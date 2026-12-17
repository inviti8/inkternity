#include <functional>
#include "../CanvasComponents/Particles/LegacyFxLibrary.hpp"
#include "../CanvasComponents/Particles/FxLibraryStore.hpp"
#include "../CanvasComponents/ParticleCanvasComponent.hpp"
#include "HostOnly.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_filesystem.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "../MainProgram.hpp"
#include "../World.hpp"
#include "../DrawingProgram/DrawingProgram.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerManager.hpp"
#include "../DrawingProgram/RasterFlatten.hpp"
#include "../CanvasComponents/CanvasComponentContainer.hpp"
#include "../CanvasComponents/CanvasComponentType.hpp"
#include "../CanvasComponents/WaypointCanvasComponent.hpp"
#include "../CanvasComponents/BrushStrokeCanvasComponent.hpp"
#include "../CanvasComponents/VectorGroupCanvasComponent.hpp"
#include "../CanvasComponents/MyPaintLayerCanvasComponent.hpp"
#include "../CanvasComponents/RectangleCanvasComponent.hpp"
#include "../CanvasComponents/EllipseCanvasComponent.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerListItem.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerFolder.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayer.hpp"
#include "../ResourceManager.hpp"
#include "../Export/WebExportSpike.hpp"
#include "../Export/WebPublish.hpp"
#include "../Export/WebExportJob.hpp"
#include "ProcessTests.hpp"
#include <cmath>
#include <map>
#include <sstream>
#include "../Waypoints/WaypointGraph.hpp"
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/Edge.hpp"
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "../PublishedCanvases.hpp"
#include "../CustomEvents.hpp"
#include "../HostMode.hpp"
#include "../SwitchCWD.hpp"
#include "../Armature/ArmatureIK.hpp"
#include "../Armature/PoseHelper.hpp"
#include <Helpers/Logger.hpp>
#include <Helpers/Networking/NetLibrary.hpp>
#include <Helpers/StringHelpers.hpp>
#include <unicode/udata.h>

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <process.h>
#else
    #include <cerrno>
    #include <signal.h>
    #include <sys/types.h>
    #include <unistd.h>
#endif

namespace HostOnly {

namespace {

// Stderr-only logging for the very early path (before MainProgram +
// Logger handlers exist). Once the file logger is wired up, prefer
// Logger::get().log("...") so output goes both to the per-canvas log
// file and to anything else the Logger fans out to.
void early_log(const std::string& s) {
    std::cerr << "[HostOnly] " << s << std::endl;
}

bool process_alive(int pid) {
#ifdef _WIN32
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                           FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    DWORD r = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return r != WAIT_OBJECT_0;
#else
    if (kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno != ESRCH;
#endif
}

struct Args {
    std::filesystem::path canvasPath;
    std::optional<int> parentPid;
};

// Argv parser for `--host-only <canvas-path> [--parent-pid <pid>]`.
// Caller verified argv[1] == "--host-only" already, so we start at
// argv[2]. Returns nullopt on malformed input.
std::optional<Args> parse_args(int argc, char** argv) {
    if (argc < 3) {
        early_log("usage: --host-only <canvas-path> [--parent-pid <pid>]");
        return std::nullopt;
    }
    Args a;
    a.canvasPath = std::filesystem::path(argv[2]);
    for (int i = 3; i < argc; i++) {
        const std::string_view flag(argv[i]);
        if (flag == "--parent-pid" && i + 1 < argc) {
            a.parentPid = std::atoi(argv[++i]);
        }
    }
    return a;
}

// Per-canvas log file: <configPath>/logs/host-<canvas-stem>.log.
// Truncates each invocation so we don't accumulate noise across
// restarts. Returns the path so we can mention it in stderr (which
// also gets piped back to the parent process for visibility).
std::filesystem::path setup_log_file(const std::filesystem::path& configPath,
                                     const std::filesystem::path& canvasPath,
                                     std::ofstream& outLogFile) {
    std::error_code ec;
    std::filesystem::create_directories(configPath / "logs", ec);
    std::string stem = canvasPath.stem().string();
    if (stem.empty()) stem = "anonymous";
    auto logPath = configPath / "logs" / ("host-" + stem + ".log");
    outLogFile.open(logPath, std::ios::out | std::ios::trunc);
    return logPath;
}

// Resolve configPath the same way the main process does, so both find
// the same DevKeys / p2p.json. See init_logs() in main.cpp.
std::filesystem::path resolve_config_path() {
#ifdef CONFIG_NEXT_TO_EXECUTABLE
    char* cwd = SDL_GetCurrentDirectory();
    std::filesystem::path p = std::filesystem::path(cwd) / "config";
    SDL_free(cwd);
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
#else
    char* configPathSDL = SDL_GetPrefPath("HEAVYMETA", "Inkternity");
    std::filesystem::path p(configPathSDL ? configPathSDL : "");
    SDL_free(configPathSDL);
    return p;
#endif
}

// Drain stdin on a background thread, set `stopFlag` when STOP is
// received or stdin closes (EOF — implies pipe closed by parent).
// Returns the joinable thread; caller is responsible for joining
// after stopFlag becomes true or after the main loop is otherwise
// shutting down.
//
// Why a thread: std::getline(std::cin, line) blocks until a line is
// available, but the host loop needs to keep ticking NetLibrary +
// the orphan-detect check. Non-blocking stdin reads are platform-
// specific (PeekNamedPipe on Windows, poll() on POSIX); a dedicated
// reader thread sidesteps that.
std::thread spawn_stdin_reader(std::atomic<bool>& stopFlag) {
    return std::thread([&stopFlag]() {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line == "STOP") {
                Logger::get().log("INFO", "[HostOnly] stdin: received STOP");
                stopFlag.store(true);
                return;
            }
            Logger::get().log("INFO",
                "[HostOnly] stdin: ignored line: " + line);
        }
        // EOF or error — parent closed its end of the pipe. Treat as
        // STOP so the main loop exits gracefully instead of hanging.
        Logger::get().log("INFO",
            "[HostOnly] stdin: EOF (parent closed pipe)");
        stopFlag.store(true);
    });
}

// Set up just enough of MainProgram to satisfy World's construction
// and NetLibrary's init. Skips: SDL window/GPU init, Skia
// GrDirectContext, the file-select / drawing screens, ICU, fonts UI.
// Keeps: input manager (cheap), FontData (used by some construction
// paths even when not rendering), DevKeys, GlobalConfig.
std::unique_ptr<MainProgram> build_headless_main(
    const std::filesystem::path& configPath,
    std::ofstream* logFile)
{
    auto m = std::make_unique<MainProgram>();
    m->logFile = logFile;
    m->conf.configPath = configPath;
    m->homePath = configPath;  // unused in this path, but field is set
    m->documentsPath = configPath;
    // World ctor reads `main.window.size` to seed the camera viewing
    // area. The actual values don't matter for hosting (no rendering),
    // but the field has to be non-degenerate (positive ints) or the
    // camera's viewing-area init can divide-by-zero downstream. 1x1
    // is the smallest valid value.
    m->window.size = Vector2i(1, 1);
    m->window.sdlWindow = nullptr;
    m->window.canCreateSurfaces = false;
    // Load config so displayName / palettes / etc. are populated.
    // Failures here are non-fatal — defaults are fine for headless
    // hosting.
    try { m->load_config(); }
    catch (const std::exception& e) {
        Logger::get().log("INFO",
            std::string("[HostOnly] load_config failed (using defaults): ") +
            e.what());
    }
    // DevKeys MUST load successfully — without app_secret, SUBSCRIPTION
    // hosting can't derive its stable globalID + localID.
    m->devKeys.ensure_app_keypair(m->conf.configPath);
    m->devKeys.load(m->conf.configPath);
    return m;
}

// Sleep cadence between ticks. Mirrors the ~60 Hz update rate the
// main UI loop drives NetLibrary at. Higher cadences burn CPU on a
// process that has no visible output; lower cadences risk latency on
// signaling traffic.
constexpr int TICK_SLEEP_MS = 16;

// Orphan-detect poll cadence — coarser than tick because we don't
// need millisecond precision on parent-death detection. 5 * 16ms ≈
// 80ms worst-case latency, well under the harness's target of ≤1s.
constexpr int PARENT_POLL_EVERY_N_TICKS = 5;

int run_host(const Args& args) {
    early_log("starting host-only for: " + args.canvasPath.string() +
              (args.parentPid
                ? " (parent-pid=" + std::to_string(*args.parentPid) + ")"
                : " (no parent-pid; orphan-detect disabled)"));

    if (!std::filesystem::exists(args.canvasPath)) {
        early_log("canvas file does not exist: " + args.canvasPath.string());
        return 1;
    }

    // Match the same early-init steps main.cpp does — CWD adjustment
    // so `data/...` resolves to the bundled assets dir, then SDL +
    // ICU + CustomEvents. The headless path doesn't render, but
    // FontData and parts of the canvas-load path still touch these.
    switch_cwd();

    // SDL with events subsystem (needed by SDL_RegisterEvents in
    // CustomEvents::init). We deliberately do NOT request VIDEO/AUDIO
    // — the side-instance has no window, no audio.
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        early_log(std::string("SDL_Init(SDL_INIT_EVENTS) failed: ") +
                  SDL_GetError());
        return 1;
    }

