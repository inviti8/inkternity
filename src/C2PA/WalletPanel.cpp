#include "WalletPanel.hpp"

#include "QrCodeRender.hpp"
#include "SharedStellarCli.hpp"
#include "SorobanSubmit.hpp"
#include "StellarCli.hpp"
#include "../AI/StellarPay.hpp"
#include "../MainProgram.hpp"
#include "../GUIStuff/GUIManager.hpp"
#include "../GUIStuff/Elements/MemoryImageDisplay.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextBoxHelpers.hpp"

#include <Helpers/Logger.hpp>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <cstring>
#include <sstream>
#include <nlohmann/json.hpp>

namespace C2PA {

namespace {

// Circle's USDC issuers. Mainnet matches what the AI proxy quotes in
// GET /warm/price; testnet is Circle's testnet issuer.
constexpr const char* kUsdcIssuerMainnet =
    "GA5ZSEJYB37JRC5AVCIA5MOP4RHTM335X2KGX3IHOJAPP5RE34K4KZVN";
constexpr const char* kUsdcIssuerTestnet =
    "GBBD47IF6LWK7P7MDEVSCWR7DPUWV3NY3DTQEVFL4NAT4AQH3ZLLFLA5";

// "10.5000000" -> "10.5", "0.0000000" -> "0".
std::string trim_amount(double v) {
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(7);
    o << v;
    std::string t = o.str();
    const auto dot = t.find('.');
    if (dot != std::string::npos) {
        size_t end = t.find_last_not_of('0');
        t.erase(end == dot ? dot : end + 1);
    }
    return t;
}

}  // namespace

// Shared with the worker thread, so it outlives the panel.
struct WalletPanel::TrustJob {
    std::atomic<int> state{0};   // 0 running, 1 ok, 2 failed
    std::string error;           // written before state leaves 0
};

bool WalletPanel::is_testnet(MainProgram& main) {
    // Env override wins for dev / smoke testing.
    if (const char* env = std::getenv("STELLAR_NETWORK")) {
        if (std::strcmp(env, "testnet") == 0) return true;
        if (std::strcmp(env, "mainnet") == 0) return false;
    }
    return main.conf.stellarNetwork == GlobalConfig::StellarNetwork::Testnet;
}

std::string WalletPanel::horizon_base_url(MainProgram& main) {
    return is_testnet(main) ? "https://horizon-testnet.stellar.org"
                            : "https://horizon.stellar.org";
}

std::string WalletPanel::usdc_issuer(MainProgram& main) {
    return is_testnet(main) ? kUsdcIssuerTestnet : kUsdcIssuerMainnet;
}

std::string WalletPanel::balance_summary() const {
    if (!haveObservedXlm_) return "";
    std::string t = trim_amount(observedXlm_) + " XLM \xC2\xB7 ";
    t += usdcLine_ ? trim_amount(observedUsdc_) + " USDC" : "USDC not enabled";
    return t;
}

std::string WalletPanel::usdc_label() const {
    return (haveObservedXlm_ && usdcLine_) ? trim_amount(observedUsdc_) + " USDC" : std::string{};
}

void WalletPanel::refresh_balance(MainProgram& main, const std::string& app_pubkey) {
    if (state_ == FetchState::InFlight) return;
    if (app_pubkey.empty()) return;

    usdcIssuerForFetch_ = usdc_issuer(main);
    const std::string url = horizon_base_url(main) + "/accounts/" + app_pubkey;
    pendingFetch_ = FileDownloader::download_data_from_url(url);
    state_ = FetchState::InFlight;
}

std::string WalletPanel::interpret_horizon_response(const std::string& body) {
    isFunded_ = false;
    if (body.empty()) return "Balance check failed (empty response).";
    // The USDC half of the display line; "" until the account exists.
    auto usdc_part = [this] {
        return usdcLine_ ? " \xC2\xB7 " + trim_amount(observedUsdc_) + " USDC"
                         : std::string(" \xC2\xB7 USDC not enabled");
    };

    try {
        auto j = nlohmann::json::parse(body);

        // 404 path: Horizon returns a `status: 404` envelope when the
        // account hasn't been created on-ledger yet. The account is
        // "unfunded" — the artist needs to send ~5 XLM to it.
        if (j.contains("status") && j["status"].is_number_integer()) {
            const int s = j["status"].get<int>();
            if (s == 404) {
                // 404 = unfunded account. Treat as a 0-XLM observation
                // so the popup baseline anchors here; the first
                // funding transfer (404 -> 5 XLM) then registers as a
                // delta and toasts the artist.
                observedXlm_     = 0.0;
                haveObservedXlm_ = true;
                usdcLine_        = false;
                observedUsdc_    = 0.0;
                return "Not funded yet — send XLM to this address.";
            }
            return "Balance check failed (HTTP " + std::to_string(s) + ").";
        }

        // Success path: `balances` is an array; native asset is the
        // entry with asset_type == "native".
        if (!j.contains("balances") || !j["balances"].is_array())
            return "Balance check failed (no balances field).";

        // USDC: a credit entry for our issuer means the trustline exists.
        usdcLine_     = false;
        observedUsdc_ = 0.0;
        for (const auto& b : j["balances"]) {
            if (!b.is_object()) continue;
            if (b.value("asset_code", "") != "USDC") continue;
            if (b.value("asset_issuer", "") != usdcIssuerForFetch_) continue;
            usdcLine_ = true;
            try { observedUsdc_ = std::stod(b.value("balance", "0")); } catch (...) {}
        }

        for (const auto& b : j["balances"]) {
            if (!b.is_object()) continue;
            if (b.value("asset_type", "") != "native") continue;
            std::string bal = b.value("balance", "");
            if (bal.empty()) continue;

            // Parse the numeric value first (before trimming display
            // zeros) so the Fund popup can detect deltas. std::stod
            // accepts Horizon's fixed-7-decimal format directly.
            try {
                observedXlm_     = std::stod(bal);
                haveObservedXlm_ = true;
            } catch (...) { /* leave observed unchanged */ }

            // Trim trailing zeros after the decimal point for display.
            // Horizon's native balance is fixed at 7 decimals — "10.5000000"
            // becomes "10.5", "0.0000000" stays "0.0".
            const auto dot = bal.find('.');
            if (dot != std::string::npos) {
                size_t end = bal.find_last_not_of('0');
                if (end > dot) bal.erase(end + 1);
                else           bal.erase(dot + 2);  // keep "x.0"
            }
            isFunded_ = true;
            return "Balance: " + bal + " XLM" + usdc_part();
        }
        // No native entry — treat as 0 XLM, but mark as observed so
        // the popup baseline still anchors on this read.
        observedXlm_     = 0.0;
        haveObservedXlm_ = true;
        return "Balance: 0 XLM" + usdc_part();
    } catch (const std::exception& e) {
        return std::string("Balance check failed (parse): ") + e.what();
    }
}

void WalletPanel::start_trust_job(MainProgram& main) {
    if (trustJob_ || !main.devKeys.is_loaded()) return;
    auto& cli = shared_stellar_cli(main.conf.configPath);
    using Av = StellarCli::Availability;
    const Av av = cli.availability();
    if (av != Av::SystemPath && av != Av::Cached) {
        // The stellar CLI is fetched on first need. pump() advances the
        // install and comes back here when it lands.
        if (av != Av::InstallInProgress && !cli.start_install()) {
            usdcStatus_  = "Could not set up payments: " + cli.last_error();
            trustWanted_ = false;
            return;
        }
        trustWanted_ = true;
        usdcStatus_  = "Setting up payments\xE2\x80\xA6";
        return;
    }
    trustWanted_ = false;
    usdcStatus_  = "Enabling USDC\xE2\x80\xA6";
    auto job = std::make_shared<TrustJob>();
    trustJob_ = job;
    const auto rpc = Soroban::config_for(is_testnet(main)
        ? GlobalConfig::StellarNetwork::Testnet : GlobalConfig::StellarNetwork::Mainnet);
    const std::string secret = main.devKeys.app_secret();
    const std::string issuer = usdc_issuer(main);
    // `cli` is a process-lifetime singleton and is no longer being installed,
    // so the worker may read it.
    std::thread([job, &cli, secret, issuer, rpc] {
        const auto r = AI::StellarPay::ensure_trustline(
            cli, secret, "USDC", issuer, rpc.rpc_url, rpc.network_passphrase);
        if (!r.ok) job->error = r.error.empty() ? "could not enable USDC" : r.error;
        job->state = r.ok ? 1 : 2;
    }).detach();
}

void WalletPanel::enable_usdc(MainProgram& main) {
    start_trust_job(main);
    main.g.gui.set_to_layout();
}

void WalletPanel::open_fund_popup(MainProgram& main) {
    if (!main.devKeys.is_loaded()) return;
    const std::string pubkey = main.devKeys.app_pubkey();
    fundPopupOpen_  = true;
    baselineSet_    = false;
    trustAutoTried_ = false;
    if (qrEncodedAddress_ != pubkey || !qrImage_) {
        qrImage_          = render_qr_image(pubkey, 256);
        qrEncodedAddress_ = pubkey;
        if (!qrImage_)
            Logger::get().log("INFO", "[C2PA::WalletPanel] QR encode returned null");
    }
    // Kick the first probe; later ones self-chain from pump().
    refresh_balance(main, pubkey);
    main.g.gui.set_to_layout();
}

void WalletPanel::pump(MainProgram& main) {
    auto& gui = main.g.gui;

    // Drain a resolved fetch on whichever frame arrives after completion.
    if (state_ == FetchState::InFlight && pendingFetch_) {
        const auto status = pendingFetch_->status.load();
        if (status == FileDownloader::DownloadData::Status::SUCCESS) {
            lastBalanceText_ = interpret_horizon_response(pendingFetch_->str);
            pendingFetch_.reset();
            state_ = FetchState::Idle;

            // Fund-popup delta detection. First successful read after
            // open just anchors the baseline (silent — the artist may
            // already be funded). Subsequent reads with a higher
            // balance toast the delta and roll baseline forward, so
            // multi-step funding ("send 5, then send 10") shows up as
            // two distinct toasts.
            if (fundPopupOpen_ && haveObservedXlm_) {
                if (!baselineSet_) {
                    baselineXlm_  = observedXlm_;
                    baselineUsdc_ = observedUsdc_;
                    baselineSet_  = true;
                } else if (observedXlm_ > baselineXlm_ + 1e-7) {
                    const double delta = observedXlm_ - baselineXlm_;
                    std::ostringstream msg;
                    msg.setf(std::ios::fixed);
                    msg.precision(delta < 1.0 ? 4 : 2);
                    msg << "Received " << delta << " XLM";
                    // USERINFO is rendered as a Toolbar-overlay toast,
                    // which only exists in canvas mode. Also stash the
                    // line into fundReceivedMsg_ so the popup itself
                    // (visible on FileSelectScreen / settings) shows
                    // the receipt prominently.
                    Logger::get().log("USERINFO", msg.str());
                    fundReceivedMsg_ = msg.str();
                    baselineXlm_     = observedXlm_;
                }
                if (observedUsdc_ > baselineUsdc_ + 1e-7) {
                    const std::string msg =
                        "Received " + trim_amount(observedUsdc_ - baselineUsdc_) + " USDC";
                    Logger::get().log("USERINFO", msg);
                    fundReceivedMsg_ = msg;
                }
                baselineUsdc_ = observedUsdc_;
            }

            // Self-chaining poll: kick the next probe while the popup
            // is open. set_to_layout() + the new in-flight fetch keep
            // render() being called, which keeps the chain alive.
            if (fundPopupOpen_) {
                refresh_balance(main, main.devKeys.app_pubkey());
            }
            gui.set_to_layout();
        } else if (status == FileDownloader::DownloadData::Status::FAILURE) {
            lastBalanceText_ = "Balance check failed (network error).";
            isFunded_ = false;
            pendingFetch_.reset();
            state_ = FetchState::Idle;
            // Retry on transient failure while polling for funds — the
            // next render will see Idle state and re-fire below.
            if (fundPopupOpen_) {
                refresh_balance(main, main.devKeys.app_pubkey());
            }
            gui.set_to_layout();
        }
    }


    // A CLI install we are waiting on (main thread only).
    if (trustWanted_) {
        auto& cli = shared_stellar_cli(main.conf.configPath);
        cli.poll_install();
        using Av = StellarCli::Availability;
        if (cli.availability() == Av::SystemPath || cli.availability() == Av::Cached) {
            start_trust_job(main);
        } else if (cli.availability() != Av::InstallInProgress) {
            trustWanted_ = false;
            usdcStatus_  = "Could not set up payments: " + cli.last_error();
        }
    }

    // A finished "enable USDC" job.
    if (trustJob_ && trustJob_->state != 0) {
        if (trustJob_->state == 1) {
            usdcStatus_.clear();
            Logger::get().log("USERINFO", "USDC is enabled for this wallet.");
        } else {
            usdcStatus_ = "Could not enable USDC: " + trustJob_->error;
        }
        trustJob_.reset();
        refresh_balance(main, main.devKeys.app_pubkey());
    }

    // While the Fund popup is open, enable USDC as soon as enough XLM is
    // there, so the artist's USDC transfer does not bounce at the sender.
    if (fundPopupOpen_ && !trustAutoTried_ && !trustJob_ && !trustWanted_ &&
        haveObservedXlm_ && state_ == FetchState::Idle &&
        !usdcLine_ && observedXlm_ >= kXlmToEnableUsdc) {
        trustAutoTried_ = true;
        start_trust_job(main);
    }

    // Heartbeat. The GUI only re-lays-out when marked dirty, and fetches,
    // installs and the worker all finish off the main thread, so keep
    // ticking while any of them is live (same pattern as GUIFloatAnimation).
    if (fundPopupOpen_ || trustJob_ || trustWanted_ || state_ == FetchState::InFlight)
        gui.set_to_layout();
}

void WalletPanel::render(MainProgram& main) {
    using namespace GUIStuff;
    using namespace ElementHelpers;
    auto& gui = main.g.gui;
    auto& io  = gui.io;

    pump(main);

    std::string pubkey = main.devKeys.is_loaded() ? main.devKeys.app_pubkey() : std::string{};

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
    }) {
        text_button(gui, "c2pa wallet toggle",
            open_ ? "[-] Wallet" : "[+] Wallet", {
            .wide = true,
            .onClick = [this, &main] {
                open_ = !open_;
                if (open_ && main.devKeys.is_loaded())
                    refresh_balance(main, main.devKeys.app_pubkey());
            },
        });
        if (open_ && pubkey.empty()) {
            text_label(gui, "App keypair not loaded — wallet unavailable.");
        } else if (open_) {
        text_label(gui,
            "This app's own wallet. It pays for AI tools (in USDC) and for "
            "the one-time verifiable publishing registration (in XLM).");
        text_label(gui, "Wallet address (same as your app identity):");
        input_text_field(gui, "c2pa wallet pubkey display", "App pubkey", &pubkey, {
            .immutable = true,
        });
        text_button(gui, "c2pa wallet copy address", "Copy address", {
            .wide = true,
            .onClick = [&main] {
                main.input.set_clipboard_str(main.devKeys.app_pubkey());
            },
        });

        // Fund button. Opens a floating popup with the address + QR +
        // a live balance poll. QR is lazily encoded the first time the
        // popup opens, cached until the pubkey changes (rotation /
        // restore). On open, baselineSet_ is cleared so the next
        // successful Horizon read becomes the new baseline — the
        // delta-detect logic above then toasts every subsequent
        // increase.
        text_button(gui, "c2pa wallet fund", "Fund", {
            .wide = true,
            .onClick = [this, &main] { open_fund_popup(main); },
        });

        const std::string balanceLabel = state_ == FetchState::InFlight
            ? "Checking balance..."
            : (lastBalanceText_.empty()
                ? "Balance: not checked yet"
                : lastBalanceText_);
        text_label(gui, balanceLabel.c_str());

        text_button(gui, "c2pa wallet refresh balance", "Refresh balance", {
            .wide = true,
            .onClick = [this, &main] {
                refresh_balance(main, main.devKeys.app_pubkey());
            },
        });

        if (!usdcStatus_.empty()) {
            text_label(gui, usdcStatus_.c_str());
        } else if (haveObservedXlm_ && !usdcLine_ && !trustJob_ && !trustWanted_) {
            // AI tools are paid in USDC, which the wallet must opt in to hold.
            if (observedXlm_ >= kXlmToEnableUsdc) {
                text_button(gui, "c2pa wallet enable usdc", "Enable USDC (for AI tools)", {
                    .wide = true,
                    .onClick = [this, &main] { enable_usdc(main); },
                });
            } else {
                text_label_light(gui,
                    "To hold USDC for AI tools, this wallet first needs about 3 XLM.");
            }
        }

        text_label_light(gui,
            "AI tools: about 3 XLM to open the wallet, then USDC to spend. "
            "Verifiable publishing: about 5 XLM to register. "
            "Send funds from any Stellar wallet or exchange (Lobstr, Solar, "
            "Freighter) — Inkternity never holds custody.");
        }  // if (open_)

    }

    render_fund_popup(main);
}

