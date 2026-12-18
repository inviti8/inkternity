#include "MyPaintLayerCanvasComponent.hpp"

#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>

#ifdef HVYM_HAS_LIBMYPAINT
extern "C" {
#include <mypaint-surface.h>
}
#include <algorithm>
#include <cmath>
#endif

CanvasComponentType MyPaintLayerCanvasComponent::get_type() const {
    return CanvasComponentType::MYPAINTLAYER;
}

#ifdef HVYM_HAS_LIBMYPAINT

MyPaintLayerCanvasComponent::MyPaintLayerCanvasComponent()
    : surface_(std::make_unique<HVYM::Brushes::LibMyPaintSkiaSurface>()) {}

void MyPaintLayerCanvasComponent::mark_dirty() {
    boundsCacheValid_ = false;
    // Drop the per-component draw cache so the next draw() recomposites
    // from the (now-modified) tile data. See header for rationale.
    drop_draw_image();
}

std::atomic<bool> MyPaintLayerCanvasComponent::warmupRunning{false};
namespace {
std::mutex g_warmRequestsMutex;
std::vector<const MyPaintLayerCanvasComponent*> g_warmRequests;
}
const MyPaintLayerCanvasComponent* MyPaintLayerCanvasComponent::take_warm_request() {
    std::scoped_lock l{g_warmRequestsMutex};
    while (!g_warmRequests.empty()) {
        const auto* p = g_warmRequests.back();
        g_warmRequests.pop_back();
        if (!p->draw_image_ready()) return p;
    }
    return nullptr;
}

void MyPaintLayerCanvasComponent::clear_warm_requests() {
    std::scoped_lock l{g_warmRequestsMutex};
    g_warmRequests.clear();
}

void MyPaintLayerCanvasComponent::drop_draw_image() {
    cachedDrawImage_.reset();
    std::scoped_lock l{warm_->m};
    ++warm_->version;
    warm_->image = DrawImage{};
    warm_->level = NO_DRAW_IMAGE;
    warm_->ready = false;
}

int MyPaintLayerCanvasComponent::level_for_scale(double screenPxPerPx) {
    if (!(screenPxPerPx > 0.0) || !std::isfinite(screenPxPerPx) || screenPxPerPx >= 0.5) return 0;
    return std::clamp(static_cast<int>(std::floor(std::log2(1.0 / screenPxPerPx))), 0, MAX_DRAW_LEVEL);
}

MyPaintLayerCanvasComponent::DrawImage MyPaintLayerCanvasComponent::build_draw_image(int level) const {
    DrawImage out;
    const auto bounds = surface_->allocated_tile_bounds_px();
    if (bounds.empty()) return out;
    SkBitmap bmp;
    if (!bmp.tryAllocPixels(SkImageInfo::Make(
            bounds.w, bounds.h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType)))
        return out;
    bmp.eraseARGB(0, 0, 0, 0);
    surface_->composite_to_bitmap(bmp, bounds.x, bounds.y);
    // setImmutable() before asImage() lets Skia share pixel memory with the
    // resulting SkImage instead of making a defensive copy.
    bmp.setImmutable();
    sk_sp<SkImage> img = bmp.asImage();
    if (!img) return out;
    level = std::clamp(level, 0, MAX_DRAW_LEVEL);
    // Shown smaller than full size: keep a reduced copy, and let the full-size
    // composite go (it is most of the memory).
    while (level > 0 && (bounds.w >> level) < 16 && (bounds.h >> level) < 16) --level;
    // Halve `level` times: a bilinear draw at exactly half size averages each
    // 2x2 block, so this is a box filter, and each step costs a quarter of the last.
    int done = 0;
    for (int w = bounds.w, h = bounds.h; done < level; ++done) {
        const int sw = std::max(1, (w + 1) / 2), sh = std::max(1, (h + 1) / 2);
        SkBitmap half;
        if (!half.tryAllocPixels(SkImageInfo::MakeN32Premul(sw, sh))) break;
        half.eraseColor(SK_ColorTRANSPARENT);
        SkCanvas c(half);
        c.drawImageRect(img, SkRect::MakeWH(w * 0.5f, h * 0.5f), SkSamplingOptions(SkFilterMode::kLinear), nullptr);
        half.setImmutable();
        sk_sp<SkImage> hi = half.asImage();
        if (!hi) break;
        img = std::move(hi);
        w = sw; h = sh;
    }
    level = done;
    // Build the mip chain here too (draw() samples with mipmaps): otherwise the
    // first draw builds it on the main thread, a long freeze for a big image.
    if (sk_sp<SkImage> mipped = img->withDefaultMipmaps()) img = std::move(mipped);
    out.image = std::move(img);
    out.x = bounds.x; out.y = bounds.y; out.w = bounds.w; out.h = bounds.h;
    out.level = level;
    return out;
}

