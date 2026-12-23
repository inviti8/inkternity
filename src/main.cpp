#include "CustomEvents.hpp"
#include "Helpers/SCollision.hpp"
#include "Helpers/StringHelpers.hpp"
#include "Helpers/FileDownloader.hpp"
#include "AI/ReangleClient.hpp"
#include "AI/WarmLease.hpp"
#include "AI/RequestSigner.hpp"
#include "AI/WarmPay.hpp"
#include "AI/X402SelfTest.hpp"
#include "AppKeyBackup.hpp"
#include "AI/PacksClient.hpp"
#include "C2PA/SharedStellarCli.hpp"
#include "DevKeys.hpp"
#include "Screens/FileSelectScreen.hpp"
#include "Screens/DesktopDrawingProgramScreen.hpp"
#include "Screens/PhoneDrawingProgramScreen.hpp"
#include "C2PA/AppCa.hpp"
#include "C2PA/LeafIssuer.hpp"
#include "C2PA/Manifest.hpp"
#include "C2PA/Registry.hpp"
#include "C2PA/StellarCli.hpp"
#include "C2PA/Verifier.hpp"
#include "VersionConstants.hpp"

extern "C" {
#include "c2pa.h"
}
#include "include/gpu/GpuTypes.h"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_oldnames.h>
#include <chrono>
#include <filesystem>
#include <include/core/SkAlphaType.h>
#include <include/core/SkColorType.h>
#include <thread>
#ifdef USE_BACKEND_OPENGL 
#ifndef __EMSCRIPTEN__
    #ifdef USE_BACKEND_OPENGLES_3_0
        #define GLAD_GLES2_IMPLEMENTATION
        #include <glad/gles3_0.h>
    #elif USE_BACKEND_OPENGL_2_1
        #define GLAD_GL_IMPLEMENTATION
        #include <glad/gl2_1.h>
    #else
        #define GLAD_GL_IMPLEMENTATION
        #include <glad/gl3_3.h>
    #endif
#endif
#endif

#include "cereal/archives/portable_binary.hpp"
#include <include/core/SkCanvas.h>
#include <include/core/SkSurface.h>
#include <include/core/SkSurfaceProps.h>
#ifdef USE_SKIA_BACKEND_GANESH
    #include <include/gpu/ganesh/GrDirectContext.h>
    #include <include/gpu/ganesh/SkSurfaceGanesh.h>
    #include <include/gpu/ganesh/GrBackendSurface.h>
#elif USE_SKIA_BACKEND_GRAPHITE
    #include <include/gpu/graphite/Surface.h>
#endif

#include <iostream>
#include <cereal/types/string.hpp>

#include "MainProgram.hpp"
#include "Diagnostics/RenderStats.hpp"
#include "DrawingProgram/RasterFlatten.hpp"
#include "DrawingProgram/Layers/DrawingProgramLayerListItem.hpp"
#include "DrawingProgram/Layers/DrawingProgramLayerFolder.hpp"
#include <functional>
#include <include/core/SkBitmap.h>
#include <include/core/SkStream.h>
#include <include/encode/SkPngEncoder.h>
#include "World.hpp"
#include <fstream>
#include <sstream>
#include <set>

#include <include/codec/SkPngDecoder.h>

#define SDL_MAIN_USE_CALLBACKS

#include <SDL3/SDL_main.h>

#include <SDL3/SDL_init.h>
#include <SDL3/SDL_pen.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL.h>
#include "DrawingProgram/DrawingProgramCache.hpp"

#include <fstream>

#ifdef __EMSCRIPTEN__
    #include <SDL3/SDL_opengl.h>
    #include <include/gpu/ganesh/gl/GrGLDirectContext.h>
    #include <include/gpu/ganesh/gl/GrGLInterface.h>
    #include <include/gpu/ganesh/gl/GrGLBackendSurface.h>
    #include <include/gpu/ganesh/gl/GrGLTypes.h>
    #include <emscripten/html5.h>
    #include <emscripten.h>
    #include <emscripten/emscripten.h>
#elif USE_BACKEND_VULKAN
    #ifdef USE_SKIA_BACKEND_GRAPHITE
        #include "VulkanContext/GraphiteNativeVulkanWindowContext.h"
    #elif USE_SKIA_BACKEND_GANESH
        #include "VulkanContext/VulkanWindowContext.h"
    #endif
    #include <tools/window/DisplayParams.h>
    #include <SDL3/SDL_vulkan.h>
#elif USE_BACKEND_OPENGL
    #include <include/gpu/ganesh/gl/GrGLDirectContext.h>
    #include <include/gpu/ganesh/gl/GrGLInterface.h>
    #include <include/gpu/ganesh/gl/GrGLBackendSurface.h>
    #include <include/gpu/ganesh/gl/GrGLTypes.h>
#endif

#ifdef __linux__
#include <unistd.h>
#include <pwd.h>
#elif _WIN32
#include <shlobj.h>
#endif

#include <Helpers/Logger.hpp>
#include "SwitchCWD.hpp"
#include "CustomEvents.hpp"
#include "Brushes/LibMyPaintBridgeTest.hpp"
#include "Brushes/LibMyPaintStrokeTest.hpp"
#include "Distribution/ProcessTests.hpp"
#include "Distribution/HostOnly.hpp"

// Use dedicated graphics card on Windows
#ifdef _WIN32
extern "C" 
{
	__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
	__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#include "AndroidJNICalls.hpp"

#include <unicode/udata.h>
std::string icudt; // Put this in global space so that it isn't deallocated

struct MainStruct {
    #ifdef USE_BACKEND_VULKAN
        #ifdef USE_SKIA_BACKEND_GANESH
            std::unique_ptr<skwindow::internal::VulkanWindowContext> vulkanWindowContext;
        #elif USE_SKIA_BACKEND_GRAPHITE
            std::unique_ptr<skwindow::internal::GraphiteVulkanWindowContext> vulkanWindowContext;
        #endif
    #elif USE_BACKEND_OPENGL
        unsigned kStencilBits = 8;
        SDL_GLContext gl_context;
        GLint defaultFBO = 0;
    #endif

    #ifdef USE_SKIA_BACKEND_GRAPHITE
    #elif USE_SKIA_BACKEND_GANESH
        sk_sp<GrDirectContext> ctx;
        GrBackendRenderTarget target;
    #endif

    std::unique_ptr<MainProgram> m;
    
    SDL_Window* window;
    
    std::array<SDL_Cursor*, SDL_SYSTEM_CURSOR_COUNT> systemCursors;
    unsigned currentCursor = 0;
    
    SkCanvas* canvas;

    SDL_Surface* iconSurface = nullptr;
    std::string iconData;

    SDL_Cursor* hiddenCursor = nullptr;

    std::filesystem::path configPath;
    std::filesystem::path homePath;
    std::ofstream logFile;

    std::chrono::steady_clock::time_point lastRenderTimePoint = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastUpdateTimePoint = std::chrono::steady_clock::now();
    std::chrono::steady_clock::duration frameRefreshDuration = std::chrono::steady_clock::duration::zero();
} MainData;

bool load_file_to_string(std::string& toRet, std::string_view fileName) {
    // https://nullptr.org/cpp-read-file-into-string/
    std::ifstream file(fileName.data(), std::ios::in | std::ios::binary | std::ios::ate);
    if(!file.is_open()) {
        std::cout << "[load_file_to_string] Could not open file " << fileName << std::endl;
        return false;
    }
    size_t fileSize;
    auto tellgResult = file.tellg();
    if(tellgResult == -1) {
        std::cout << "[load_file_to_string] tellg failed for file " << fileName << std::endl;
        return false;
    }

    fileSize = static_cast<size_t>(tellgResult);

    file.seekg(0, std::ios_base::beg);

    toRet.resize(fileSize);
    file.read(toRet.data(), fileSize);

    file.close();
    return true;
}

void get_refresh_rate(MainStruct& mS) {
    mS.frameRefreshDuration = std::chrono::seconds(0);
    SDL_DisplayID displayID = SDL_GetDisplayForWindow(mS.window);
    if(displayID == 0)
        return;
    const SDL_DisplayMode* displayMode = SDL_GetCurrentDisplayMode(displayID);
    if(!displayMode)
        return;
    if(displayMode->refresh_rate != 0.0f)
        mS.frameRefreshDuration = std::chrono::microseconds(static_cast<int>((1.0f / displayMode->refresh_rate) * 1000000.0f));
}

void initialize_sdl(MainStruct& mS, int wWidth, int wHeight) {
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, "Inkternity");
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_VERSION_STRING, VersionConstants::CURRENT_VERSION_STRING.c_str());
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, "com.inkternity.inkternity");
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_CREATOR_STRING, "HEAVYMETA LCA (forked from InfiniPaint by Yousef Khadadeh)");
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_COPYRIGHT_STRING, "Copyright (c) 2026 HEAVYMETA LCA; portions Copyright (c) 2026 Yousef Khadadeh");
    // TODO: replace with Inkternity's homepage once one exists.
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_URL_STRING, "https://infinipaint.com/");
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_TYPE_STRING, "application");

    SDL_SetHint(SDL_HINT_APP_NAME, "Inkternity");
    SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
    // The pen is handled natively (backend_pen_*). Without this, a stylus contact
    // on touchscreen devices ALSO emits a synthetic finger/touch event, so every
    // GUI press fires twice per tap — invisible for one-shot actions, but it makes
    // a toggle (e.g. the layer visibility eye) cancel itself and appear dead.
    SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_KEYBOARD_ELEMENT, "#canvas"); // Ensures that SDL only grabs input when browser is focused on canvas

    if(!SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error("[SDL_Init] " + std::string(SDL_GetError()));

    Uint32 window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef USE_BACKEND_VULKAN
    window_flags |= SDL_WINDOW_VULKAN;
#elif USE_BACKEND_OPENGL
    window_flags |= SDL_WINDOW_OPENGL;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);

    #if defined(__EMSCRIPTEN__) || defined(USE_BACKEND_OPENGLES_3_0)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    #elif defined(USE_BACKEND_OPENGL_2_1)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    #else
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    #endif

    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, mS.kStencilBits);
    SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, 1);