void WalletPanel::render_fund_popup(MainProgram& main) {
    using namespace GUIStuff;
    using namespace ElementHelpers;
    auto& gui = main.g.gui;
    auto& io  = gui.io;
    if (!fundPopupOpen_ || !main.devKeys.is_loaded()) return;
    std::string pubkey = main.devKeys.app_pubkey();

        // Floating, attached to the GUIManager root so it overlays the
        // whole screen wherever the caller sits in the layout. No
        // outside-click dismiss (it raced the Fund button); Close is the
        // only way out.
        if (fundPopupOpen_) {
            gui.set_z_index(gui.get_z_index() + 100, [&] {
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(420), .height = CLAY_SIZING_FIT(0)},
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {
                    .zIndex = static_cast<int16_t>(gui.get_z_index()),
                    .attachPoints = {
                        .element = CLAY_ATTACH_POINT_CENTER_CENTER,
                        .parent  = CLAY_ATTACH_POINT_CENTER_CENTER,
                    },
                    .attachTo = CLAY_ATTACH_TO_ROOT,
                },
            }) {
                text_label_centered(gui, "Fund this wallet");
                text_label(gui,
                    "1. Send about 3 XLM to the address below (it keeps the "
                    "wallet open and pays network fees).\n"
                    "2. USDC is then switched on for this wallet automatically.\n"
                    "3. Send USDC on the Stellar network to the same address. "
                    "AI tools are paid from it.\n"
                    "This window watches the network and shows funds as they arrive.");

                input_text_field(gui, "c2pa fund popup address",
                    "App pubkey", &pubkey, { .immutable = true });
                text_button(gui, "c2pa fund popup copy",
                    "Copy address", {
                    .wide = true,
                    .onClick = [&main] {
                        main.input.set_clipboard_str(
                            main.devKeys.app_pubkey());
                    },
                });

                if (qrImage_) {
                    constexpr float kQrSide = 192.0f;
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = {
                                .width  = CLAY_SIZING_FIXED(kQrSide),
                                .height = CLAY_SIZING_FIXED(kQrSide),
                            },
                        },
                        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                    }) {
                        gui.element<MemoryImageDisplay>(
                            "c2pa fund popup qr",
                            MemoryImageDisplay::Data{
                                .img = qrImage_, .radius = 0.0f });
                    }
                }

                // Receipt banner. When the delta-detect branch above
                // fires, fundReceivedMsg_ holds e.g. "Received 10.00
                // XLM" — surface it inside the popup since the global
                // USERINFO toast only renders in canvas mode and
                // settings testers wouldn't otherwise see it.
                if (!fundReceivedMsg_.empty()) {
                    text_label_centered(gui, fundReceivedMsg_.c_str());
                }

                const std::string status = state_ == FetchState::InFlight
                    ? "Polling for funds..."
                    : (lastBalanceText_.empty()
                        ? "Polling for funds..."
                        : lastBalanceText_);
                text_label(gui, status.c_str());
                if (!usdcStatus_.empty()) {
                    text_label(gui, usdcStatus_.c_str());
                } else if (haveObservedXlm_ && !usdcLine_) {
                    text_label_light(gui, observedXlm_ >= kXlmToEnableUsdc
                        ? "USDC is not enabled yet."
                        : "Waiting for XLM. Do not send USDC yet: it would be returned.");
                } else if (usdcLine_) {
                    text_label_light(gui, "USDC is enabled. You can send USDC now.");
                }
                text_button(gui, "c2pa fund popup close",
                    "Close", {
                    .wide = true,
                    .onClick = [this] {
                        fundPopupOpen_ = false;
                        baselineSet_   = false;
                        fundReceivedMsg_.clear();
                    },
                });
            }
            });
        }
}

}  // namespace C2PA
