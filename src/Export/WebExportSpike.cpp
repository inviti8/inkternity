#include "WebExportSpike.hpp"

#include "../World.hpp"
#include "../CanvasTheme.hpp"
#include "../ResourceManager.hpp"
#include "../DrawingProgram/DrawingProgram.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerManager.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerListItem.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayerFolder.hpp"
#include "../DrawingProgram/Layers/DrawingProgramLayer.hpp"
#include "../DrawingProgram/Layers/MotionPath.hpp"
#include "../CanvasComponents/CanvasComponentContainer.hpp"
#include "../CanvasComponents/CanvasComponentType.hpp"
#include "../CanvasComponents/BrushStrokeCanvasComponent.hpp"
#include "../CanvasComponents/BrushStrokeTessellation.hpp"
#include "../CanvasComponents/VectorGroupCanvasComponent.hpp"
#include "../CanvasComponents/MyPaintLayerCanvasComponent.hpp"
#include "../CanvasComponents/ImageCanvasComponent.hpp"
#include "../CanvasComponents/RectangleCanvasComponent.hpp"
#include "../CanvasComponents/EllipseCanvasComponent.hpp"
#include "../CanvasComponents/SkeletalCanvasComponent.hpp"
#include "../CanvasComponents/ParticleCanvasComponent.hpp"
#include "../Waypoints/WaypointGraph.hpp"
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/Edge.hpp"

#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkMatrix.h>
#include <include/core/SkPath.h>
#include <include/pathops/SkPathOps.h>
#include <include/core/SkPathUtils.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRect.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkStream.h>
#include <include/encode/SkPngEncoder.h>
#include <include/core/SkData.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkBitmap.h>
#include <nlohmann/json.hpp>
#include <earcut.hpp>
#include <miniz.h>
#include <chrono>
#include <array>
#include <map>

#include <cmath>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace WebExportSpike {
namespace {

using json = nlohmann::json;
constexpr int TILE = 512;

// Coordinates (WEB_EXPORT.md decision 4). The app's world is an exact integer
// lattice (WorldScalar = big integer / 2^32) with no size limit, so one double
// origin cannot hold a deep canvas. Every position is therefore written relative
// to an ANCHOR: a point (nx, ny) * 2^e lattice units with a unit of 2^e lattice
// units. Anchors are exact (written as integers), made automatically wherever an
// element does not fit an existing one, and an element's numbers stay small:
// its unit within 2^ANCHOR_SCALE_BITS of the anchor's, its origin within
// 2^ANCHOR_REACH_BITS anchor units.
using BigInt = boost::multiprecision::cpp_int;
constexpr int ANCHOR_SCALE_BITS = 10;
constexpr int ANCHOR_REACH_BITS = 22;

struct Anchor {
    BigInt nx, ny;      // origin = (nx, ny) << e, in lattice units
    int e = 0;          // unit = 2^e lattice units
};

// The frame numbers are written in: one anchor.
struct Ref {
    WorldVec pos;       // anchor origin
    int e = 0;
    int a = -1;         // anchor index
};

// v / 2^e as a double, for any size of v and e.
double scaled(const WorldScalar& v, int e) {
    BigInt u = v.get_underlying_val();
    if (e > 64) { u >>= (e - 64); e = 64; }
    return std::ldexp(u.convert_to<double>(), -e);
}

// log2 of a positive lattice value (-1 for zero or negative).
int lattice_log2(const WorldScalar& v) {
    const BigInt& u = v.get_underlying_val();
    return u > 0 ? static_cast<int>(boost::multiprecision::msb(u)) : -1;
}

struct Stats {
    uint64_t rasterFiles = 0, rasterBytes = 0, rasterLevel0Bytes = 0, rasterPixelsL0 = 0;
    uint64_t meshFiles = 0, meshBytes = 0, meshTris = 0, sourcePoints = 0;
    uint64_t imageBytes = 0, skinBytes = 0;
    uint64_t rigs = 0, effects = 0, runtimeBytes = 0;
    // Per-layer raster merge (WEB_EXPORT.md M1).
    uint64_t rasterPieces = 0, rasterOutputs = 0, mergedRuns = 0, mergedPieces = 0, resampledPieces = 0;
    uint64_t mergeSplitsScale = 0, mergeSplitsRotation = 0, mergeSplitsMemory = 0;
    // Layer masks (WEB_EXPORT.md decision 8).
    uint64_t maskedLayers = 0, maskedPieces = 0, maskNotAppliedElements = 0, masksIgnoredAnimated = 0;
    uint64_t bakedLayers = 0, bakedElements = 0, bakeRefused = 0, blendIgnored = 0;
    uint64_t shapes = 0, shapeOutlines = 0;
    uint64_t audioClips = 0, textBoxes = 0;
    std::vector<std::string> notes;     // what the artist should be told
    uint64_t skipped = 0;
};

json xf_to_json(const CoordSpaceHelper& c, const Ref& ref) {
    const WorldVec d = c.pos - ref.pos;
    return json{
        {"a", ref.a},
        {"x", scaled(d.x(), ref.e)},
        {"y", scaled(d.y(), ref.e)},
        {"s", scaled(c.inverseScale, ref.e)},
        {"r", c.rotation}};
}

bool fits_anchor(const Anchor& an, const Ref& ref, const CoordSpaceHelper& c) {
    const int le = lattice_log2(c.inverseScale);
    if (le < 0 || std::abs(le - an.e) > ANCHOR_SCALE_BITS) return false;
    const WorldVec d = c.pos - ref.pos;
    const double lim = std::ldexp(1.0, ANCHOR_REACH_BITS);
    return std::abs(scaled(d.x(), ref.e)) < lim && std::abs(scaled(d.y(), ref.e)) < lim;
}

bool write_bytes(const std::filesystem::path& p, const void* data, size_t n) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(static_cast<const char*>(data), static_cast<std::streamsize>(n));
    return static_cast<bool>(f);
}

bool region_is_empty(const SkPixmap& pm, int x0, int y0, int w, int h) {
    for (int y = y0; y < y0 + h; ++y) {
        const uint32_t* row = pm.addr32(x0, y);
        for (int x = 0; x < w; ++x)
            if (row[x] & 0xFF000000u) return false;   // RGBA8888: alpha is the high byte (little-endian)
    }
    return true;
}

// Cut one pyramid level into TILE-sized PNGs, skipping fully transparent tiles.
json write_level_tiles(const SkBitmap& bmp, const std::filesystem::path& dir,
                       const std::string& prefix, int level, Stats& st) {
    json tiles = json::array();
    SkPixmap pm;
    if (!bmp.peekPixels(&pm)) return tiles;
    for (int ty = 0; ty * TILE < bmp.height(); ++ty) {
        for (int tx = 0; tx * TILE < bmp.width(); ++tx) {
            const int x0 = tx * TILE, y0 = ty * TILE;
            const int w = std::min(TILE, bmp.width() - x0), h = std::min(TILE, bmp.height() - y0);
            if (region_is_empty(pm, x0, y0, w, h)) continue;
            SkPixmap sub;
            if (!pm.extractSubset(&sub, SkIRect::MakeXYWH(x0, y0, w, h))) continue;
            SkDynamicMemoryWStream ws;
            SkPngEncoder::Options opt;
            opt.fZLibLevel = 6;
            if (!SkPngEncoder::Encode(&ws, sub, opt)) continue;
            const auto data = ws.detachAsData();
            const std::string name = prefix + "_L" + std::to_string(level) + "_" +
                                     std::to_string(tx) + "_" + std::to_string(ty) + ".png";
            if (!write_bytes(dir / name, data->data(), data->size())) continue;
            st.rasterFiles++;
            st.rasterBytes += data->size();
            if (level == 0) st.rasterLevel0Bytes += data->size();
            tiles.push_back(json{{"f", name}, {"x", x0}, {"y", y0}, {"w", w}, {"h", h}});
        }
    }
    return tiles;
}

#ifdef HVYM_HAS_LIBMYPAINT
// One painted piece (a MYPAINTLAYER element) composited to a premultiplied bitmap.
struct RasterPiece {
    SkBitmap bmp;
    int bx = 0, by = 0;              // bitmap origin in the piece's own pixel space
    double x = 0, y = 0, s = 1, r = 0;   // the piece's space in its run's anchor (see xf_to_json)
};

bool composite_piece(MyPaintLayerCanvasComponent& mp, RasterPiece& out) {
    const auto b = mp.surface().allocated_tile_bounds_px();
    if (b.empty()) return false;
    // Premultiplied so the box-filter downsample below doesn't bleed colour out
    // of transparent texels; the PNG encoder writes it back unpremultiplied.
    SkBitmap unpremul;
    if (!unpremul.tryAllocPixels(SkImageInfo::Make(b.w, b.h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType)))
        return false;
    unpremul.eraseARGB(0, 0, 0, 0);
    mp.surface().composite_to_bitmap(unpremul, b.x, b.y);
    if (!out.bmp.tryAllocPixels(SkImageInfo::Make(b.w, b.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType)))
        return false;
    if (!unpremul.readPixels(out.bmp.pixmap())) return false;
    out.bx = b.x; out.by = b.y;
    return true;
}