void MyPaintLayerCanvasComponent::warm_draw_image(int level) const {
    if (level < 0) level = warm_->planned;
    if (warm_->level <= level || surface_->allocated_tile_count() == 0) return;
    const uint64_t v = warm_->version;
    DrawImage di = build_draw_image(level);
    if (!di.image) return;
    std::scoped_lock l{warm_->m};
    if (warm_->version != v || warm_->level <= di.level) return;   // the tiles changed meanwhile, or draw() got there first
    warm_->level = di.level;
    warm_->image = std::move(di);
    warm_->ready = true;
}

void MyPaintLayerCanvasComponent::save(cereal::PortableBinaryOutputArchive& a) const {
    // DISTRIBUTION-PHASE1 / RASTER-WIRE-SYNC.md — wire payload mirrors
    // the disk payload (save_file below). Both halves of the on-the-wire
    // bytes for a libmypaint stroke are exactly what save_file writes:
    // tile data via save_tiles_to_archive + the v0.9+ stroke-recording
    // fields. Wire is between peers running the same build, so no
    // version gating — both sides will read what we wrote in the same
    // order. The recording fields cost ~16 bytes + ~12 bytes per sample
    // on top of the tile data; cheap.
    surface_->save_tiles_to_archive(a);
    a(strokeRecordingValid_);
    a(recordedColor_.x(), recordedColor_.y(), recordedColor_.z());
    a(recordedBaseRadius_);
    a(recordedSamples_);
}

void MyPaintLayerCanvasComponent::load(cereal::PortableBinaryInputArchive& a) {
    surface_->load_tiles_from_archive(a);
    boundsCacheValid_ = false;
    drop_draw_image();
    a(strokeRecordingValid_);
    float r, g, b;
    a(r, g, b);
    recordedColor_ = Eigen::Vector3f{r, g, b};
    a(recordedBaseRadius_);
    a(recordedSamples_);
}

void MyPaintLayerCanvasComponent::save_file(cereal::PortableBinaryOutputArchive& a) const {
    surface_->save_tiles_to_archive(a);
    // PHASE2 M1: per-stroke recording. Always written from v0.9 onward;
    // older versions had no recording field.
    a(strokeRecordingValid_);
    a(recordedColor_.x(), recordedColor_.y(), recordedColor_.z());
    a(recordedBaseRadius_);
    a(recordedSamples_);
}

void MyPaintLayerCanvasComponent::load_file(cereal::PortableBinaryInputArchive& a, VersionNumber version) {
    if (version >= VersionNumber(0, 7, 0)) {
        surface_->load_tiles_from_archive(a);
        boundsCacheValid_ = false;
    }
    // Pre-0.7 files had MyPaintLayer save_file as a stub (no bytes
    // written), so there's nothing to read. The layer just stays empty.

    if (version >= VersionNumber(0, 9, 0)) {
        a(strokeRecordingValid_);
        float r, g, b;
        a(r, g, b);
        recordedColor_ = Eigen::Vector3f{r, g, b};
        a(recordedBaseRadius_);
        a(recordedSamples_);
    }
    // Pre-0.9 components stay with strokeRecordingValid_ = false
    // (the ctor default), which makes them no-ops for the stroke
    // vectorize tool — exactly the design-doc behavior.
}

std::unique_ptr<CanvasComponent> MyPaintLayerCanvasComponent::get_data_copy() const {
    auto toRet = std::make_unique<MyPaintLayerCanvasComponent>();
    toRet->surface_->copy_tiles_from(*surface_);
    toRet->strokeRecordingValid_ = strokeRecordingValid_;
    toRet->recordedColor_       = recordedColor_;
    toRet->recordedBaseRadius_  = recordedBaseRadius_;
    toRet->recordedSamples_     = recordedSamples_;
    toRet->boundsCacheValid_    = false;
    return toRet;
}