#endif

    mS.window = SDL_CreateWindow("Inkternity", wWidth, wHeight, window_flags);
    if(mS.window == nullptr)
        throw std::runtime_error("[SDL_CreateWindow] " + std::string(SDL_GetError()));

    if(load_file_to_string(mS.iconData, "data/progicons/icon.png")) {
        sk_sp<SkData> newData = SkData::MakeWithoutCopy(mS.iconData.c_str(), mS.iconData.size());
        std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(newData, {SkPngDecoder::Decoder()});
        if(codec) {
            sk_sp<SkImage> newImage = std::get<0>(codec->getImage());
            SkPixmap px;
            newImage->peekPixels(&px);
            mS.iconSurface = SDL_CreateSurfaceFrom(newImage->width(), newImage->height(), SDL_PIXELFORMAT_RGBA32, px.writable_addr(), px.rowBytes());
            SDL_SetWindowIcon(mS.window, mS.iconSurface);
        }
    }

    SDL_SetWindowPosition(mS.window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

#ifdef USE_BACKEND_OPENGL
    mS.gl_context = SDL_GL_CreateContext(mS.window);
    if(mS.gl_context == nullptr)
        throw std::runtime_error("[SDL_GL_CreateContext] " + std::string(SDL_GetError()));

    SDL_GL_MakeCurrent(mS.window, mS.gl_context);

    #ifndef __EMSCRIPTEN__

        #ifdef USE_BACKEND_OPENGLES_3_0
            if(!gladLoadGLES2(SDL_GL_GetProcAddress))
                throw std::runtime_error("[gladLoadGLES2] Failed to load GLAD OpenGLES 3.0 Loader");
        #elif defined(USE_BACKEND_OPENGL_2_1)
            if(!gladLoadGL(SDL_GL_GetProcAddress))
                throw std::runtime_error("[gladLoadGL] Failed to load GLAD OpenGL 2.1 Loader");
        #else
            if(!gladLoadGL(SDL_GL_GetProcAddress))
                throw std::runtime_error("[gladLoadGL] Failed to load GLAD OpenGL 3.3 Loader");
        #endif

        #ifndef USE_BACKEND_OPENGL_2_1
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &mS.defaultFBO);
        #endif

        Logger::get().log("INFO", "GL Version: " + std::string(reinterpret_cast<const char*>(glGetString(GL_VERSION))));
    #endif

#endif

    SDL_SetWindowSize(mS.window, wWidth, wHeight);

    SDL_ShowWindow(mS.window);

    for(unsigned i = 0; i < SDL_SYSTEM_CURSOR_COUNT; i++)
        mS.systemCursors[i] = SDL_CreateSystemCursor((SDL_SystemCursor)i);

    get_refresh_rate(mS);
}

void sdl_terminate(MainStruct& mS) {
    for(unsigned i = 0; i < SDL_SYSTEM_CURSOR_COUNT; i++)
        SDL_DestroyCursor(mS.systemCursors[i]);
    if(mS.iconSurface)
        SDL_DestroySurface(mS.iconSurface);
    if(mS.hiddenCursor)
        SDL_DestroyCursor(mS.hiddenCursor);

    //SDL_GL_DestroyContext(mS.gl_context);
    //SDL_DestroyWindow(mS.window);
    //SDL_Quit();
}

void resize_window(MainStruct& mS) {
    // Having intermediate surface allows for changing options more easily
    mS.m->refresh_draw_surfaces();

#ifdef USE_BACKEND_VULKAN
    mS.vulkanWindowContext->resize(mS.m->window.size.x(), mS.m->window.size.y());
#elif USE_BACKEND_OPENGL

    GrGLFramebufferInfo info;
    info.fFBOID = (GrGLuint)mS.defaultFBO;
    info.fFormat = GL_RGBA8;

    SkSurfaceProps props2;
    mS.target = GrBackendRenderTargets::MakeGL(mS.m->window.size.x(), mS.m->window.size.y(), 0, mS.kStencilBits, info);
    mS.m->window.nativeSurface = SkSurfaces::WrapBackendRenderTarget(mS.ctx.get(), mS.target, kBottomLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, SkColorSpace::MakeSRGB(), &props2);

    if(!mS.m->window.nativeSurface)
        throw std::runtime_error("[resize_window] Could not make surface");
    mS.canvas = mS.m->window.nativeSurface->getCanvas();
    if(!mS.canvas)
        throw std::runtime_error("[resize_window] No canvas made");

#endif
}

#ifdef __EMSCRIPTEN__
const char* emscripten_before_unload(int eventType, const void *reserved, void *userData) {
    MainStruct& mS = *((MainStruct*)userData);
    mS.m->save_config();
    return "";
}
#endif

void init_logs(MainStruct& mS) {
    char* homePathSDL = SDL_GetCurrentDirectory();
    mS.homePath = std::filesystem::path(homePathSDL);
    SDL_free(homePathSDL);
#ifdef CONFIG_NEXT_TO_EXECUTABLE
    std::string CONFIG_FOLDER_NAME = "config";
    std::filesystem::create_directory(CONFIG_FOLDER_NAME);
    mS.configPath = mS.homePath / CONFIG_FOLDER_NAME;
#else
    char* configPathSDL = SDL_GetPrefPath("HEAVYMETA", "Inkternity");
    mS.configPath = std::filesystem::path(configPathSDL);
    SDL_free(configPathSDL);
#endif
    // Testing aid: run as a separate, throwaway install (its own identity,
    // settings and logs) without touching the real one. Deleting the folder is
    // a clean reinstall.
    if (const char* over = std::getenv("INKTERNITY_CONFIG_DIR"); over && *over) {
        std::error_code ec;
        const std::filesystem::path p(std::u8string_view(reinterpret_cast<const char8_t*>(over)));
        std::filesystem::create_directories(p, ec);
        if (!ec) mS.configPath = p;
    }
    mS.logFile = std::ofstream(mS.configPath / "log.txt");
    Logger::get().add_log("FATAL", [&, mS = &mS](const std::string& text) {
        mS->logFile << "[FATAL] " << text << std::endl;
        std::cerr << "[FATAL] " << text << std::endl;
        mS->logFile.close();
    });
    Logger::get().add_log("INFO", [&, mS = &mS](const std::string& text) {
        mS->logFile << "[INFO] " << text << std::endl;
        Logger::get().cross_platform_println("[INFO] " + text);
    });

    Logger::get().log("INFO", "Home Path: " + mS.homePath.string());
    Logger::get().log("INFO", "Config Path: " + mS.configPath.string());
}

