#include "ToolClient.hpp"
#include "RequestSigner.hpp"
#include "WarmLease.hpp"

#include <Helpers/Logger.hpp>

#ifndef __EMSCRIPTEN__

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include <curl/curl.h>
#include <curl/multi.h>
#include <nlohmann/json.hpp>

namespace AI {
namespace {

// One in-flight easy handle plus everything it borrows for the duration of the
// transfer. curl keeps pointers into `mime`/`headers`/the field buffers, so they
// must outlive the handle — this struct owns them and is freed only after
// curl_multi_remove_handle + curl_easy_cleanup.
struct Handler {
    CURL* easy = nullptr;
    curl_mime* mime = nullptr;
    curl_slist* headers = nullptr;
    std::shared_ptr<ToolClient::Request> req;
    std::string toolName;   // for messages/logging
    // Stable backing store for the multipart fields: curl_mime_data reads lazily
    // (CURL_ZERO_TERMINATED for text, explicit length for files), so the bytes
    // these Fields own must stay put until cleanup. Owned here by value.
    std::vector<ToolClient::Field> fields;
    // For re-signing a resend after a 402 (see retry_after_payment).
    std::string apiKey;
    int paymentRetriesLeft = 15;
    std::chrono::steady_clock::time_point retryAt{};
};

// Seconds between resends while the renewal loop buys the next window. 15 tries
// cover a slow purchase (CLI pipeline + ledger close) with room to spare.
constexpr int kPaymentRetrySeconds = 5;

std::mutex gMutex;
std::vector<Handler*> gNew;           // handed off from request(), not yet in the multi
std::vector<Handler*> gCurrent;       // owned by the worker thread
std::vector<Handler*> gWaiting;       // refused with 402, resent at retryAt (worker thread)
std::atomic<bool> gShutdown{false};
std::unique_ptr<std::thread> gThread;
CURLM* gMulti = nullptr;

// libcurl write callback — binary safe. A .glb contains embedded NULs, so we
// must append by length, never treat the buffer as a C string (REANGLE_API.md §6).
size_t write_to_vector(void* data, size_t size, size_t nmemb, void* userp) {
    auto* out = static_cast<std::vector<uint8_t>*>(userp);
    const size_t n = size * nmemb;
    const auto* bytes = static_cast<const uint8_t*>(data);
    out->insert(out->end(), bytes, bytes + n);
    return n;
}

// Capture the headers we branch on: X-Cache (was it a cache hit?), X-Tool-Version
// (which pipeline built the mesh), and X-Cache-Key (the content address / library
// asset id). Case-insensitive name match.
size_t header_callback(char* buffer, size_t size, size_t nitems, void* userp) {
    auto* req = static_cast<ToolClient::Request*>(userp);
    const size_t n = size * nitems;
    std::string line(buffer, n);

    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string name = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // trim surrounding whitespace + trailing CRLF from the value
        auto notspace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notspace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notspace).base(), value.end());

        if (name == "x-cache") {
            std::string v = value;
            std::transform(v.begin(), v.end(), v.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            req->cacheHit = (v == "hit");
        } else if (name == "x-tool-version") {
            req->toolVersion = value;
        } else if (name == "x-cache-key") {
            req->cacheKey = value;
        }
    }
    return n;
}

// best-effort progress. The server sends nothing until it sends everything
// (REANGLE_API.md §2), so this is only meaningful during the final download and
// the UI must treat it as indeterminate — but we still surface it.
int xfer_callback(void* clientp, curl_off_t dltotal, curl_off_t dlnow,
                  curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) {
    auto* req = static_cast<ToolClient::Request*>(clientp);
    req->progress = (dltotal > 0) ? static_cast<float>(dlnow) / static_cast<float>(dltotal) : 0.0f;
    return 0;
}

