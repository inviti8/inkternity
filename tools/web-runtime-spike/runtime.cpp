// WebAssembly simulation module for the web reader (WEB_EXPORT.md, spike S1).
//
// Runs the SAME vendored runtimes and the SAME draw adapters as the desktop app:
//   rigs      deps/dragonbones            + src/Skeletal/SkiaDragonBones.cpp
//   particles deps/timelinefx_legacy      + src/CanvasComponents/Particles/LegacyFx*.cpp
// The adapters are compiled against shim/skia_shim.h, whose SkCanvas records
// textured triangles instead of rasterising. Each build_* call leaves one draw
// list (vertices, indices, batches) for the player to upload to WebGL.
//
// Single-threaded, no filesystem, no special server headers.

#include "SkiaDragonBones.hpp"
#include "LegacyFxLibrary.hpp"
#include "LegacyFxRenderer.hpp"
#include "TLFXEffect.h"

#include <emscripten/emscripten.h>

#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

struct Rig {
    dragonBones::SkiaFactory factory;
    dragonBones::SkiaArmatureProxy* proxy = nullptr;   // owned by the DragonBones object pool
    dragonBones::DragonBonesData* data = nullptr;
    sk_sp<SkImage> atlas;
    std::vector<std::string> names;
    SkCanvas canvas;
    float bounds[4] = {0, 0, 0, 0};
};

// Mirrors ParticleCanvasComponent: a huge virtual viewport centred on the origin.
constexpr float kVp = 100000.f;
constexpr float kVpHalf = kVp * 0.5f;

struct Fx {
    LegacyFxLibrary* lib = nullptr;
    std::unique_ptr<LegacyFxRenderer> pm;
    std::string effect;
    TLFX::Effect* eff = nullptr;      // the playing instance (owned by pm); null when stopped
    float offX = 0.f, offY = 0.f;     // Anim-FX emitter offset, simulation units
    float accum = 0.f;
    bool started = false;
    int emptyFrames = 0;
    SkCanvas canvas;
};

std::vector<std::unique_ptr<Rig>> g_rigs;
std::vector<std::unique_ptr<LegacyFxLibrary>> g_libs;
std::vector<std::vector<std::string>> g_libNames;
std::vector<std::unique_ptr<Fx>> g_fx;
SkCanvas* g_out = nullptr;

Rig* rig_at(int id) { return (id >= 0 && id < static_cast<int>(g_rigs.size())) ? g_rigs[id].get() : nullptr; }
Fx* fx_at(int id) { return (id >= 0 && id < static_cast<int>(g_fx.size())) ? g_fx[id].get() : nullptr; }

}  // namespace