// --reader-bench <canvas> <out.csv>: open the canvas, enter reader mode, step
// through the waypoints by following each stop's first not-yet-visited choice,
// and write one CSV row per frame (timings + draw counters), then quit. A real
// window on the real GPU, so the numbers are what a reader sees.
namespace {
struct ReaderBench {
    bool on = false;
    std::filesystem::path out, canvas;
    std::vector<std::string> hide;  // layer / folder names to hide before the run (to attribute cost)
    std::filesystem::path shotsDir; // shots=<dir>: a PNG of the window at each stop
    std::string captureNext;        // file name for the next presented frame
    std::unordered_set<int> shotTaken;
    std::string flatten;            // flatten=<layer>: at waypoint 8's view, flatten it in edit mode, draw 10 s, quit
    int editFrames = 0;
    std::ofstream f;
    int stage = 0;                  // 0 waiting for the canvas, 1 running
    int framesWithWorld = 0;
    int leg = 0;
    std::unordered_set<NetworkingObjects::NetObjID> visited;
    std::chrono::steady_clock::time_point begin, last, restSince;
    bool atRest = false;
};
ReaderBench g_bench;

void reader_bench_tick(MainStruct& mS) {
    using clock = std::chrono::steady_clock;
    ReaderBench& b = g_bench;
    if(!b.on) return;
    const auto now = clock::now();
    if(b.stage == 0) {
        if(b.begin == clock::time_point{}) {
            b.begin = now;
            // Open it the way the lobby does, so the canvas screen is shown.
            mS.m->input_open_infinipaint_file_callback({ .isClient = false, .filePathSource = b.canvas });
        }
        if(now - b.begin > std::chrono::seconds(180)) { Logger::get().log("INFO", "[reader-bench] the canvas never opened"); mS.m->setToQuit = true; return; }
        auto w = mS.m->world;
        if(!w || w->filePath.empty()) return;
        if(++b.framesWithWorld < 180) return;       // let the first view's textures settle
        for(auto* item : w->drawProg.layerMan.get_flattened_layer_list())
            if(item && std::find(b.hide.begin(), b.hide.end(), item->get_name()) != b.hide.end()) {
                item->set_visible(w->drawProg.layerMan, false);
                Logger::get().log("INFO", "[reader-bench] hid " + item->get_name());
            }
        if(!b.flatten.empty()) {
            // Edit-mode flatten, as the artist does it: look at frame 4 (waypoint 8), flatten, keep drawing.
            if(auto& nodes = w->wpGraph.get_nodes()) {
                int i = 0;
                for(auto& info : *nodes) if(i++ == 8) { w->drawData.cam.c = info.obj->get_coords(); break; }
            }
            for(auto* item : w->drawProg.layerMan.get_flattened_layer_list())
                if(item && !item->is_folder() && item->get_name() == b.flatten) {
                    for(auto* rootItem = w->drawProg.layerMan.get_layer_tree_root(); rootItem; rootItem = nullptr) {
                        std::function<bool(DrawingProgramLayerListItem&)> find = [&](DrawingProgramLayerListItem& f) -> bool {
                            if(!f.is_folder()) return false;
                            for(auto& ch : *f.get_folder().folderList)
                                if(ch.obj.get() == item) { w->drawProg.layerMan.set_editing_layer(ch.obj); return true; }
                                else if(find(*ch.obj)) return true;
                            return false;
                        };
                        find(*rootItem);
                    }
                    break;
                }
            Logger::get().log("INFO", "[reader-bench] flattening " + b.flatten);
            RasterFlatten::flatten_layer(w->drawProg, true);
            b.stage = 2;
            b.begin = b.last = now;
            return;
        }
        w->readerMode.set_active(true);
        b.f.open(b.out, std::ios::trunc);
        b.f << "t_s,leg,wp,state,frame_ms,main_draw_ms,flush_ms,swap_ms,prog_draw_ms,update_ms,direct_draws,node_blits,save_layers,tree_walks,layers_in_view,node_rebuilds\n";
        b.stage = 1;
        b.begin = b.last = now;
        return;
    }
    auto w = mS.m->world;
    if(!w) { mS.m->setToQuit = true; return; }
    if(b.stage == 2) {
        if(now - b.begin > std::chrono::seconds(10)) { Logger::get().log("INFO", "[reader-bench] edit-mode run done"); mS.m->setToQuit = true; }
        return;
    }
    ReaderMode& rm = w->readerMode;
    const double ms = std::chrono::duration<double, std::milli>(now - b.last).count();
    b.last = now;
    int wp = -1;
    if(auto& nodes = w->wpGraph.get_nodes()) {
        int i = 0;
        for(auto& info : *nodes) { if(info.obj.get_net_id() == rm.get_current()) { wp = i; break; } ++i; }
    }
    const float alpha = rm.choice_buttons_alpha();
    const bool rest = alpha > 0.0f;
    const auto& L = RenderStats::get().live;
    b.f << std::chrono::duration<double>(now - b.begin).count() << ',' << b.leg << ',' << wp << ',' << (rest ? "rest" : "move") << ','
        << ms << ',' << L.mainDrawMs << ',' << L.flushMs << ',' << L.swapMs << ',' << L.drawMs << ',' << L.updateMs << ','
        << L.directComponentDraws << ',' << L.cachedNodeBlits << ',' << L.saveLayersIssued << ',' << L.treeWalks << ','
        << L.visibleLayersInView << ',' << L.nodeRebuilds << '\n';

    if(now - b.begin > std::chrono::seconds(600)) { b.f.close(); mS.m->setToQuit = true; return; }
    if(!rest || rm.current_is_transition()) { b.atRest = false; return; }
    if(!b.atRest) { b.atRest = true; b.restSince = now; }
    if(!b.shotsDir.empty() && wp >= 0 && now - b.restSince > std::chrono::milliseconds(1200) && !b.shotTaken.contains(wp)) {
        b.shotTaken.insert(wp);
        b.captureNext = (b.shotsDir / ("wp" + std::to_string(wp) + ".png")).string();
    }
    if(now - b.restSince < std::chrono::milliseconds(1500)) return;   // sit for a moment, like a reader
    b.visited.insert(rm.get_current());
    for(auto& [target, label] : rm.outgoing_choices()) {
        if(b.visited.contains(target)) continue;
        ++b.leg;
        b.atRest = false;
        rm.navigate_to(target);
        return;
    }
    Logger::get().log("INFO", "[reader-bench] done, " + std::to_string(b.leg) + " moves, written to " + b.out.string());
    b.f.close();
    mS.m->setToQuit = true;
}
}

SDL_AppResult SDL_AppInit(void **appstate, int argc, char **argv) {
#ifdef __ANDROID__
    std::scoped_lock a{AndroidJNICalls::globalCallMutex};
#endif

    // M1/M2 brush bridge tests (PHASE1.md §10): drive synthetic libmypaint
    // operations and exit. Bypass normal app startup, so they must run before
    // icu/SDL/MainProgram init. Gated on libmypaint since the entry points
    // live in HVYM::Brushes — disabled on Android (and Emscripten).
    //   --mypaint-hello-dab   <out.png>  one dab on MyPaintFixedTiledSurface
    //   --mypaint-stroke-test <out.png>  multi-dab stroke on LibMyPaintSkiaSurface (M2)
#ifdef HVYM_HAS_LIBMYPAINT
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string_view flag(argv[i]);
        if (flag == "--mypaint-hello-dab") {
            const bool ok = HVYM::Brushes::run_libmypaint_hello_dab(
                std::filesystem::path(argv[i + 1]));
            return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
        }
        if (flag == "--mypaint-stroke-test") {
            const bool ok = HVYM::Brushes::run_libmypaint_stroke_test(
                std::filesystem::path(argv[i + 1]));
            return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
        }
    }
