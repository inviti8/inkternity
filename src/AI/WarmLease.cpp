#include "WarmLease.hpp"

#include <atomic>
#include "RequestSigner.hpp"
#include "WarmPay.hpp"
#include "X402Challenge.hpp"

#include <Helpers/Logger.hpp>

#ifndef __EMSCRIPTEN__

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

namespace AI {
namespace {

using Clock = std::chrono::steady_clock;

// One held lease. Guarded by gMutex (UI reads state/elapsed under the same lock;
// those calls are per-frame and cheap). No atomics — the map would not be movable.
struct Lease {
    std::string        leaseId;
    WarmLease::State   state = WarmLease::State::WARMING;
    float              elapsed = 0.0f;
    Clock::time_point  nextRenew{};        // default (epoch) → due immediately on acquire
    bool               releaseRequested = false;
};

std::atomic<bool> gShutdown{false};

std::mutex gMutex;                          // guards gUrl/gKey/gLeases + CV predicate + billing
std::condition_variable gCv;
std::string gUrl, gKey;                     // shared base + key (same for both tools)
std::map<std::string, Lease> gLeases;       // key = tool name ("reangle" | "mesh")
std::unique_ptr<std::thread> gThread;

// Billing (Phase 4). Set once the artist consents; the renewal thread reads these
// to answer a 402 by paying a warm window on-chain. gConsumedPriceIds guards
// against paying the same quote twice within a retry storm (§4 settle-on-grant).
bool gPayEnabled = false;
PayContext gPayCtx;
std::set<std::string> gConsumedPriceIds;
std::atomic<bool> gNeedsFunds{false};

// Idle stop. gUsedSincePurchase: a tool request started since the last window
// was bought. gWindowsBought: windows bought since AI was switched on (the
// first is always bought). gIdleStop is sticky until the next enable so both
// tools' renewals in one batch reach the same decision.
std::atomic<bool> gUsedSincePurchase{false};
std::atomic<int>  gToolsInFlight{0};
std::atomic<int>  gWindowsBought{0};
std::atomic<bool> gIdleStop{false};
std::atomic<bool> gIdleStoppedNotice{false};

// Prepaid value (AI_BILLING_PACKS.md). With no own-wallet payment set up, a 402
// that offers packs means "this install has no value left": gNeedsValue tells
// the GUI to offer "Add value". Value is spent by the server while a lease is
// held, so idleness is timed here: gLastUseS is the last switch-on or tool
// request, in steady-clock seconds.
std::atomic<bool> gNeedsValue{false};
std::atomic<long long> gLastUseS{0};
constexpr long long kValueIdleStopS = 15 * 60;
long long steady_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
}

// Fallback lease-metering label when no wallet identity is loaded. With a
// DevKeys identity present, the label IS the wallet pubkey (per-user
// attribution) — the single-string change AI_BILLING_INTEGRATION.md §5 calls
// the whole attribution gap. Kept only as the pre-identity fallback.
const char* kLabel = "inkternity";

// The metering label for /warm bodies: the wallet pubkey when signing is
// available, else the legacy shared label.
std::string lease_label() {
    return RequestSigner::available() ? RequestSigner::pubkey() : std::string(kLabel);
}

// Append the Phase-1 signed-identity headers (X-Ink-Pubkey / X-Ink-Auth) to a
// curl header list, alongside the existing X-API-Key. No-op when no identity is
// loaded. Returns the (possibly-grown) list.
curl_slist* append_signed_headers(curl_slist* headers, const std::string& method,
                                  const std::string& tool, const std::string& leaseId) {
    for (const auto& h : RequestSigner::sign_request(method, "/warm", tool, leaseId))
        headers = curl_slist_append(headers, (h.name + ": " + h.value).c_str());
    return headers;
}

size_t collect(void* data, size_t size, size_t nmemb, void* userp) {
    auto* out = static_cast<std::string*>(userp);
    out->append(static_cast<const char*>(data), size * nmemb);
    return size * nmemb;
}

// Shared TLS/timeout policy (matches ReangleClient): verification ON, backed by the
// Windows system cert store (OpenSSL backend has no default CA store). The /warm
// call is a fast JSON round-trip, so a SHORT timeout — a 30 s (cold-start-sized)
// budget it never needs would let two failures exceed the 60 s TTL and drop the
// lease (WARM_LEASE_FIX_PROMPT.md §5).
void apply_common(CURL* c, curl_slist* headers) {
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);
}