// A single piece: its own tile pyramid, pixels untouched at level 0.
json export_single_piece(RasterPiece& piece, const std::filesystem::path& dir,
                         const std::string& prefix, Stats& st) {
    json j;
    SkBitmap bmp = std::move(piece.bmp);
    struct { int x, y, w, h; } b{piece.bx, piece.by, bmp.width(), bmp.height()};

    st.rasterPixelsL0 += static_cast<uint64_t>(b.w) * static_cast<uint64_t>(b.h);
    j["ox"] = b.x; j["oy"] = b.y; j["w"] = b.w; j["h"] = b.h;
    json levels = json::array();
    int level = 0;
    for (;;) {
        levels.push_back(json{{"w", bmp.width()}, {"h", bmp.height()},
                              {"tiles", write_level_tiles(bmp, dir, prefix, level, st)}});
        if (std::max(bmp.width(), bmp.height()) <= TILE) break;
        const int nw = std::max(1, (bmp.width() + 1) / 2), nh = std::max(1, (bmp.height() + 1) / 2);
        SkBitmap next;
        if (!next.tryAllocPixels(SkImageInfo::Make(nw, nh, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) break;
        if (!bmp.pixmap().scalePixels(next.pixmap(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear))) break;
        bmp = std::move(next);
        ++level;
    }
    j["levels"] = std::move(levels);
    j["t"] = "raster";
    j["xf"] = json{{"x", piece.x}, {"y", piece.y}, {"s", piece.s}, {"r", piece.r}};
    st.rasterOutputs++;
    return j;
}

// Writes a tile pyramid for a W x H pixel area. `renderLevel0` fills one level-0
// tile (allocating it) and returns false when there is nothing there. Every coarser
// level is made by halving the level below it (four tiles into one), so the cost
// of drawing the content is paid once and not again at every zoom level. Fully
// empty tiles are skipped. Level sizes are exact (fractional) so each level is
// exactly half the one below.
json build_pyramid(int W, int H, const std::filesystem::path& dir, const std::string& prefix, Stats& st,
                   const std::function<bool(SkBitmap& tile, int x0, int y0, int w, int h)>& renderLevel0) {
    const SkSamplingOptions sampling(SkFilterMode::kLinear);
    std::map<std::pair<int, int>, SkBitmap> below, here;   // non-empty tiles by (column, row)
    json levels = json::array();
    for (int level = 0;; ++level) {
        const double scale = 1.0 / static_cast<double>(1 << level);
        const double lw = W * scale, lh = H * scale;
        const int iw = static_cast<int>(std::ceil(lw)), ih = static_cast<int>(std::ceil(lh));
        json tiles = json::array();
        here.clear();
        for (int y0 = 0; y0 < ih; y0 += TILE) {
            for (int x0 = 0; x0 < iw; x0 += TILE) {
                const int w = std::min(TILE, iw - x0), h = std::min(TILE, ih - y0);
                const int tx = x0 / TILE, ty = y0 / TILE;
                SkBitmap tile;
                if (level == 0) {
                    if (!renderLevel0(tile, x0, y0, w, h)) continue;
                } else {
                    const SkBitmap* kids[4] = {nullptr, nullptr, nullptr, nullptr};
                    bool any = false;
                    for (int i = 0; i < 4; ++i) {
                        auto it = below.find({tx * 2 + (i & 1), ty * 2 + (i >> 1)});
                        if (it != below.end()) { kids[i] = &it->second; any = true; }
                    }
                    if (!any) continue;
                    if (!tile.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) continue;
                    tile.eraseARGB(0, 0, 0, 0);
                    SkCanvas canvas(tile);
                    for (int i = 0; i < 4; ++i) {
                        if (!kids[i]) continue;
                        const SkRect dst = SkRect::MakeXYWH((i & 1) * (TILE / 2.0f), (i >> 1) * (TILE / 2.0f),
                                                            kids[i]->width() / 2.0f, kids[i]->height() / 2.0f);
                        canvas.drawImageRect(kids[i]->asImage(), dst, sampling);
                    }
                }
                SkPixmap pm;
                if (!tile.peekPixels(&pm) || region_is_empty(pm, 0, 0, w, h)) continue;
                SkDynamicMemoryWStream ws;
                SkPngEncoder::Options opt;
                opt.fZLibLevel = 6;
                if (!SkPngEncoder::Encode(&ws, pm, opt)) continue;
                const auto data = ws.detachAsData();
                const std::string name = prefix + "_L" + std::to_string(level) + "_" +
                                         std::to_string(tx) + "_" + std::to_string(ty) + ".png";
                if (!write_bytes(dir / name, data->data(), data->size())) continue;
                st.rasterFiles++;
                st.rasterBytes += data->size();
                if (level == 0) st.rasterLevel0Bytes += data->size();
                tiles.push_back(json{{"f", name}, {"x", x0}, {"y", y0}, {"w", w}, {"h", h}});
                tile.setImmutable();
                here.emplace(std::make_pair(tx, ty), std::move(tile));
            }
        }
        levels.push_back(json{{"w", lw}, {"h", lh}, {"tiles", std::move(tiles)}});
        if (std::max(iw, ih) <= TILE) break;
        below.swap(here);
    }
    return levels;
}

// Several pieces of one layer, adjacent in stacking order, drawn into ONE tile
// pyramid. The pyramid lives in the space of the finest piece, so that piece keeps
// its pixels and coarser ones are scaled up (by at most MERGE_MAX_RATIO). Every
// level is rendered straight from the pieces, tile by tile, so nothing the size of
// the whole layer is ever held in memory. Fully empty tiles are skipped.
// A layer's mask shapes, each in its own element space.
struct MaskShape {
    SkPath path;
    double x = 0, y = 0, s = 1, r = 0;   // in the same anchor as the run it clips
    bool inverted = false;
};

constexpr double MERGE_MAX_RATIO = 2.0;          // coarsest : finest pixel size within one merge
constexpr double MERGE_MAX_PIXELS = 300e6;       // source pixels held at once (about 1.2 GB)

json export_merged_run(std::vector<RasterPiece>& run, const std::filesystem::path& dir,
                       const std::string& prefix, Stats& st, const std::vector<MaskShape>& masks) {
    json j;
    size_t bi = 0;
    for (size_t i = 1; i < run.size(); ++i) if (run[i].s < run[bi].s) bi = i;
    const double bx = run[bi].x, by = run[bi].y, bs = run[bi].s, br = run[bi].r;
    const double cb = std::cos(-br), sb = std::sin(-br);

    struct Placed { sk_sp<SkImage> img; SkMatrix m; SkRect dst; };
    std::vector<Placed> placed;
    SkRect all = SkRect::MakeEmpty();
    for (auto& p : run) {
        const double k = p.s / bs, dr = p.r - br;
        const double dx = (p.x - bx) / bs, dy = (p.y - by) / bs;
        const double tx = cb * dx - sb * dy, ty = sb * dx + cb * dy;
        // piece bitmap pixel -> merged space: R(dr) * (pixel + origin) * k + t
        SkMatrix m = SkMatrix::Translate(static_cast<float>(tx), static_cast<float>(ty));
        m.preRotate(static_cast<float>(dr * 180.0 / 3.14159265358979323846));
        m.preScale(static_cast<float>(k), static_cast<float>(k));
        m.preTranslate(static_cast<float>(p.bx), static_cast<float>(p.by));
        const bool exact = std::abs(k - 1.0) < 1e-6 && std::abs(dr) < 1e-9 &&
                           std::abs(tx - std::round(tx)) < 1e-3 && std::abs(ty - std::round(ty)) < 1e-3;
        if (!exact) st.resampledPieces++;
        st.rasterPixelsL0 += static_cast<uint64_t>(p.bmp.width()) * static_cast<uint64_t>(p.bmp.height());
        p.bmp.setImmutable();
        sk_sp<SkImage> img = p.bmp.asImage();
        if (!img) continue;
        const SkRect dst = m.mapRect(SkRect::MakeWH(static_cast<float>(p.bmp.width()), static_cast<float>(p.bmp.height())));
        all.join(dst);
        placed.push_back(Placed{std::move(img), m, dst});
    }
    if (placed.empty() || all.isEmpty()) return j;

    // The layer's mask, moved into merged space. Same rule as the app
    // (DrawingProgramCache::apply_layer_mask_clip): keep the union of the normal
    // shapes, then cut each inverted shape out.
    SkPath keep;
    bool haveKeep = false;
    std::vector<SkPath> holes;
    for (const MaskShape& ms : masks) {
        const double k = ms.s / bs, dr = ms.r - br;
        const double dx = (ms.x - bx) / bs, dy = (ms.y - by) / bs;
        SkMatrix m = SkMatrix::Translate(static_cast<float>(cb * dx - sb * dy), static_cast<float>(sb * dx + cb * dy));
        m.preRotate(static_cast<float>(dr * 180.0 / 3.14159265358979323846));
        m.preScale(static_cast<float>(k), static_cast<float>(k));
        SkPath moved = ms.path.makeTransform(m);
        if (ms.inverted) holes.push_back(std::move(moved));
        else if (!haveKeep) { keep = std::move(moved); haveKeep = true; }
        else Op(keep, moved, kUnion_SkPathOp, &keep);
    }

    const int X0 = static_cast<int>(std::floor(all.fLeft)), Y0 = static_cast<int>(std::floor(all.fTop));
    const int W = static_cast<int>(std::ceil(all.fRight)) - X0, H = static_cast<int>(std::ceil(all.fBottom)) - Y0;
    j["ox"] = X0; j["oy"] = Y0; j["w"] = W; j["h"] = H;

    const SkSamplingOptions sampling(SkFilterMode::kLinear);
    json levels = build_pyramid(W, H, dir, prefix, st, [&](SkBitmap& tile, int x0, int y0, int w, int h) {
        // This tile's footprint in merged space.
        const SkRect foot = SkRect::MakeXYWH(static_cast<float>(X0 + x0), static_cast<float>(Y0 + y0),
                                             static_cast<float>(w), static_cast<float>(h));
        bool any = false;
        for (auto& pl : placed) if (SkRect::Intersects(pl.dst, foot)) { any = true; break; }
        if (!any) return false;
        if (!tile.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) return false;
        tile.eraseARGB(0, 0, 0, 0);
        SkCanvas canvas(tile);
        canvas.translate(-foot.fLeft, -foot.fTop);
        if (haveKeep) canvas.clipPath(keep, SkClipOp::kIntersect, true);
        for (const SkPath& hole : holes) canvas.clipPath(hole, SkClipOp::kDifference, true);
        for (auto& pl : placed) {
            if (!SkRect::Intersects(pl.dst, foot)) continue;
            canvas.save();
            canvas.concat(pl.m);
            canvas.drawImage(pl.img, 0, 0, sampling);
            canvas.restore();
        }
        return true;
    });
    j["levels"] = std::move(levels);
    j["t"] = "raster";
    j["merged"] = run.size();
    j["xf"] = json{{"x", bx}, {"y", by}, {"s", bs}, {"r", br}};
    st.rasterOutputs++;
    st.mergedRuns++;
    st.mergedPieces += run.size();
    return j;
}
#endif

struct MeshWriter {
    std::vector<float> verts;   // xy per vertex, 3 vertices per triangle
    json batches = json::array();
    void add_batch(const std::vector<float>& tri, const Vector4f& color) {
        if (tri.empty()) return;
        batches.push_back(json{{"first", verts.size() / 2}, {"count", tri.size() / 2},
                               {"rgba", {color.x(), color.y(), color.z(), color.w()}}});
        verts.insert(verts.end(), tri.begin(), tri.end());
    }
};

// Same tessellation the app draws (smooth_points + create_triangles, LOD 0).
void tessellate(const std::vector<BrushStrokeCanvasComponentPoint>& pts, bool roundCaps,
                const std::function<Vector2f(Vector2f)>& xf, std::vector<float>& out) {
    if (pts.empty()) return;
    const auto smoothed = BrushTess::smooth_points(pts, 0, pts.size() - 1, BrushTess::DEFAULT_SMOOTHNESS);
    BrushTess::create_triangles([&](Vector2f a, Vector2f b, Vector2f c) {
        for (const Vector2f& p : {xf(a), xf(b), xf(c)}) { out.push_back(p.x()); out.push_back(p.y()); }
        return false;
    }, pts, roundCaps, smoothed, 0, nullptr);
}

// Vector strokes as points (M3): the player builds the triangles with the app's
// own tessellation code, compiled to WebAssembly (tools/web-runtime-spike/tess.cpp).
// File: u32 stroke count; 6 floats per stroke (point count, round caps, then the
// stroke's placement in its element: tx, ty, scale, rotation); then x, y, width
// per point, strokes one after another. Batches name stroke ranges.
bool g_vectorsAsTriangles = false;

struct StrokeWriter {
    std::vector<float> meta, points;
    uint32_t strokes = 0;
    json batches = json::array();
    void add_stroke(const std::vector<BrushStrokeCanvasComponentPoint>& pts, bool roundCaps,
                    float tx, float ty, float sc, float rot) {
        meta.insert(meta.end(), {static_cast<float>(pts.size()), roundCaps ? 1.0f : 0.0f, tx, ty, sc, rot});
        for (const auto& p : pts) { points.push_back(p.pos.x()); points.push_back(p.pos.y()); points.push_back(p.width); }
        ++strokes;
    }
    void add_batch(uint32_t first, uint32_t count, const Vector4f& color) {
        if (!count) return;
        batches.push_back(json{{"s0", first}, {"sn", count}, {"rgba", {color.x(), color.y(), color.z(), color.w()}}});
    }
};

// `tri` is the same strokes tessellated here: used for the bounds and the counts.
json finish_strokes(StrokeWriter& sw, const std::vector<float>& tri, const std::filesystem::path& dir,
                    const std::string& name, Stats& st) {
    json j;
    if (tri.empty() || !sw.strokes) return j;
    std::vector<char> buf(sizeof(uint32_t) + (sw.meta.size() + sw.points.size()) * sizeof(float));
    std::memcpy(buf.data(), &sw.strokes, sizeof(uint32_t));
    std::memcpy(buf.data() + sizeof(uint32_t), sw.meta.data(), sw.meta.size() * sizeof(float));
    std::memcpy(buf.data() + sizeof(uint32_t) + sw.meta.size() * sizeof(float), sw.points.data(), sw.points.size() * sizeof(float));
    write_bytes(dir / name, buf.data(), buf.size());
    st.meshFiles++;
    st.meshBytes += buf.size();
    st.meshTris += tri.size() / 6;
    float bb[4] = {tri[0], tri[1], tri[0], tri[1]};
    for (size_t i = 0; i + 1 < tri.size(); i += 2) {
        bb[0] = std::min(bb[0], tri[i]);     bb[1] = std::min(bb[1], tri[i + 1]);
        bb[2] = std::max(bb[2], tri[i]);     bb[3] = std::max(bb[3], tri[i + 1]);
    }
    j["bb"] = {bb[0], bb[1], bb[2], bb[3]};
    j["f"] = name;
    j["points"] = true;
    j["tris"] = tri.size() / 6;
    j["batches"] = std::move(sw.batches);
    return j;
}

json finish_mesh(MeshWriter& mw, const std::filesystem::path& dir, const std::string& name, Stats& st) {
    json j;
    if (mw.verts.empty()) return j;
    write_bytes(dir / name, mw.verts.data(), mw.verts.size() * sizeof(float));
    st.meshFiles++;
    st.meshBytes += mw.verts.size() * sizeof(float);
    st.meshTris += mw.verts.size() / 6;
    float bb[4] = {mw.verts[0], mw.verts[1], mw.verts[0], mw.verts[1]};
    for (size_t i = 0; i + 1 < mw.verts.size(); i += 2) {
        bb[0] = std::min(bb[0], mw.verts[i]);     bb[1] = std::min(bb[1], mw.verts[i + 1]);
        bb[2] = std::max(bb[2], mw.verts[i]);     bb[3] = std::max(bb[3], mw.verts[i + 1]);
    }
    j["bb"] = {bb[0], bb[1], bb[2], bb[3]};
    j["f"] = name;
    j["batches"] = std::move(mw.batches);
    return j;
}

// Every contour of a path as a polygon: lines as they are, curves cut into short segments.
std::vector<std::vector<Vector2f>> flatten_contours(const SkPath& path) {
    constexpr int STEPS = 32;
    std::vector<std::vector<Vector2f>> all;
    std::vector<Vector2f> out;
    auto finish = [&]() {
        if (out.size() > 1 && (out.front() - out.back()).norm() < 1e-6f) out.pop_back();
        if (out.size() >= 3) all.push_back(out);
        out.clear();
    };
    SkPath::Iter it(path, false);
    SkPoint p[4];
    for (;;) {
        const SkPath::Verb v = it.next(p);
        if (v == SkPath::kDone_Verb) break;
        if (v == SkPath::kMove_Verb) {
            finish();
            out.push_back({p[0].fX, p[0].fY});
        } else if (v == SkPath::kLine_Verb) {
            out.push_back({p[1].fX, p[1].fY});
        } else if (v == SkPath::kQuad_Verb || v == SkPath::kConic_Verb) {
            const float w = v == SkPath::kConic_Verb ? it.conicWeight() : 1.0f;
            for (int i = 1; i <= STEPS; ++i) {
                const float t = static_cast<float>(i) / STEPS, u = 1.0f - t;
                const float a = u * u, b = 2.0f * u * t * w, c = t * t, d = a + b + c;
                out.push_back({(a * p[0].fX + b * p[1].fX + c * p[2].fX) / d, (a * p[0].fY + b * p[1].fY + c * p[2].fY) / d});
            }
        } else if (v == SkPath::kCubic_Verb) {
            for (int i = 1; i <= STEPS; ++i) {
                const float t = static_cast<float>(i) / STEPS, u = 1.0f - t;
                const float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
                out.push_back({a * p[0].fX + b * p[1].fX + c * p[2].fX + d * p[3].fX,
                               a * p[0].fY + b * p[1].fY + c * p[2].fY + d * p[3].fY});
            }
        }
    }
    finish();
    return all;
}

bool point_in_polygon(const Vector2f& q, const std::vector<Vector2f>& poly) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vector2f& a = poly[i]; const Vector2f& b = poly[j];
        if ((a.y() > q.y()) != (b.y() > q.y()) &&
            q.x() < (b.x() - a.x()) * (q.y() - a.y()) / (b.y() - a.y()) + a.x()) in = !in;
    }
    return in;
}

