#include "PacksClient.hpp"

#ifndef __EMSCRIPTEN__

#include "RequestSigner.hpp"

#include <Helpers/Logger.hpp>
#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

namespace AI {
namespace {

std::mutex gMutex;
PacksClient::Snapshot gState;
std::atomic<bool> gOrderBusy{false}, gPollBusy{false}, gBalanceBusy{false};

template <typename F> void change(F&& f) {
    std::lock_guard<std::mutex> lk(gMutex);
    f(gState);
    ++gState.revision;
}

size_t collect(void* data, size_t size, size_t nmemb, void* userp) {
    static_cast<std::string*>(userp)->append(static_cast<const char*>(data), size * nmemb);
    return size * nmemb;
}

struct Reply {
    bool        sent = false;   // the request reached a server
    long        http = 0;
    std::string body;
    std::string transportError;
};

// One signed request. `path` is what the server sees and what is signed.
Reply call(const std::string& endpoint, const std::string& apiKey, const char* method, const std::string& path) {
    Reply r;
    CURL* c = curl_easy_init();
    if (!c) { r.transportError = "could not start a request"; return r; }
    std::string base = endpoint;
    if (!base.empty() && base.back() == '/') base.pop_back();
    const std::string url = base + path;

    curl_slist* headers = nullptr;
    if (!apiKey.empty()) headers = curl_slist_append(headers, ("X-API-Key: " + apiKey).c_str());
    for (const auto& h : RequestSigner::sign_request(method, path, "packs", ""))
        headers = curl_slist_append(headers, (h.name + ": " + h.value).c_str());
    const bool post = std::string(method) == "POST";
    if (post) {
        headers = curl_slist_append(headers, "Content-Type: application/json");
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, "{}");
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, 2L);
    }
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);   // the proxy reads the payment network inside these calls
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);
    const CURLcode code = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.http);
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    if (code != CURLE_OK) r.transportError = curl_easy_strerror(code);
    else r.sent = true;
    // Never the body: an order's body carries the payment reference.
    Logger::get().cross_platform_println(std::string("[packs] ") + method + " " + path + " -> " +
        (r.sent ? "HTTP " + std::to_string(r.http) : "failed: " + r.transportError));
    return r;
}

// A JSON value that may be a string or a number, as text.
std::string text_of(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number()) { char b[48]; std::snprintf(b, sizeof b, "%.7g", it->get<double>()); return b; }
    return {};
}

void take_balance(PacksClient::Snapshot& s, const nlohmann::json& j) {
    const std::string b = text_of(j, "balance");
    if (!b.empty()) { s.balance = b; s.balanceKnown = true; }
    const std::string m = text_of(j, "max_balance");
    if (!m.empty()) s.maxBalance = m;
    if (j.contains("approx_seconds") && j["approx_seconds"].is_number()) s.approxSeconds = j["approx_seconds"].get<double>();
}

std::string failure_words(const Reply& r) {
    if (!r.sent) return "Could not reach the AI service. Check your connection and try again.";
    if (r.http == 401) return "The AI service did not recognise this app.";
    if (r.http == 503) return "The AI service cannot take payments right now. Try again in a minute.";
    return "The AI service answered with an error (" + std::to_string(r.http) + ").";
}

}  // namespace

void PacksClient::request_order(const std::string& endpoint, const std::string& apiKey) {
    if (gOrderBusy.exchange(true)) return;
    change([](Snapshot& s) { s.orderLoading = true; s.haveOrder = false; s.amounts.clear(); s.paid = false; s.full = false; s.error.clear(); });
    std::thread([endpoint, apiKey] {
        const Reply r = call(endpoint, apiKey, "POST", "/packs/order");
        const auto j = (r.sent && r.http == 200) ? nlohmann::json::parse(r.body, nullptr, false) : nlohmann::json();
        change([&](Snapshot& s) {
            s.orderLoading = false;
            if (r.sent && r.http == 404) { s.unavailable = true; s.error = "Adding value is not available at this AI service yet."; return; }
            if (!j.is_object()) { s.error = failure_words(r); return; }
            s.unavailable = false;
            take_balance(s, j);
            s.full = j.value("full", false);
            if (j.contains("amounts") && j["amounts"].is_array())
                for (const auto& a : j["amounts"]) {
                    Amount am;
                    am.amount = text_of(a, "amount");
                    am.payUri = text_of(a, "pay_uri");
                    if (!am.amount.empty() && !am.payUri.empty()) s.amounts.push_back(std::move(am));
                }
            s.haveOrder = !s.amounts.empty() || s.full;
            if (!s.haveOrder) s.error = "The AI service sent nothing to pay.";
        });
        gOrderBusy = false;
    }).detach();
}

void PacksClient::poll_order(const std::string& endpoint, const std::string& apiKey) {
    if (gPollBusy.exchange(true)) return;
    std::thread([endpoint, apiKey] {
        const Reply r = call(endpoint, apiKey, "GET", "/packs/order");
        const auto j = (r.sent && r.http == 200) ? nlohmann::json::parse(r.body, nullptr, false) : nlohmann::json();
        if (j.is_object()) {
            const bool paid = j.value("paid", false);
            Logger::get().cross_platform_println(std::string("[packs] poll: paid=") + (paid ? "true" : "false"));
            change([&](Snapshot& s) {
                take_balance(s, j);
                if (paid) s.paid = true;
            });
        }
        gPollBusy = false;
    }).detach();
}

void PacksClient::refresh_balance(const std::string& endpoint, const std::string& apiKey) {
    if (gBalanceBusy.exchange(true)) return;
    std::thread([endpoint, apiKey] {
        const Reply r = call(endpoint, apiKey, "GET", "/packs/balance");
        const auto j = (r.sent && r.http == 200) ? nlohmann::json::parse(r.body, nullptr, false) : nlohmann::json();
        change([&](Snapshot& s) {
            if (r.sent && r.http == 404) { s.unavailable = true; return; }
            if (j.is_object()) { s.unavailable = false; take_balance(s, j); }
        });
        gBalanceBusy = false;
    }).detach();
}

PacksClient::Snapshot PacksClient::snapshot() {
    std::lock_guard<std::mutex> lk(gMutex);
    return gState;
}

void PacksClient::clear_order() {
    change([](Snapshot& s) { s.haveOrder = false; s.orderLoading = false; s.amounts.clear(); s.paid = false; s.full = false; s.error.clear(); });
}

std::string PacksClient::dollars(const std::string& amount) {
    char* end = nullptr;
    const double v = std::strtod(amount.c_str(), &end);
    if (end == amount.c_str()) return "$" + amount;
    char b[32];
    std::snprintf(b, sizeof b, "$%.2f", v);
    return b;
}

std::string PacksClient::balance_line(const Snapshot& s) {
    if (!s.balanceKnown) return {};
    std::string t = dollars(s.balance) + " value";
    if (s.approxSeconds >= 0) {
        const long mins = std::lround(std::floor(s.approxSeconds / 60.0));
        t += " \xC2\xB7 about " + std::to_string(mins) + " min";
    }
    return t;
}

}  // namespace AI

#else  // __EMSCRIPTEN__: no AI networking in the web player.

namespace AI {
void PacksClient::request_order(const std::string&, const std::string&) {}
void PacksClient::poll_order(const std::string&, const std::string&) {}
void PacksClient::refresh_balance(const std::string&, const std::string&) {}
PacksClient::Snapshot PacksClient::snapshot() { return {}; }
void PacksClient::clear_order() {}
std::string PacksClient::dollars(const std::string& a) { return "$" + a; }
std::string PacksClient::balance_line(const Snapshot&) { return {}; }
}

#endif