void MyPaintLayerCanvasComponent::set_data_from(const CanvasComponent& other) {
    const auto& src = static_cast<const MyPaintLayerCanvasComponent&>(other);
    surface_->copy_tiles_from(*src.surface_);
    drop_draw_image();
    strokeRecordingValid_ = src.strokeRecordingValid_;
    recordedColor_        = src.recordedColor_;
    recordedBaseRadius_   = src.recordedBaseRadius_;
    recordedSamples_      = src.recordedSamples_;
    boundsCacheValid_     = false;
}

uint64_t MyPaintLayerCanvasComponent::get_memory_size_bytes() const {
    // Uncompressed in-RAM cost = allocated tiles * (kTilePx^2 px * RGBA * 16bpc).
    // This is the figure the artist manages via Reduce Layer Resolution and the
    // one that hits the memory ceiling (RasterResolution.cpp uses the same math).
    constexpr uint64_t kBytesPerTile =
        static_cast<uint64_t>(HVYM::Brushes::LibMyPaintSkiaSurface::kTilePx) *
        HVYM::Brushes::LibMyPaintSkiaSurface::kTilePx * 4ull * 2ull;
    return static_cast<uint64_t>(surface_->allocated_tile_count()) * kBytesPerTile;
}

void MyPaintLayerCanvasComponent::draw(SkCanvas* canvas, const DrawData&, const std::shared_ptr<void>&) const {
    if (surface_->allocated_tile_count() == 0) return;

    // Per-component draw cache (PERF-INVESTIGATION.md finding #2). Build
    // the bitmap + SkImage once per surface mutation; reuse the SkImage
    // for every subsequent draw until mark_dirty() invalidates. Skia's
    // own GPU texture cache then handles the upload-once, blit-many
    // pattern across frames.
    const SkMatrix& m = canvas->getTotalMatrix();
    const double screenPxPerPx = std::sqrt(std::abs(static_cast<double>(m.getScaleX()) * m.getScaleY() -
                                                    static_cast<double>(m.getSkewX()) * m.getSkewY()));
    // Up to 25% coarser than the screen is accepted (not noticeably softer),
    // so a camera settling a little closer doesn't rebuild every piece.
    const int need = level_for_scale(screenPxPerPx * 0.75);
    // Shown closer than the image has detail for: build a finer one. (A finer
    // image than needed is kept: rebuilding coarser on every zoom out and
    // finer on every zoom in would stall transitions.)
    if (cachedDrawImage_ && cachedLevel_ > need) cachedDrawImage_.reset();
    auto adopt = [&](DrawImage&& di) {
        cachedDrawImage_ = std::move(di.image);
        cachedDrawX_ = di.x; cachedDrawY_ = di.y; cachedDrawW_ = di.w; cachedDrawH_ = di.h;
        cachedLevel_ = di.level;
        warm_->level = di.level;
        warm_->ready = true;
    };
    if (!cachedDrawImage_) {
        {
            // Assembled ahead of time by the reader-mode warm-up?
            std::scoped_lock l{warm_->m};
            if (warm_->image.image && warm_->image.level <= need) adopt(std::move(warm_->image));
            warm_->image = DrawImage{};
        }
        if (!cachedDrawImage_ && warmupRunning) {
            const auto b = surface_->allocated_tile_bounds_px();
            const float onScreen = std::max(b.w, b.h) * static_cast<float>(screenPxPerPx);
            if (onScreen < 48.0f) {
                std::scoped_lock l{g_warmRequestsMutex};
                if (std::find(g_warmRequests.begin(), g_warmRequests.end(), this) == g_warmRequests.end())
                    g_warmRequests.push_back(this);
                return;
            }
        }
        if (!cachedDrawImage_) {
            DrawImage di = build_draw_image(need);
            if (!di.image) return;
            adopt(std::move(di));
        }
    }

    SkPaint paint;
    // PHASE5.5: mipmapped + linear sampling. A flattened layer can be a very
    // large image; drawn minified (zoomed out / fast pan) the default nearest
    // sampling scatters reads across the full-res texture every frame — the
    // "zoom out gets choppy" symptom. Mipmaps make a minified draw sample a
    // small LOD instead (cost ~ screen pixels, not image size). Ganesh
    // generates + caches the mip chain on first use.
    const float k = 1.0f / static_cast<float>(1 << cachedLevel_);
    canvas->drawImageRect(cachedDrawImage_,
                          SkRect::MakeWH(cachedDrawW_ * k, cachedDrawH_ * k),
                          SkRect::MakeXYWH(static_cast<SkScalar>(cachedDrawX_), static_cast<SkScalar>(cachedDrawY_),
                                           static_cast<SkScalar>(cachedDrawW_), static_cast<SkScalar>(cachedDrawH_)),
                          SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                          &paint, SkCanvas::kFast_SrcRectConstraint);
}