extern "C" {

// ------------------------------------------------------------------ images
EMSCRIPTEN_KEEPALIVE int img_count() { return static_cast<int>(shim_images().size()); }
EMSCRIPTEN_KEEPALIVE const uint8_t* img_png(int id) { return shim_images()[id].png.data(); }
EMSCRIPTEN_KEEPALIVE int img_png_len(int id) { return static_cast<int>(shim_images()[id].png.size()); }

// ------------------------------------------------------------------ last draw list
EMSCRIPTEN_KEEPALIVE const float* out_verts() { return g_out ? g_out->verts.data() : nullptr; }
EMSCRIPTEN_KEEPALIVE int out_vert_floats() { return g_out ? static_cast<int>(g_out->verts.size()) : 0; }
EMSCRIPTEN_KEEPALIVE const uint32_t* out_indices() { return g_out ? g_out->indices.data() : nullptr; }
EMSCRIPTEN_KEEPALIVE int out_index_count() { return g_out ? static_cast<int>(g_out->indices.size()) : 0; }
EMSCRIPTEN_KEEPALIVE const int32_t* out_batches() { return g_out ? g_out->batches.data() : nullptr; }

// ------------------------------------------------------------------ rigs
// Returns a rig id, or -1. The atlas PNG is loaded by the player; only its size is needed here.
EMSCRIPTEN_KEEPALIVE int rig_create(const char* ske, int skeLen, const char* atlasJson, int atlasLen,
                                    int atlasW, int atlasH) {
    auto r = std::make_unique<Rig>();
    r->atlas = SkImage::Register(atlasW, atlasH, nullptr, 0);
    r->data = r->factory.loadDragonBonesData(std::string(ske, skeLen));
    if (!r->data || r->data->getArmatureNames().empty()) return -1;
    r->factory.loadTextureAtlasData(std::string(atlasJson, atlasLen), r->atlas);
    r->proxy = r->factory.buildArmatureDisplay(r->data->getArmatureNames()[0]);
    if (!r->proxy) return -1;
    r->names = r->proxy->getAnimation()->getAnimationNames();
    g_rigs.push_back(std::move(r));
    return static_cast<int>(g_rigs.size()) - 1;
}
EMSCRIPTEN_KEEPALIVE int rig_image(int id) { auto r = rig_at(id); return r ? r->atlas->id() : -1; }
EMSCRIPTEN_KEEPALIVE int rig_anim_count(int id) { auto r = rig_at(id); return r ? static_cast<int>(r->names.size()) : 0; }
EMSCRIPTEN_KEEPALIVE const char* rig_anim_name(int id, int i) { return rig_at(id)->names[i].c_str(); }
// playTimes: 0 = loop, N = play N times. index < 0 plays nothing.
EMSCRIPTEN_KEEPALIVE void rig_play(int id, int animIndex, int playTimes) {
    auto r = rig_at(id);
    if (r && animIndex >= 0 && animIndex < static_cast<int>(r->names.size()))
        r->proxy->getAnimation()->play(r->names[animIndex], playTimes);
}
EMSCRIPTEN_KEEPALIVE void rig_stop(int id) { if (auto r = rig_at(id)) r->proxy->getAnimation()->stop(""); }
EMSCRIPTEN_KEEPALIVE int rig_is_playing(int id) { auto r = rig_at(id); return r && r->proxy->getAnimation()->isPlaying(); }
EMSCRIPTEN_KEEPALIVE void rig_update(int id, float dt) {
    auto r = rig_at(id);
    if (r && r->proxy->getArmature()) r->proxy->getArmature()->advanceTime(dt);
}
// Builds the draw list for the current pose; returns the batch count.
EMSCRIPTEN_KEEPALIVE int rig_build(int id) {
    auto r = rig_at(id);
    if (!r) return 0;
    r->canvas.reset();
    r->proxy->draw(&r->canvas);
    g_out = &r->canvas;
    return static_cast<int>(r->canvas.batches.size() / 4);
}
// Rig-local bounds of the current pose: minX, minY, maxX, maxY (null if nothing drawable).
EMSCRIPTEN_KEEPALIVE const float* rig_bounds(int id) {
    auto r = rig_at(id);
    if (!r) return nullptr;
    float lx = std::numeric_limits<float>::max(), ly = lx;
    float hx = std::numeric_limits<float>::lowest(), hy = hx;
    r->proxy->accumulateBounds(SkMatrix::I(), lx, ly, hx, hy);
    if (hx < lx || hy < ly) return nullptr;
    r->bounds[0] = lx; r->bounds[1] = ly; r->bounds[2] = hx; r->bounds[3] = hy;
    return r->bounds;
}

// ------------------------------------------------------------------ particles
// Loads a legacy TimelineFX .eff (zip of data.xml + shape PNGs). Returns a library id, or -1.
EMSCRIPTEN_KEEPALIVE int fx_lib_load(const uint8_t* bytes, int len) {
    auto lib = std::make_unique<LegacyFxLibrary>();
    if (!lib->loadFromEff(bytes, static_cast<size_t>(len))) return -1;
    g_libNames.push_back(lib->topLevelEffectNames());
    g_libs.push_back(std::move(lib));
    return static_cast<int>(g_libs.size()) - 1;
}
EMSCRIPTEN_KEEPALIVE int fx_lib_effect_count(int lib) { return static_cast<int>(g_libNames[lib].size()); }
EMSCRIPTEN_KEEPALIVE const char* fx_lib_effect_name(int lib, int i) { return g_libNames[lib][i].c_str(); }

// One placed effect. localScale as stored on the canvas element. Returns an id, or -1.
EMSCRIPTEN_KEEPALIVE int fx_create(int lib, const char* effectName, float localScale) {
    if (lib < 0 || lib >= static_cast<int>(g_libs.size())) return -1;
    if (!g_libs[lib]->GetEffect(effectName)) return -1;
    auto f = std::make_unique<Fx>();
    f->lib = g_libs[lib].get();
    f->effect = effectName;
    f->pm = std::make_unique<LegacyFxRenderer>(5000, 1);
    f->pm->SetScreenSize(static_cast<int>(kVp), static_cast<int>(kVp));
    f->pm->SetOrigin(0.f, 0.f, localScale);
    g_fx.push_back(std::move(f));
    return static_cast<int>(g_fx.size()) - 1;
}
// (Re)start the effect from the beginning — ParticleCanvasComponent::play_effect().
EMSCRIPTEN_KEEPALIVE void fx_play(int id) {
    auto f = fx_at(id);
    if (!f) return;
    TLFX::Effect* tmpl = f->lib->GetEffect(f->effect.c_str());
    if (!tmpl) return;
    f->pm->ClearAll();
    f->eff = nullptr;
    f->eff = new TLFX::Effect(*tmpl, f->pm.get(), true);
    f->eff->SetX(f->offX);
    f->eff->SetY(f->offY);
    f->pm->AddEffect(f->eff);
    f->started = true;
    f->emptyFrames = 0;
    f->accum = 0.f;
}
EMSCRIPTEN_KEEPALIVE void fx_stop(int id) {
    auto f = fx_at(id);
    if (!f) return;
    f->pm->ClearAll();
    f->eff = nullptr;
    f->started = false;
    f->emptyFrames = 0;
}
// Anim-FX: move the emitter by an offset from its painted position, in simulation
// units (component-local / localScale) — ParticleCanvasComponent::drive_anim_fx().
EMSCRIPTEN_KEEPALIVE void fx_set_offset(int id, float x, float y) {
    auto f = fx_at(id);
    if (!f) return;
    f->offX = x; f->offY = y;
    if (!f->pm->has_effect(f->eff)) f->eff = nullptr;      // finished effects are deleted by the manager
    if (f->eff) { f->eff->SetX(x); f->eff->SetY(y); }
}
// Fixed-step simulation driven by real time, as on desktop (at most 4 steps a frame).
EMSCRIPTEN_KEEPALIVE void fx_update(int id, float dt) {
    auto f = fx_at(id);
    if (!f || !f->started) return;
    const float step = 1.0f / TLFX::EffectsLibrary::GetUpdateFrequency();
    f->accum += dt;
    int steps = 0;
    while (f->accum >= step && steps < 4) { f->pm->Update(); f->accum -= step; ++steps; }
    if (f->accum > step) f->accum = 0.f;
    f->emptyFrames = (f->pm->GetParticlesInUse() == 0) ? f->emptyFrames + 1 : 0;
}
EMSCRIPTEN_KEEPALIVE int fx_started(int id) { auto f = fx_at(id); return f && f->started; }
EMSCRIPTEN_KEEPALIVE int fx_done(int id) { auto f = fx_at(id); return f && f->started && f->emptyFrames > 15; }
EMSCRIPTEN_KEEPALIVE int fx_particles(int id) { auto f = fx_at(id); return f ? f->pm->GetParticlesInUse() : 0; }
// Builds the draw list for the current particles; returns the batch count.
EMSCRIPTEN_KEEPALIVE int fx_build(int id) {
    auto f = fx_at(id);
    if (!f) return 0;
    f->canvas.reset();
    g_out = &f->canvas;
    if (!f->started) return 0;
    f->pm->set_canvas(&f->canvas);
    f->pm->drawn = 0;
    f->canvas.save();
    f->canvas.translate(-kVpHalf, -kVpHalf);
    f->pm->DrawParticles();
    f->canvas.restore();
    return static_cast<int>(f->canvas.batches.size() / 4);
}

}  // extern "C"
