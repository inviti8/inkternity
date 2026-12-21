#pragma once
// Headless end-to-end check for the Phase-4 pay path (AI_BILLING_PHASE4.md §10
// task 8): drives the REAL compiled RequestSigner + X402Challenge + StellarPay +
// WarmPay::settle_window against a live proxy, so the app<->proxy handshake is
// exercised without the GUI. Invoked via `inkternity --x402-selftest`.

#include "WarmPay.hpp"   // PayContext
#include <string>

namespace C2PA { class StellarCli; }

namespace AI {

// POST /warm (signed) -> expect 402 -> settle_window (pay on-chain) -> POST /warm
// again. Returns a human-readable report; `ok` is the overall pass/fail (a
// settled payment counts as pass even if the grant is still pending — settle-on-
// grant without a warm GPU).
std::string x402_selftest(const std::string& endpoint, const std::string& apiKey,
                          const PayContext& ctx, bool& ok);

// Headless installer check (`inkternity --ai-probe`): no money moves.
//   1. POST /warm, signed, to `endpoint`. 402 (or 200) proves the connection
//      (TLS trust store on this platform) and that the signature is accepted.
//      401 = signature refused; 0 = transport/TLS failure.
//   2. Make the stellar CLI available under `configDir` (probe, auto-install
//      from GitHub Releases if needed) and run `stellar --version`.
// Returns a report; `ok` only if both parts pass.
std::string ai_probe(const std::string& endpoint, const std::string& pubkey,
                     C2PA::StellarCli& cli, bool& ok);

}  // namespace AI