// Any filled path as triangles (x, y per vertex). Skia first rewrites the path as
// contours that do not cross (so winding rules and self-intersection are gone);
// a contour inside an odd number of others is a hole of the one around it.
void triangulate_path(const SkPath& path, std::vector<float>& tri) {
    SkPath simple;
    if (!Simplify(path, &simple)) simple = path;
    const auto rings = flatten_contours(simple);
    // Is ring a inside ring b? Rings may touch at a point, so go by most of a's corners.
    auto inside = [&](size_t a, size_t b) {
        size_t in = 0;
        for (const Vector2f& v : rings[a]) in += point_in_polygon(v, rings[b]);
        return in * 2 > rings[a].size();
    };
    std::vector<int> depth(rings.size(), 0);
    for (size_t i = 0; i < rings.size(); ++i)
        for (size_t j = 0; j < rings.size(); ++j)
            if (i != j && inside(i, j)) depth[i]++;
    using Pt = std::array<float, 2>;
    for (size_t i = 0; i < rings.size(); ++i) {
        if (depth[i] % 2) continue;                       // a hole: handled with its outer ring
        std::vector<std::vector<Pt>> poly(1);
        std::vector<Pt> flat;
        for (const Vector2f& v : rings[i]) { poly[0].push_back({v.x(), v.y()}); flat.push_back({v.x(), v.y()}); }
        for (size_t j = 0; j < rings.size(); ++j) {
            if (depth[j] != depth[i] + 1 || !inside(j, i)) continue;
            poly.emplace_back();
            for (const Vector2f& v : rings[j]) { poly.back().push_back({v.x(), v.y()}); flat.push_back({v.x(), v.y()}); }
        }
        for (uint32_t ix : mapbox::earcut<uint32_t>(poly)) { tri.push_back(flat[ix][0]); tri.push_back(flat[ix][1]); }
    }
}

// The area a shape's outline covers, as the app strokes it (round caps, Skia's
// default mitre joins), turned into a fill path.
SkPath outline_as_fill(const SkPath& path, float strokeWidth) {
    SkPaint p;
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeWidth(strokeWidth);
    SkPath out;
    skpathutils::FillPathWithPaint(path, p, &out);
    return out;
}