std::string warm_url(const std::string& baseUrl) {
    std::string u = baseUrl;
    if (!u.empty() && u.back() == '/') u.pop_back();
    return u + "/warm";
}

struct WarmResult {
    bool        ok = false;
    std::string leaseId;
    bool        ready = false;
    double      elapsed = 0.0;
    double      ttl = 60.0;          // lease_ttl_s from the response
    double      renewWithin = 20.0;  // renew_within_s from the response
    bool        paymentRequired = false;  // HTTP 402 — no live paid window
    std::string body;                     // response body (the x402 challenge on 402)
};

// Build a /warm body. `tool` is ALWAYS included — omitting it warms reangle by
// default (the bug). `lease_id` only on renew/release.
std::string warm_body(const std::string& tool, const std::string& leaseId) {
    std::string b = "{\"tool\":\"" + tool + "\",\"label\":\"" + lease_label() + "\"";
    if (!leaseId.empty()) b += ",\"lease_id\":\"" + leaseId + "\"";
    b += "}";
    return b;
}

// POST /warm for `tool` — acquire (empty leaseId) or extend. ok=false on any
// transport/HTTP/parse failure; the caller maps that to State::FAILED + a retry.
WarmResult post_warm(const std::string& baseUrl, const std::string& key,
                     const std::string& tool, const std::string& leaseId) {
    WarmResult r;
    CURL* c = curl_easy_init();
    if (!c) return r;

    const std::string url = warm_url(baseUrl);
    const std::string body = warm_body(tool, leaseId);
    std::string resp;

    curl_slist* headers = nullptr;
    if (!key.empty())   // legacy shared key: optional override, retired server-side
        headers = curl_slist_append(headers, ("X-API-Key: " + key).c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = append_signed_headers(headers, "POST", tool, leaseId);

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)body.size());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &resp);
    apply_common(c, headers);

    const CURLcode code = curl_easy_perform(c);
    long http = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);

    if (code != CURLE_OK) {
        Logger::get().cross_platform_println(std::string("[warm:") + tool +
            "] request failed: " + curl_easy_strerror(code));
        return r;
    }
    if (http != 200) {
        Logger::get().cross_platform_println("[warm:" + tool + "] HTTP " +
            std::to_string(http) + ": " + resp.substr(0, 200));
        if (http == 402) { r.paymentRequired = true; r.body = resp; }
        return r;
    }
    auto j = nlohmann::json::parse(resp, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return r;

    r.leaseId     = j.value("lease_id", leaseId);
    r.ready       = j.value("ready", false);
    r.elapsed     = j.value("elapsed_s", 0.0);
    r.ttl         = j.value("lease_ttl_s", 60.0);
    r.renewWithin = j.value("renew_within_s", 20.0);
    r.ok = true;
    return r;
}