    // ICU common data — same load main.cpp does. The data buffer must
    // outlive every UCD lookup, so keep it in a function-static.
    static std::string icudt;
    {
        UErrorCode uerr = U_ZERO_ERROR;
        try {
            icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr);
            if (U_FAILURE(uerr)) {
                early_log(std::string("udata_setCommonData failed: ") +
                          u_errorName(uerr));
            }
        } catch (const std::exception& e) {
            early_log(std::string("could not load icudt77l-small.dat: ") +
                      e.what() + " (continuing without ICU)");
        }
    }

    CustomEvents::init();

    auto configPath = resolve_config_path();
    if (configPath.empty()) {
        early_log("could not resolve config path");
        SDL_Quit();
        return 1;
    }

    std::ofstream logFileStream;
    auto logPath = setup_log_file(configPath, args.canvasPath, logFileStream);
    if (!logFileStream.is_open()) {
        early_log("could not open log file: " + logPath.string());
        // Continue — the file logger will be a no-op but stderr still
        // works.
    }
    early_log("log file: " + logPath.string());

    // Wire a minimal Logger that writes to our per-canvas log file.
    // The MainProgram ctor will register WORLDFATAL/USERINFO/CHAT
    // handlers that target *logFile too — we set logFile to a
    // local ofstream so those handlers find a live stream.
    Logger::get().add_log("INFO", [&logFileStream](const std::string& text) {
        if (logFileStream.is_open())
            logFileStream << "[INFO] " << text << std::endl;
        std::cerr << "[HostOnly][INFO] " << text << std::endl;
    });
    Logger::get().add_log("FATAL", [&logFileStream](const std::string& text) {
        if (logFileStream.is_open())
            logFileStream << "[FATAL] " << text << std::endl;
        std::cerr << "[HostOnly][FATAL] " << text << std::endl;
    });

    std::unique_ptr<MainProgram> m;
    try {
        m = build_headless_main(configPath, &logFileStream);
    } catch (const std::exception& e) {
        Logger::get().log("FATAL",
            std::string("[HostOnly] MainProgram setup failed: ") + e.what());
        SDL_Quit();
        return 1;
    }

    // Lock acquisition is the cheap fast-fail gate: another process
    // (typically a stale lock we'll silently reclaim, or a sibling
    // side-instance that won the race) → exit 2 before we spend
    // cycles loading the canvas.
    if (!PublishedCanvases::try_acquire_lock(args.canvasPath)) {
        Logger::get().log("FATAL",
            "[HostOnly] could not acquire lock for " +
            args.canvasPath.string() +
            " — another process holds it");
        SDL_Quit();
        return 2;
    }
    Logger::get().log("INFO",
        "[HostOnly] acquired lock for " + args.canvasPath.string());

    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false;
        openFile.filePathSource = args.canvasPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world);
        m->world = world;
    } catch (const std::exception& e) {
        Logger::get().log("FATAL",
            std::string("[HostOnly] World construction failed: ") + e.what());
        PublishedCanvases::release_lock(args.canvasPath);
        SDL_Quit();
        return 1;
    }

    try {
        world->start_hosting(HostMode::SUBSCRIPTION, "", "");
    } catch (const std::exception& e) {
        Logger::get().log("FATAL",
            std::string("[HostOnly] start_hosting failed: ") + e.what());
        m->worlds.clear();
        m->world.reset();
        world.reset();
        PublishedCanvases::release_lock(args.canvasPath);
        SDL_Quit();
        return 1;
    }
    Logger::get().log("INFO",
        "[HostOnly] hosting started, netSource=" + world->netSource);

    // Print READY to stdout so the parent process can synchronize
    // ("started hosting, can now route subscribers here"). Mirrors
    // the protocol the test harness uses for stdin-loop children.
    std::cout << "READY " << world->netSource << std::endl;
    std::cout.flush();

    std::atomic<bool> stopRequested{false};
    std::thread stdinReader = spawn_stdin_reader(stopRequested);

    int tick = 0;
    int exit_code = 0;
    while (!stopRequested.load()) {
        NetLibrary::update();
        world->update();
        tick++;
        if (args.parentPid &&
            (tick % PARENT_POLL_EVERY_N_TICKS == 0) &&
            !process_alive(*args.parentPid))
        {
            Logger::get().log("INFO",
                "[HostOnly] parent process " +
                std::to_string(*args.parentPid) +
                " is no longer alive — initiating orphan shutdown");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(TICK_SLEEP_MS));
    }

    Logger::get().log("INFO", "[HostOnly] shutting down");
    std::cout << "STOPPING" << std::endl;
    std::cout.flush();

    // World holds a NetServer registered with NetLibrary. Dropping
    // the shared_ptr triggers the dtor chain → NetServer is unregistered
    // → libdatachannel closes peer connections and the signaling WSS.
    m->worlds.clear();
    m->world.reset();
    world.reset();

    PublishedCanvases::release_lock(args.canvasPath);
    Logger::get().log("INFO", "[HostOnly] released lock");

    // The stdin thread may still be blocked in getline. If stdin is a
    // pipe and the parent has closed it, getline returns false and
    // the thread exits cleanly. If the parent has NOT closed it
    // (orphan-detect path: parent killed -9), getline blocks
    // indefinitely. Detach so we don't deadlock on join — the OS
    // reaps the thread when the process exits.
    if (stdinReader.joinable())
        stdinReader.detach();

    // Tear down MainProgram explicitly so its destructors run with
    // Logger still wired. NetLibrary::destroy() is invoked transitively
    // by MainProgram's dtor chain via the existing shutdown path.
    m.reset();

    SDL_Quit();
    return exit_code;
}