#endif // HVYM_HAS_LIBMYPAINT

    // C2PA bridge: smoke-test the Verifier on a path. Writes
    // {status, title, generator, detail} to a report file.
    //   --c2pa-verify-test <src> <report>
    {
        for (int i = 1; i + 2 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-verify-test") {
                const std::filesystem::path src(argv[i + 1]);
                const std::filesystem::path rpt(argv[i + 2]);
                Logger::get().add_log("INFO",       [](const std::string&) {});
                Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
                Logger::get().add_log("USERINFO",   [](const std::string&) {});
                auto vr = C2PA::verify_file(src);
                std::ofstream f(rpt, std::ios::binary | std::ios::trunc);
                f << "status="    << C2PA::verify_status_str(vr.status) << "\n";
                f << "title="     << vr.title     << "\n";
                f << "generator=" << vr.generator << "\n";
                f << "detail="    << vr.detail    << "\n";
                return SDL_APP_SUCCESS;
            }
        }
    }

    // C2PA bridge: smoke-test the sidecar path. Takes an arbitrary
    // source file + format hint, writes <src>.c2pa next to it.
    //   --c2pa-sidecar-test <src> <format-mime>
    {
        for (int i = 1; i + 2 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-sidecar-test") {
                const std::filesystem::path src(argv[i + 1]);
                const std::string fmt(argv[i + 2]);
                static std::string smokeLog;
                Logger::get().add_log("INFO",       [](const std::string& s){ smokeLog += s + "\n"; });
                Logger::get().add_log("WORLDFATAL", [](const std::string& s){ smokeLog += "[FATAL] " + s + "\n"; });
                Logger::get().add_log("USERINFO",   [](const std::string& s){ smokeLog += s + "\n"; });
                C2PA::AppCa ca = C2PA::AppCa::generate("Inkternity",
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF");
                C2PA::MemberLeaf leaf = C2PA::issue_leaf(ca,
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF",
                    "Inkternity Smoke");
                if (!ca.valid() || !leaf.valid()) return SDL_APP_FAILURE;
                const std::string manifest = R"({
                    "claim_generator": "inkternity/0.12.0",
                    "title": "Sidecar Smoke",
                    "assertions": [
                        { "label": "c2pa.actions",
                          "data": { "actions": [{"action":"c2pa.created"}] } }
                    ]
                })";
                auto sr = C2PA::write_sidecar(src, manifest, fmt, ca, leaf);
                std::ofstream lf(src.string() + ".smoke.log",
                    std::ios::binary | std::ios::trunc);
                lf << "success=" << (sr.success ? "yes" : "no") << "\n";
                lf << "error=" << sr.error << "\n";
                lf << "--- captured log ---\n" << smokeLog;
                return sr.success ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
            }
        }
    }

    // C2PA bridge: smoke-test the full embed + read pipeline. Takes
    // an unsigned source image, embeds a manifest signed by a fresh
    // CA + leaf, writes the dest image, then reads it back and
    // dumps the JSON to a report file.
    //   --c2pa-embed-test <src.png> <dest.png> <report.txt>
    {
        for (int i = 1; i + 3 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-embed-test") {
                const std::filesystem::path src(argv[i + 1]);
                const std::filesystem::path dst(argv[i + 2]);
                const std::filesystem::path rpt(argv[i + 3]);
                Logger::get().add_log("INFO",       [](const std::string&) {});
                Logger::get().add_log("WORLDFATAL", [](const std::string&) {});
                Logger::get().add_log("USERINFO",   [](const std::string&) {});

                C2PA::AppCa ca = C2PA::AppCa::generate("Inkternity",
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF");
                C2PA::MemberLeaf leaf = C2PA::issue_leaf(ca,
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF",
                    "Inkternity Smoke");
                if (!ca.valid() || !leaf.valid()) return SDL_APP_FAILURE;

                const std::string manifest = R"({
                    "claim_generator": "inkternity/0.12.0",
                    "title": "Inkternity Embed Smoke Test",
                    "assertions": [
                        { "label": "c2pa.actions",
                          "data": { "actions": [{"action":"c2pa.created"}] } }
                    ]
                })";
                auto er = C2PA::embed_into_image_file(src, dst, manifest, ca, leaf);
                std::ofstream f(rpt, std::ios::binary | std::ios::trunc);
                f << "embed_ok=" << (er.success ? "yes" : "no") << "\n";
                if (!er.success) f << "embed_error=" << er.error << "\n";
                if (er.success) {
                    auto rr = C2PA::read_and_verify(dst);
                    f << "read_has_manifest=" << (rr.has_manifest ? "yes" : "no") << "\n";
                    if (!rr.error.empty()) f << "read_error=" << rr.error << "\n";
                    if (rr.has_manifest) {
                        f << "manifest_len=" << rr.manifest_json.size() << "\n";
                        f << "manifest_preview="
                          << rr.manifest_json.substr(0, 500) << "\n";
                    }
                }
                return SDL_APP_SUCCESS;
            }
        }
    }

    // C2PA bridge: smoke-test the c2pa-rs prebuilt linkage by calling
    // c2pa_version(). Writes the version string to the named file.
    // Confirms cbindgen header + import lib + DLL load all align.
    //   --c2pa-rs-version <out-file>
    {
        for (int i = 1; i + 1 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-rs-version") {
                const std::filesystem::path outFile(argv[i + 1]);
                char* v = c2pa_version();
                std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
                f << (v ? v : "(c2pa_version returned NULL)");
                if (v) free(v);
                return SDL_APP_SUCCESS;
            }
        }
    }

    // C2PA bridge: smoke-test the LeafIssuer path. Generates a fresh
    // CA + a fresh leaf signed by that CA, writes both DER blobs to
    // the named output paths. Lets us round-trip through
    // mock_c2pa/andromica/ca_generation.py::verify_chain externally.
    //   --c2pa-leaf-test <ca.der> <leaf.der>
    {
        for (int i = 1; i + 2 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-leaf-test") {
                const std::filesystem::path caPath(argv[i + 1]);
                const std::filesystem::path leafPath(argv[i + 2]);
                C2PA::AppCa ca = C2PA::AppCa::generate(
                    "Inkternity",
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF");
                if (!ca.valid()) return SDL_APP_FAILURE;
                C2PA::MemberLeaf leaf = C2PA::issue_leaf(ca,
                    "GAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAWHF",
                    "Smoke Test Member");
                if (!leaf.valid()) return SDL_APP_FAILURE;
                {
                    std::ofstream f(caPath, std::ios::binary | std::ios::trunc);
                    auto der = ca.der_bytes();
                    f.write(reinterpret_cast<const char*>(der.data()),
                            static_cast<std::streamsize>(der.size()));
                }
                {
                    std::ofstream f(leafPath, std::ios::binary | std::ios::trunc);
                    const auto& der = leaf.cert_der();
                    f.write(reinterpret_cast<const char*>(der.data()),
                            static_cast<std::streamsize>(der.size()));
                }
                return SDL_APP_SUCCESS;
            }
        }
    }

    // C2PA bridge: probe the stellar CLI (PATH + cache) and print the
    // resolved state. Used to smoke-test the auto-install path without
    // running the full GUI. Same bypass-before-init pattern as the
    // mypaint flags. Pass a config-path dir via argv[i+1].
    //   --c2pa-stellar-probe <output-file>   writes a small report
    //
    // inkternity.exe is /SUBSYSTEM:WINDOWS on Windows so std::cout doesn't
    // reach the parent shell. We write the report to a file the caller
    // can read.
    {
        for (int i = 1; i + 1 < argc; ++i) {
            const std::string_view flag(argv[i]);
            if (flag == "--c2pa-stellar-probe") {
                // SDL_CreateProcess needs SDL infrastructure even though
                // no subsystem is required.
                if (!SDL_Init(0)) return SDL_APP_FAILURE;
                // Production C2PA modules call Logger::log("INFO"/"WORLDFATAL", ...);
                // the normal init_logs registration runs later in
                // SDL_AppInit, so register minimal sinks here for the
                // probe path. Without these, Logger::log() throws on a
                // missing channel and the stack-canary kills the process.
                // Capture into a buffer the probe dumps at the end —
                // verifies the per-CLI-invocation trace works.
                static std::string s_probeLogBuf;
                Logger::get().add_log("INFO",      [&](const std::string& s){ s_probeLogBuf += "[INFO] "       + s + "\n"; });
                Logger::get().add_log("WORLDFATAL",[&](const std::string& s){ s_probeLogBuf += "[WORLDFATAL] " + s + "\n"; });
                Logger::get().add_log("USERINFO",  [&](const std::string& s){ s_probeLogBuf += "[USERINFO] "   + s + "\n"; });
                std::filesystem::path outFile(argv[i + 1]);
                C2PA::StellarCli cli(outFile.parent_path());
                auto av = cli.probe();
                const char* avs = "?";
                switch (av) {
                    case C2PA::StellarCli::Availability::Unknown:           avs = "unknown"; break;
                    case C2PA::StellarCli::Availability::SystemPath:        avs = "system-path"; break;
                    case C2PA::StellarCli::Availability::Cached:            avs = "cached"; break;
                    case C2PA::StellarCli::Availability::NotAvailable:      avs = "not-available"; break;
                    case C2PA::StellarCli::Availability::InstallInProgress: avs = "installing"; break;
                    case C2PA::StellarCli::Availability::InstallFailed:     avs = "install-failed"; break;
                }
                std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
                f << "asset_triple: " << C2PA::StellarCli::asset_triple() << "\n";
                f << "release_url:  " << C2PA::StellarCli::release_url() << "\n";
                f << "availability: " << avs << "\n";
                f << "binary_path:  " << cli.binary_path().string() << "\n";
                if (!cli.binary_path().empty()) {
                    auto r = cli.invoke({"--version"});
                    f << "version_ok:   " << (r.ok() ? "yes" : "no") << "\n";
                    f << "version_out:  " << r.out << "\n";
                    f.flush();

                    // Live hvym_registry lookup against mainnet for both
                    // networks. Now that the Windows subprocess path
                    // uses _popen (MSVCRT) instead of SDL_CreateProcess,
                    // network-bound CLI calls no longer trip
                    // STATUS_STACK_BUFFER_OVERRUN. live=yes means we
                    // hit hvym_registry; live=no means we fell back to
                    // the §0 hardcoded ID (offline / RPC failure).
                    C2PA::Registry reg(cli);
                    auto mainId = reg.cert_registry_id(
                        GlobalConfig::StellarNetwork::Mainnet);
                    f << "cert_reg_mainnet: " << mainId
                      << " (live=" << (reg.last_was_from_registry() ? "yes" : "no") << ")\n";
                    f.flush();
                    auto testId = reg.cert_registry_id(
                        GlobalConfig::StellarNetwork::Testnet);
                    f << "cert_reg_testnet: " << testId
                      << " (live=" << (reg.last_was_from_registry() ? "yes" : "no") << ")\n";
                }
                f << "\n--- captured log ---\n";
                f << s_probeLogBuf;
                f.close();
                return SDL_APP_SUCCESS;
            }
        }
    }

    // x402 pay-path e2e (AI_BILLING_PHASE4.md §10 task 8): drive the real
    // RequestSigner + WarmPay::settle_window against a live proxy on testnet,
    // headless. DevKeys is loaded from the given config dir (use a throwaway,
    // funded testnet wallet — never the real one). Same bypass-before-init
    // pattern as the c2pa probe; writes a report to <output-file>.
    //   --x402-selftest <endpoint> <api-key> <config-dir> <output-file>
    {
        for (int i = 1; i + 4 < argc; ++i) {
            if (std::string_view(argv[i]) != "--x402-selftest") continue;
            if (!SDL_Init(0)) return SDL_APP_FAILURE;
            static std::string s_log;
            Logger::get().add_log("INFO",       [&](const std::string& s){ s_log += "[INFO] "       + s + "\n"; });
            Logger::get().add_log("USERINFO",   [&](const std::string& s){ s_log += "[USERINFO] "   + s + "\n"; });
            Logger::get().add_log("WORLDFATAL", [&](const std::string& s){ s_log += "[WORLDFATAL] " + s + "\n"; });

            const std::string endpoint = argv[i + 1];
            const std::string apiKey   = argv[i + 2];
            const std::filesystem::path cfg(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 3])));
            const std::filesystem::path outFile(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 4])));

            DevKeys dk;
            dk.load(cfg);
            std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
            if (!dk.is_loaded()) {
                f << "FAIL: DevKeys not loaded from " << cfg.string() << "\n" << s_log;
                return SDL_APP_FAILURE;
            }
            AI::RequestSigner::init(dk.app_seed_bytes(), dk.app_pubkey());
            AI::PayContext ctx;
            ctx.cli             = &C2PA::shared_stellar_cli(cfg);
            ctx.pubkey          = dk.app_pubkey();
            ctx.secret          = dk.app_secret();
            ctx.expectedNetwork = "testnet";
            f << "wallet=" << dk.app_pubkey() << "\n";

            bool ok = false;
            const std::string report = AI::x402_selftest(endpoint, apiKey, ctx, ok);
            f << report << "\n--- log ---\n" << s_log;
            f.close();
            return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
        }
    }

    // App key backup codec against the known-answer vector shared with the
    // HEAVYMETA app (../heavymeta/docs/APP-KEY-BACKUP.md). Headless, no network.
    //   --appkey-selftest <output-file>
    {
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::string_view(argv[i]) != "--appkey-selftest") continue;
            const std::filesystem::path outFile(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 1])));
            std::string report;
            const bool ok = AppKeyBackup::self_test(report);
            std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
            f << report << (ok ? "PASS: all\n" : "FAIL: see above\n");
            f.close();
            return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
        }
    }

    // Prepaid value client against a packs-enabled proxy (AI_BILLING_PACKS.md),
    // headless. Orders, writes the first code to <payuri-file> for the test
    // harness to pay (that file holds the payment reference: delete it after),
    // waits for the payment, then checks a lease is granted on value alone.
    //   --packs-probe <endpoint> <config-dir> <output-file> <payuri-file>
    {
        for (int i = 1; i + 4 < argc; ++i) {
            if (std::string_view(argv[i]) != "--packs-probe") continue;
            if (!SDL_Init(0)) return SDL_APP_FAILURE;
            static std::string p_log;
            Logger::get().add_log("INFO",       [&](const std::string& s){ p_log += "[INFO] "       + s + "\n"; });
            Logger::get().add_log("USERINFO",   [&](const std::string& s){ p_log += "[USERINFO] "   + s + "\n"; });
            Logger::get().add_log("WORLDFATAL", [&](const std::string& s){ p_log += "[WORLDFATAL] " + s + "\n"; });
            const std::string endpoint = argv[i + 1];
            const std::filesystem::path cfg(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 2])));
            const std::filesystem::path outFile(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 3])));
            const std::filesystem::path uriFile(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 4])));
            std::error_code ec;
            std::filesystem::create_directories(cfg, ec);
            std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
            auto done = [&](bool ok) { f << (ok ? "PASS: all\n" : "FAIL: see above\n") << p_log; f.close(); AI::WarmLease::cleanup(); return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE; };
            auto nap = [](int ms) { SDL_Delay(static_cast<Uint32>(ms)); };
            DevKeys dk;
            dk.ensure_app_keypair(cfg);
            dk.load(cfg);
            if (!dk.is_loaded()) { f << "FAIL: no identity in " << cfg.string() << "\n"; return done(false); }
            AI::RequestSigner::init(dk.app_seed_bytes(), dk.app_pubkey());
            f << "identity=" << dk.app_pubkey() << "\n";
            using PC = AI::PacksClient;
            using WL = AI::WarmLease;

            // 1. With no value, a lease is refused and the client asks for value.
            WL::init();
            WL::clear_billing();
            PC::refresh_balance(endpoint, "");
            nap(2500);
            const bool hadValue = [&] { const auto s = PC::snapshot(); char* e = nullptr; return s.balanceKnown && std::strtod(s.balance.c_str(), &e) > 0; }();
            f << "balance before: " << PC::balance_line(PC::snapshot()) << "\n";
            if (!hadValue) {
                WL::enable(endpoint, "", "reangle");
                bool asked = false;
                for (int t = 0; t < 40 && !asked; ++t) { nap(250); asked = WL::take_needs_value(); }
                f << (asked ? "PASS" : "FAIL") << ": no value -> the client is told to add value\n";
                if (!asked) return done(false);
                nap(1500);
            }

            // 2. Order.
            PC::request_order(endpoint, "");
            PC::Snapshot s;
            for (int t = 0; t < 80; ++t) { nap(250); s = PC::snapshot(); if (!s.orderLoading) break; }
            if (s.amounts.empty()) { f << "FAIL: order: " << (s.error.empty() ? "no amounts" : s.error) << "\n"; return done(false); }
            f << "PASS: order with " << s.amounts.size() << " amounts:";
            for (const auto& a : s.amounts) f << " " << PC::dollars(a.amount);
            f << "; code starts " << s.amounts[0].payUri.substr(0, s.amounts[0].payUri.find('?')) << "\n";
            f.flush();
            { std::ofstream u(uriFile, std::ios::binary | std::ios::trunc); u << s.amounts[0].payUri; }

            // 3. Wait for the payment (the harness pays the code in the file).
            bool paid = false;
            for (int t = 0; t < 80 && !paid; ++t) { PC::poll_order(endpoint, ""); nap(3000); paid = PC::snapshot().paid; }
            f << (paid ? "PASS" : "FAIL") << ": payment seen by the poll\n";
            if (!paid) return done(false);
            PC::refresh_balance(endpoint, "");
            nap(2500);
            s = PC::snapshot();
            f << "balance after: " << PC::balance_line(s) << "\n";

            // 4. A lease is now granted on value alone.
            WL::enable(endpoint, "", "reangle");
            bool granted = false;
            for (int t = 0; t < 60 && !granted; ++t) {
                nap(250);
                const auto st = WL::state("reangle");
                granted = st == WL::State::WARM || (st == WL::State::WARMING && t > 12 && !WL::take_needs_value());
                if (st == WL::State::WARM) break;
            }
            f << (granted ? "PASS" : "FAIL") << ": lease granted on value (state " << static_cast<int>(WL::state("reangle")) << ")\n";
            WL::disable_all();
            nap(1500);
            return done(granted);
        }
    }

    // Installer check for CI (.github/workflows/test-installers.yml): a signed
    // request to the AI service plus a stellar CLI install, headless, spending
    // nothing. DevKeys is loaded from (or generated in) <config-dir>.
    //   --ai-probe <endpoint> <config-dir> <output-file>
    {
        for (int i = 1; i + 3 < argc; ++i) {
            if (std::string_view(argv[i]) != "--ai-probe") continue;
            if (!SDL_Init(0)) return SDL_APP_FAILURE;
            static std::string s_log;
            Logger::get().add_log("INFO",       [&](const std::string& s){ s_log += "[INFO] "       + s + "\n"; });
            Logger::get().add_log("USERINFO",   [&](const std::string& s){ s_log += "[USERINFO] "   + s + "\n"; });
            Logger::get().add_log("WORLDFATAL", [&](const std::string& s){ s_log += "[WORLDFATAL] " + s + "\n"; });

            const std::string endpoint = argv[i + 1];
            const std::filesystem::path cfg(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 2])));
            const std::filesystem::path outFile(std::u8string_view(reinterpret_cast<char8_t*>(argv[i + 3])));
            std::error_code ec;
            std::filesystem::create_directories(cfg, ec);

            std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
            DevKeys dk;
            dk.ensure_app_keypair(cfg);      // a fresh throwaway key if none is there
            dk.load(cfg);
            if (!dk.is_loaded()) {
                f << "FAIL: DevKeys not loaded from " << cfg.string() << "\n" << s_log;
                return SDL_APP_FAILURE;
            }
            AI::RequestSigner::init(dk.app_seed_bytes(), dk.app_pubkey());
            f << "wallet=" << dk.app_pubkey() << "\n";
            f.flush();

            FileDownloader::init();          // the CLI install downloads through it
            bool ok = false;
            const std::string report =
                AI::ai_probe(endpoint, dk.app_pubkey(), C2PA::shared_stellar_cli(cfg), ok);
            FileDownloader::cleanup();
            f << report << "\n--- log ---\n" << s_log;
            f.close();
            return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
        }
    }

    // DP1-B test harness (DISTRIBUTION-PHASE1.md §4): cross-platform
    // spawn / kill / stdin-stop / parent-death / lock-handoff exercises
    // for the side-instance auto-host plumbing. Same bypass-before-init
    // pattern as the mypaint flags above. See ProcessTests.hpp for the
    // full flag list.
    ProcessTests::set_self_exe_path(ProcessTests::resolve_self_exe(argv[0]));
    if (auto rc = ProcessTests::dispatch(argc, argv)) {
        return *rc == 0 ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }

    // DP1-B `--host-only` side-instance entry (DISTRIBUTION-PHASE1.md
    // §4.3). Headless host process spawned by the main Inkternity for
    // each published canvas. Must dispatch before SDL_INIT_VIDEO /
    // window setup — the side-instance is window-less.
    if (auto rc = HostOnly::dispatch(argc, argv)) {
        return *rc == 0 ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }

    std::vector<std::filesystem::path> listOfFilesToOpenFromCommand;
    if(argc >= 4 && std::string_view(argv[1]) == "--reader-bench") {
        g_bench.on = true;
        g_bench.out = std::filesystem::absolute(std::filesystem::path(std::u8string_view(reinterpret_cast<char8_t*>(argv[3]))));
        g_bench.canvas = std::filesystem::canonical(std::filesystem::path(std::u8string_view(reinterpret_cast<char8_t*>(argv[2]))));
        for(int i = 4; i < argc; ++i) {
            const std::string a(argv[i]);
            if(a == "nocache") { RenderStats::get().disableDrawCaches = true; continue; }
            if(a.rfind("shots=", 0) == 0) { g_bench.shotsDir = std::filesystem::path(a.substr(6)); std::filesystem::create_directories(g_bench.shotsDir); continue; }
            if(a.rfind("flatten=", 0) == 0) { g_bench.flatten = a.substr(8); continue; }
            if(a.rfind("hide=", 0) != 0) continue;
            std::stringstream ss(a.substr(5));
            for(std::string n; std::getline(ss, n, ',');) if(!n.empty()) g_bench.hide.push_back(n);
        }
    }
    else for(int i = 1; i < argc; i++)
        listOfFilesToOpenFromCommand.emplace_back(std::filesystem::canonical(std::filesystem::path(std::u8string_view(reinterpret_cast<char8_t*>(argv[i])))));
    switch_cwd();

    UErrorCode uerr = U_ZERO_ERROR;
    icudt = read_file_to_string("data/icudt77l-small.dat");
    udata_setCommonData((void *) icudt.data(), &uerr);
    if (U_FAILURE(uerr)) {
        char* errorName = const_cast<char*>(u_errorName(uerr));
        std::cout << "Failed to load icudt77l-small.dat" << std::endl;
        std::cout << errorName << std::endl;
    }

    MainStruct* mSPtr = new MainStruct;
    *appstate = (void*)mSPtr;
    MainStruct& mS = *mSPtr;

    init_logs(mS);

    FileDownloader::init();
    AI::ReangleClient::init();
    AI::WarmLease::init();

