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
#include <include/core/SkRect.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkStream.h>
#include <include/encode/SkPngEncoder.h>
#include <nlohmann/json.hpp>
#include <map>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace WebExportSpike {
namespace {

using json = nlohmann::json;
constexpr int TILE = 512;

// Everything is written in one double-precision space "W":
//   W = (world - ref.pos) / ref.inverseScale
// with ref = the first waypoint's camera (else the saved camera). Doubles carry
// 53 bits, enough for this spike's canvas; the real format needs a hierarchical
// scheme for unbounded zoom depth.
struct Ref {
    WorldVec pos;
    double invScale;
};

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
    std::vector<std::string> notes;     // what the artist should be told
    uint64_t skipped = 0;
};

json xf_to_json(const CoordSpaceHelper& c, const Ref& ref) {
    const WorldVec d = c.pos - ref.pos;
    return json{
        {"x", static_cast<double>(d.x()) / ref.invScale},
        {"y", static_cast<double>(d.y()) / ref.invScale},
        {"s", static_cast<double>(c.inverseScale) / ref.invScale},
        {"r", c.rotation}};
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
    double x = 0, y = 0, s = 1, r = 0;   // the piece's space in W (see xf_to_json)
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

// Several pieces of one layer, adjacent in stacking order, drawn into ONE tile
// pyramid. The pyramid lives in the space of the finest piece, so that piece keeps
// its pixels and coarser ones are scaled up (by at most MERGE_MAX_RATIO). Every
// level is rendered straight from the pieces, tile by tile, so nothing the size of
// the whole layer is ever held in memory. Fully empty tiles are skipped.
// A layer's mask shapes, each in its own element space.
struct MaskShape {
    SkPath path;
    double x = 0, y = 0, s = 1, r = 0;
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

    // Level 0 is drawn from the pieces. Every coarser level is made by halving the
    // level below it (four tiles into one), so the cost of stacked, overlapping
    // pieces is paid once and not again at every zoom level.
    const SkSamplingOptions sampling(SkFilterMode::kLinear);
    std::map<std::pair<int, int>, SkBitmap> below, here;   // non-empty tiles by (column, row)
    json levels = json::array();
    for (int level = 0;; ++level) {
        const double scale = 1.0 / static_cast<double>(1 << level);
        const double lw = W * scale, lh = H * scale;                 // exact (may be fractional)
        const int iw = static_cast<int>(std::ceil(lw)), ih = static_cast<int>(std::ceil(lh));
        json tiles = json::array();
        here.clear();
        for (int y0 = 0; y0 < ih; y0 += TILE) {
            for (int x0 = 0; x0 < iw; x0 += TILE) {
                const int w = std::min(TILE, iw - x0), h = std::min(TILE, ih - y0);
                const int tx = x0 / TILE, ty = y0 / TILE;
                SkBitmap tile;
                if (level == 0) {
                    // This tile's footprint in merged space.
                    const SkRect foot = SkRect::MakeXYWH(static_cast<float>(X0 + x0), static_cast<float>(Y0 + y0),
                                                         static_cast<float>(w), static_cast<float>(h));
                    bool any = false;
                    for (auto& pl : placed) if (SkRect::Intersects(pl.dst, foot)) { any = true; break; }
                    if (!any) continue;
                    if (!tile.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) continue;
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
        if (level == 0) placed.clear();          // source pieces are no longer needed
        if (std::max(iw, ih) <= TILE) break;
        below.swap(here);
    }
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

struct Ctx {
    World& world;
    Ref ref;
    std::filesystem::path outDir;
    Stats st;
    int nextId = 0;
    std::unordered_map<NetworkingObjects::NetObjID, std::string> imageFiles;
    std::unordered_map<NetworkingObjects::NetObjID, std::string> runtimeFiles;
    bool mergeRasters = true;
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
            auto flush = [&]() { if (haveRun) mw.add_batch(run, runColor); run.clear(); haveRun = false; };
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
                if (!haveRun) { runColor = s.color; haveRun = true; }
                run.insert(run.end(), tri.begin(), tri.end());
                if (translucent) flush();   // isolated batch, like the app
            }
            flush();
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
            break;
        }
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
    j["xf"] = xf_to_json(cont.coords, cx.ref);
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
    std::vector<MaskShape> masks;
    for (auto& ci : *item.get_layer().components) {
        auto& comp = ci.obj->get_comp();
        if (!comp.is_mask()) continue;
        std::optional<SkPath> path = comp.get_mask_path();
        if (!path.has_value() || path->isEmpty()) continue;
        const json xf = xf_to_json(ci.obj->coords, cx.ref);
        masks.push_back(MaskShape{*path, xf["x"], xf["y"], xf["s"], xf["r"], comp.is_mask_inverted()});
    }
    if (!masks.empty() && animated) {
        cx.st.masksIgnoredAnimated++;
        cx.st.notes.push_back("mask ignored on layer \"" + item.get_name() + "\": it is inside an animated group");
        masks.clear();
    }
    uint64_t maskedHere = 0, notMaskedHere = 0;
#ifdef HVYM_HAS_LIBMYPAINT
    std::vector<RasterPiece> run;
    double runMin = 0, runMax = 0, runPixels = 0;
    auto flush = [&]() {
        if (run.empty()) return;
        const std::string id = "c" + std::to_string(cx.nextId++);
        maskedHere += masks.empty() ? 0 : run.size();
        // A masked layer always goes through the merge path, even for one piece,
        // because that is where the mask is applied.
        json j = (run.size() == 1 && masks.empty())
                     ? export_single_piece(run[0], cx.outDir / "tiles", id, cx.st)
                     : export_merged_run(run, cx.outDir / "tiles", id, cx.st, masks);
        if (!j.is_null() && !j.empty()) comps.push_back(std::move(j));
        run.clear();
        runPixels = 0;
    };
#endif
    for (auto& ci : *item.get_layer().components) {
        auto& comp = ci.obj->get_comp();
#ifdef HVYM_HAS_LIBMYPAINT
        if (comp.get_type() == CanvasComponentType::MYPAINTLAYER) {
            RasterPiece p;
            if (!composite_piece(static_cast<MyPaintLayerCanvasComponent&>(comp), p)) continue;
            const json xf = xf_to_json(ci.obj->coords, cx.ref);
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
        json c = export_component(cx, *ci.obj);
        if (!c.is_null() && !c.empty()) {
            if (!masks.empty()) notMaskedHere++;
            comps.push_back(std::move(c));
        }
    }
#ifdef HVYM_HAS_LIBMYPAINT
    flush();
#endif
    if (!masks.empty()) {
        cx.st.maskedLayers++;
        cx.st.maskedPieces += maskedHere;
        cx.st.maskNotAppliedElements += notMaskedHere;
        if (notMaskedHere)
            cx.st.notes.push_back("mask on layer \"" + item.get_name() + "\" was applied to its painted pieces but NOT to " +
                                  std::to_string(notMaskedHere) + " other element(s) (strokes, images, rigs): not supported yet");
    }
}

json export_item(Ctx& cx, DrawingProgramLayerListItem& item, bool animated = false) {
    json j;
    j["name"] = item.get_name();
    j["visible"] = item.get_visible();
    j["alpha"] = item.get_alpha();
    j["blend"] = static_cast<int>(item.get_blend_mode());
    j["kind"] = static_cast<int>(item.get_kind());
    if (item.is_flipbook_group()) {
        j["flipbook"] = json{{"fps", item.get_flipbook_fps()},
                             {"style", static_cast<int>(item.get_flipbook_play_style())},
                             {"trigger", static_cast<int>(item.get_flipbook_trigger_mode())},
                             {"invert", item.get_flipbook_invert()},
                             {"minPx", item.get_auto_trigger_min_screen_px()}};
    }
    if (item.is_parallax_group()) {
        const WorldVec d = item.get_parallax_anchor() - cx.ref.pos;
        j["parallaxGroup"] = json{{"ax", static_cast<double>(d.x()) / cx.ref.invScale},
                                  {"ay", static_cast<double>(d.y()) / cx.ref.invScale},
                                  {"refScale", static_cast<double>(item.get_parallax_ref_scale()) / cx.ref.invScale}};
    }
    if (item.get_parallax_depth() != 0.0f) j["parallaxDepth"] = item.get_parallax_depth();
    if (item.is_anim_fx_group()) j["animFx"] = true;
    if (const MotionPath* mp = item.get_motion_path()) {
        json p;
        p["xf"] = xf_to_json(mp->coords, cx.ref);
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

bool export_world(World& world, const std::filesystem::path& outDir,
                  const std::function<void(const std::string&)>& log, bool mergeRasters) {
    std::error_code ec;
    for (const char* sub : {"tiles", "mesh", "img", "skins", "fx"})
        std::filesystem::create_directories(outDir / sub, ec);
    if (ec) { log("cannot create output folder: " + ec.message()); return false; }

    Ctx cx{world, Ref{}, outDir, Stats{}, 0, {}};
    cx.mergeRasters = mergeRasters;
    auto& wp = world.wpGraph;
    bool haveRef = false;
    if (wp.get_nodes()) {
        for (auto& info : *wp.get_nodes()) {
            cx.ref.pos = info.obj->get_coords().pos;
            cx.ref.invScale = static_cast<double>(info.obj->get_coords().inverseScale);
            haveRef = true;
            break;
        }
    }
    if (!haveRef) {
        cx.ref.pos = world.drawData.cam.c.pos;
        cx.ref.invScale = static_cast<double>(world.drawData.cam.c.inverseScale);
    }

    json scene;
    scene["version"] = 0;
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
            n["cam"] = xf_to_json(w.get_coords(), cx.ref);
            n["window"] = {w.get_window_size().x(), w.get_window_size().y()};
            n["transition"] = w.is_transition();
            n["stopTime"] = w.get_stop_time();
            n["speed"] = w.get_transition_speed_multiplier();
            n["easing"] = static_cast<int>(w.get_transition_easing());
            n["buttonPos"] = {w.get_button_pos().x(), w.get_button_pos().y()};
            n["buttonPosCustom"] = w.get_button_pos_custom();
            n["buttonScale"] = w.get_button_scale();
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

    const std::string text = scene.dump();
    write_bytes(outDir / "scene.json", text.data(), text.size());

    const auto& s = cx.st;
    auto mb = [](uint64_t b) { return std::to_string(b / 1048576) + "." + std::to_string((b % 1048576) * 10 / 1048576) + " MB"; };
    log("scene.json: " + mb(text.size()));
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
    for (const std::string& n : s.notes) log("note: " + n);
    log("mesh: " + std::to_string(s.meshFiles) + " files, " + std::to_string(s.meshTris) + " triangles, " +
        mb(s.meshBytes) + " (from " + std::to_string(s.sourcePoints) + " source points = " +
        mb(s.sourcePoints * 12) + " as raw points)");
    log("images: " + mb(s.imageBytes) + ", skins: " + mb(s.skinBytes) +
        ", skipped elements: " + std::to_string(s.skipped));
    log("rigs: " + std::to_string(s.rigs) + ", particle effects: " + std::to_string(s.effects) +
        ", their files: " + mb(s.runtimeBytes));
    return true;
}

}  // namespace WebExportSpike