// RECOVERY: headlessly load a canvas with World::recoveryLoad enabled
// (zero-pads the decompressed buffer so a tail over-read returns zeros
// instead of throwing, and logs per-subsystem stream positions), then
// write a clean copy to outPath. Mirrors run_host's minimal headless
// init but skips the publish lock and the hosting loop. The per-subsystem
// position log tells us whether the parse stayed aligned to the very end
// (recovery trustworthy) or desynced early (a real serialization bug).
int run_recover(const std::filesystem::path& inPath,
                const std::filesystem::path& outPath,
                const std::filesystem::path& eventSound = {},
                const std::filesystem::path& fxImport = {},
                const std::string& flattenLayer = {}) {
    early_log("recover: in=" + inPath.string() + " out=" + outPath.string());
    if (!std::filesystem::exists(inPath)) {
        early_log("input canvas does not exist: " + inPath.string());
        return 1;
    }

    switch_cwd();
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        early_log(std::string("SDL_Init(SDL_INIT_EVENTS) failed: ") + SDL_GetError());
        return 1;
    }

    static std::string icudt;
    {
        UErrorCode uerr = U_ZERO_ERROR;
        try {
            icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr);
            if (U_FAILURE(uerr))
                early_log(std::string("udata_setCommonData failed: ") + u_errorName(uerr));
        } catch (const std::exception& e) {
            early_log(std::string("could not load icudt77l-small.dat: ") +
                      e.what() + " (continuing without ICU)");
        }
    }

    CustomEvents::init();

    auto configPath = resolve_config_path();
    if (configPath.empty()) {
        early_log("could not resolve config path");
        SDL_Quit();
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(configPath / "logs", ec);
    std::ofstream logFileStream(configPath / "logs" / "recover.log",
                                std::ios::out | std::ios::trunc);
    auto fanout = [&logFileStream](const char* tag, const std::string& text) {
        if (logFileStream.is_open())
            logFileStream << tag << " " << text << std::endl;
        std::cerr << "[recover]" << tag << " " << text << std::endl;
    };
    Logger::get().add_log("INFO",       [&](const std::string& t){ fanout("[INFO]", t); });
    Logger::get().add_log("USERINFO",   [&](const std::string& t){ fanout("[USERINFO]", t); });
    Logger::get().add_log("WORLDFATAL", [&](const std::string& t){ fanout("[FATAL]", t); });
    Logger::get().add_log("FATAL",      [&](const std::string& t){ fanout("[FATAL]", t); });

    std::unique_ptr<MainProgram> m;
    try {
        m = build_headless_main(configPath, &logFileStream);
    } catch (const std::exception& e) {
        Logger::get().log("FATAL", std::string("MainProgram setup failed: ") + e.what());
        SDL_Quit();
        return 1;
    }

    World::recoveryLoad = true;
    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false;
        openFile.filePathSource = inPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world);
        m->world = world;
    } catch (const std::exception& e) {
        Logger::get().log("FATAL", std::string("recover load FAILED (over-read exceeds pad): ") + e.what());
        World::recoveryLoad = false;
        SDL_Quit();
        return 1;
    }
    World::recoveryLoad = false;

    // Test aid (event-sound=<mp3>): add an event "sound test" carrying this sound,
    // so saving, loading and exporting an event's sound can be checked headlessly.
    if (!eventSound.empty()) {
        auto res = world->rMan.add_resource_file(eventSound);
        if (res) {
            const uint32_t id = world->events.add("sound test");
            world->events.find(id)->audioId = res.get_net_id();
        }
    }
    // Test aid (flatten=<layer name>): Flatten Layer on that layer, as the
    // layer menu does, then report what the layer holds afterwards.
    if (!flattenLayer.empty()) {
        auto l2 = [](const WorldScalar& v) { const double d = static_cast<double>(v); return d > 0.0 ? std::log2(d) : 0.0; };
        std::function<bool(DrawingProgramLayerListItem&)> find = [&](DrawingProgramLayerListItem& item) -> bool {
            if (!item.is_folder()) return false;
            for (auto& ch : *item.get_folder().folderList) {
                if (ch.obj->get_name() == flattenLayer && !ch.obj->is_folder()) {
                    world->drawProg.layerMan.set_editing_layer(ch.obj);
                    return true;
                }
                if (find(*ch.obj)) return true;
            }
            return false;
        };
        auto* root = world->drawProg.layerMan.get_layer_tree_root();
        if (!root || !find(*root)) Logger::get().log("USERINFO", "flatten: no layer called " + flattenLayer);
        else {
            if (auto lk = world->drawProg.layerMan.get_editing_layer().lock())
                for (auto& ci : *lk->get_layer().components) {
                    auto& cont = *ci.obj;
                    const auto wb = cont.get_world_bounds();
                    std::string b = "none";
                    if (wb) b = std::to_string(l2(wb->dim().x())) + " x " + std::to_string(l2(wb->dim().y()));
                    Logger::get().log("USERINFO", "flatten: before, type " + std::to_string(static_cast<int>(cont.get_comp().get_type())) +
                        " scale 2^" + std::to_string(l2(cont.coords.inverseScale)) + " bounds 2^" + b);
                }
            RasterFlatten::flatten_layer(world->drawProg, true);
            if (auto lk = world->drawProg.layerMan.get_editing_layer().lock()) {
                std::map<std::string, int> types;
                for (auto& ci : *lk->get_layer().components)
                    types[std::to_string(static_cast<int>(ci.obj->get_comp().get_type()))]++;
                for (auto& [t, n] : types) Logger::get().log("USERINFO", "flatten: after, type " + t + " x " + std::to_string(n));
            }
        }
    }
    // Test aid (fx-import=<eff>): import a particle library, as File > Import FX
    // Library does, then list which library copy each placed effect uses.
    if (!fxImport.empty()) {
        auto report = [&](const char* when) {
            std::map<std::string, int> uses;
            for (auto* oi : world->drawProg.layerMan.get_flattened_component_list()) {
                if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::PARTICLE) continue;
                auto& pc = static_cast<ParticleCanvasComponent&>(oi->obj->get_comp());
                auto res = world->netObjMan.get_obj_temporary_ref_from_id<ResourceData>(pc.d.libraryResourceId);
                const std::string key = (res ? res->name + " " + std::to_string(res->data ? res->data->size() : 0) + " bytes" : std::string("MISSING")) + " / " + pc.d.effectName;
                uses[key]++;
            }
            for (const auto& [k, n] : uses) Logger::get().log("USERINFO", std::string(when) + ": " + std::to_string(n) + " x " + k);
        };
        report("before");
        world->drawProg.import_fx_library(fxImport);
        if (auto& plan = world->drawProg.pendingFxImport) {
            // What the confirmation dialog would show; the test then confirms.
            std::string added, missing;
            for (const auto& n : plan->added) added += (added.empty() ? "" : ", ") + n;
            for (const auto& n : plan->missing) missing += (missing.empty() ? "" : ", ") + n;
            Logger::get().log("USERINFO", "confirm: " + plan->libName + ", " + std::to_string(plan->effects) + " effects; new: " +
                (added.empty() ? "none" : added) + "; missing: " + (missing.empty() ? "none" : missing) + "; moving " + std::to_string(plan->moving));
            const auto file = plan->file;
            plan.reset();
            world->drawProg.import_fx_library(file, true);
        }
        report("after");
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
        if (auto* store = world->drawProg.fx_store())
            for (const auto& e : store->entries())
                Logger::get().log("USERINFO", "panel: " + e.name + " (" + std::to_string(e.lib ? e.lib->topLevelEffectNames().size() : 0) + " effects)");
#endif
    }
    for (const auto& e : world->events.list)
        if (e.has_audio()) {
            auto res = world->netObjMan.get_obj_temporary_ref_from_id<ResourceData>(e.audioId);
            Logger::get().log("USERINFO", "event \"" + e.name + "\" sound: " + (res && res->data ? res->name + ", " + std::to_string(res->data->size()) + " bytes" : std::string("MISSING")));
        }

    try {
        world->save_recovery_copy(outPath);
        Logger::get().log("USERINFO", "recovered canvas written to " + outPath.string());
    } catch (const std::exception& e) {
        Logger::get().log("FATAL", std::string("recover save failed: ") + e.what());
        m->worlds.clear();
        m->world.reset();
        world.reset();
        SDL_Quit();
        return 1;
    }

    m->worlds.clear();
    m->world.reset();
    world.reset();
    m.reset();
    SDL_Quit();
    return 0;
}