#ifdef NDEBUG
    try {
#endif
        int initWidth = 1000;
        int initHeight = 900;

        #ifdef __EMSCRIPTEN__
        {
            Vector2d sizeD;
            EMSCRIPTEN_RESULT result = emscripten_get_element_css_size("#canvas", &sizeD.x(), &sizeD.y());
            if(result != EMSCRIPTEN_RESULT_SUCCESS)
                std::cout << "Failed to get canvas size" << std::endl;
            else {
                initWidth = sizeD.x();
                initHeight = sizeD.y();
                std::cout << "Initial window size: " << initWidth << " " << initHeight << std::endl;
            }
        }
        #endif

        initialize_sdl(mS, initWidth, initHeight);

        CustomEvents::init();

        int32_t cursorData[2] = {0, 0};
        mS.hiddenCursor = SDL_CreateCursor((Uint8 *)cursorData, (Uint8 *)cursorData, 8, 8, 4, 4);

        mS.m = std::make_unique<MainProgram>();
        mS.m->logFile = &mS.logFile;
        mS.m->conf.configPath = mS.configPath;
        mS.m->homePath = mS.homePath;
        #ifndef __EMSCRIPTEN__
            const char* documentsPathSDL = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
            if(!documentsPathSDL) {
                documentsPathSDL = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
                if(!documentsPathSDL)
                    mS.m->documentsPath = mS.m->conf.configPath;
                else
                    mS.m->documentsPath = std::filesystem::path(documentsPathSDL);
            }
            else
                mS.m->documentsPath = std::filesystem::path(documentsPathSDL);
        #endif
        mS.m->window.sdlWindow = mS.window;
        mS.m->update_scale_and_density();
        mS.m->load_config();
        mS.m->devKeys.ensure_app_keypair(mS.m->conf.configPath);
        mS.m->devKeys.load(mS.m->conf.configPath);

        // AI_BILLING_INTEGRATION.md Phase 1 — arm request signing with the
        // wallet identity so /warm and /tools/* calls are attributed to the
        // DevKeys pubkey. Disabled (no-op) if the keypair didn't load.
        AI::RequestSigner::init(
            mS.m->devKeys.is_loaded() ? mS.m->devKeys.app_seed_bytes() : nullptr,
            mS.m->devKeys.is_loaded() ? mS.m->devKeys.app_pubkey() : std::string());

        // DISTRIBUTION-PHASE1.md §4.3 — auto-host every published
        // canvas via a `--host-only` side-instance OS process. Each
        // marker in `saves/` whose lock isn't already held gets its
        // own headless child; the main process retains no in-process
        // host state (cap-1-per-process from NetLibrary still applies
        // to *this* process, but every side-instance is its own
        // process with its own NetLibrary).
        mS.m->sideInstances = std::make_unique<SideInstances>(
            ProcessTests::self_exe_path());
        const size_t spawned = mS.m->sideInstances->scan_and_spawn(
            mS.m->conf.configPath / "saves");
        if (spawned > 0) {
            Logger::get().log("USERINFO",
                "Auto-host: spawned " + std::to_string(spawned) +
                " side-instance(s) for published canvas(es)");
        }
        #ifdef __EMSCRIPTEN__
            emscripten_set_beforeunload_callback((void*)mSPtr, emscripten_before_unload);
        #endif
        #ifdef USE_BACKEND_VULKAN
            #ifdef USE_SKIA_BACKEND_GRAPHITE
                std::unique_ptr<const skwindow::DisplayParams> displayParams = skwindow::DisplayParamsBuilder().build();

                mS.vulkanWindowContext = std::make_unique<skwindow::internal::GraphiteVulkanWindowContext>(std::move(displayParams),
                                                                [window = mS.window](VkInstance instance) {
                                                                    VkSurfaceKHR toRet;
                                                                    if(!SDL_Vulkan_CreateSurface(window, instance, nullptr, &toRet))
                                                                        throw std::runtime_error("Failed to create SDL vulkan surface");
                                                                    else
                                                                        std::cout << "Successfully created surface!" << std::endl;
                                                                    return toRet;
                                                                },
                                                                SDL_Vulkan_GetPresentationSupport,
                                                                (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr());
                mS.m->window.nativeSurface = mS.vulkanWindowContext->getBackbufferSurface();
            #elif USE_SKIA_BACKEND_GANESH
                std::unique_ptr<const skwindow::DisplayParams> displayParams = skwindow::DisplayParamsBuilder().detach();

                mS.vulkanWindowContext = std::make_unique<skwindow::internal::VulkanWindowContext>(std::move(displayParams),
                                            [window = mS.window](VkInstance instance) {
                                                VkSurfaceKHR toRet;
                                                if(!SDL_Vulkan_CreateSurface(window, instance, nullptr, &toRet))
                                                    throw std::runtime_error("Failed to create SDL vulkan surface");
                                                else
                                                    std::cout << "Successfully created surface!" << std::endl;
                                                return toRet;
                                            },
                                            SDL_Vulkan_GetPresentationSupport,
                                            (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr());

                mS.ctx = mS.vulkanWindowContext->fContext; // fContext is supposed to be private, but put it in public for convenience for this app
                mS.m->window.nativeSurface = mS.vulkanWindowContext->getBackbufferSurface();
            #endif
        #elif USE_BACKEND_OPENGL
            sk_sp<const GrGLInterface> iface = GrGLMakeNativeInterface();

            GrContextOptions opts;
            opts.fSuppressPrints = true;
            opts.fDisableDriverCorrectnessWorkarounds = mS.m->conf.disableGraphicsDriverWorkarounds; // Driver workarounds causing glitches on intel drivers on windows, but are required in the Emscripten version. Good idea to have a toggle for it

            mS.ctx = GrDirectContexts::MakeGL(iface, opts);
            if(!mS.ctx)
                throw std::runtime_error("[GrDirectContexts::MakeGL] Could not make context");
            // PHASE5.5: large flattened layers are big textures; the default Skia
            // budget evicts + re-uploads them every motion frame. Hold the working
            // set resident so panning/zooming a heavy canvas doesn't thrash.
            if(mS.m->conf.gpuResourceCacheBudgetMB > 0)
                mS.ctx->setResourceCacheLimit(static_cast<size_t>(mS.m->conf.gpuResourceCacheBudgetMB) * 1024ull * 1024ull);
        #endif

#ifdef USE_SKIA_BACKEND_GRAPHITE
        mS.m->window.recorder = [&]() { return mS.vulkanWindowContext->graphiteRecorder(); };
#elif USE_SKIA_BACKEND_GANESH
        mS.m->window.ctx = mS.ctx;
#endif

#ifdef __EMSCRIPTEN__
        SDL_GetWindowPosition(mS.window, &mS.m->window.pos.x(), &mS.m->window.pos.y());
        mS.m->window.writtenPos.x() = mS.m->window.pos.x();
        mS.m->window.writtenPos.y() = mS.m->window.pos.y();
        mS.m->window.size.x() = initWidth;
        mS.m->window.size.y() = initHeight;
        mS.m->window.writtenSize.x() = initWidth;
        mS.m->window.writtenSize.y() = initHeight;
#else
        if(mS.m->window.pos.x() >= 0 && mS.m->window.pos.y() >= 0 && mS.m->window.size.x() >= 0 && mS.m->window.size.y() >= 0) {
            SDL_SetWindowSize(mS.window, mS.m->window.size.x(), mS.m->window.size.y());
            SDL_SetWindowPosition(mS.window, mS.m->window.pos.x(), mS.m->window.pos.y());
        }
        else {
            SDL_GetWindowPosition(mS.window, &mS.m->window.pos.x(), &mS.m->window.pos.y());
            mS.m->window.writtenPos.x() = mS.m->window.pos.x();
            mS.m->window.writtenPos.y() = mS.m->window.pos.y();
            mS.m->window.size.x() = initWidth;
            mS.m->window.size.y() = initHeight;
            mS.m->window.writtenSize.x() = initWidth;
            mS.m->window.writtenSize.y() = initHeight;
        }

        if(mS.m->window.maximized)
            SDL_MaximizeWindow(mS.window);

        if(mS.m->window.fullscreen)
            SDL_SetWindowFullscreen(mS.window, true);
#endif

        mS.m->input.update_safe_area();

        mS.m->window.canCreateSurfaces = true;
        resize_window(mS);

        mS.m->set_first_screen(std::make_unique<FileSelectScreen>(*mS.m));

        if(listOfFilesToOpenFromCommand.empty()) {
            //mS.m->create_new_tab({
            //    .isClient = false
            //});
        }
        else {
            for(std::filesystem::path& f : listOfFilesToOpenFromCommand) {
                mS.m->create_new_tab({
                    .isClient = false,
                    .filePathSource = f
                });
            }
        }

        mS.m->update(); // Run update once to make sure that callbacks dont crash

#ifdef NDEBUG
    }
    catch(const std::exception& e) {
        Logger::get().log("FATAL", e.what());
        return SDL_APP_FAILURE;
    }
#endif
    return SDL_APP_CONTINUE;
}

void bench_capture(SkSurface* surf) {
    if(g_bench.captureNext.empty() || !surf) return;
    SkBitmap bmp;
    if(bmp.tryAllocPixels(SkImageInfo::MakeN32Premul(surf->width(), surf->height())) && surf->readPixels(bmp, 0, 0)) {
        SkFILEWStream out(g_bench.captureNext.c_str());
        SkPngEncoder::Encode(&out, bmp.pixmap(), {});
    }
    g_bench.captureNext.clear();
}

void regular_draw(MainStruct& mS) {
    mS.lastRenderTimePoint = std::chrono::steady_clock::now();

    // PHASE5.5 M0: top-level frame-phase timing (mainDraw=CPU recording,
    // flush=GPU flushAndSubmit, swap=present/vsync). Localizes cost when the
    // DrawingProgram timers read ~0.
    RenderStats& rs = RenderStats::get();
    auto phaseClock = std::chrono::steady_clock::now();
    auto markPhase = [&phaseClock]() {
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - phaseClock).count();
        phaseClock = now;
        return ms;
    };

    if(mS.m->window.intermediateSurfaceMSAA) {
        SkCanvas* intermediateCanvas = mS.m->window.intermediateSurfaceMSAA->getCanvas();
        intermediateCanvas->save();
        intermediateCanvas->translate(mS.m->input.screenOffset.x(), mS.m->input.screenOffset.y());
        mS.m->draw(intermediateCanvas);
        intermediateCanvas->restore();
        rs.live.mainDrawMs = markPhase();

        #ifdef USE_BACKEND_VULKAN
            mS.vulkanWindowContext->getBackbufferSurface()->getCanvas()->drawImage(mS.m->window.intermediateSurfaceMSAA->makeTemporaryImage(), 0, 0);
            mS.ctx->flushAndSubmit();
            rs.live.flushMs = markPhase();
            mS.vulkanWindowContext->swapBuffers();
            rs.live.swapMs = markPhase();
        #elif USE_BACKEND_OPENGL
            mS.canvas->drawImage(mS.m->window.intermediateSurfaceMSAA->makeTemporaryImage(), 0, 0);
            bench_capture(mS.m->window.intermediateSurfaceMSAA.get());
            mS.ctx->flushAndSubmit();
            rs.live.flushMs = markPhase();
            SDL_GL_SwapWindow(mS.window);
            rs.live.swapMs = markPhase();
        #endif
    }
    else {
        #ifdef USE_BACKEND_VULKAN
            mS.m->draw(mS.vulkanWindowContext->getBackbufferSurface()->getCanvas());
            rs.live.mainDrawMs = markPhase();
            mS.ctx->flushAndSubmit();
            rs.live.flushMs = markPhase();
            mS.vulkanWindowContext->swapBuffers();
            rs.live.swapMs = markPhase();
        #elif USE_BACKEND_OPENGL
            mS.canvas->save();
            mS.canvas->translate(mS.m->input.screenOffset.x(), mS.m->input.screenOffset.y());
            mS.m->draw(mS.canvas);
            mS.canvas->restore();
            rs.live.mainDrawMs = markPhase();
            bench_capture(mS.m->window.nativeSurface.get());
            mS.ctx->flushAndSubmit();
            rs.live.flushMs = markPhase();
            SDL_GL_SwapWindow(mS.window);
            rs.live.swapMs = markPhase();
        #endif
    }
}