void MyPaintLayerCanvasComponent::initialize_draw_data(DrawingProgram&) {
}

bool MyPaintLayerCanvasComponent::collides_within_coords(const SCollision::ColliderCollection<float>& checkAgainst) const {
    // Coarse AABB-vs-AABB. EraserTool needs this to return true so the layer
    // gets through to its dispatch (which then punches destination-out dabs
    // instead of marking the whole component for delete). Per-pixel
    // precision isn't useful here: a dab outside the actually-painted
    // region is a no-op on the raster surface.
    const auto bounds = get_obj_coord_bounds();
    if (bounds.dim().x() <= 0.0f || bounds.dim().y() <= 0.0f) return false;
    return SCollision::collide(checkAgainst.bounds, bounds);
}

void MyPaintLayerCanvasComponent::erase_along_segment(const Vector2f& localStart, const Vector2f& localEnd, float localRadius) {
    if (localRadius <= 0.0f) return;
    // PHASE2 M1: any eraser touch on this stroke's tiles invalidates
    // the recorded path — replaying it would no longer match what the
    // user sees. Per design doc, the simplest correct behavior is
    // "touched stroke is fully consumed from the recording log."
    invalidate_recording();
    MyPaintSurface* surf = surface_->surface();
    const Vector2f delta = localEnd - localStart;
    const float segLen = delta.norm();
    // ~one dab every half-radius along the segment, plus an anchor so a
    // zero-length segment (single click) still punches one dab.
    const float spacing = std::max(localRadius * 0.5f, 1.0f);
    const int steps = std::max(1, static_cast<int>(std::ceil(segLen / spacing)) + 1);
    const int r = static_cast<int>(std::ceil(localRadius));
    bool anyDab = false;
    mypaint_surface_begin_atomic(surf);
    for (int i = 0; i < steps; ++i) {
        const float t = (steps == 1) ? 0.0f : static_cast<float>(i) / static_cast<float>(steps - 1);
        const Vector2f p = localStart + delta * t;
        // Skip dabs whose footprint covers only unallocated tiles. Without
        // this, sweeping the eraser past a stroke's edge into blank canvas
        // makes libmypaint allocate fresh transparent tiles for every dab
        // — growing component bounds, serialized payload, and BVH AABBs
        // for zero visual effect. Reported as eraser sluggishness after
        // repeated use; see docs/design/PERF-INVESTIGATION.md.
        const int pxX0 = static_cast<int>(std::floor(p.x())) - r;
        const int pxY0 = static_cast<int>(std::floor(p.y())) - r;
        if (!surface_->has_any_tile_in_pixel_rect(pxX0, pxY0, 2 * r, 2 * r))
            continue;
        anyDab = true;
        mypaint_surface_draw_dab(
            surf,
            p.x(), p.y(),
            localRadius,
            0.0f, 0.0f, 0.0f,  // color is irrelevant for an eraser dab (alpha_eraser=0)
            1.0f,              // opaque
            0.6f,              // hardness — somewhat soft eraser edge
            0.0f,              // softness  (NOT 1.0; that's libmypaint's draw-skip kill switch)
            0.0f,              // alpha_eraser=0 → destination-out
            1.0f, 0.0f,        // aspect_ratio, angle
            0.0f, 0.0f,        // lock_alpha, colorize
            0.0f, 0.0f,        // posterize, posterize_num
            1.0f               // paint
        );
    }
    mypaint_surface_end_atomic(surf, nullptr);
    if (anyDab) {
        // Reclaim any tile this segment fully cleared. libmypaint never
        // frees tiles, so without this an erased-to-nothing region keeps
        // its 32 KiB buffer (and its contribution to component bounds).
        // Scoped to the segment's pixel footprint so the scan stays cheap
        // at 60 Hz. See PERF-INVESTIGATION.md (monotonic tile growth).
        const float minX = std::min(localStart.x(), localEnd.x()) - localRadius;
        const float minY = std::min(localStart.y(), localEnd.y()) - localRadius;
        const float maxX = std::max(localStart.x(), localEnd.x()) + localRadius;
        const float maxY = std::max(localStart.y(), localEnd.y()) + localRadius;
        surface_->drop_fully_transparent_tiles_in_pixel_rect(
            static_cast<int>(std::floor(minX)), static_cast<int>(std::floor(minY)),
            static_cast<int>(std::ceil(maxX - minX)) + 1,
            static_cast<int>(std::ceil(maxY - minY)) + 1);
        mark_dirty();
    }
}