// Map a human-readable failure for a completed-but-non-200 transfer. The service
// returns JSON errors ({"detail": "..."}) with the real code (REANGLE_API.md §3);
// we translate to something an artist understands and keep the body for the log.
// Tool-specific hints (e.g. "try a front-facing pose") belong to the flow layer;
// these stay tool-neutral and name the tool.
// Pull `detail` out of a FastAPI-style `{"detail": "..."}` error body, if the body
// is that JSON. Returns "" when the body is not JSON or has no string `detail` —
// so callers can fall back to a coded message. Truncated to keep a runaway body out
// of a toast.
std::string json_detail(const std::vector<uint8_t>& body) {
    try {
        auto j = nlohmann::json::parse(body.begin(), body.end(), nullptr, /*allow_exceptions=*/false);
        if (j.is_discarded() || !j.contains("detail") || !j["detail"].is_string()) return {};
        std::string d = j["detail"].get<std::string>();
        if (d.size() > 300) d.resize(300);
        return d;
    } catch (...) {
        return {};
    }
}

std::string message_for_http(const std::string& tool, long code,
                             const std::vector<uint8_t>& body) {
    switch (code) {
        case 401: return "The " + tool + " service did not accept this app's wallet signature.";
        case 402: return "Paid AI time ran out and could not be renewed \xE2\x80\x94 check the wallet balance, then switch AI on again.";
        case 413: return "Drawing is too large to send — reduce the selection size.";
        case 422: return "The " + tool + " request was malformed (internal bug).";
        case 500: return "The " + tool + " pipeline failed on this drawing — try a clearer input.";
        case 502:
        case 504: {
            // The proxy's 840 s budget returns 504 with a JSON `detail` explaining a
            // genuinely stuck job. Now that the client timeout (≥900 s) outlasts that
            // budget, this path is actually reachable, so surface the service's own
            // words rather than "try again in a moment" — which would train the
            // retry-twice distrust the timeout design exists to avoid (MESH_API.md §3).
            std::string detail = json_detail(body);
            if (!detail.empty()) return "The " + tool + " service: " + detail;
            return "The " + tool + " service could not finish this request in time.";
        }
        case 503: return "The " + tool + " service is misconfigured — try again later.";
        default:  break;
    }
    std::string detail = json_detail(body);
    if (detail.empty()) {
        detail.assign(body.begin(), body.end());
        if (detail.size() > 300) detail.resize(300);
    }
    return "The " + tool + " service errored (HTTP " + std::to_string(code) + "): " + detail;
}

// The .glb ASCII magic. Both current tools return model/gltf-binary; validating
// before load keeps a JSON error body (on an unexpected 200-with-wrong-body path)
// out of the mesh loader (REANGLE_API.md §6).
bool looks_like_glb(const std::vector<uint8_t>& b) {
    return b.size() >= 12 && std::memcmp(b.data(), "glTF", 4) == 0;
}

void finish(Handler* h, CURLcode result) {
    ToolClient::Request& req = *h->req;
    if (result == CURLE_OK) {
        curl_easy_getinfo(h->easy, CURLINFO_RESPONSE_CODE, &req.httpCode);
        if (req.httpCode == 200 && looks_like_glb(req.glb)) {
            req.status = ToolClient::Request::Status::SUCCESS;
        } else if (req.httpCode == 200) {
            req.error = "The " + h->toolName + " service returned a non-model response.";
            req.glb.clear();
            req.status = ToolClient::Request::Status::FAILURE;
        } else {
            req.error = message_for_http(h->toolName, req.httpCode, req.glb);
            // Worker thread: use cross_platform_println (plain stdout), NOT
            // Logger::log — the latter runs a UI callback under its lock on THIS
            // thread and throws on an unknown category. The user-facing message
            // is surfaced on the main thread by the flow's tick via req.error.
            Logger::get().cross_platform_println(
                "[" + h->toolName + "] HTTP " + std::to_string(req.httpCode) + ": " +
                std::string(req.glb.begin(), req.glb.end()).substr(0, 300));
            req.glb.clear();
            req.status = ToolClient::Request::Status::FAILURE;
        }
    } else {
        // Transport failure (timeout, DNS, TLS, connection reset). A retry after a
        // timeout usually collects a finished, cached result (REANGLE_API.md §4).
        req.error = "The " + h->toolName + " request failed: " + curl_easy_strerror(result);
        req.glb.clear();
        req.status = ToolClient::Request::Status::FAILURE;
    }
}