// DIAGNOSTIC (read-only): headlessly load a canvas and dump the waypoint graph
// (nodes + skins + edges) cross-referenced against the on-canvas
// WaypointCanvasComponents. Used to debug "skins show in the node tree but the
// reader-mode nav buttons are unskinned" — a button shows its TARGET waypoint's
// skin, so a skinned node with no INCOMING edge can never surface on a button, and
// an orphaned/missing canvas component points at a layer merge/delete that cut the
// marker (and possibly swept edges) out of the graph.
int run_waypoint_report(const std::filesystem::path& inPath,
                        const std::filesystem::path& reportPath) {
    early_log("waypoint-report: in=" + inPath.string());
    if (!std::filesystem::exists(inPath)) {
        early_log("input canvas does not exist: " + inPath.string());
        return 1;
    }
    switch_cwd();
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        early_log(std::string("SDL_Init failed: ") + SDL_GetError());
        return 1;
    }
    static std::string icudt;
    {
        UErrorCode uerr = U_ZERO_ERROR;
        try {
            icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr);
        } catch (const std::exception&) {}
    }
    CustomEvents::init();
    auto configPath = resolve_config_path();
    if (configPath.empty()) { early_log("no config path"); SDL_Quit(); return 1; }
    Logger::get().add_log("INFO",       [](const std::string&) {});
    Logger::get().add_log("USERINFO",   [](const std::string&) {});
    Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
    Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });

    std::error_code lec;
    std::filesystem::create_directories(configPath / "logs", lec);
    std::ofstream logFileStream(configPath / "logs" / "waypoint-report.log",
                                std::ios::out | std::ios::trunc);
    std::unique_ptr<MainProgram> m;
    try { m = build_headless_main(configPath, &logFileStream); }
    catch (const std::exception& e) { early_log(std::string("headless main failed: ") + e.what()); SDL_Quit(); return 1; }

    World::recoveryLoad = true;   // tolerate a tail over-read on an old file
    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false;
        openFile.filePathSource = inPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world);
        m->world = world;
    } catch (const std::exception& e) {
        early_log(std::string("load failed: ") + e.what());
        World::recoveryLoad = false; SDL_Quit(); return 1;
    }
    World::recoveryLoad = false;

    std::ofstream r(reportPath, std::ios::out | std::ios::trunc);
    auto& wp = world->wpGraph;

    // Nodes + id->index map + skin flags.
    std::unordered_map<NetworkingObjects::NetObjID, int> idToIndex;
    std::vector<bool> skinned, isTrans;
    int nodeCount = 0;
    r << "=== NODES ===\n";
    if (wp.get_nodes()) {
        int i = 0;
        for (auto& info : *wp.get_nodes()) {
            idToIndex[info.obj.get_net_id()] = i;
            const bool sk = info.obj->has_skin();
            const bool tr = info.obj->is_transition();
            skinned.push_back(sk); isTrans.push_back(tr);
            r << "  [" << i << "] skin=" << (sk ? "YES" : "no")
              << " transition=" << (tr ? "yes" : "no")
              << " label=\"" << info.obj->get_label() << "\"\n";
            ++i;
        }
        nodeCount = i;
    }
    r << "  nodeCount=" << nodeCount << "\n";

    // Edges + incoming-edge tally per node.
    std::vector<int> incoming(static_cast<size_t>(nodeCount), 0);
    int edgeCount = 0;
    r << "=== EDGES (fromIdx -> toIdx) ===\n";
    if (wp.get_edges()) {
        for (auto& info : *wp.get_edges()) {
            auto f = idToIndex.find(info.obj->get_from());
            auto t = idToIndex.find(info.obj->get_to());
            const int fi = f != idToIndex.end() ? f->second : -1;
            const int ti = t != idToIndex.end() ? t->second : -1;
            if (ti >= 0 && ti < nodeCount) incoming[static_cast<size_t>(ti)]++;
            r << "  " << fi << " -> " << ti
              << (fi < 0 || ti < 0 ? "   [DANGLING endpoint!]" : "") << "\n";
            ++edgeCount;
        }
    }
    r << "  edgeCount=" << edgeCount << "\n";

    // Canvas WaypointCanvasComponents cross-referenced to live nodes.
    int compCount = 0, orphaned = 0;
    std::vector<int> hasComponent(static_cast<size_t>(nodeCount), 0);
    r << "=== CANVAS WAYPOINT COMPONENTS ===\n";
    for (auto* oi : world->drawProg.layerMan.get_flattened_component_list()) {
        if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::WAYPOINT) continue;
        ++compCount;
        const auto wpid = static_cast<WaypointCanvasComponent&>(oi->obj->get_comp()).get_waypoint_id();
        auto it = idToIndex.find(wpid);
        if (it == idToIndex.end()) { ++orphaned; r << "  comp -> ORPHANED (no live node)\n"; }
        else hasComponent[static_cast<size_t>(it->second)] = 1;
    }
    r << "  componentCount=" << compCount << "  orphaned=" << orphaned << "\n";

    // The money summary: skinned nodes that can never appear on a button
    // (no incoming edge), and skinned nodes whose on-canvas marker is missing.
    r << "=== SUMMARY ===\n";
    for (int i = 0; i < nodeCount; ++i) {
        if (!skinned[static_cast<size_t>(i)]) continue;
        r << "  skinned node [" << i << "]: incomingEdges=" << incoming[static_cast<size_t>(i)]
          << " canvasMarker=" << (hasComponent[static_cast<size_t>(i)] ? "present" : "MISSING")
          << (incoming[static_cast<size_t>(i)] == 0 ? "   <= no button can ever show this skin" : "")
          << "\n";
    }
    r.close();
    early_log("waypoint-report written to " + reportPath.string());

    m->worlds.clear(); m->world.reset(); world.reset(); m.reset();
    SDL_Quit();
    return 0;
}