void MyPaintLayerCanvasComponent::begin_recorded_stroke(const Eigen::Vector3f& color, float baseRadius) {
    recordedSamples_.clear();
    recordedColor_ = color;
    recordedBaseRadius_ = baseRadius;
    strokeRecordingValid_ = true;
}

void MyPaintLayerCanvasComponent::record_stroke_sample(float x, float y, float pressure) {
    if (!strokeRecordingValid_) return;
    recordedSamples_.push_back({x, y, pressure});
}

void MyPaintLayerCanvasComponent::invalidate_recording() {
    strokeRecordingValid_ = false;
    recordedSamples_.clear();   // also free the storage
    recordedSamples_.shrink_to_fit();
}

SCollision::AABB<float> MyPaintLayerCanvasComponent::get_obj_coord_bounds() const {
    if (!boundsCacheValid_) {
        const auto px = surface_->allocated_tile_bounds_px();
        if (px.empty()) {
            boundsCache_ = SCollision::AABB<float>{};
        } else {
            boundsCache_.min = Vector2f(static_cast<float>(px.x), static_cast<float>(px.y));
            boundsCache_.max = Vector2f(static_cast<float>(px.x + px.w),
                                        static_cast<float>(px.y + px.h));
        }
        boundsCacheValid_ = true;
    }
    return boundsCache_;
}

#else  // !HVYM_HAS_LIBMYPAINT

MyPaintLayerCanvasComponent::MyPaintLayerCanvasComponent() {}
void MyPaintLayerCanvasComponent::save(cereal::PortableBinaryOutputArchive&) const {}
void MyPaintLayerCanvasComponent::load(cereal::PortableBinaryInputArchive&) {}
void MyPaintLayerCanvasComponent::save_file(cereal::PortableBinaryOutputArchive&) const {}
void MyPaintLayerCanvasComponent::load_file(cereal::PortableBinaryInputArchive&, VersionNumber) {}
std::unique_ptr<CanvasComponent> MyPaintLayerCanvasComponent::get_data_copy() const {
    return std::make_unique<MyPaintLayerCanvasComponent>();
}
void MyPaintLayerCanvasComponent::set_data_from(const CanvasComponent&) {}
uint64_t MyPaintLayerCanvasComponent::get_memory_size_bytes() const { return 0; }
void MyPaintLayerCanvasComponent::draw(SkCanvas*, const DrawData&, const std::shared_ptr<void>&) const {}
void MyPaintLayerCanvasComponent::initialize_draw_data(DrawingProgram&) {}
bool MyPaintLayerCanvasComponent::collides_within_coords(const SCollision::ColliderCollection<float>&) const { return false; }
SCollision::AABB<float> MyPaintLayerCanvasComponent::get_obj_coord_bounds() const { return {}; }
// No libmypaint in this build — erase has nothing to do (the layer can't
// have any pixels in the first place).
// (mark_dirty / surface() are gated by HVYM_HAS_LIBMYPAINT in the header.)

#endif