// Wrap post_warm with the Phase-4 pay path: on a 402, if billing is enabled and
// consented, buy a warm window on-chain (once per quote) and retry. Runs on the
// renewal thread, entirely OUTSIDE gMutex — settlement is a 5-10 s CLI round trip.
WarmResult warm_with_pay(const std::string& baseUrl, const std::string& key,
                         const std::string& tool, const std::string& leaseId) {
    WarmResult r = post_warm(baseUrl, key, tool, leaseId);
    if (r.ok || !r.paymentRequired) return r;

    PayContext ctx;
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(gMutex);
        enabled = gPayEnabled;
        ctx = gPayCtx;
    }
    if (!enabled) {
        // No own-wallet payment. When the server offers prepaid value, this
        // 402 means the install has none left: stop asking (each try is a
        // refusal) and let the GUI offer "Add value".
        const auto j = nlohmann::json::parse(r.body, nullptr, /*allow_exceptions=*/false);
        const nlohmann::json* packs = nullptr;
        if (j.is_object()) {
            if (j.contains("packs")) packs = &j["packs"];
            else if (j.contains("detail") && j["detail"].is_object() && j["detail"].contains("packs")) packs = &j["detail"]["packs"];
        }
        if (packs && packs->is_object() && packs->value("available", false)) {
            gNeedsValue = true;
            std::lock_guard<std::mutex> lk(gMutex);
            for (auto& [t, L] : gLeases) L.releaseRequested = true;
        }
        return r;   // otherwise: no consent/identity — surfaces as FAILED
    }

    auto ch = X402Challenge::parse(r.body);
    if (!ch || !ch->valid()) {
        Logger::get().cross_platform_println("[warm:" + tool + "] 402 with unparseable challenge");
        return r;
    }

    // Idle stop: a whole paid window went by without a tool request, so do not
    // buy another. Release the leases; the artist switches AI back on to resume.
    if (gIdleStop ||
        (gWindowsBought > 0 && !gUsedSincePurchase && gToolsInFlight == 0)) {
        if (!gIdleStop.exchange(true)) {
            gIdleStoppedNotice = true;
            Logger::get().cross_platform_println(
                "[warm] idle for a whole paid window; not buying another");
        }
        std::lock_guard<std::mutex> lk(gMutex);
        for (auto& [t, L] : gLeases) L.releaseRequested = true;
        return r;
    }

    // Don't pay the same quote twice (retry storms / settle-on-grant pending window).
    {
        std::lock_guard<std::mutex> lk(gMutex);
        if (!ch->priceId.empty() && gConsumedPriceIds.count(ch->priceId))
            return post_warm(baseUrl, key, tool, leaseId);   // already paid; just retry
        auto it = gLeases.find(tool);                          // show PAYING while we settle
        if (it != gLeases.end()) it->second.state = WarmLease::State::PAYING;
    }

    const SettleResult s = settle_window(*ch, tool, baseUrl, key, ctx);
    if (!s.ok) {
        Logger::get().cross_platform_println("[warm:" + tool + "] window purchase failed: " + s.error);
        if (s.needsFunds) gNeedsFunds = true;
        return r;   // stays FAILED; the artist sees the reason in the log
    }
    {
        std::lock_guard<std::mutex> lk(gMutex);
        if (!ch->priceId.empty()) gConsumedPriceIds.insert(ch->priceId);
    }
    ++gWindowsBought;
    gUsedSincePurchase = false;
    return post_warm(baseUrl, key, tool, leaseId);   // window granted (or pending) — retry
}

void delete_warm(const std::string& baseUrl, const std::string& key,
                 const std::string& tool, const std::string& leaseId) {
    if (leaseId.empty()) return;
    CURL* c = curl_easy_init();
    if (!c) return;
    const std::string url = warm_url(baseUrl);
    const std::string body = warm_body(tool, leaseId);   // include tool — releasing
    std::string resp;                                    // the wrong tool leaks the lease
    curl_slist* headers = nullptr;
    if (!key.empty())   // legacy shared key: optional override, retired server-side
        headers = curl_slist_append(headers, ("X-API-Key: " + key).c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = append_signed_headers(headers, "DELETE", tool, leaseId);
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "DELETE");
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)body.size());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &resp);
    apply_common(c, headers);
    curl_easy_perform(c);   // best-effort; the lease also lapses on its own
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
}