// REPAIR (VECTOR_ERASER/waypoint fix): reconnect a canvas whose on-canvas waypoint
// markers have decoupled from the graph (ghost markers referencing deleted nodes, real
// nodes with no marker). Deletes the orphaned markers and creates a fresh marker for
// each live node that lacks one (placed at the node's camera-view center), then writes
// a repaired copy. With the INFPNT000035 linkage block, the repaired file keeps its
// links across future loads.
int run_repair_waypoints(const std::filesystem::path& inPath,
                         const std::filesystem::path& outPath) {
    early_log("repair-waypoints: in=" + inPath.string() + " out=" + outPath.string());
    if (!std::filesystem::exists(inPath)) { early_log("input missing"); return 1; }
    switch_cwd();
    if (!SDL_Init(SDL_INIT_EVENTS)) { early_log(std::string("SDL_Init failed: ") + SDL_GetError()); return 1; }
    static std::string icudt;
    { UErrorCode uerr = U_ZERO_ERROR;
      try { icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr); } catch (...) {} }
    CustomEvents::init();
    auto configPath = resolve_config_path();
    if (configPath.empty()) { early_log("no config path"); SDL_Quit(); return 1; }
    std::error_code lec; std::filesystem::create_directories(configPath / "logs", lec);
    std::ofstream logFileStream(configPath / "logs" / "repair-waypoints.log", std::ios::out | std::ios::trunc);
    Logger::get().add_log("INFO",       [](const std::string&) {});
    Logger::get().add_log("USERINFO",   [](const std::string&) {});
    Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
    Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });

    std::unique_ptr<MainProgram> m;
    try { m = build_headless_main(configPath, &logFileStream); }
    catch (const std::exception& e) { early_log(std::string("headless main failed: ") + e.what()); SDL_Quit(); return 1; }

    World::recoveryLoad = true;
    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false; openFile.filePathSource = inPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world); m->world = world;
    } catch (const std::exception& e) { early_log(std::string("load failed: ") + e.what()); World::recoveryLoad = false; SDL_Quit(); return 1; }
    World::recoveryLoad = false;

    auto& wp = world->wpGraph;
    auto& layerMan = world->drawProg.layerMan;

    // Live node ids + which already have a marker.
    std::unordered_set<NetworkingObjects::NetObjID> liveNodes;
    if (wp.get_nodes())
        for (auto& info : *wp.get_nodes()) liveNodes.insert(info.obj.get_net_id());

    std::unordered_set<NetworkingObjects::NetObjID> nodesWithMarker;
    std::unordered_set<CanvasComponentContainer::ObjInfo*> orphans;
    for (auto* oi : layerMan.get_flattened_component_list()) {
        if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::WAYPOINT) continue;
        const auto id = static_cast<WaypointCanvasComponent&>(oi->obj->get_comp()).get_waypoint_id();
        if (liveNodes.count(id)) nodesWithMarker.insert(id);
        else orphans.insert(oi);
    }
    early_log("repair: live nodes=" + std::to_string(liveNodes.size()) +
              " orphaned markers=" + std::to_string(orphans.size()) +
              " nodes already marked=" + std::to_string(nodesWithMarker.size()));

    // Delete ghost markers (their dead ids don't match any node, so the eraseCallback's
    // wpGraph sweep is a safe no-op).
    if (!orphans.empty()) layerMan.erase_component_container(orphans);

    // Target layer for the new markers: the first leaf layer that is NOT inside a
    // flip-book / Anim-FX / parallax group. Markers sit at each waypoint's view, so
    // parked in a frame layer they'd spread the group's bounds across the whole
    // canvas and break its "on screen" trigger. Fall back to any leaf if every
    // layer is inside such a group.
    auto leaves = layerMan.get_flattened_static_layer_list();
    if (leaves.empty()) {
        early_log("repair: no layer outside an animated group; using the first layer");
        leaves = layerMan.get_flattened_layer_list();
    }
    if (leaves.empty()) { early_log("repair: no layer to place markers on; aborting"); SDL_Quit(); return 1; }
    DrawingProgramLayerListItem* target = leaves.front();

    // Create a marker for each live node lacking one, at its camera-view center.
    int created = 0;
    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    auto& destComponents = target->get_layer().components;
    if (wp.get_nodes()) {
        for (auto& info : *wp.get_nodes()) {
            const auto nodeId = info.obj.get_net_id();
            if (nodesWithMarker.count(nodeId)) continue;
            const auto ws = info.obj->get_window_size();
            const Vector2f markerPos{static_cast<float>(ws.x()) * 0.5f, static_cast<float>(ws.y()) * 0.5f};
            auto* container = new CanvasComponentContainer(world->netObjMan, CanvasComponentType::WAYPOINT);
            container->coords = info.obj->get_coords();
            static_cast<WaypointCanvasComponent&>(container->get_comp()).set_data(nodeId, markerPos);
            toPlace.emplace_back(destComponents->end(), container);
            ++created;
        }
    }
    if (!toPlace.empty()) {
        const auto placed = layerMan.add_many_components_to_specific_layer(*target, toPlace);
        for (auto& pit : placed) pit->obj->commit_update(world->drawProg);
    }
    early_log("repair: created " + std::to_string(created) + " marker(s) on layer '" + target->get_name() + "'");

    try { world->save_recovery_copy(outPath); }
    catch (const std::exception& e) { early_log(std::string("repair save failed: ") + e.what()); SDL_Quit(); return 1; }
    early_log("repaired canvas written to " + outPath.string());

    m->worlds.clear(); m->world.reset(); world.reset(); m.reset();
    SDL_Quit();
    return 0;
}