struct Ctx {
    World& world;
    std::vector<Anchor> anchors;
    std::filesystem::path outDir;
    Stats st;
    int nextId = 0;
    std::unordered_map<NetworkingObjects::NetObjID, std::string> imageFiles;
    std::unordered_map<NetworkingObjects::NetObjID, std::string> runtimeFiles;
    bool mergeRasters = true;
    std::string forceBakeLayer;      // test aid: bake this layer as if it were masked
    std::vector<CoordSpaceHelper> waypointCams;
    std::vector<Vector2f> waypointWindows;

    Ref ref_of(int a) const {
        const Anchor& an = anchors[static_cast<size_t>(a)];
        return Ref{WorldVec{WorldScalar(BigInt(an.nx << an.e), true), WorldScalar(BigInt(an.ny << an.e), true)}, an.e, a};
    }
    // The anchor these coordinates are written in: the existing one closest in
    // scale that they fit, else a new one at their own position and scale.
    Ref anchor_for(const CoordSpaceHelper& c) {
        const int le = std::max(0, lattice_log2(c.inverseScale));
        int best = -1, bestDiff = 0;
        for (size_t i = 0; i < anchors.size(); ++i) {
            const int diff = std::abs(le - anchors[i].e);
            if (best >= 0 && diff >= bestDiff) continue;
            if (fits_anchor(anchors[i], ref_of(static_cast<int>(i)), c)) { best = static_cast<int>(i); bestDiff = diff; }
        }
        if (best >= 0) return ref_of(best);
        Anchor an;
        an.e = le;
        an.nx = c.pos.x().get_underlying_val() >> le;
        an.ny = c.pos.y().get_underlying_val() >> le;
        anchors.push_back(std::move(an));
        return ref_of(static_cast<int>(anchors.size()) - 1);
    }
    json xf(const CoordSpaceHelper& c) { return xf_to_json(c, anchor_for(c)); }
};

// Copies an embedded resource (rig JSON, rig atlas, particle library) to
// <out>/fx/ unchanged and returns its file name; "" if the resource is missing.
// Each resource is written once however many elements use it.
std::string export_runtime_resource(Ctx& cx, const NetworkingObjects::NetObjID& id, const char* ext) {
    auto it = cx.runtimeFiles.find(id);
    if (it != cx.runtimeFiles.end()) return it->second;
    auto resMap = cx.world.rMan.copy_resource_set_to_map({id});
    auto rit = resMap.find(id);
    if (rit == resMap.end() || !rit->second.data) return {};
    const std::string& bytes = *rit->second.data;
    const std::string name = "res" + std::to_string(cx.runtimeFiles.size()) + ext;
    write_bytes(cx.outDir / "fx" / name, bytes.data(), bytes.size());
    cx.st.runtimeBytes += bytes.size();
    cx.runtimeFiles.emplace(id, name);
    return name;
}

// Filled rectangle / polygon / ellipse as flat-colour triangles. Outlines and
// non-convex polygons are not drawn yet (counted for the export summary).
template <class Shape>
json export_shape(Ctx& cx, const Shape& sh, const std::string& id) {
    json j;
    const int mode = static_cast<int>(sh.d.fillStrokeMode);     // 0 fill, 1 outline, 2 both
    const SkPath& path = sh.get_shape_path();
    MeshWriter mw;
    if (mode == 0 || mode == 2) {
        std::vector<float> tri;
        triangulate_path(path, tri);
        mw.add_batch(tri, sh.d.fillColor);
    }
    if ((mode == 1 || mode == 2) && sh.d.strokeWidth > 0.0f) {   // drawn after the fill, as in the app
        std::vector<float> tri;
        triangulate_path(outline_as_fill(path, sh.d.strokeWidth), tri);
        mw.add_batch(tri, sh.d.strokeColor);
        cx.st.shapeOutlines++;
    }
    j = finish_mesh(mw, cx.outDir / "mesh", id + ".bin", cx.st);
    if (j.is_null()) return j;
    j["t"] = "mesh";
    cx.st.shapes++;
    return j;
}