// Auth headers for one attempt. The signature carries a time and a nonce, so a
// resend needs a fresh one.
void set_auth_headers(Handler* h) {
    if (h->headers) { curl_slist_free_all(h->headers); h->headers = nullptr; }
    if (!h->apiKey.empty())   // legacy shared key: optional override, retired server-side
        h->headers = curl_slist_append(h->headers, ("X-API-Key: " + h->apiKey).c_str());
    for (const auto& sh : RequestSigner::sign_request("POST", "/tools/" + h->toolName, h->toolName, ""))
        h->headers = curl_slist_append(h->headers, (sh.name + ": " + sh.value).c_str());
    curl_easy_setopt(h->easy, CURLOPT_HTTPHEADER, h->headers);
}

// The paid window ran out just before this request (the renewal loop only
// notices at its next tick). The proxy refuses before reading the upload, so
// nothing was spent: ask the loop to renew now, and resend once it has paid.
// False when a resend is pointless (AI switched off, or out of tries).
bool retry_after_payment(Handler* h, CURLcode result) {
    if (result != CURLE_OK) return false;
    long code = 0;
    curl_easy_getinfo(h->easy, CURLINFO_RESPONSE_CODE, &code);
    if (code != 402 || h->paymentRetriesLeft <= 0 || !WarmLease::any_enabled()) return false;
    --h->paymentRetriesLeft;
    h->req->glb.clear();
    h->req->progress = 0.0f;
    h->retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(kPaymentRetrySeconds);
    WarmLease::renew_now();
    Logger::get().cross_platform_println(
        "[" + h->toolName + "] paid window ended; renewing, then resending");
    return true;
}

void free_handler(Handler* h) {
    if (h->easy) curl_easy_cleanup(h->easy);
    if (h->mime) curl_mime_free(h->mime);
    if (h->headers) curl_slist_free_all(h->headers);
    delete h;
}

// Move handles queued by request() into the multi (worker thread only).
void add_new_handlers_to_multi() {
    std::scoped_lock lock(gMutex);
    for (Handler* h : gNew) {
        curl_multi_add_handle(gMulti, h->easy);
        gCurrent.push_back(h);
    }
    gNew.clear();
}

// The background transfer loop. Started lazily on the first request(), lives
// until cleanup() sets gShutdown and joins.
void worker_update() {
    gMulti = curl_multi_init();
    int stillRunning = 0;

    for (;;) {
        if (gShutdown) break;

        add_new_handlers_to_multi();
        CURLMcode mc = curl_multi_perform(gMulti, &stillRunning);

        for (;;) {
            int msgCount = 0;
            CURLMsg* msg = curl_multi_info_read(gMulti, &msgCount);
            if (!msg) break;
            if (msg->msg != CURLMSG_DONE) continue;
            auto it = std::find_if(gCurrent.begin(), gCurrent.end(),
                                   [&](Handler* h) { return h->easy == msg->easy_handle; });
            if (it != gCurrent.end()) {
                Handler* h = *it;
                curl_multi_remove_handle(gMulti, h->easy);
                gCurrent.erase(it);
                if (retry_after_payment(h, msg->data.result)) {
                    gWaiting.push_back(h);
                } else {
                    finish(h, msg->data.result);
                    WarmLease::note_tool_finished();
                    free_handler(h);
                }
            }
        }

        // Resend requests that were waiting on a window purchase.
        for (auto it = gWaiting.begin(); it != gWaiting.end();) {
            Handler* h = *it;
            if (std::chrono::steady_clock::now() < h->retryAt) { ++it; continue; }
            set_auth_headers(h);
            curl_multi_add_handle(gMulti, h->easy);
            gCurrent.push_back(h);
            it = gWaiting.erase(it);
        }

        if (mc != CURLM_OK) {
            Logger::get().cross_platform_println("[toolclient] curl_multi failed; worker stopping.");
            break;
        }
        int numfds = 0;
        curl_multi_poll(gMulti, nullptr, 0, 1000, &numfds);
    }

    // Fail anything still in flight so no handle waits forever on shutdown.
    for (Handler* h : gCurrent) {
        h->req->error = "Request cancelled (application closing).";
        h->req->status = ToolClient::Request::Status::FAILURE;
        curl_multi_remove_handle(gMulti, h->easy);
        free_handler(h);
    }
    gCurrent.clear();
    for (Handler* h : gWaiting) {
        h->req->error = "Request cancelled (application closing).";
        h->req->status = ToolClient::Request::Status::FAILURE;
        free_handler(h);
    }
    gWaiting.clear();
    curl_multi_cleanup(gMulti);
    gMulti = nullptr;
}

}  // namespace