// SPIKE (web export scoping, read-only): headlessly load a canvas and report what
// it actually uses - layer tree with compositing/animation settings, element counts
// per type, vector point totals, raster sizes, scale range, resources, waypoints.
namespace {
const char* inv_type_name(CanvasComponentType t) {
    switch (t) {
        case CanvasComponentType::BRUSHSTROKE:  return "stroke";
        case CanvasComponentType::RECTANGLE:    return "rect";
        case CanvasComponentType::ELLIPSE:      return "ellipse";
        case CanvasComponentType::TEXTBOX:      return "text";
        case CanvasComponentType::IMAGE:        return "image";
        case CanvasComponentType::MYPAINTLAYER: return "mypaint";
        case CanvasComponentType::WAYPOINT:     return "waypointMarker";
        case CanvasComponentType::PARTICLE:     return "particle";
        case CanvasComponentType::ARMATURE:     return "armature";
        case CanvasComponentType::VECTORGROUP:  return "vectorGroup";
        case CanvasComponentType::SKELETAL:     return "skeletal";
    }
    return "?";
}
double inv_log2(const WorldScalar& s) {
    const double d = static_cast<double>(s);
    return d > 0.0 ? std::log2(d) : 0.0;
}
struct InvTotals {
    std::map<std::string, uint64_t> typeCount;
    std::map<int, uint64_t> blendUse;          // layers+folders per blend mode
    uint64_t strokePoints = 0, groupSubStrokes = 0, groupPoints = 0;
    uint64_t translucentStrokes = 0, masks = 0;
    uint64_t mypaintTiles = 0, mypaintPixels = 0, mypaintMaxSide = 0;
    uint64_t layers = 0, folders = 0, hidden = 0, sketch = 0, alphaLayers = 0;
    uint64_t flipbooks = 0, parallaxGroups = 0, parallaxLayers = 0, animFx = 0, motionPaths = 0;
    int maxDepth = 0;
    double minLog2 = 1e300, maxLog2 = -1e300;
    std::vector<std::string> shapes;           // one line per rectangle / ellipse
};
void inv_walk(DrawingProgramLayerListItem& item, int depth, std::ostream& r, InvTotals& t) {
    const std::string ind(static_cast<size_t>(depth) * 2, ' ');
    t.maxDepth = std::max(t.maxDepth, depth);
    const int blend = static_cast<int>(item.get_blend_mode());
    if (depth > 0) {
        t.blendUse[blend]++;
        if (!item.get_visible()) t.hidden++;
        if (item.get_alpha() < 1.0f) t.alphaLayers++;
        if (item.get_kind() == LayerKind::SKETCH) t.sketch++;
    }
    r << ind << (item.is_folder() ? "[folder] " : "[layer]  ") << '"' << item.get_name() << '"'
      << " kind=" << static_cast<int>(item.get_kind())
      << " vis=" << item.get_visible() << " alpha=" << item.get_alpha() << " blend=" << blend;
    if (item.is_flipbook_group()) {
        t.flipbooks++;
        r << " FLIPBOOK(fps=" << item.get_flipbook_fps()
          << " style=" << static_cast<int>(item.get_flipbook_play_style())
          << " trigger=" << static_cast<int>(item.get_flipbook_trigger_mode())
          << " invert=" << item.get_flipbook_invert()
          << " minPx=" << item.get_auto_trigger_min_screen_px() << ")";
    }
    if (item.is_parallax_group()) { t.parallaxGroups++; r << " PARALLAXGROUP"; }
    if (item.get_parallax_depth() != 0.0f) { t.parallaxLayers++; r << " parallaxDepth=" << item.get_parallax_depth(); }
    if (item.is_anim_fx_group()) { t.animFx++; r << " ANIMFX"; }
    if (item.has_motion_path()) { t.motionPaths++; r << " MOTIONPATH"; }

    if (item.is_folder()) {
        t.folders++;
        r << "\n";
        for (auto& c : *item.get_folder().folderList) inv_walk(*c.obj, depth + 1, r, t);
        return;
    }
    t.layers++;
    std::map<std::string, uint64_t> local;
    uint64_t pts = 0, tiles = 0;
    double lo = 1e300, hi = -1e300;
    for (auto& ci : *item.get_layer().components) {
        auto& cont = *ci.obj;
        auto& comp = cont.get_comp();
        const auto type = comp.get_type();
        local[inv_type_name(type)]++;
        t.typeCount[inv_type_name(type)]++;
        if (comp.is_mask()) t.masks++;
        if (type == CanvasComponentType::RECTANGLE || type == CanvasComponentType::ELLIPSE) {
            auto col = [](const Vector4f& c) {
                std::ostringstream o;
                o << "(" << c.x() << "," << c.y() << "," << c.z() << "," << c.w() << ")";
                return o.str();
            };
            std::ostringstream o;
            o << "layer \"" << item.get_name() << "\" " << inv_type_name(type) << (comp.is_mask() ? " MASK" : "");
            if (type == CanvasComponentType::RECTANGLE) {
                auto& s2 = static_cast<RectangleCanvasComponent&>(comp);
                o << " fillStrokeMode=" << static_cast<int>(s2.d.fillStrokeMode) << " fill=" << col(s2.d.fillColor)
                  << " stroke=" << col(s2.d.strokeColor) << " strokeWidth=" << s2.d.strokeWidth;
            } else {
                auto& s2 = static_cast<EllipseCanvasComponent&>(comp);
                o << " fillStrokeMode=" << static_cast<int>(s2.d.fillStrokeMode) << " fill=" << col(s2.d.fillColor)
                  << " stroke=" << col(s2.d.strokeColor) << " strokeWidth=" << s2.d.strokeWidth;
            }
            t.shapes.push_back(o.str());
        }
        if (type != CanvasComponentType::WAYPOINT) {
            const double l = inv_log2(cont.coords.inverseScale);
            lo = std::min(lo, l); hi = std::max(hi, l);
        }
        if (type == CanvasComponentType::BRUSHSTROKE) {
            auto& b = static_cast<BrushStrokeCanvasComponent&>(comp);
            pts += b.d.points->size(); t.strokePoints += b.d.points->size();
            if (b.d.color.w() < 1.0f) t.translucentStrokes++;
        } else if (type == CanvasComponentType::VECTORGROUP) {
            auto& g = static_cast<VectorGroupCanvasComponent&>(comp);
            t.groupSubStrokes += g.d.subStrokes.size();
            for (auto& s : g.d.subStrokes) {
                pts += s.points->size(); t.groupPoints += s.points->size();
                if (s.color.w() < 1.0f) t.translucentStrokes++;
            }
        }
#ifdef HVYM_HAS_LIBMYPAINT
        else if (type == CanvasComponentType::MYPAINTLAYER) {
            auto& mp = static_cast<MyPaintLayerCanvasComponent&>(comp);
            const auto n = mp.surface().allocated_tile_count();
            const auto b = mp.surface().allocated_tile_bounds_px();
            tiles += n; t.mypaintTiles += n;
            if (!b.empty()) {
                t.mypaintPixels += static_cast<uint64_t>(b.w) * static_cast<uint64_t>(b.h);
                t.mypaintMaxSide = std::max<uint64_t>(t.mypaintMaxSide, static_cast<uint64_t>(std::max(b.w, b.h)));
            }
        }
#endif
    }
    for (auto& [k, v] : local) r << " " << k << "=" << v;
    if (pts) r << " points=" << pts;
    if (tiles) r << " tiles=" << tiles;
    if (hi >= lo) {
        r << " log2scale=[" << lo << "," << hi << "]";
        t.minLog2 = std::min(t.minLog2, lo); t.maxLog2 = std::max(t.maxLog2, hi);
    }
    r << "\n";
}
}  // namespace

int run_canvas_inventory(const std::filesystem::path& inPath,
                         const std::filesystem::path& reportPath) {
    early_log("canvas-inventory: in=" + inPath.string());
    if (!std::filesystem::exists(inPath)) { early_log("input missing"); return 1; }
    switch_cwd();
    if (!SDL_Init(SDL_INIT_EVENTS)) { early_log(std::string("SDL_Init failed: ") + SDL_GetError()); return 1; }
    static std::string icudt;
    { UErrorCode uerr = U_ZERO_ERROR;
      try { icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr); } catch (...) {} }
    CustomEvents::init();
    auto configPath = resolve_config_path();
    if (configPath.empty()) { early_log("no config path"); SDL_Quit(); return 1; }
    std::error_code lec; std::filesystem::create_directories(configPath / "logs", lec);
    std::ofstream logFileStream(configPath / "logs" / "canvas-inventory.log", std::ios::out | std::ios::trunc);
    Logger::get().add_log("INFO",       [](const std::string&) {});
    Logger::get().add_log("USERINFO",   [](const std::string&) {});
    Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
    Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });

    std::unique_ptr<MainProgram> m;
    try { m = build_headless_main(configPath, &logFileStream); }
    catch (const std::exception& e) { early_log(std::string("headless main failed: ") + e.what()); SDL_Quit(); return 1; }

    World::recoveryLoad = true;
    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false; openFile.filePathSource = inPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world); m->world = world;
    } catch (const std::exception& e) { early_log(std::string("load failed: ") + e.what()); World::recoveryLoad = false; SDL_Quit(); return 1; }
    World::recoveryLoad = false;

    std::ofstream r(reportPath, std::ios::out | std::ios::trunc);
    InvTotals t;
    r << "=== LAYER TREE (top of list draws on top) ===\n";
    if (auto* root = world->drawProg.layerMan.get_layer_tree_root()) inv_walk(*root, 0, r, t);

    r << "=== TOTALS ===\n";
    r << "  folders=" << t.folders << " layers=" << t.layers << " maxDepth=" << t.maxDepth
      << " hidden=" << t.hidden << " sketchKind=" << t.sketch << " alpha<1=" << t.alphaLayers << "\n";
    r << "  flipbooks=" << t.flipbooks << " parallaxGroups=" << t.parallaxGroups
      << " parallaxLayers=" << t.parallaxLayers << " animFx=" << t.animFx << " motionPaths=" << t.motionPaths << "\n";
    r << "  blend mode use (layers+folders):";
    for (auto& [k, v] : t.blendUse) r << " " << k << "x" << v;
    r << "\n  elements:";
    for (auto& [k, v] : t.typeCount) r << " " << k << "=" << v;
    r << "\n  masks=" << t.masks << " translucentStrokes=" << t.translucentStrokes << "\n";
    r << "=== SHAPES ===\n";
    for (const std::string& line : t.shapes) r << "  " << line << "\n";
    r << "  strokePoints=" << t.strokePoints << " groupSubStrokes=" << t.groupSubStrokes
      << " groupPoints=" << t.groupPoints << "\n";
    r << "  mypaintTiles=" << t.mypaintTiles << " mypaintBoundsPixels=" << t.mypaintPixels
      << " mypaintMaxSidePx=" << t.mypaintMaxSide << "\n";
    if (t.maxLog2 >= t.minLog2)
        r << "  element log2(inverseScale) range=[" << t.minLog2 << "," << t.maxLog2
          << "] span=" << (t.maxLog2 - t.minLog2) << " (zoom factor 2^span)\n";

    r << "=== RESOURCES ===\n";
    uint64_t resBytes = 0;
    if (world->drawData.rMan) {
        for (auto& res : world->drawData.rMan->resource_list()) {
            const uint64_t n = res->data ? res->data->size() : 0;
            resBytes += n;
            r << "  " << n << " bytes  \"" << res->name << "\"\n";
        }
    }
    r << "  totalBytes=" << resBytes << "\n";

    r << "=== WAYPOINTS ===\n";
    if (world->wpGraph.get_nodes()) {
        int i = 0;
        for (auto& info : *world->wpGraph.get_nodes()) {
            const auto ws = info.obj->get_window_size();
            r << "  [" << i++ << "] log2scale=" << inv_log2(info.obj->get_coords().inverseScale)
              << " rot=" << info.obj->get_coords().rotation
              << " window=" << ws.x() << "x" << ws.y()
              << " transition=" << info.obj->is_transition()
              << " skin=" << info.obj->has_skin() << "\n";
        }
    }
    r.close();
    early_log("canvas-inventory written to " + reportPath.string());
    m->worlds.clear(); m->world.reset(); world.reset(); m.reset();
    SDL_Quit();
    return 0;
}