// Self-check for the shape code (command-line "shape-test"): triangulates a few
// awkward shapes, fills and outlines, and compares the triangles' coverage with
// Skia drawing the same path. Reports the share of pixels that differ.
void shape_self_test(const std::function<void(const std::string&)>& log) {
    struct Case { const char* name; SkPath path; };
    std::vector<Case> cases;
    { SkPathBuilder p; for (int i = 0; i < 10; ++i) { const float r = i % 2 ? 60.f : 150.f, a = 0.628318f * i;
          const SkPoint q{200 + r * std::sin(a), 200 - r * std::cos(a)}; if (i) p.lineTo(q); else p.moveTo(q); } p.close();
      cases.push_back({"star", p.detach()}); }
    { SkPathBuilder p; p.moveTo(60, 60); p.lineTo(340, 60); p.lineTo(340, 150); p.lineTo(160, 150); p.lineTo(160, 340); p.lineTo(60, 340); p.close();
      cases.push_back({"L shape", p.detach()}); }
    { SkPathBuilder p; p.moveTo(80, 200); p.cubicTo(80, 20, 320, 20, 320, 200); p.cubicTo(320, 300, 240, 260, 200, 200); p.cubicTo(160, 140, 80, 380, 80, 200); p.close();
      cases.push_back({"curved blob", p.detach()}); }
    { SkPathBuilder p; p.addOval(SkRect::MakeLTRB(70, 110, 330, 290)); cases.push_back({"ellipse", p.detach()}); }
    { SkPathBuilder p; p.moveTo(80, 80); p.lineTo(320, 320); p.lineTo(320, 80); p.lineTo(80, 320); p.close();
      cases.push_back({"bow tie (self-crossing)", p.detach()}); }
    auto coverage = [](const SkPath& fill, const std::vector<float>* tri) {
        SkBitmap bm;
        bm.allocPixels(SkImageInfo::Make(400, 400, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
        bm.eraseARGB(0, 0, 0, 0);
        SkCanvas c(bm);
        SkPaint p; p.setAntiAlias(false); p.setColor(SK_ColorWHITE);
        if (tri) {
            SkPathBuilder t;
            for (size_t i = 0; i + 5 < tri->size(); i += 6) {
                t.moveTo((*tri)[i], (*tri)[i + 1]); t.lineTo((*tri)[i + 2], (*tri)[i + 3]); t.lineTo((*tri)[i + 4], (*tri)[i + 5]); t.close();
                c.drawPath(t.detach(), p);
            }
        } else c.drawPath(fill, p);
        return bm;
    };
    for (const Case& cs : cases) {
        for (int outline = 0; outline < 2; ++outline) {
            const SkPath target = outline ? outline_as_fill(cs.path, 18.0f) : cs.path;
            std::vector<float> tri;
            triangulate_path(target, tri);
            const SkBitmap a = coverage(target, nullptr), b = coverage(target, &tri);
            int diff = 0, filled = 0;
            for (int y = 0; y < 400; ++y) for (int x = 0; x < 400; ++x) {
                const bool pa = *a.getAddr32(x, y) != 0, pb = *b.getAddr32(x, y) != 0;
                diff += pa != pb; filled += pa;
            }
            log(std::string("shape-test ") + cs.name + (outline ? " outline" : " fill") + ": " + std::to_string(tri.size() / 6) +
                " triangles, " + std::to_string(filled) + " px filled, " + std::to_string(diff) + " px differ");
        }
    }
}

json export_component(Ctx& cx, CanvasComponentContainer& cont) {
    auto& comp = cont.get_comp();
    if (comp.is_mask()) return json{};   // a mask shapes its layer; it is not content
    const auto type = comp.get_type();
    json j;
    const std::string id = "c" + std::to_string(cx.nextId++);
    switch (type) {
        case CanvasComponentType::BRUSHSTROKE: {
            auto& b = static_cast<BrushStrokeCanvasComponent&>(comp);
            cx.st.sourcePoints += b.d.points->size();
            MeshWriter mw;
            std::vector<float> tri;
            tessellate(*b.d.points, b.d.hasRoundCaps, [](Vector2f p) { return p; }, tri);
            if (!g_vectorsAsTriangles) {
                StrokeWriter sw;
                sw.add_stroke(*b.d.points, b.d.hasRoundCaps, 0.f, 0.f, 1.f, 0.f);
                sw.add_batch(0, 1, b.d.color);
                j = finish_strokes(sw, tri, cx.outDir / "mesh", id + ".pts", cx.st);
                if (j.is_null()) return j;
                j["t"] = "mesh";
                break;
            }
            mw.add_batch(tri, b.d.color);
            j = finish_mesh(mw, cx.outDir / "mesh", id + ".bin", cx.st);
            if (j.is_null()) return j;
            j["t"] = "mesh";
            break;
        }
        case CanvasComponentType::VECTORGROUP: {
            auto& g = static_cast<VectorGroupCanvasComponent&>(comp);
            MeshWriter mw;
            std::vector<float> run;
            bool haveRun = false;
            Vector4f runColor{0, 0, 0, 0};
            StrokeWriter sw;
            std::vector<float> allTri;
            uint32_t runFirst = 0;
            auto flush = [&]() {
                if (haveRun) {
                    mw.add_batch(run, runColor);
                    sw.add_batch(runFirst, sw.strokes - runFirst, runColor);
                    allTri.insert(allTri.end(), run.begin(), run.end());
                }
                run.clear(); haveRun = false;
            };
            for (const auto& s : g.d.subStrokes) {
                if (s.points->empty()) continue;
                cx.st.sourcePoints += s.points->size();
                const float tx = static_cast<float>(s.coords.pos.x()), ty = static_cast<float>(s.coords.pos.y());
                const float sc = static_cast<float>(s.coords.inverseScale);
                const float cs = static_cast<float>(std::cos(s.coords.rotation)), sn = static_cast<float>(std::sin(s.coords.rotation));
                std::vector<float> tri;
                tessellate(*s.points, s.hasRoundCaps, [&](Vector2f p) {
                    const Vector2f sp = sc * p;
                    return Vector2f{tx + cs * sp.x() - sn * sp.y(), ty + sn * sp.x() + cs * sp.y()};
                }, tri);
                if (tri.empty()) continue;
                const bool translucent = s.color.w() < 1.0f;
                const bool same = haveRun && runColor.x() == s.color.x() && runColor.y() == s.color.y() &&
                                  runColor.z() == s.color.z() && runColor.w() == s.color.w();
                if (translucent || !same) flush();
                if (!haveRun) { runColor = s.color; haveRun = true; runFirst = sw.strokes; }
                sw.add_stroke(*s.points, s.hasRoundCaps, tx, ty, sc, static_cast<float>(s.coords.rotation));
                run.insert(run.end(), tri.begin(), tri.end());
                if (translucent) flush();   // isolated batch, like the app
            }
            flush();
            if (!g_vectorsAsTriangles) {
                j = finish_strokes(sw, allTri, cx.outDir / "mesh", id + ".pts", cx.st);
                if (j.is_null()) return j;
                j["t"] = "mesh";
                break;
            }
            j = finish_mesh(mw, cx.outDir / "mesh", id + ".bin", cx.st);
            if (j.is_null()) return j;
            j["t"] = "mesh";
            break;
        }
#ifdef HVYM_HAS_LIBMYPAINT
        case CanvasComponentType::MYPAINTLAYER:
            return json{};   // handled by export_layer_components (merged per layer)
#endif
        case CanvasComponentType::IMAGE: {
            auto& im = static_cast<ImageCanvasComponent&>(comp);
            auto it = cx.imageFiles.find(im.d.imageID);
            if (it == cx.imageFiles.end()) {
                auto resMap = cx.world.rMan.copy_resource_set_to_map({im.d.imageID});
                auto rit = resMap.find(im.d.imageID);
                if (rit == resMap.end() || !rit->second.data) { cx.st.skipped++; return json{}; }
                const std::string& bytes = *rit->second.data;
                const bool png = bytes.size() > 4 && static_cast<unsigned char>(bytes[0]) == 0x89;
                const std::string name = "img" + std::to_string(cx.imageFiles.size()) + (png ? ".png" : ".jpg");
                write_bytes(cx.outDir / "img" / name, bytes.data(), bytes.size());
                cx.st.imageBytes += bytes.size();
                it = cx.imageFiles.emplace(im.d.imageID, name).first;
            }
            j["t"] = "image";
            j["f"] = it->second;
            j["p1"] = {im.d.p1.x(), im.d.p1.y()};
            j["p2"] = {im.d.p2.x(), im.d.p2.y()};
            j["c1"] = {im.d.cropP1.x(), im.d.cropP1.y()};
            j["c2"] = {im.d.cropP2.x(), im.d.cropP2.y()};
            break;
        }
        case CanvasComponentType::SKELETAL: {
            // DragonBones rig: ship its three files as they are; the web runtime
            // plays them with the same code the desktop app uses.
            auto& sk = static_cast<SkeletalCanvasComponent&>(comp);
            const std::string ske = export_runtime_resource(cx, sk.d.skeletonResId, ".json");
            const std::string atlas = export_runtime_resource(cx, sk.d.atlasJsonResId, ".json");
            const std::string tex = export_runtime_resource(cx, sk.d.atlasPngResId, ".png");
            if (ske.empty() || atlas.empty() || tex.empty()) { cx.st.skipped++; return json{}; }
            cx.st.rigs++;
            j["t"] = "rig";
            j["ske"] = ske;
            j["atlas"] = atlas;
            j["tex"] = tex;
            j["pos"] = {sk.d.pos.x(), sk.d.pos.y()};
            j["scale"] = sk.d.scale;
            j["half"] = {sk.d.halfExtent.x(), sk.d.halfExtent.y()};
            j["clip"] = sk.d.clip;              // "" = the rig's first clip
            j["playMode"] = sk.d.playMode;      // 0 auto (loop), 1 on touch
            j["playing"] = sk.d.playing;
            // EVENTS.md: what the rig reacts to and fires. `clip` above is its idle clip.
            if (!sk.d.listenRows.empty()) {
                json rows = json::array();
                for (const auto& r : sk.d.listenRows)
                    if (r.eventId) rows.push_back(json{{"e", r.eventId}, {"clip", r.clip}, {"loop", r.loop}, {"hold", r.holdLast}});
                j["listen"] = rows;
            }
            auto fire_rows = [](const std::vector<EventFireRow>& in) {
                json rows = json::array();
                for (const auto& r : in) if (r.eventId) rows.push_back(json::array({r.eventId, r.delay}));
                return rows;
            };
            if (!sk.d.fireOnTap.empty()) j["fireTap"] = fire_rows(sk.d.fireOnTap);
            // Per clip ("" = any clip): fired when it finishes a play-once run.
            json ends = json::object();
            for (const auto& ce : sk.d.clipEnds) {
                json rows = fire_rows(ce.rows);
                if (!rows.empty()) ends[ce.clip] = rows;
            }
            if (!ends.empty()) j["fireEnd"] = ends;
            break;
        }
        case CanvasComponentType::PARTICLE: {
            // Legacy TimelineFX effect: ship the .eff library once, name the effect.
            auto& pc = static_cast<ParticleCanvasComponent&>(comp);
            const std::string lib = export_runtime_resource(cx, pc.d.libraryResourceId, ".eff");
            if (lib.empty()) { cx.st.skipped++; return json{}; }
            cx.st.effects++;
            j["t"] = "fx";
            j["lib"] = lib;
            j["effect"] = pc.d.effectName;
            j["localScale"] = pc.d.localScale;
            j["radius"] = pc.d.radius;
            j["boundsScale"] = pc.d.boundsScale;
            j["playMode"] = pc.d.playMode;      // 0 auto, 1 on touch
            // EVENTS.md: event ids that start and stop the effect.
            for (const auto& [key, rows] : {std::pair<const char*, const std::vector<EventFireRow>*>{"startOn", &pc.d.startOn},
                                            std::pair<const char*, const std::vector<EventFireRow>*>{"stopOn", &pc.d.stopOn}}) {
                json ids = json::array();
                for (const auto& r : *rows) if (r.eventId) ids.push_back(r.eventId);
                if (!ids.empty()) j[key] = ids;
            }
            break;
        }
        case CanvasComponentType::RECTANGLE:
            j = export_shape(cx, static_cast<RectangleCanvasComponent&>(comp), id);
            if (j.is_null() || j.empty()) { cx.st.skipped++; return json{}; }
            break;
        case CanvasComponentType::ELLIPSE:
            j = export_shape(cx, static_cast<EllipseCanvasComponent&>(comp), id);
            if (j.is_null() || j.empty()) { cx.st.skipped++; return json{}; }
            break;
        case CanvasComponentType::WAYPOINT:
            return json{};   // editor chrome
        case CanvasComponentType::ARMATURE:
            return json{};   // 3D armature: a drawing reference, never exported
        default:
            // rect/ellipse/text: not in the spike yet.
            cx.st.skipped++;
            j["t"] = "skipped";
            j["kind"] = static_cast<int>(type);
            break;
    }
    j["xf"] = cx.xf(cont.coords);
    return j;
}

// Largest side, in pixels, a baked layer may have. Beyond this the content spans
// too wide a zoom range to bake at one resolution (decision 7's exception).
constexpr int BAKE_MAX_PX = 16384;

bool is_live_element(CanvasComponentType t) {
    return t == CanvasComponentType::SKELETAL || t == CanvasComponentType::PARTICLE;
}

// Collapse: draw a layer's static elements (painted pieces, strokes, shapes, text,
// images) through the app's own drawing code into one tile pyramid, with the
// layer's mask applied. Same approach as Flatten Layer (RasterFlatten.cpp), but
// on a CPU surface and tile by tile. Resolution: the finest painted piece or
// image on the layer, and never coarser than twice the closest waypoint view that
// shows the layer (so strokes stay sharp where the reader is taken).
// Returns null (and leaves a note) when the result would be too large.
json bake_layer(Ctx& cx, DrawingProgramLayerListItem& item,
                const std::vector<CanvasComponentContainer*>& sources, const std::string& prefix) {
    json j;
    std::optional<SCollision::AABB<WorldScalar>> bounds;
    std::optional<WorldScalar> targetInv;
    bool hasVector = false;     // anything with no pixel size of its own
    for (auto* c : sources) {
        const auto& wb = c->get_world_bounds();
        if (!wb.has_value()) continue;
        if (!bounds) bounds = wb.value(); else bounds->include_aabb_in_bounds(wb.value());
        const auto t = c->get_comp().get_type();
        if (t == CanvasComponentType::MYPAINTLAYER || t == CanvasComponentType::IMAGE)
            { if (!targetInv || c->coords.inverseScale < *targetInv) targetInv = c->coords.inverseScale; }
        else hasVector = true;
    }
    if (!bounds) return j;
    // Painted pieces and images already fix the detail that exists; the waypoint
    // rule only matters once strokes, shapes or text are in the mix.
    for (size_t i = 0; hasVector && i < cx.waypointCams.size(); ++i) {
        const CoordSpaceHelper& cam = cx.waypointCams[i];
        // Does this waypoint's view touch the layer? (Bounding boxes, rotation ignored.)
        const Vector2f lo = cam.to_space(bounds->min), hi = cam.to_space(bounds->max);
        const Vector2f win = cx.waypointWindows[i];
        if (std::max(lo.x(), hi.x()) < 0 || std::max(lo.y(), hi.y()) < 0 ||
            std::min(lo.x(), hi.x()) > win.x() || std::min(lo.y(), hi.y()) > win.y()) continue;
        const WorldScalar wanted = cam.inverseScale.divide_double(2.0);
        if (!targetInv || wanted < *targetInv) targetInv = wanted;
    }
    const WorldVec dim = bounds->dim();
    if (!targetInv) {   // nothing to go by: a 4096 px bake
        const WorldScalar a = dim.x().divide_double(4096.0), b = dim.y().divide_double(4096.0);
        targetInv = a > b ? a : b;
    }
    const CoordSpaceHelper target(bounds->min, *targetInv, 0.0);
    const Vector2f resF = target.to_space(bounds->max);
    if (!(resF.x() <= BAKE_MAX_PX && resF.y() <= BAKE_MAX_PX)) {
        cx.st.bakeRefused++;
        cx.st.notes.push_back(std::to_string(sources.size()) + " element(s) on layer \"" + item.get_name() +
                              "\" could not be turned into raster: at the detail needed that would be " +
                              std::to_string(static_cast<long long>(resF.x())) + " x " + std::to_string(static_cast<long long>(resF.y())) +
                              " px (limit " + std::to_string(BAKE_MAX_PX) + ")");
        return j;
    }
    const int W = std::max(1, static_cast<int>(std::ceil(resF.x()))), H = std::max(1, static_cast<int>(std::ceil(resF.y())));

    json levels = build_pyramid(W, H, cx.outDir / "tiles", prefix, cx.st, [&](SkBitmap& tile, int x0, int y0, int w, int h) {
        if (!tile.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) return false;
        tile.eraseARGB(0, 0, 0, 0);
        SkCanvas canvas(tile);
        // Point the app's camera at this tile (the trick Flatten Layer uses).
        DrawData dd = cx.world.drawData;
        dd.cam.c = CoordSpaceHelper(target.from_space(Vector2f{static_cast<float>(x0), static_cast<float>(y0)}), *targetInv, 0.0);
        dd.cam.set_viewing_area(Vector2f{static_cast<float>(w), static_cast<float>(h)});
        dd.refresh_draw_optimizing_values();
        canvas.save();
        cx.world.drawProg.drawCache.apply_layer_mask_clip(item, &canvas, dd);
        for (auto* c : sources) c->draw_with_predraw_data(&canvas, dd, c->calculate_predraw_data(dd));
        canvas.restore();
        return true;
    });
    cx.st.rasterPixelsL0 += static_cast<uint64_t>(W) * static_cast<uint64_t>(H);
    j["ox"] = 0; j["oy"] = 0; j["w"] = W; j["h"] = H;
    j["levels"] = std::move(levels);
    j["t"] = "raster";
    j["baked"] = sources.size();
    j["xf"] = cx.xf(target);
    cx.st.rasterOutputs++;
    cx.st.bakedLayers++;
    cx.st.bakedElements += sources.size();
    return j;
}

// A layer's elements in stacking order. Painted pieces that sit next to each other
// in that order are merged into one tile pyramid; anything else between them (a
// stroke, an image, a rig) ends the merge, so stacking is never changed. A merge is
// also ended when the next piece differs too much in pixel size, is rotated
// differently, or would exceed the memory budget.
void export_layer_components(Ctx& cx, DrawingProgramLayerListItem& item, json& comps, bool animated) {
    // Mask shapes clip the whole layer. On static content they are baked into the
    // painted pieces; inside an animated group they are ignored (decision 8).
    struct MaskSource { SkPath path; CoordSpaceHelper coords; bool inverted; };
    std::vector<MaskSource> masks;
    for (auto& ci : *item.get_layer().components) {
        auto& comp = ci.obj->get_comp();
        if (!comp.is_mask()) continue;
        std::optional<SkPath> path = comp.get_mask_path();
        if (!path.has_value() || path->isEmpty()) continue;
        masks.push_back(MaskSource{*path, ci.obj->coords, comp.is_mask_inverted()});
    }
    if (!masks.empty() && animated) {
        cx.st.masksIgnoredAnimated++;
        cx.st.notes.push_back("mask ignored on layer \"" + item.get_name() + "\": it is inside an animated group");
        masks.clear();
    }
    // On a static masked layer everything is turned into raster so the mask can be
    // baked in. Painted pieces keep their own exact tiles (the merge below); each
    // run of other static elements between them (strokes, shapes, text, images) is
    // drawn to its own raster by bake_layer. Stacking order is unchanged. Rigs and
    // particle effects stay live and are not masked.
    const bool forced = !cx.forceBakeLayer.empty() && item.get_name() == cx.forceBakeLayer;
    const bool bakeOthers = (!masks.empty() || forced) && !animated;
    std::vector<CanvasComponentContainer*> otherRun;
    uint64_t bakedHere = 0, liveHere = 0;
    uint64_t maskedHere = 0, notMaskedHere = 0;
#ifdef HVYM_HAS_LIBMYPAINT
    std::vector<RasterPiece> run;
    Ref runRef;                       // the anchor every piece of the run is written in
    double runMin = 0, runMax = 0, runPixels = 0;
    auto flush = [&]() {
        if (run.empty()) return;
        const std::string id = "c" + std::to_string(cx.nextId++);
        maskedHere += masks.empty() ? 0 : run.size();
        std::vector<MaskShape> runMasks;
        for (const MaskSource& m : masks) {
            const json xf = xf_to_json(m.coords, runRef);
            runMasks.push_back(MaskShape{m.path, xf["x"], xf["y"], xf["s"], xf["r"], m.inverted});
        }
        // A masked layer always goes through the merge path, even for one piece,
        // because that is where the mask is applied.
        json j = (run.size() == 1 && masks.empty())
                     ? export_single_piece(run[0], cx.outDir / "tiles", id, cx.st)
                     : export_merged_run(run, cx.outDir / "tiles", id, cx.st, runMasks);
        if (!j.is_null() && !j.empty()) { j["xf"]["a"] = runRef.a; comps.push_back(std::move(j)); }
        run.clear();
        runPixels = 0;
    };
#endif
    auto flushOthers = [&]() {
        if (otherRun.empty()) return;
        json baked = bake_layer(cx, item, otherRun, "b" + std::to_string(cx.nextId++));
        if (!baked.is_null() && !baked.empty()) {
            bakedHere += otherRun.size();
            comps.push_back(std::move(baked));
        } else {
            // Too large to bake: fall back to exporting them as they are, unmasked.
            for (auto* c : otherRun) {
                json j = export_component(cx, *c);
                if (!j.is_null() && !j.empty()) { if (!masks.empty()) notMaskedHere++; comps.push_back(std::move(j)); }
            }
        }
        otherRun.clear();
    };
    for (auto& ci : *item.get_layer().components) {
        auto& comp = ci.obj->get_comp();
        if (comp.is_mask()) continue;      // shapes the layer; never ends a run
#ifdef HVYM_HAS_LIBMYPAINT
        if (comp.get_type() == CanvasComponentType::MYPAINTLAYER) {
            flushOthers();
            RasterPiece p;
            if (!composite_piece(static_cast<MyPaintLayerCanvasComponent&>(comp), p)) continue;
            // A piece that does not fit the run's anchor starts a new run.
            if (!run.empty() && !fits_anchor(cx.anchors[static_cast<size_t>(runRef.a)], runRef, ci.obj->coords)) {
                cx.st.mergeSplitsScale++;
                flush();
            }
            if (run.empty()) runRef = cx.anchor_for(ci.obj->coords);
            const json xf = xf_to_json(ci.obj->coords, runRef);
            p.x = xf["x"]; p.y = xf["y"]; p.s = xf["s"]; p.r = xf["r"];
            cx.st.rasterPieces++;
            const double px = static_cast<double>(p.bmp.width()) * p.bmp.height();
            if (!run.empty()) {
                const double lo = std::min(runMin, p.s), hi = std::max(runMax, p.s);
                const bool scaleOk = hi / lo <= MERGE_MAX_RATIO;
                const bool rotOk = std::abs(p.r - run[0].r) < 1e-9;
                const bool memOk = runPixels + px <= MERGE_MAX_PIXELS;
                if (!cx.mergeRasters || !scaleOk || !rotOk || !memOk) {
                    if (cx.mergeRasters) {
                        if (!scaleOk) cx.st.mergeSplitsScale++;
                        else if (!rotOk) cx.st.mergeSplitsRotation++;
                        else cx.st.mergeSplitsMemory++;
                    }
                    flush();
                }
            }
            if (run.empty()) { runMin = runMax = p.s; }
            else { runMin = std::min(runMin, p.s); runMax = std::max(runMax, p.s); }
            runPixels += px;
            run.push_back(std::move(p));
            continue;
        }
        flush();
#endif
        const auto t = comp.get_type();
        if (t == CanvasComponentType::WAYPOINT || t == CanvasComponentType::ARMATURE) continue;
        if (bakeOthers && !is_live_element(t)) { otherRun.push_back(&(*ci.obj)); continue; }
        flushOthers();
        if (t == CanvasComponentType::TEXTBOX) {
            // Text is drawn by the app's own text code into a picture (first version:
            // sharp at the waypoint views that show it, soft if zoomed far past them).
            json baked = bake_layer(cx, item, {&(*ci.obj)}, "t" + std::to_string(cx.nextId++));
            if (!baked.is_null() && !baked.empty()) { cx.st.textBoxes++; comps.push_back(std::move(baked)); }
            else cx.st.skipped++;
            continue;
        }
        json c = export_component(cx, *ci.obj);
        if (!c.is_null() && !c.empty()) {
            if (!masks.empty()) { notMaskedHere++; if (is_live_element(t)) liveHere++; }
            comps.push_back(std::move(c));
        }
    }
#ifdef HVYM_HAS_LIBMYPAINT
    flush();
#endif
    flushOthers();
    if (!masks.empty()) {
        cx.st.maskedLayers++;
        cx.st.maskedPieces += maskedHere;
        cx.st.maskNotAppliedElements += notMaskedHere;
        if (notMaskedHere)
            cx.st.notes.push_back("mask on layer \"" + item.get_name() + "\" was NOT applied to " + std::to_string(notMaskedHere) +
                                  " element(s): " + std::to_string(liveHere) + " rig/particle element(s) that stay live, " +
                                  std::to_string(notMaskedHere - liveHere) + " too large to turn into raster");
    }
}

json export_item(Ctx& cx, DrawingProgramLayerListItem& item, bool animated = false) {
    json j;
    j["name"] = item.get_name();
    j["visible"] = item.get_visible();
    j["alpha"] = item.get_alpha();
    j["blend"] = static_cast<int>(item.get_blend_mode());
    // 3 = normal (SrcOver). The player also does plus (12), screen (14) and multiply (24).
    if (const int bm = static_cast<int>(item.get_blend_mode()); bm != 3 && bm != 12 && bm != 14 && bm != 24) {
        cx.st.blendIgnored++;
        cx.st.notes.push_back("blend mode on \"" + item.get_name() + "\" is ignored on the web (drawn as normal)");
    }
    j["kind"] = static_cast<int>(item.get_kind());
    if (item.is_flipbook_group()) {
        j["flipbook"] = json{{"fps", item.get_flipbook_fps()},
                             {"style", static_cast<int>(item.get_flipbook_play_style())},
                             {"trigger", static_cast<int>(item.get_flipbook_trigger_mode())},
                             {"invert", item.get_flipbook_invert()},
                             {"minPx", item.get_auto_trigger_min_screen_px()},
                             {"playOn", item.get_flipbook_play_event()},     // EVENTS.md: event ids, 0 = none
                             {"stopOn", item.get_flipbook_stop_event()}};
    }
    if (item.is_parallax_group()) {
        // The parallax anchor point and reference scale, as a frame like any other.
        const json xf = cx.xf(CoordSpaceHelper(item.get_parallax_anchor(), item.get_parallax_ref_scale(), 0.0));
        j["parallaxGroup"] = json{{"a", xf["a"]}, {"ax", xf["x"]}, {"ay", xf["y"]}, {"refScale", xf["s"]}};
    }
    if (item.get_parallax_depth() != 0.0f) j["parallaxDepth"] = item.get_parallax_depth();
    if (item.is_anim_fx_group()) {
        j["animFx"] = true;
        j["animFxMinPx"] = item.get_auto_trigger_min_screen_px();
    }
    if (const MotionPath* mp = item.get_motion_path()) {
        json p;
        p["xf"] = cx.xf(mp->coords);
        auto vecs = [](const std::vector<Vector2f>& v) {
            json a = json::array();
            for (auto& q : v) { a.push_back(q.x()); a.push_back(q.y()); }
            return a;
        };
        p["points"] = vecs(mp->points);
        p["in"] = vecs(mp->controlIn);
        p["out"] = vecs(mp->controlOut);
        p["seconds"] = mp->nodeSeconds;
        p["scale"] = mp->nodeScale;
        p["easing"] = mp->nodeEasing;
        p["rotation"] = mp->nodeRotation;
        p["style"] = static_cast<int>(mp->playStyle);
        j["motionPath"] = std::move(p);
    }
    if (item.is_folder()) {
        json kids = json::array();
        const bool kidsAnimated = animated || item.is_flipbook_group() || item.is_parallax_group() ||
                                  item.is_anim_fx_group() || item.get_motion_path() != nullptr;
        for (auto& c : *item.get_folder().folderList) kids.push_back(export_item(cx, *c.obj, kidsAnimated));
        j["children"] = std::move(kids);
    } else {
        json comps = json::array();
        // Reader mode never shows SKETCH layers; don't ship their content.
        if (item.get_kind() != LayerKind::SKETCH) {
            export_layer_components(cx, item, comps, animated);
        }
        j["components"] = std::move(comps);
    }
    return j;
}

}  // namespace

namespace {
std::string g_siteTitle = "Inkternity canvas";
bool g_siteLandscape = false;
std::filesystem::path g_siteIcon;

// Writes the artist's picture as a square icon of `side` pixels. False if it cannot be read.
bool write_icon(const std::filesystem::path& source, const std::filesystem::path& to, int side) {
    const std::string bytes = [&] { std::ifstream f(source, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }();
    if (bytes.empty()) return false;
    sk_sp<SkImage> img = SkImages::DeferredFromEncodedData(SkData::MakeWithCopy(bytes.data(), bytes.size()));
    if (!img || img->width() < 1 || img->height() < 1) return false;
    const float sq = static_cast<float>(std::min(img->width(), img->height()));
    const SkRect from = SkRect::MakeXYWH((img->width() - sq) / 2, (img->height() - sq) / 2, sq, sq);
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(side, side, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) return false;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas(bm);
    canvas.drawImageRect(img, from, SkRect::MakeWH(side, side), SkSamplingOptions(SkCubicResampler::Mitchell()), nullptr, SkCanvas::kStrict_SrcRectConstraint);
    SkPixmap pm;
    SkDynamicMemoryWStream ws;
    if (!bm.peekPixels(&pm) || !SkPngEncoder::Encode(&ws, pm, {})) return false;
    const auto data = ws.detachAsData();
    write_bytes(to, data->data(), data->size());
    return true;
}

std::string read_text(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
void replace_all(std::string& s, const std::string& what, const std::string& with) {
    for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += with.size()) s.replace(at, what.size(), with);
}
std::string html_escape(std::string s) {
    replace_all(s, "&", "&amp;"); replace_all(s, "<", "&lt;"); replace_all(s, ">", "&gt;"); replace_all(s, "\"", "&quot;");
    return s;
}

// Makes the export folder a complete site: the player (shipped with the app in
// data/web-player/), a web-app manifest, the offline cache script with this
// export's build id, the list of every file (files.json), and .nojekyll so
// GitHub Pages serves the folder as it is.
bool package_site(const std::filesystem::path& outDir, const std::function<void(const std::string&)>& log) {
    const std::filesystem::path player = "data/web-player";
    std::error_code ec;
    if (!std::filesystem::exists(player / "player.js", ec)) {
        log("web player not found at data/web-player; the export has no page to open it with");
        return false;
    }
    const std::string build = std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    for (const char* f : {"player.js", "ink-runtime.js", "ink-runtime.wasm", "icon-192.png", "icon-512.png"})
        std::filesystem::copy_file(player / f, outDir / f, std::filesystem::copy_options::overwrite_existing, ec);
    if (!g_siteIcon.empty()) {
        if (write_icon(g_siteIcon, outDir / "icon-192.png", 192) && write_icon(g_siteIcon, outDir / "icon-512.png", 512)) log("icon: " + g_siteIcon.string());
        else log("note: the icon picture could not be read; the Inkternity icon is used");
    }
    std::string page = read_text(player / "index.html");
    replace_all(page, "{{TITLE}}", html_escape(g_siteTitle));
    replace_all(page, "{{BUILD}}", build);
    write_bytes(outDir / "index.html", page.data(), page.size());
    std::string sw = read_text(player / "sw.js");
    replace_all(sw, "{{BUILD}}", build);
    write_bytes(outDir / "sw.js", sw.data(), sw.size());
    const json manifest{
        {"name", g_siteTitle}, {"short_name", g_siteTitle}, {"start_url", "."}, {"scope", "."},
        {"display", "fullscreen"}, {"orientation", g_siteLandscape ? "landscape" : "any"}, {"background_color", "#000000"}, {"theme_color", "#000000"},
        {"icons", json::array({json{{"src", "icon-192.png"}, {"sizes", "192x192"}, {"type", "image/png"}},
                               json{{"src", "icon-512.png"}, {"sizes", "512x512"}, {"type", "image/png"}}})}};
    const std::string mtext = manifest.dump(2);
    write_bytes(outDir / "manifest.webmanifest", mtext.data(), mtext.size());
    write_bytes(outDir / ".nojekyll", "", 0);

    json files = json::array();
    uint64_t total = 0, count = 0, biggest = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(outDir, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const std::string rel = std::filesystem::relative(it->path(), outDir, ec).generic_string();
        if (rel == "files.json" || rel == "sw.js" || rel == ".nojekyll") continue;
        const uint64_t size = it->file_size();
        files.push_back(json{{"path", rel}, {"size", size}});
        total += size; ++count; biggest = std::max(biggest, size);
    }
    const std::string ftext = json{{"build", build}, {"files", files}}.dump();
    // The player wants the plain list.
    const std::string flist = files.dump();
    write_bytes(outDir / "files.json", flist.data(), flist.size());
    (void)ftext;
    log("site: " + std::to_string(count) + " files, " + std::to_string(total / 1048576) + " MB, largest file " +
        std::to_string(biggest / 1048576) + " MB, build " + build);
    if (biggest > 100ull * 1048576) log("note: a file is over 100 MB; GitHub will refuse it");
    if (total > 1000ull * 1048576) log("note: the site is over 1 GB, the size limit of a GitHub Pages site");
    return true;
}
}  // namespace

void set_site_title(const std::string& title) { if (!title.empty()) g_siteTitle = title; }
void set_site_landscape(bool on) { g_siteLandscape = on; }
void set_site_icon(const std::filesystem::path& image) { g_siteIcon = image; }

bool zip_folder(const std::filesystem::path& folder, const std::filesystem::path& zipFile,
                const std::function<void(const std::string&)>& log) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, zipFile.string().c_str(), 0)) { log("cannot create " + zipFile.string()); return false; }
    std::error_code ec;
    bool ok = true;
    uint64_t count = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(folder, ec); ok && !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const std::string rel = std::filesystem::relative(it->path(), folder, ec).generic_string();
        // Pictures are already compressed; store them, deflate the rest.
        const bool packed = rel.size() > 4 && (rel.ends_with(".png") || rel.ends_with(".mp3") || rel.ends_with(".jpg"));
        ok = mz_zip_writer_add_file(&zip, rel.c_str(), it->path().string().c_str(), nullptr, 0,
                                    packed ? MZ_NO_COMPRESSION : MZ_DEFAULT_LEVEL) != 0;
        ++count;
    }
    ok = mz_zip_writer_finalize_archive(&zip) && ok;
    mz_zip_writer_end(&zip);
    if (!ok) { log("writing the zip failed"); return false; }
    log("zip: " + std::to_string(count) + " files, " + std::to_string(std::filesystem::file_size(zipFile, ec) / 1048576) + " MB at " + zipFile.string());
    return true;
}