// The renewal loop. One thread renews every held lease before its TTL. Wakes on a
// 1 s tick (cheap — at most two leases), on enable/disable (CV), and on shutdown.
void worker() {
    for (;;) {
        std::vector<std::pair<std::string, std::string>> toRenew;    // (tool, leaseId)
        std::vector<std::pair<std::string, std::string>> toRelease;  // (tool, leaseId)
        std::string url, key;
        bool shuttingDown = false;
        {
            std::unique_lock<std::mutex> lk(gMutex);
            gCv.wait_for(lk, std::chrono::seconds(1), [] {
                if (gShutdown.load()) return true;
                const auto now = Clock::now();
                for (auto& [t, L] : gLeases)
                    if (L.releaseRequested || L.nextRenew <= now) return true;
                return false;
            });
            url = gUrl; key = gKey;
            shuttingDown = gShutdown.load();
            const auto now = Clock::now();
            // Value mode: a held lease spends value every minute, so switch
            // off after a quiet spell. (The own-wallet path has its own idle
            // stop, at the moment the next window would be bought.)
            if (!gPayEnabled && !gLeases.empty() && gToolsInFlight == 0 &&
                steady_s() - gLastUseS > kValueIdleStopS) {
                bool any = false;
                for (auto& [t, L] : gLeases) if (!L.releaseRequested) { L.releaseRequested = true; any = true; }
                if (any) gIdleStoppedNotice = true;
            }
            for (auto& [t, L] : gLeases) {
                if (shuttingDown || L.releaseRequested)
                    toRelease.emplace_back(t, L.leaseId);
                else if (L.nextRenew <= now)
                    toRenew.emplace_back(t, L.leaseId);
            }
        }

        // Network OUTSIDE the lock.
        for (auto& [t, lid] : toRelease) delete_warm(url, key, t, lid);
        std::vector<std::pair<std::string, WarmResult>> results;
        results.reserve(toRenew.size());
        for (auto& [t, lid] : toRenew) results.emplace_back(t, warm_with_pay(url, key, t, lid));

        {
            std::lock_guard<std::mutex> lk(gMutex);
            for (auto& [t, lid] : toRelease) gLeases.erase(t);
            const auto now = Clock::now();
            for (auto& [t, r] : results) {
                auto it = gLeases.find(t);
                if (it == gLeases.end() || it->second.releaseRequested) continue;
                Lease& L = it->second;
                if (r.ok) {
                    L.leaseId = r.leaseId;
                    L.state = r.ready ? WarmLease::State::WARM : WarmLease::State::WARMING;
                    L.elapsed = static_cast<float>(r.elapsed);
                    // Renew by (ttl - renew_within), not "sleep renew_within" — the
                    // service means "renew when within renew_within of expiry"
                    // (WARM_LEASE_FIX_PROMPT.md §4). Clamp to a sane floor.
                    double interval = r.ttl - r.renewWithin;
                    if (interval < 5.0) interval = 5.0;
                    L.nextRenew = now + std::chrono::duration_cast<Clock::duration>(
                                            std::chrono::duration<double>(interval));
                } else {
                    L.state = WarmLease::State::FAILED;
                    L.nextRenew = now + std::chrono::seconds(3);   // retry soon, stay under TTL
                }
            }
        }

        if (shuttingDown) break;
    }
}

}  // namespace

void WarmLease::init() { gShutdown = false; }

void WarmLease::enable(const std::string& baseUrl, const std::string& apiKey,
                       const std::string& tool) {
    {
        std::lock_guard<std::mutex> lk(gMutex);
        gUrl = baseUrl;
        gKey = apiKey;
        bool anyHeld = false;
        for (auto& [t, L] : gLeases) if (!L.releaseRequested) anyHeld = true;
        if (!anyHeld) {               // a fresh switch-on: restart the idle count
            gLastUseS = steady_s();
            gWindowsBought = 0;
            gUsedSincePurchase = false;
            gIdleStop = false;
        }
        auto it = gLeases.find(tool);
        if (it == gLeases.end()) {
            Lease L;
            L.state = State::WARMING;
            L.nextRenew = Clock::now();   // acquire on the next tick
            gLeases.emplace(tool, std::move(L));
        } else {
            it->second.releaseRequested = false;   // re-enable a lease mid-release
        }
        if (!gThread)
            gThread = std::make_unique<std::thread>(worker);
    }
    gCv.notify_all();
}

bool WarmLease::take_needs_funds() { return gNeedsFunds.exchange(false); }
bool WarmLease::take_needs_value() { return gNeedsValue.exchange(false); }
bool WarmLease::take_idle_stopped() { return gIdleStoppedNotice.exchange(false); }

void WarmLease::note_tool_started()  { gUsedSincePurchase = true; gLastUseS = steady_s(); ++gToolsInFlight; }
void WarmLease::note_tool_finished() { gUsedSincePurchase = true; gLastUseS = steady_s(); --gToolsInFlight; }