int run_web_export_spike(const std::filesystem::path& inPath,
                         const std::filesystem::path& outDir, bool mergeRasters,
                         const std::string& forceBakeLayer) {
    early_log("web-export-spike: in=" + inPath.string());
    if (!std::filesystem::exists(inPath)) { early_log("input missing"); return 1; }
    switch_cwd();
    if (!SDL_Init(SDL_INIT_EVENTS)) { early_log(std::string("SDL_Init failed: ") + SDL_GetError()); return 1; }
    static std::string icudt;
    { UErrorCode uerr = U_ZERO_ERROR;
      try { icudt = read_file_to_string("data/icudt77l-small.dat");
            udata_setCommonData(static_cast<void*>(icudt.data()), &uerr); } catch (...) {} }
    CustomEvents::init();
    auto configPath = resolve_config_path();
    if (configPath.empty()) { early_log("no config path"); SDL_Quit(); return 1; }
    std::error_code lec; std::filesystem::create_directories(configPath / "logs", lec);
    std::ofstream logFileStream(configPath / "logs" / "web-export-spike.log", std::ios::out | std::ios::trunc);
    Logger::get().add_log("INFO",       [](const std::string&) {});
    Logger::get().add_log("USERINFO",   [](const std::string&) {});
    Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
    Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });

    std::unique_ptr<MainProgram> m;
    try { m = build_headless_main(configPath, &logFileStream); }
    catch (const std::exception& e) { early_log(std::string("headless main failed: ") + e.what()); SDL_Quit(); return 1; }

    World::recoveryLoad = true;
    std::shared_ptr<World> world;
    try {
        CustomEvents::OpenInfiniPaintFileEvent openFile{};
        openFile.isClient = false; openFile.filePathSource = inPath;
        world = std::make_shared<World>(*m, openFile);
        m->worlds.emplace_back(world); m->world = world;
    } catch (const std::exception& e) { early_log(std::string("load failed: ") + e.what()); World::recoveryLoad = false; SDL_Quit(); return 1; }
    World::recoveryLoad = false;

    const bool ok = WebExportSpike::export_world(*world, outDir, [](const std::string& t){ early_log(t); }, mergeRasters, forceBakeLayer);
    early_log(ok ? "web-export-spike written to " + outDir.string() : std::string("web-export-spike FAILED"));
    m->worlds.clear(); m->world.reset(); world.reset(); m.reset();
    SDL_Quit();
    return ok ? 0 : 1;
}

}  // anonymous namespace

