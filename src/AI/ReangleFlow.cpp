#include "ReangleFlow.hpp"
#include "RequestSigner.hpp"

#include "ReangleClient.hpp"
#include "ServiceCapture.hpp"       // capture_has_content / encode_capture_png (shared)
#include "../DrawingProgram/DrawingProgram.hpp"
#include "../DrawingProgram/Tools/SquareCanvasCaptureTool.hpp"
#include "../Armature/ArmatureModalScreen.hpp"
#include "../World.hpp"
#include "../MainProgram.hpp"        // world.main.conf — the HVYM Tools key/endpoint fields
#include "../GlobalConfig.hpp"

#include <Helpers/Logger.hpp>

#include <include/core/SkImage.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace AI {
namespace {

// The single in-flight reangle (null when idle). Only touched on the UI thread
// (begin_capture/start/tick all run there), so no locking needed here — the
// atomics live inside ReangleClient::Request for the worker-thread handoff.
std::shared_ptr<ReangleClient::Request> gPending;
// The world region the pending reangle was captured from, so the result can be
// placed back over the source pixels at the right scale/position.
SquareCanvasCaptureTool::CaptureRegion gPendingRegion;

std::string env_or(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

}  // namespace

bool ReangleFlow::resolve_config(const GlobalConfig& conf, std::string& key,
                                 std::string& endpoint) {
    key = !conf.hvymToolsKey.empty() ? conf.hvymToolsKey : env_or("HVYM_TOOLS_KEY", "");
    endpoint = !conf.hvymToolsEndpoint.empty()
                   ? conf.hvymToolsEndpoint
                   : env_or("HVYM_TOOLS_ENDPOINT", "https://img.hvym.link");
    // The shared key is retired: the wallet signature (RequestSigner, from
    // DevKeys) plus payment is the gate. A key is still sent if one is set, as
    // a developer override for a proxy that has not enforced signatures yet.
    return RequestSigner::available() || !key.empty();
}

bool ReangleFlow::is_busy() { return gPending != nullptr; }

void ReangleFlow::begin_capture(DrawingProgram& drawP) {
    if (is_busy()) {
        Logger::get().log("USERINFO", "A reangle is already in progress — one at a time.");
        return;
    }
    const auto previousToolType = drawP.drawTool ? drawP.drawTool->get_type()
                                                 : DrawingProgramToolType::MYPAINTBRUSH;
    // The DrawingProgram outlives the tool (owned by World), so capturing it by
    // reference for the capture callback is safe.
    auto onCapture = [&drawP](sk_sp<SkImage> image,
                              const SquareCanvasCaptureTool::CaptureRegion& region) {
        if (!capture_has_content(image)) {
            Logger::get().log("USERINFO",
                "Reangle: that area is empty — frame a drawn character and try again.");
            return;
        }
        auto png = encode_capture_png(image);
        if (!png) {
            Logger::get().log("USERINFO", "Reangle: could not read the captured region.");
            return;
        }
        start(drawP, std::move(*png), region);
    };
    // 512² is the validated input size (REANGLE_API.md §8); the service mattes +
    // normalizes internally, so a larger capture would only cost upload time.
    // Opaque WYSIWYG capture for the service; center-out drag so the artist can put
    // the cursor on a feature and have it be the known centre of the reangled quad.
    auto tool = std::make_unique<SquareCanvasCaptureTool>(
        drawP, /*targetSize=*/512, previousToolType, std::move(onCapture),
        /*transparentBackground=*/false, /*centerOut=*/true);
    drawP.switch_to_tool_ptr(std::move(tool));
    Logger::get().log("USERINFO",
        "Reangle: put the cursor on the character's centre and drag out to frame it.");
}

void ReangleFlow::start(DrawingProgram& drawP, std::vector<uint8_t> png,
                        const SquareCanvasCaptureTool::CaptureRegion& region) {
    // Settings → Debug field wins; a blank field falls back to the env var, then
    // (for the endpoint) the built-in default. Lets a demo skip the env var.
    std::string key, endpoint;
    if (!ReangleFlow::resolve_config(drawP.world.main.conf, key, endpoint)) {
        Logger::get().log("USERINFO",
            "AI tools need this app's identity key, which isn't available.");
        return;
    }
    gPendingRegion = region;
    gPending = ReangleClient::request(png, endpoint, key, 256);
    // request() can fail synchronously (bad config / empty image) — surface that
    // now rather than leaving a dead handle for tick() to report.
    if (gPending && gPending->status == ReangleClient::Request::Status::FAILURE) {
        Logger::get().log("USERINFO", gPending->error);
        gPending = nullptr;
        return;
    }
    Logger::get().log("USERINFO",
        "Building a 3D proxy — the first request after idle can take a few minutes.");
}

void ReangleFlow::tick(DrawingProgram& drawP) {
    if (!gPending) return;
    const auto status = gPending->status.load();
    if (status == ReangleClient::Request::Status::IN_PROGRESS) return;

    auto done = gPending;   // keep the handle alive while we consume it
    gPending = nullptr;
    if (status == ReangleClient::Request::Status::SUCCESS) {
        const bool placed = ArmatureModalScreen::load_reangle_mesh_into_canvas(
            drawP, std::string_view(reinterpret_cast<const char*>(done->glb.data()),
                                    done->glb.size()),
            gPendingRegion.topLeft, gPendingRegion.sideWorld, gPendingRegion.rotation);
        if (placed)
            Logger::get().log("USERINFO", done->cacheHit
                ? "Reangle ready (cached) — orbit the camera, then bake the view you want."
                : "Reangle ready — orbit the camera, then bake the view you want.");
        // On failure the loader already logged the specific reason.
    } else {
        Logger::get().log("USERINFO",
            done->error.empty() ? "Reangle failed." : done->error);
    }
}

}  // namespace AI
