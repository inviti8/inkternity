#pragma once
// Prepaid value for the AI tools ("packs"). docs/design/AI_BILLING_PACKS.md;
// the routes are ../hvym-img-tools/docs/PACKS.md, which is the authority.
//
// The artist pays the co-op from the HEAVYMETA phone app against a code this
// app shows; the proxy credits this install's identity; the tools then run and
// value is drawn down by the server a minute at a time. This file is the three
// signed calls (tool = "packs"). Each runs on its own short-lived thread and
// lands in one shared snapshot the GUI reads.
//
// The reference ("ref") an order carries is the note of a public payment. It
// is never logged here and never put in a URL.

#include <cstdint>
#include <string>
#include <vector>

namespace AI {

class PacksClient {
public:
    struct Amount {
        std::string amount;   // dollars, as the server wrote it ("5")
        std::string payUri;   // the code to show. Render as given; never rebuild it.
    };

    struct Snapshot {
        // Balance (from any of the three calls).
        bool        balanceKnown = false;
        std::string balance;          // dollars, e.g. "4.95"
        std::string maxBalance;
        double      approxSeconds = -1;   // only from /packs/balance
        // Order (POST /packs/order).
        bool        orderLoading = false;
        bool        haveOrder = false;
        bool        full = false;         // nothing fits under the cap
        std::vector<Amount> amounts;
        // Poll (GET /packs/order).
        bool        paid = false;         // money reached this install since the order was made
        // "packs are not switched on at this server" (404 from the routes).
        bool        unavailable = false;
        std::string error;                // last failure, in plain words
        uint64_t    revision = 0;         // goes up whenever anything above changes
    };

    // POST /packs/order: a fresh set of codes. Clears `paid`.
    static void request_order(const std::string& endpoint, const std::string& apiKey);
    // GET /packs/order: has the payment arrived? No-op while one is in flight.
    static void poll_order(const std::string& endpoint, const std::string& apiKey);
    // GET /packs/balance. No-op while one is in flight.
    static void refresh_balance(const std::string& endpoint, const std::string& apiKey);

    static Snapshot snapshot();
    // Forget the order and the paid flag (the popup closed).
    static void clear_order();

    // "$4.95" from "4.95" / "5" / "4.9500000".
    static std::string dollars(const std::string& amount);
    // "$4.95 value · about 99 min", or "" when the balance is not known.
    static std::string balance_line(const Snapshot& s);
};

}  // namespace AI