void set_vectors_as_triangles(bool on) { g_vectorsAsTriangles = on; }
void run_shape_self_test(const std::function<void(const std::string&)>& log) { shape_self_test(log); }

bool export_world(World& world, const std::filesystem::path& outDir,
                  const std::function<void(const std::string&)>& log, bool mergeRasters,
                  const std::string& forceBakeLayer) {
    std::error_code ec;
    // Exporting again into an earlier export: drop its content folders first, so
    // files the canvas no longer has are not published. Only done when the folder
    // is recognisably one of ours.
    if (std::filesystem::exists(outDir / "scene.json", ec) && std::filesystem::exists(outDir / "player.js", ec))
        for (const char* sub : {"tiles", "mesh", "img", "skins", "fx"}) std::filesystem::remove_all(outDir / sub, ec);
    ec.clear();
    for (const char* sub : {"tiles", "mesh", "img", "skins", "fx"})
        std::filesystem::create_directories(outDir / sub, ec);
    if (ec) { log("cannot create output folder: " + ec.message()); return false; }

    Ctx cx{world, {}, outDir, Stats{}, 0, {}};
    cx.mergeRasters = mergeRasters;
    cx.forceBakeLayer = forceBakeLayer;
    auto& wp = world.wpGraph;

    json scene;
    scene["version"] = 1;     // 1: positions are relative to anchors
    scene["home"] = cx.xf(world.drawData.cam.c);     // where the artist left the view
    scene["tile"] = TILE;
    const SkColor4f bg = world.canvasTheme.get_back_color();
    scene["background"] = {bg.fR, bg.fG, bg.fB, bg.fA};

    // Waypoints: camera (same model as the app: screenPx -> W = R(r)*px*s + xy).
    json nodes = json::array();
    std::unordered_map<NetworkingObjects::NetObjID, int> idToIndex;
    if (wp.get_nodes()) {
        int i = 0;
        for (auto& info : *wp.get_nodes()) {
            idToIndex[info.obj.get_net_id()] = i;
            auto& w = *info.obj;
            json n;
            n["label"] = w.get_label();
            n["cam"] = cx.xf(w.get_coords());
            cx.waypointCams.push_back(w.get_coords());
            cx.waypointWindows.push_back(Vector2f{static_cast<float>(w.get_window_size().x()), static_cast<float>(w.get_window_size().y())});
            n["window"] = {w.get_window_size().x(), w.get_window_size().y()};
            n["transition"] = w.is_transition();
            n["stopTime"] = w.get_stop_time();
            n["speed"] = w.get_transition_speed_multiplier();
            n["easing"] = static_cast<int>(w.get_transition_easing());
            n["buttonPos"] = {w.get_button_pos().x(), w.get_button_pos().y()};
            n["buttonPosCustom"] = w.get_button_pos_custom();
            n["buttonScale"] = w.get_button_scale();
            // Audio (AUDIO.md): the clip is copied as it is; the player applies the arrival rule.
            if (w.has_audio()) {
                const std::string clip = export_runtime_resource(cx, w.get_audio_id(), ".mp3");
                if (!clip.empty()) { n["audio"] = clip; n["audioLoops"] = w.get_audio_loops(); cx.st.audioClips++; }
            }
            if (w.get_stop_audio()) n["stopAudio"] = true;
            // EVENTS.md: rows are [eventId, delaySeconds].
            for (const auto& [key, rows] : {std::pair<const char*, const std::vector<EventFireRow>*>{"onArrive", &w.get_on_arrive()},
                                            std::pair<const char*, const std::vector<EventFireRow>*>{"onLeave", &w.get_on_leave()}}) {
                json out = json::array();
                for (const auto& r : *rows) if (r.eventId) out.push_back(json::array({r.eventId, r.delay}));
                if (!out.empty()) n[key] = out;
            }
            {   // "go to waypoint": event ids that bring the reader here
                json ids = json::array();
                for (const auto& r : w.get_go_here_on()) if (r.eventId) ids.push_back(r.eventId);
                if (!ids.empty()) n["goOn"] = ids;
            }
            if (auto skin = w.get_skin()) {
                SkPixmap pm;
                SkBitmap tmp;
                if (tmp.tryAllocPixels(SkImageInfo::Make(skin->width(), skin->height(), kRGBA_8888_SkColorType, kPremul_SkAlphaType)) &&
                    skin->readPixels(tmp.pixmap(), 0, 0) && tmp.peekPixels(&pm)) {
                    SkDynamicMemoryWStream ws;
                    if (SkPngEncoder::Encode(&ws, pm, {})) {
                        const auto data = ws.detachAsData();
                        const std::string name = "skin" + std::to_string(i) + ".png";
                        write_bytes(outDir / "skins" / name, data->data(), data->size());
                        cx.st.skinBytes += data->size();
                        n["skin"] = name;
                    }
                }
            }
            nodes.push_back(std::move(n));
            ++i;
        }
    }
    json edges = json::array();
    if (wp.get_edges()) {
        for (auto& info : *wp.get_edges()) {
            auto f = idToIndex.find(info.obj->get_from());
            auto t = idToIndex.find(info.obj->get_to());
            if (f == idToIndex.end() || t == idToIndex.end()) continue;
            json e{{"from", f->second}, {"to", t->second}};
            if (info.obj->get_label()) e["label"] = *info.obj->get_label();
            edges.push_back(std::move(e));
        }
    }
    scene["waypoints"] = std::move(nodes);
    scene["edges"] = std::move(edges);
    scene["jumpTransitionTime"] = 0.5;   // app default; a per-user setting, not in the file

    log("exporting layers...");
    if (auto* root = world.drawProg.layerMan.get_layer_tree_root())
        scene["root"] = export_item(cx, *root);

    json anchors = json::array();
    for (const Anchor& an : cx.anchors)
        anchors.push_back(json{{"e", an.e}, {"x", an.nx.str()}, {"y", an.ny.str()}});
    scene["anchors"] = std::move(anchors);

    scene["title"] = g_siteTitle;
    if (!world.events.list.empty()) {     // EVENTS.md: names are for people reading the file; the player uses ids
        json ev = json::array();
        for (const auto& e : world.events.list) {
            json je{{"id", e.id}, {"name", e.name}};
            if (e.has_audio()) {     // the event's sound, as for a waypoint's
                const std::string clip = export_runtime_resource(cx, e.audioId, ".mp3");
                if (!clip.empty()) { je["audio"] = clip; je["audioLoops"] = e.audioLoops; cx.st.audioClips++; }
            }
            if (e.stopAudio) je["stopAudio"] = true;
            ev.push_back(je);
        }
        scene["events"] = ev;
    }
    if (g_siteLandscape) scene["orientation"] = "landscape";
    const std::string text = scene.dump();
    write_bytes(outDir / "scene.json", text.data(), text.size());
    package_site(outDir, log);

    const auto& s = cx.st;
    auto mb = [](uint64_t b) { return std::to_string(b / 1048576) + "." + std::to_string((b % 1048576) * 10 / 1048576) + " MB"; };
    log("scene.json: " + mb(text.size()) + ", " + std::to_string(cx.anchors.size()) + " anchor(s)");
    log("raster: " + std::to_string(s.rasterFiles) + " tiles, " + mb(s.rasterBytes) +
        " (level 0 only: " + mb(s.rasterLevel0Bytes) + ", level-0 bounds " +
        std::to_string(s.rasterPixelsL0 / 1000000) + " MP)");
    log(std::string("raster merge: ") + (mergeRasters ? "on" : "off") + ", " + std::to_string(s.rasterPieces) +
        " painted pieces -> " + std::to_string(s.rasterOutputs) + " tile sets (" + std::to_string(s.mergedRuns) +
        " merges covering " + std::to_string(s.mergedPieces) + " pieces, " + std::to_string(s.resampledPieces) +
        " pieces resampled); merges ended by pixel-size difference " + std::to_string(s.mergeSplitsScale) +
        ", rotation " + std::to_string(s.mergeSplitsRotation) + ", memory budget " + std::to_string(s.mergeSplitsMemory));
    log("masks: " + std::to_string(s.maskedLayers) + " masked layer(s) baked into " + std::to_string(s.maskedPieces) +
        " painted piece(s); not applied to " + std::to_string(s.maskNotAppliedElements) + " other element(s); ignored in animated groups: " +
        std::to_string(s.masksIgnoredAnimated));
    log("drawn to raster for masking: " + std::to_string(s.bakedElements) + " element(s) in " + std::to_string(s.bakedLayers) +
        " raster(s); refused as too large: " + std::to_string(s.bakeRefused) +
        "; blend modes ignored: " + std::to_string(s.blendIgnored));
    log("text boxes turned into pictures: " + std::to_string(s.textBoxes));
    log("shapes: " + std::to_string(s.shapes) + " exported, " + std::to_string(s.shapeOutlines) + " with an outline");
    for (const std::string& n : s.notes) log("note: " + n);
    log(std::string("vectors written as ") + (g_vectorsAsTriangles ? "triangles" : "points (the player builds the triangles)"));
    log("mesh: " + std::to_string(s.meshFiles) + " files, " + std::to_string(s.meshTris) + " triangles, " +
        mb(s.meshBytes) + " (from " + std::to_string(s.sourcePoints) + " source points = " +
        mb(s.sourcePoints * 12) + " as raw points)");
    log("images: " + mb(s.imageBytes) + ", skins: " + mb(s.skinBytes) +
        ", skipped elements: " + std::to_string(s.skipped));
    log("waypoints with an audio clip: " + std::to_string(s.audioClips));
    log("rigs: " + std::to_string(s.rigs) + ", particle effects: " + std::to_string(s.effects) +
        ", their files: " + mb(s.runtimeBytes));
    return true;
}

}  // namespace WebExportSpike