SDL_AppResult SDL_AppIterate(void *appstate) {
#ifdef __ANDROID__
    std::scoped_lock a{AndroidJNICalls::globalCallMutex};
#endif

    std::chrono::steady_clock::time_point frameTimeStart = std::chrono::steady_clock::now();

    MainStruct& mS = *((MainStruct*)appstate);
    mS.lastUpdateTimePoint = std::chrono::steady_clock::now();

    // PHASE5.5 M0: publish the finished frame's counters and start a fresh one at
    // the true frame boundary. Safe here because the overlay reads `shown`, not
    // `live` (double-buffered) — reset placement no longer races the GUI read.
    {
        RenderStats& rs = RenderStats::get();
        rs.push_frame_ms(std::chrono::duration<float, std::milli>(mS.m->window.lastFrameTime).count());
        rs.begin_frame();
    }

#ifdef NDEBUG
    try {
#endif
        mS.m->update();

        if(mS.m->setToQuit)
            return SDL_APP_SUCCESS;

        if(mS.m->input.hideCursor) {
            SDL_HideCursor();
            SDL_SetCursor(mS.hiddenCursor); // Using this because SDL hidden cursor sometimes doesnt work
        }
        else {
            SDL_ShowCursor();
            SDL_SetCursor(mS.systemCursors[static_cast<unsigned>(mS.m->input.cursorIcon)]);
        }

        regular_draw(mS);
        reader_bench_tick(mS);

        mS.m->input.frame_reset(mS.m->window.size);
#ifdef NDEBUG
    }
    catch(const std::exception& e) {
        Logger::get().log("FATAL", e.what());
        return SDL_APP_FAILURE;
    }
#endif

    mS.m->window.lastFrameTime = std::chrono::steady_clock::now() - frameTimeStart;

    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event) {
#ifdef __ANDROID__
    std::scoped_lock a{AndroidJNICalls::globalCallMutex};
#endif

    MainStruct& mS = *((MainStruct*)appstate);

#ifdef NDEBUG
    try {
#endif
        switch(event->type) {
            case SDL_EVENT_QUIT:
                Logger::get().log("INFO", "[SDL_AppEvent] Quit");
                if(mS.m->app_close_requested())
                    return SDL_APP_SUCCESS;
                break;
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
                Logger::get().log("INFO", "[SDL_AppEvent] Entering background");
                mS.m->input_app_about_to_go_to_background_callback();
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if(event->window.windowID == SDL_GetWindowID(mS.window)) {
                    if(mS.m->app_close_requested())
                        return SDL_APP_SUCCESS;
                }
                break;
            case SDL_EVENT_WINDOW_MOVED:
                mS.m->window.pos.x() = event->window.data1;
                mS.m->window.pos.y() = event->window.data2;
                if(!mS.m->window.fullscreen && !mS.m->window.maximized) {
                    mS.m->window.writtenPos.x() = event->window.data1;
                    mS.m->window.writtenPos.y() = event->window.data2;
                }
                get_refresh_rate(mS);
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                mS.m->window.size.x() = event->window.data1;
                mS.m->window.size.y() = event->window.data2;
                if(!mS.m->window.fullscreen && !mS.m->window.maximized) {
                    mS.m->window.writtenSize.x() = event->window.data1;
                    mS.m->window.writtenSize.y() = event->window.data2;
                }
                resize_window(mS);
                mS.m->update_scale_and_density();
                mS.m->input.backend_window_resize_update();
                get_refresh_rate(mS);
                break;
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
                mS.m->update_scale_and_density();
                mS.m->input.backend_window_scale_update(event->window);
                get_refresh_rate(mS);
                break;
            case SDL_EVENT_WINDOW_MAXIMIZED:
                mS.m->window.maximized = true;
                get_refresh_rate(mS);
                break;
            case SDL_EVENT_WINDOW_RESTORED:
                mS.m->window.maximized = false;
                get_refresh_rate(mS);
                break;
            case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED: {
                mS.m->input.backend_window_resize_update();
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
                #ifdef _WIN32
                    if(!mS.m->conf.tabletOptions.ignoreMouseMovementWhenPenInProximity || !mS.m->input.pen.inProximity)
                #endif
                    {
                        mS.m->input.backend_mouse_motion_update(event->motion);
                    }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                mS.m->input.backend_mouse_button_up_update(event->button);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                mS.m->input.backend_mouse_button_down_update(event->button);
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                mS.m->input.backend_mouse_wheel_update(event->wheel);
                break;
            case SDL_EVENT_KEY_DOWN:
               mS.m->input.backend_key_down_update(event->key);
               break;
            case SDL_EVENT_KEY_UP:
                mS.m->input.backend_key_up_update(event->key);
                break;
            case SDL_EVENT_TEXT_INPUT:
                mS.m->input.backend_input_text_event(event->text.text);
                break;
            case SDL_EVENT_DROP_FILE:
                mS.m->input.backend_drop_file_event(event->drop);
                break;
            case SDL_EVENT_DROP_TEXT:
                mS.m->input.backend_drop_text_event(event->drop);
                break;
            case SDL_EVENT_PEN_PROXIMITY_IN: {
                mS.m->input.pen.inProximity = true;
                break;
            }
            case SDL_EVENT_PEN_PROXIMITY_OUT: {
                mS.m->input.pen.inProximity = false;
                // Don't let a stale eraser-tip bit survive between hovers — otherwise
                // the next stray pen event re-applies it (see pen_tool_switch_check).
                mS.m->input.pen.isEraser = false;
                break;
            }
            case SDL_EVENT_PEN_MOTION: {
                mS.m->input.backend_pen_motion_update(event->pmotion);
                break;
            }
            case SDL_EVENT_PEN_AXIS: {
                mS.m->input.backend_pen_axis_update(event->paxis);
                break;
            }
            case SDL_EVENT_PEN_DOWN: {
                mS.m->input.backend_pen_touch_down_update(event->ptouch);
                break;
            }
            case SDL_EVENT_PEN_UP: {
                mS.m->input.backend_pen_touch_up_update(event->ptouch);
                break;
            }
            case SDL_EVENT_PEN_BUTTON_UP: {
                mS.m->input.backend_pen_button_up_update(event->pbutton);
                break;
            }
            case SDL_EVENT_PEN_BUTTON_DOWN: {
                mS.m->input.backend_pen_button_down_update(event->pbutton);
                break;
            }
            case SDL_EVENT_FINGER_DOWN: {
                mS.m->input.backend_touch_finger_down_update(event->tfinger);
                break;
            }
            case SDL_EVENT_FINGER_UP: {
                mS.m->input.backend_touch_finger_up_update(event->tfinger);
                break;
            }
            case SDL_EVENT_FINGER_MOTION: {
                mS.m->input.backend_touch_finger_motion_update(event->tfinger);
                break;
            }
            case SDL_EVENT_DISPLAY_ORIENTATION:
            case SDL_EVENT_DISPLAY_ADDED:
            case SDL_EVENT_DISPLAY_REMOVED:
            case SDL_EVENT_DISPLAY_MOVED:
            case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
            case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
            case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
            case SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED: {
                get_refresh_rate(mS);
                break;
            }
            case SDL_EVENT_SCREEN_KEYBOARD_SHOWN:
                break;
            case SDL_EVENT_SCREEN_KEYBOARD_HIDDEN:
                break;
            default: {
                if(event->type == CustomEvents::PasteEvent::EVENT_NUM)
                    mS.m->input_paste_callback(*CustomEvents::get_event<CustomEvents::PasteEvent>());
                else if(event->type == CustomEvents::OpenInfiniPaintFileEvent::EVENT_NUM)
                    mS.m->input_open_infinipaint_file_callback(*CustomEvents::get_event<CustomEvents::OpenInfiniPaintFileEvent>());
                else if(event->type == CustomEvents::AddFileToCanvasEvent::EVENT_NUM)
                    mS.m->input_add_file_to_canvas_callback(*CustomEvents::get_event<CustomEvents::AddFileToCanvasEvent>());
                else if(event->type == CustomEvents::RefreshTextBoxInputEvent::EVENT_NUM) {
                    // Must pop eventDataQueue to stay aligned with SDL's queue —
                    // emit_event always pushes both queues, so any handler that
                    // skips get_event<T>() leaks an entry and causes the next
                    // custom event to type-confuse.
                    CustomEvents::get_event<CustomEvents::RefreshTextBoxInputEvent>();
                    mS.m->input.refresh_receiving_text_box_input();
                }
                break;
            }
        }
#ifdef NDEBUG
    }
    catch(const std::exception& e) {
        Logger::get().log("FATAL", e.what());
        return SDL_APP_FAILURE;
    }
#endif

    return mS.m->setToQuit ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

// NOTE: On Android, SDL_AppQuit is triggered by onDestroy. onDestroy may or may not be called, and even if it is, it may only be partially called. You should not rely on it.
void SDL_AppQuit(void *appstate, SDL_AppResult result) {
#ifndef __ANDROID__
    // SDL3 invokes SDL_AppQuit even when SDL_AppInit returned SDL_APP_SUCCESS
    // before populating *appstate (e.g. our --mypaint-hello-dab and
    // --mypaint-stroke-test bridge flags exit before MainStruct is allocated).
    // Guard against the null/garbage pointer so those exits are clean.
    if (!appstate) return;

    DrawingProgramCache::delete_all_draw_cache();

    MainStruct& mS = *((MainStruct*)appstate);
    try {
        mS.m->save_config();
        mS.m->early_destroy();
        sdl_terminate(mS);
    }
    catch(const std::exception& e) {
        Logger::get().log("FATAL", e.what());
    }

    delete (&mS);

    SDL_Quit();

    AI::WarmLease::cleanup();
    AI::ReangleClient::cleanup();
    FileDownloader::cleanup();
#endif
}