void ToolClient::init() {
    // curl_global_init is owned by FileDownloader::init (called alongside this in
    // main.cpp); we only reset our own shutdown flag.
    gShutdown = false;
}

std::shared_ptr<ToolClient::Request> ToolClient::request(
        const std::string& baseUrl, const std::string& apiKey,
        const std::string& toolName, std::vector<Field> fields, long timeoutSeconds) {
    auto req = std::make_shared<Request>();

    if (baseUrl.empty()) {
        req->error = "The " + toolName + " tool is not configured (no endpoint URL).";
        req->status = Request::Status::FAILURE;
        return req;
    }
    if (fields.empty()) {
        req->error = "Nothing to send to the " + toolName + " tool (no fields).";
        req->status = Request::Status::FAILURE;
        return req;
    }

    auto* h = new Handler();
    h->req = req;
    h->toolName = toolName;
    h->fields = std::move(fields);   // own the field bytes for the transfer's lifetime

    h->easy = curl_easy_init();
    if (!h->easy) {
        free_handler(h);
        req->error = "The " + toolName + " request could not be created (curl init failed).";
        req->status = Request::Status::FAILURE;
        return req;
    }

    std::string url = baseUrl;
    if (!url.empty() && url.back() == '/') url.pop_back();
    url += "/tools/" + toolName;   // the proxy routes by tool name → RunPod endpoint
    curl_easy_setopt(h->easy, CURLOPT_URL, url.c_str());

    // --- auth --------------------------------------------------------------
    // X-API-Key stays (coarse gate + coordinated cutover), plus the Phase-1
    // signed-identity headers so the proxy attributes inference to the wallet
    // pubkey, not the shared key (AI_BILLING_INTEGRATION.md §5-6). No-op when
    // no DevKeys identity is loaded.
    h->apiKey = apiKey;
    set_auth_headers(h);

    // --- multipart body ----------------------------------------------------
    h->mime = curl_mime_init(h->easy);
    for (const Field& f : h->fields) {
        curl_mimepart* part = curl_mime_addpart(h->mime);
        curl_mime_name(part, f.name.c_str());
        if (!f.bytes.empty()) {   // file part
            if (!f.filename.empty()) curl_mime_filename(part, f.filename.c_str());
            if (!f.mimeType.empty()) curl_mime_type(part, f.mimeType.c_str());
            curl_mime_data(part, reinterpret_cast<const char*>(f.bytes.data()), f.bytes.size());
        } else {                  // text part
            curl_mime_data(part, f.textValue.c_str(), CURL_ZERO_TERMINATED);
        }
    }
    curl_easy_setopt(h->easy, CURLOPT_MIMEPOST, h->mime);

    // --- timeouts (REANGLE_API.md §2, MESH_API.md §3) ----------------------
    // A cold serverless worker can take minutes to first byte; a "reasonable"
    // default aborts mid-cold-start while the job keeps running server-side. The
    // budget is per-tool (mesh cold-start measured ~547 s) and must exceed the
    // service's own budget so a stuck job surfaces as its JSON error, not a client
    // timeout.
    curl_easy_setopt(h->easy, CURLOPT_TIMEOUT, (long)timeoutSeconds);  // whole transfer
    curl_easy_setopt(h->easy, CURLOPT_CONNECTTIMEOUT, 15L);    // TCP+TLS only
    // During a cold start literally nothing transfers for minutes — the exact
    // condition the low-speed abort exists to kill. Disable it here.
    curl_easy_setopt(h->easy, CURLOPT_LOW_SPEED_LIMIT, 0L);
    curl_easy_setopt(h->easy, CURLOPT_LOW_SPEED_TIME, 0L);
    curl_easy_setopt(h->easy, CURLOPT_NOSIGNAL, 1L);
    // No CURLOPT_FOLLOWLOCATION: this is a stable HTTPS POST endpoint. An
    // unexpected 3xx would otherwise silently downgrade the multipart POST to a
    // GET; we'd rather it surface as a non-200 the caller reports.
    curl_easy_setopt(h->easy, CURLOPT_USERAGENT, "Inkternity-Tools/1.0");

    // --- TLS: verification stays ON ---------------------------------------
    // The API key rides in a request header; without certificate verification it
    // is exposed to anyone able to intercept the connection (REANGLE_API.md §5).
    // (FileDownloader disables verification for public asset downloads — we must
    // NOT copy that here.)
    curl_easy_setopt(h->easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h->easy, CURLOPT_SSL_VERIFYHOST, 2L);
    // This build's libcurl uses the OpenSSL backend, which on Windows ships with
    // NO default CA store — so verifying a perfectly valid cert fails with
    // CURLE_PEER_FAILED_VERIFICATION ("SSL peer certificate ... was not OK").
    // NATIVE_CA makes it read the OS trust store (Windows cert store), keeping
    // verification ON. No-op where the backend already uses the system store.
    curl_easy_setopt(h->easy, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);

    // --- binary-safe collection + header capture ---------------------------
    curl_easy_setopt(h->easy, CURLOPT_WRITEFUNCTION, write_to_vector);
    curl_easy_setopt(h->easy, CURLOPT_WRITEDATA, &req->glb);
    curl_easy_setopt(h->easy, CURLOPT_HEADERFUNCTION, header_callback);
    curl_easy_setopt(h->easy, CURLOPT_HEADERDATA, req.get());
    curl_easy_setopt(h->easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h->easy, CURLOPT_XFERINFOFUNCTION, xfer_callback);
    curl_easy_setopt(h->easy, CURLOPT_XFERINFODATA, req.get());

    {
        std::scoped_lock lock(gMutex);
        gNew.push_back(h);
    }
    WarmLease::note_tool_started();
    if (!gThread)
        gThread = std::make_unique<std::thread>(worker_update);

    return req;
}

void ToolClient::cleanup() {
    if (gThread && gThread->joinable()) {
        gShutdown = true;
        gThread->join();
    }
    gThread = nullptr;
    // Drain any handlers queued but never picked up by the (now-stopped) worker.
    std::scoped_lock lock(gMutex);
    for (Handler* h : gNew) {
        h->req->error = "Request cancelled (application closing).";
        h->req->status = Request::Status::FAILURE;
        free_handler(h);
    }
    gNew.clear();
}

}  // namespace AI

#else  // __EMSCRIPTEN__

// The WASM build cannot reach the service (no CORS — REANGLE_API.md §9). Provide
// the symbols so shared UI code links, but fail every request immediately.
namespace AI {

void ToolClient::init() {}
void ToolClient::cleanup() {}

std::shared_ptr<ToolClient::Request> ToolClient::request(
        const std::string&, const std::string&, const std::string& toolName,
        std::vector<Field>) {
    auto req = std::make_shared<Request>();
    req->error = "The " + toolName + " tool is not available in the web version.";
    req->status = Request::Status::FAILURE;
    return req;
}

}  // namespace AI

#endif