void WarmLease::renew_now() {
    {
        std::lock_guard<std::mutex> lk(gMutex);
        const auto now = Clock::now();
        for (auto& [t, L] : gLeases)
            if (!L.releaseRequested && L.state != State::PAYING) L.nextRenew = now;
    }
    gCv.notify_all();
}

void WarmLease::disable(const std::string& tool) {
    {
        std::lock_guard<std::mutex> lk(gMutex);
        auto it = gLeases.find(tool);
        if (it != gLeases.end()) it->second.releaseRequested = true;
    }
    gCv.notify_all();
}

void WarmLease::disable_all() {
    {
        std::lock_guard<std::mutex> lk(gMutex);
        for (auto& [t, L] : gLeases) L.releaseRequested = true;
    }
    gCv.notify_all();
}

void WarmLease::set_billing(const PayContext& ctx) {
    std::lock_guard<std::mutex> lk(gMutex);
    gPayCtx = ctx;
    gPayEnabled = (ctx.cli != nullptr && !ctx.secret.empty() && !ctx.pubkey.empty());
}

void WarmLease::clear_billing() {
    std::lock_guard<std::mutex> lk(gMutex);
    gPayEnabled = false;
    gPayCtx = PayContext{};
    gConsumedPriceIds.clear();
}

void WarmLease::cleanup() {
    { std::lock_guard<std::mutex> lk(gMutex); gShutdown = true; }
    gCv.notify_all();
    if (gThread && gThread->joinable()) gThread->join();
    gThread = nullptr;
    std::lock_guard<std::mutex> lk(gMutex);
    gLeases.clear();
}

bool WarmLease::is_enabled(const std::string& tool) {
    std::lock_guard<std::mutex> lk(gMutex);
    auto it = gLeases.find(tool);
    return it != gLeases.end() && !it->second.releaseRequested;
}

WarmLease::State WarmLease::state(const std::string& tool) {
    std::lock_guard<std::mutex> lk(gMutex);
    auto it = gLeases.find(tool);
    if (it == gLeases.end() || it->second.releaseRequested) return State::OFF;
    return it->second.state;
}

float WarmLease::elapsed_s(const std::string& tool) {
    std::lock_guard<std::mutex> lk(gMutex);
    auto it = gLeases.find(tool);
    return (it == gLeases.end()) ? 0.0f : it->second.elapsed;
}

WarmLease::State WarmLease::combined_state() {
    std::lock_guard<std::mutex> lk(gMutex);
    bool any = false, anyFailed = false, anyPaying = false, allWarm = true;
    for (auto& [t, L] : gLeases) {
        if (L.releaseRequested) continue;
        any = true;
        if (L.state == State::FAILED) anyFailed = true;
        if (L.state == State::PAYING) anyPaying = true;
        if (L.state != State::WARM) allWarm = false;
    }
    if (!any) return State::OFF;
    if (anyFailed) return State::FAILED;
    if (anyPaying) return State::PAYING;
    return allWarm ? State::WARM : State::WARMING;
}

bool WarmLease::any_enabled() {
    std::lock_guard<std::mutex> lk(gMutex);
    for (auto& [t, L] : gLeases)
        if (!L.releaseRequested) return true;
    return false;
}

}  // namespace AI

#else  // __EMSCRIPTEN__

namespace AI {
void WarmLease::init() {}
void WarmLease::cleanup() {}
void WarmLease::enable(const std::string&, const std::string&, const std::string&) {}
void WarmLease::disable(const std::string&) {}
void WarmLease::disable_all() {}
void WarmLease::set_billing(const PayContext&) {}
void WarmLease::clear_billing() {}
bool WarmLease::is_enabled(const std::string&) { return false; }
WarmLease::State WarmLease::state(const std::string&) { return State::OFF; }
float WarmLease::elapsed_s(const std::string&) { return 0.0f; }
WarmLease::State WarmLease::combined_state() { return State::OFF; }
bool WarmLease::any_enabled() { return false; }
bool WarmLease::take_needs_funds() { return false; }
bool WarmLease::take_needs_value() { return false; }
bool WarmLease::take_idle_stopped() { return false; }
void WarmLease::note_tool_started() {}
void WarmLease::note_tool_finished() {}
void WarmLease::renew_now() {}
}  // namespace AI

#endif