std::optional<int> dispatch(int argc, char** argv) {
    if (argc < 2) return std::nullopt;
    const std::string_view cmd(argv[1]);

    if (cmd == "--host-only") {
        auto args = parse_args(argc, argv);
        if (!args) return 1;
        return run_host(*args);
    }

    if (cmd == "--recover-canvas") {
        if (argc < 4) {
            early_log("usage: --recover-canvas <in-canvas> <out-canvas>");
            return 1;
        }
        std::filesystem::path sound, fx;
        std::string flat;
        for (int i = 4; i < argc; ++i) {
            if (std::string(argv[i]).rfind("flatten=", 0) == 0) flat = std::string(argv[i]).substr(8);
            if (std::string(argv[i]).rfind("event-sound=", 0) == 0) sound = std::string(argv[i]).substr(12);
            if (std::string(argv[i]).rfind("fx-import=", 0) == 0) fx = std::string(argv[i]).substr(10);
        }
        return run_recover(std::filesystem::path(argv[2]),
                           std::filesystem::path(argv[3]), sound, fx, flat);
    }

    if (cmd == "--waypoint-report") {
        if (argc < 4) {
            early_log("usage: --waypoint-report <in-canvas> <out-report.txt>");
            return 1;
        }
        return run_waypoint_report(std::filesystem::path(argv[2]),
                                   std::filesystem::path(argv[3]));
    }

    if (cmd == "--canvas-inventory") {
        if (argc < 4) { early_log("usage: --canvas-inventory <in-canvas> <out-report.txt>"); return 1; }
        return run_canvas_inventory(std::filesystem::path(argv[2]), std::filesystem::path(argv[3]));
    }

    // --web-export <canvas> <folder | file.zip | github> [title=<text>] [name=<repo>] [landscape]
    // The same job the app's Export for Web dialog runs.
    if (cmd == "--web-export") {
        if (argc < 4) { early_log("usage: inkternity --web-export <canvas> <folder | file.zip | github> [title=<text>] [name=<repo>] [landscape]"); return 1; }
        std::error_code aec;
        WebExportJob::Request rq;
        rq.canvasFile = std::filesystem::absolute(std::filesystem::path(argv[2]), aec);
        const std::string dest = argv[3];
        rq.title = rq.canvasFile.stem().string();
        for (int i = 4; i < argc; ++i) {
            const std::string a = argv[i];
            if (a.rfind("title=", 0) == 0) rq.title = a.substr(6);
            else if (a.rfind("name=", 0) == 0) rq.siteName = a.substr(5);
            else if (a == "landscape") rq.landscape = true;
            else if (a.rfind("icon=", 0) == 0) rq.iconFile = std::filesystem::absolute(std::filesystem::path(a.substr(5)), aec);
        }
        if (dest == "github") rq.kind = WebExportJob::Kind::Publish;
        else {
            rq.destination = std::filesystem::absolute(std::filesystem::path(dest), aec);
            rq.kind = rq.destination.extension() == ".zip" ? WebExportJob::Kind::Zip : WebExportJob::Kind::Folder;
        }
        if (!SDL_Init(SDL_INIT_EVENTS)) { early_log(std::string("SDL_Init failed: ") + SDL_GetError()); return 1; }
        rq.configPath = resolve_config_path();
        rq.selfExe = ProcessTests::self_exe_path();
        Logger::get().add_log("INFO", [](const std::string&) {});
        WebExportJob::start(rq);
        uint64_t seen = 0;
        std::string lastStatus;
        WebExportJob::Snapshot s;
        do {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            s = WebExportJob::snapshot();
            if (s.revision != seen) {
                seen = s.revision;
                if (!s.signInCode.empty()) early_log("[web-export] sign-in code: " + s.signInCode);
                if (s.status != lastStatus) { lastStatus = s.status; early_log("[web-export] " + s.status); }
            }
        } while (!s.finished);
        if (!s.detail.empty()) early_log("[web-export] " + s.detail);
        if (!s.ok) early_log("[web-export] FAILED: " + s.error);
        else early_log("[web-export] done: " + (s.kind == WebExportJob::Kind::Publish ? s.url : s.output.string()));
        SDL_Quit();
        return s.ok ? 0 : 1;
    }

    // --web-publish <site-folder> [check] [name=<repo>] [title=<text>]
    // Publishes a web export folder to GitHub Pages in the signed-in account.
    // "check" only looks (tools, sign-in, repository) and changes nothing.
    if (cmd == "--web-publish") {
        if (argc < 3) { early_log("usage: inkternity --web-publish <site-folder> [check] [name=<repo>] [title=<text>]"); return 1; }
        std::error_code aec;
        const std::filesystem::path folder = std::filesystem::absolute(std::filesystem::path(argv[2]), aec);
        std::string title = folder.filename().string(), name;
        bool checkOnly = false;
        for (int i = 3; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "check") checkOnly = true;
            else if (a.rfind("name=", 0) == 0) name = a.substr(5);
            else if (a.rfind("title=", 0) == 0) title = a.substr(6);
        }
        if (name.empty()) name = WebPublish::repo_name_from_title(title);
        if (!SDL_Init(SDL_INIT_EVENTS)) { early_log(std::string("SDL_Init failed: ") + SDL_GetError()); return 1; }
        const auto configPath = resolve_config_path();
        Logger::get().add_log("INFO", [](const std::string&) {});
        WebPublish::Callbacks cb;
        cb.status = [](const std::string& s) { early_log("[publish] " + s); };
        cb.signInCode = [](const std::string& code, const std::string& url) {
            early_log("[publish] Enter this code in the browser: " + code + "  (" + url + ")");
            SDL_OpenURL(url.c_str());
        };
        cb.progress = [last = -1](float p) mutable {
            const int step = static_cast<int>(p * 10);
            if (step != last) { last = step; early_log("[publish] upload " + std::to_string(step * 10) + "%"); }
        };
        const WebPublish::Result r = checkOnly ? WebPublish::check(configPath, name, cb)
                                               : WebPublish::publish(configPath, folder, name, title, cb);
        SDL_Quit();
        return r.ok ? 0 : 1;
    }

    if (cmd == "--web-export-spike") {
        if (argc < 4) { early_log("usage: --web-export-spike <in-canvas> <out-dir> [zip] [title=<name>] [no-merge] [tri-mesh] [shape-test] [bake-layer=<name>]"); return 1; }
        // Absolute paths: the headless start-up changes the working directory.
        std::error_code aec;
        // Optional: "no-merge" (one tile set per painted piece), and
        // "bake-layer=<name>" (test aid: collapse that layer as if it were masked).
        bool merge = true, zip = false;
        std::string bakeLayer;
        WebExportSpike::set_site_title(std::filesystem::path(argv[2]).stem().string());
        for (int i = 4; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "no-merge") merge = false;
            else if (a == "zip") zip = true;
            else if (a == "landscape") WebExportSpike::set_site_landscape(true);
            else if (a.rfind("icon=", 0) == 0) WebExportSpike::set_site_icon(std::filesystem::path(a.substr(5)));
            else if (a.rfind("title=", 0) == 0) WebExportSpike::set_site_title(a.substr(6));
            else if (a == "tri-mesh") WebExportSpike::set_vectors_as_triangles(true);
            else if (a == "shape-test") WebExportSpike::run_shape_self_test([](const std::string& m) { early_log("[HostOnly] " + m); });
            else if (a.rfind("bake-layer=", 0) == 0) bakeLayer = a.substr(11);
        }
        const std::filesystem::path outAbs = std::filesystem::absolute(std::filesystem::path(argv[3]), aec);
        const int rc = run_web_export_spike(std::filesystem::absolute(std::filesystem::path(argv[2]), aec), outAbs, merge, bakeLayer);
        if (rc == 0 && zip) {
            std::filesystem::path zipFile = outAbs; zipFile += ".zip";
            if (!WebExportSpike::zip_folder(outAbs, zipFile, [](const std::string& m) { early_log("[HostOnly] " + m); })) return 1;
        }
        return rc;
    }

    if (cmd == "--repair-waypoints") {
        if (argc < 4) {
            early_log("usage: --repair-waypoints <in-canvas> <out-canvas>");
            return 1;
        }
        return run_repair_waypoints(std::filesystem::path(argv[2]),
                                    std::filesystem::path(argv[3]));
    }

    // ARMATURE_IK.md M1: headless check of the limb IK solver against a rig.
    // Pure CPU (no window, no GL, no canvas).
    if (cmd == "--armature-ik-selftest") {
        if (argc < 4) {
            early_log("usage: --armature-ik-selftest <model.glb> <out-report.txt>");
            return 1;
        }
        Logger::get().add_log("INFO",       [](const std::string&) {});
        Logger::get().add_log("USERINFO",   [](const std::string&) {});
        Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
        Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });
        const int rc = Armature::IK::run_selftest(std::filesystem::path(argv[2]),
                                                  std::filesystem::path(argv[3]));
        early_log(std::string("armature-ik-selftest: ") + (rc == 0 ? "PASS" : "FAIL") +
                  " — report at " + argv[3]);
        return rc;
    }

    // ARMATURE_PHOTO_POSE.md: run a pose helper executable on one image through
    // the editor's own launch + parse code.
    if (cmd == "--pose-helper-detect") {
        if (argc < 5) {
            early_log("usage: --pose-helper-detect <helper-exe> <image> <out-report.txt>");
            return 1;
        }
        Logger::get().add_log("INFO",       [](const std::string&) {});
        Logger::get().add_log("USERINFO",   [](const std::string&) {});
        Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
        Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });
        const int rc = Armature::PoseHelper::run_detect_test(
            std::filesystem::path(argv[2]), std::filesystem::path(argv[3]), std::filesystem::path(argv[4]));
        early_log(std::string("pose-helper-detect: ") + (rc == 0 ? "done" : "FAILED") + " — report at " + argv[4]);
        return rc;
    }

    if (cmd == "--pose-helper-install") {
        if (argc < 4) {
            early_log("usage: --pose-helper-install <config-dir> <out-report.txt>");
            return 1;
        }
        Logger::get().add_log("INFO",       [](const std::string&) {});
        Logger::get().add_log("USERINFO",   [](const std::string&) {});
        Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
        Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });
        const int rc = Armature::PoseHelper::run_install_test(
            std::filesystem::path(argv[2]), std::filesystem::path(argv[3]));
        early_log(std::string("pose-helper-install: ") + (rc == 0 ? "done" : "FAILED") + " — report at " + argv[3]);
        return rc;
    }

    // ARMATURE_IK.md M4: fit a rig to a joint-positions file (e.g. photo landmarks)
    // and report the match; optionally write the result as a pose preset.
    if (cmd == "--armature-retarget") {
        if (argc < 5) {
            early_log("usage: --armature-retarget <model.glb> <targets.json> <out-report.txt> [out-pose.json]");
            return 1;
        }
        Logger::get().add_log("INFO",       [](const std::string&) {});
        Logger::get().add_log("USERINFO",   [](const std::string&) {});
        Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
        Logger::get().add_log("FATAL",      [](const std::string& t){ std::cerr << "[FATAL] " << t << std::endl; });
        const int rc = Armature::IK::run_retarget(
            std::filesystem::path(argv[2]), std::filesystem::path(argv[3]),
            std::filesystem::path(argv[4]),
            argc >= 6 ? std::filesystem::path(argv[5]) : std::filesystem::path());
        early_log(std::string("armature-retarget: ") + (rc == 0 ? "done" : "FAILED") +
                  " — report at " + argv[4]);
        return rc;
    }

    return std::nullopt;
}

}  // namespace HostOnly
