#include "RasterFlatten.hpp"

#include "DrawingProgram.hpp"
#include "../World.hpp"
#include "../MainProgram.hpp"
#include "../CoordSpaceHelper.hpp"
#include "../DrawData.hpp"
#include "../CanvasComponents/CanvasComponentContainer.hpp"
#include "../CanvasComponents/ImageCanvasComponent.hpp"
#include "../CanvasComponents/MyPaintLayerCanvasComponent.hpp"
#include "../CanvasComponents/TextBoxCanvasComponent.hpp"
#include "../CanvasComponents/BrushStrokeCanvasComponent.hpp"
#include "../CanvasComponents/VectorGroupCanvasComponent.hpp"
#include "../ResourceManager.hpp"
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/WaypointGraph.hpp"
#include "../Brushes/LibMyPaintSkiaSurface.hpp"
#include "Layers/DrawingProgramLayerManager.hpp"
#include "Layers/DrawingProgramLayerListItem.hpp"
#include "Layers/SerializedBlendMode.hpp"

#include <Helpers/Logger.hpp>

#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>
#include <include/core/SkSurface.h>
#include <map>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace RasterFlatten {

// Per-axis cap on the baked bitmap so an over-zoomed-out flatten can't ask
// for a gigapixel surface. Hit when the in-view region is physically large
// relative to the bake scale; then we coarsen the scale to fit and tell
// the user. Live-tunable (Settings → Debug), persisted in config.json —
// defined outside the HVYM_HAS_LIBMYPAINT guard because GlobalConfig and
// the settings GUI reference it in every build.
int MAXIMUM_FLATTEN_SIZE_PX = 8192;

float CONSOLIDATE_SIMPLIFY_STRENGTH = 0.3f;

// Consolidate Vectors — a pure-vector sister to flatten_layer (NOT gated on
// libmypaint: no rasterization, no libmypaint surface). Bakes every vector
// brush stroke on the editing layer into ONE VECTORGROUP component: the strokes
// keep their exact geometry, z-order, and per-stroke color/alpha, but the layer
// collapses from N components (N BVH entries + N predraws + N colliders every
// pan frame) to one — killing the O(N) pan cost while staying infinitely
// zoomable and memory-cheap. Rasters/images/text/shapes are ignored. Undoable
// via the same place-before-erase machinery flatten uses; no-op with a notice
// if fewer than two eligible strokes exist.
void consolidate_vectors(DrawingProgram& drawP) {
    auto& world = drawP.world;

    auto editLayer = drawP.layerMan.get_editing_layer().lock();
    if (!editLayer || editLayer->is_folder()) {
        Logger::get().log("USERINFO", "Consolidate Vectors: no active layer.");
        return;
    }
    if (drawP.layerMan.editing_layer_is_parallaxed()) {
        Logger::get().log("USERINFO",
            "This layer has parallax depth — set its depth to 0 to consolidate it.");
        return;
    }
    auto& components = editLayer->get_layer().components;
    if (!components) return;

    // Collect vector brush strokes only (ignore rasters, images, text, shapes,
    // waypoints, particles, armatures), preserving z-ascending order, and skip
    // any stroke that's currently selected (mid-manipulation).
    std::vector<CanvasComponentContainer::ObjInfoIterator> sources;
    std::optional<SCollision::AABB<WorldScalar>> mergedAABB;
    std::optional<WorldScalar> finestInverseScale;
    for (auto it = components->begin(); it != components->end(); ++it) {
        auto& container = *it->obj;
        if (container.get_comp().get_type() != CanvasComponentType::BRUSHSTROKE) continue;
        if (drawP.selection.is_selected(&(*it))) continue;
        const auto wb = container.get_world_bounds();
        if (!wb.has_value()) continue;
        sources.push_back(it);
        if (!mergedAABB) mergedAABB = wb.value();
        else mergedAABB->include_aabb_in_bounds(wb.value());
        const WorldScalar inv = container.coords.inverseScale;
        if (!finestInverseScale || inv < finestInverseScale.value())
            finestInverseScale = inv;
    }

    if (sources.size() < 2) {
        Logger::get().log("USERINFO",
            "Consolidate Vectors: need at least 2 vector strokes on the layer (found " +
            std::to_string(sources.size()) + ").");
        return;
    }

    // Group coord space: anchored at the merged bounds' min, at the sharpest
    // source's scale, unrotated. Each stroke is stored RELATIVE to this so its
    // native tessellation stays exact and the whole group transform-follows when
    // the container is later moved/scaled.
    const CoordSpaceHelper groupCoords(mergedAABB->min, finestInverseScale.value(), 0.0);

    auto* merged = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::VECTORGROUP);
    merged->coords = groupCoords;
    auto& group = static_cast<VectorGroupCanvasComponent&>(merged->get_comp());
    group.d.subStrokes.reserve(sources.size());
    for (auto& it : sources) {
        auto& container = *it->obj;
        auto& stroke = static_cast<BrushStrokeCanvasComponent&>(container.get_comp());
        VectorGroupCanvasComponent::SubStroke sub;
        sub.coords = groupCoords.other_coord_space_to_this_space(container.coords);
        sub.points = stroke.d.points;   // lossless — share the immutable stroke data; Optimize reduces later
        sub.color = stroke.d.color;
        sub.hasRoundCaps = stroke.d.hasRoundCaps;
        group.d.subStrokes.push_back(std::move(sub));
    }

    // Anchor the group at the top of the consolidated block (highest z among the
    // sources), so it lands where the most-recent stroke was.
    CanvasComponentContainer::ObjInfoIterator anchor = sources.front();
    for (auto& it : sources)
        if (it->pos > anchor->pos) anchor = it;

    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    toPlace.emplace_back(anchor, merged);
    const auto placed = drawP.layerMan.add_many_components_to_specific_layer(*editLayer, toPlace);
    for (auto& pit : placed)
        pit->obj->commit_update(drawP);

    std::vector<CanvasComponentContainer::ObjInfo*> toErase;
    toErase.reserve(sources.size());
    for (auto& it : sources) toErase.push_back(&(*it));
    drawP.layerMan.erase_component_container(toErase);

    Logger::get().log("USERINFO",
        "Consolidated " + std::to_string(sources.size()) + " vector strokes into one component.");
}

// Optimize Vectors — the separate, tunable pass. Point-reduces (RDP) every
// consolidated vector object on the editing layer using CONSOLIDATE_SIMPLIFY_STRENGTH
// (Settings → "Vector optimize strength"), cutting triangle count/memory for
// production. Undoable and re-runnable (undo, change the strength, run again to
// re-tune). No-op with a notice if the strength is 0 or there's nothing to
// optimize. Kept separate from Consolidate so merging stays lossless.
void optimize_vectors(DrawingProgram& drawP) {
    auto& world = drawP.world;

    auto editLayer = drawP.layerMan.get_editing_layer().lock();
    if (!editLayer || editLayer->is_folder()) {
        Logger::get().log("USERINFO", "Optimize Vectors: no active layer.");
        return;
    }
    auto& components = editLayer->get_layer().components;
    if (!components) return;

    if (CONSOLIDATE_SIMPLIFY_STRENGTH <= 0.0f) {
        Logger::get().log("USERINFO",
            "Optimize Vectors: strength is 0 (lossless). Raise 'Vector optimize strength' in Settings first.");
        return;
    }

    // Collect the consolidated vector objects (skip any mid-manipulation).
    std::vector<CanvasComponentContainer::ObjInfoIterator> groups;
    for (auto it = components->begin(); it != components->end(); ++it) {
        if (it->obj->get_comp().get_type() != CanvasComponentType::VECTORGROUP) continue;
        if (drawP.selection.is_selected(&(*it))) continue;
        groups.push_back(it);
    }
    if (groups.empty()) {
        Logger::get().log("USERINFO",
            "Optimize Vectors: no consolidated vector object on this layer — run Consolidate Vectors first.");
        return;
    }

    // Build a reduced copy of each group and swap it in via the same
    // place-before-erase undo machinery Consolidate/Flatten use.
    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    std::vector<CanvasComponentContainer::ObjInfo*> toErase;
    size_t pointsBefore = 0, pointsAfter = 0;

    for (auto& it : groups) {
        auto& container = *it->obj;
        auto& oldGroup = static_cast<VectorGroupCanvasComponent&>(container.get_comp());

        auto* optimized = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::VECTORGROUP);
        optimized->coords = container.coords;
        auto& newGroup = static_cast<VectorGroupCanvasComponent&>(optimized->get_comp());
        newGroup.d.subStrokes.reserve(oldGroup.d.subStrokes.size());

        for (auto& sub : oldGroup.d.subStrokes) {
            VectorGroupCanvasComponent::SubStroke ns;
            ns.coords = sub.coords;
            ns.color = sub.color;
            ns.hasRoundCaps = sub.hasRoundCaps;
            // Epsilon scaled to this stroke's own brush width (zoom-consistent).
            float avgW = 0.0f;
            if (!sub.points->empty()) {
                for (const auto& p : *sub.points) avgW += p.width;
                avgW /= static_cast<float>(sub.points->size());
            }
            pointsBefore += sub.points->size();
            auto reduced = BrushTess::simplify_points(*sub.points, CONSOLIDATE_SIMPLIFY_STRENGTH * avgW);
            pointsAfter += reduced.size();
            ns.points = std::make_shared<std::vector<BrushStrokeCanvasComponentPoint>>(std::move(reduced));
            newGroup.d.subStrokes.push_back(std::move(ns));
        }

        toPlace.emplace_back(it, optimized);
        toErase.push_back(&(*it));
    }

    const auto placed = drawP.layerMan.add_many_components_to_specific_layer(*editLayer, toPlace);
    for (auto& pit : placed)
        pit->obj->commit_update(drawP);
    drawP.layerMan.erase_component_container(toErase);

    Logger::get().log("USERINFO",
        "Optimized " + std::to_string(groups.size()) + " vector object(s): " +
        std::to_string(pointsBefore) + " -> " + std::to_string(pointsAfter) + " points.");
}

#ifdef HVYM_HAS_LIBMYPAINT

namespace {

// Scale an inverse scale (world units per pixel) by f. FixedPoint's
// multiply_double / divide_double invert any factor below 1, so only ever
// hand them factors of at least 1.
WorldScalar scale_inv(const WorldScalar& inv, double f) {
    if (!(f > 0.0) || !std::isfinite(f) || f == 1.0) return inv;
    return f > 1.0 ? inv.multiply_double(f) : inv.divide_double(1.0 / f);
}

// Bytes one stored painted tile costs (64x64 px, 4 channels of 16 bits).
constexpr uint64_t TILE_BYTES = uint64_t(HVYM::Brushes::LibMyPaintSkiaSurface::kTilePx) * HVYM::Brushes::LibMyPaintSkiaSurface::kTilePx * 4 * 2;
// The bake is cut into square pieces this big, each its own painted
// component: a painted component is drawn from one image of all its tiles,
// which past ~16k px fails (GPU texture limits, gigabytes of RAM) and then
// draws nothing. Pieces off screen aren't drawn at all.
constexpr int CHUNK_PX = 4096;
// Per-axis limit on one cluster's whole bake (it is stored sparsely, so this
// is a safety net, not a memory budget; the confirmation is that).
constexpr int MAX_BAKE_PX = 65536;
// Ask before a flatten that would hold more than this.
constexpr uint64_t CONFIRM_BYTES = uint64_t(200) << 20;

struct ClusterBake {
    std::vector<size_t> members;          // indices into sources, z-ascending
    CoordSpaceHelper coords;              // pos = top-left of the bake, rotation 0
    Vector2i resolution{1, 1};
    bool capped = false;                  // MAX_BAKE_PX forced a coarser scale
};

}  // namespace

void flatten_layer(DrawingProgram& drawP, bool confirmed) {
    auto& world = drawP.world;
    auto& main = world.main;

    // Flatten the layer currently being edited — same scoping as the brush,
    // eraser, and vectorize tool. Bail if the edit target is unset/a folder.
    auto editLayer = drawP.layerMan.get_editing_layer().lock();
    if (!editLayer || editLayer->is_folder()) {
        Logger::get().log("USERINFO", "Flatten: no active layer to flatten.");
        return;
    }
    // PHASE4 Part A (§6): editing — flatten included — is locked to
    // depth-0 layers: a parallaxed layer renders through its derived camera,
    // so the views used below wouldn't match what the artist sees.
    if (drawP.layerMan.editing_layer_is_parallaxed()) {
        Logger::get().log("USERINFO",
            "This layer has parallax depth — set its depth to 0 to flatten it.");
        return;
    }
    auto& components = editLayer->get_layer().components;
    if (!components) return;

    const auto& cam = world.drawData.cam;

    // Collect every visual component on the layer (the whole layer, not just
    // what's on screen). Skip-list rather than allow-list:
    //  - WAYPOINT: functional marker, not artwork.
    //  - IMAGE without its resource on hand (still downloading / display
    //    missing): baking the gray placeholder would lose the real image.
    //  - currently-selected components: mid-manipulation, and some types
    //    draw editing overlays (crop shade, handles) that must not bake.
    std::vector<CanvasComponentContainer::ObjInfoIterator> sources;
    std::vector<CanvasComponentContainer::ObjInfoIterator> maskSources;   // PHASE7: clip shapes
    size_t skippedPendingImages = 0;
    uint64_t bytesBefore = 0;
    for (auto it = components->begin(); it != components->end(); ++it) {
        auto& container = *it->obj;
        const auto type = container.get_comp().get_type();
        if (type == CanvasComponentType::WAYPOINT) continue;
        const auto wb = container.get_world_bounds();
        if (!wb.has_value()) continue;
        if (drawP.selection.is_selected(&(*it))) continue;
        if (type == CanvasComponentType::IMAGE) {
            auto& img = static_cast<ImageCanvasComponent&>(container.get_comp());
            if (img.d.editing) continue;
            const bool stillDownloading = std::any_of(
                drawP.droppedDownloadingFiles.begin(), drawP.droppedDownloadingFiles.end(),
                [&](const auto& df) { return df.comp == &(*it); });
            if (stillDownloading || !world.drawData.rMan->get_display_data(img.d.imageID)) {
                ++skippedPendingImages;
                continue;
            }
        }
        if (type == CanvasComponentType::TEXTBOX &&
            static_cast<TextBoxCanvasComponent&>(container.get_comp()).d.editing)
            continue;  // text being typed right now — don't bake the cursor

        // PHASE7: mask shapes aren't artwork — they define the clip and are
        // consumed by the bake (collected here for the clip + erased after).
        if (container.get_comp().is_mask()) {
            maskSources.push_back(it);
            continue;
        }
        sources.push_back(it);
        bytesBefore += container.get_comp().get_memory_size_bytes();
    }

    // Normally need >= 2 components to merge; but baking even a single shape is
    // meaningful when there's a mask to collapse into it (PHASE7).
    const bool enoughToBake = sources.size() >= 2 || (!sources.empty() && !maskSources.empty());
    if (!enoughToBake) {
        Logger::get().log("USERINFO",
            "Flatten: need at least 2 components on the layer (found " +
            std::to_string(sources.size()) + ").");
        return;
    }

    // Artwork far apart (a stray stroke at another scene's zoom, say) would
    // stretch one bake over all of it. So group the sources into clusters of
    // nearby artwork and bake each cluster on its own: two pieces join when
    // the gap between them is no bigger than the larger of them. Ordinary
    // layers come out as a single cluster.
    std::vector<SCollision::AABB<WorldScalar>> srcBounds;
    for (auto& it : sources) srcBounds.push_back(it->obj->get_world_bounds().value());
    auto closeBy = [](const SCollision::AABB<WorldScalar>& p, const SCollision::AABB<WorldScalar>& q) {
        const WorldVec dp = p.dim(), dq = q.dim();
        WorldScalar t = dp.x();
        if (dp.y() > t) t = dp.y();
        if (dq.x() > t) t = dq.x();
        if (dq.y() > t) t = dq.y();
        return !(p.min.x() - q.max.x() > t) && !(q.min.x() - p.max.x() > t) &&
               !(p.min.y() - q.max.y() > t) && !(q.min.y() - p.max.y() > t);
    };
    std::vector<int> clusterOf(sources.size());
    for (size_t i = 0; i < sources.size(); ++i) clusterOf[i] = static_cast<int>(i);
    std::vector<SCollision::AABB<WorldScalar>> clusterBounds = srcBounds;
    for (bool merged = true; merged;) {
        merged = false;
        for (size_t i = 0; i < sources.size() && !merged; ++i) {
            if (clusterOf[i] != static_cast<int>(i)) continue;   // i is not a cluster head
            for (size_t j = i + 1; j < sources.size(); ++j) {
                if (clusterOf[j] != static_cast<int>(j)) continue;
                if (!closeBy(clusterBounds[i], clusterBounds[j])) continue;
                clusterBounds[i].include_aabb_in_bounds(clusterBounds[j]);
                for (auto& co : clusterOf) if (co == static_cast<int>(j)) co = static_cast<int>(i);
                merged = true;
                break;
            }
        }
    }
    std::vector<ClusterBake> bakes;
    {
        std::map<int, size_t> slot;
        for (size_t i = 0; i < sources.size(); ++i) {
            auto [itS, fresh] = slot.emplace(clusterOf[i], bakes.size());
            if (fresh) bakes.emplace_back();
            bakes[itS->second].members.push_back(i);
        }
    }

    // The views the artwork is looked at from: every waypoint (as it fills the
    // current window in reader mode) and the current view. A view "shows" a
    // cluster when they overlap.
    struct View { SCollision::AABB<WorldScalar> box; WorldScalar inv; };
    std::vector<View> views;
    const Vector2f win = cam.viewingArea;
    auto add_view = [&](const CoordSpaceHelper& cs, Vector2f size, double fit) {
        if (!(size.x() > 0.0f && size.y() > 0.0f)) return;
        SCollision::AABB<WorldScalar> box{cs.from_space(Vector2f{0.0f, 0.0f}), cs.from_space(Vector2f{0.0f, 0.0f})};
        for (const Vector2f& q : {Vector2f{size.x(), 0.0f}, Vector2f{0.0f, size.y()}, size}) {
            const WorldVec w = cs.from_space(q);
            box.include_aabb_in_bounds(SCollision::AABB<WorldScalar>{w, w});
        }
        views.push_back({box, scale_inv(cs.inverseScale, 1.0 / fit)});
    };
    add_view(cam.c, win, 1.0);
    if (auto& nodes = world.wpGraph.get_nodes()) {
        for (auto& info : *nodes) {
            const auto ws = info.obj->get_window_size();
            if (ws.x() <= 0 || ws.y() <= 0) continue;
            // Reader mode fits the waypoint's frame to the window.
            const double fit = (win.x() > 0.0f && win.y() > 0.0f)
                ? std::min(win.x() / static_cast<double>(ws.x()), win.y() / static_cast<double>(ws.y())) : 1.0;
            add_view(info.obj->get_coords(), Vector2f{static_cast<float>(ws.x()), static_cast<float>(ws.y())}, fit);
        }
    }

    // Bake scale per cluster: as sharp as the closest view that shows it (a
    // waypoint, or the current view — zoom in before flattening to keep more
    // detail), but no finer than its pieces have detail for: a painted piece's
    // own pixels, or 4x the zoom a stroke was drawn at (so a view of another
    // scene that overlaps a stray stroke can't blow it up). Nothing looks at
    // it: the finest scale its pieces were made at.
    const int maxDim = MAX_BAKE_PX;
    bool anyCapped = false;
    for (auto& cb : bakes) {
        std::optional<SCollision::AABB<WorldScalar>> box;
        std::optional<WorldScalar> native;
        bool hasVector = false;
        for (size_t i : cb.members) {
            if (!box) box = srcBounds[i]; else box->include_aabb_in_bounds(srcBounds[i]);
            auto& container = *sources[i]->obj;
            const auto type = container.get_comp().get_type();
            const WorldScalar inv = container.coords.inverseScale;
            if (!native || inv < native.value()) native = inv;
            if (type != CanvasComponentType::MYPAINTLAYER && type != CanvasComponentType::IMAGE) hasVector = true;
        }
        const WorldScalar finest = hasVector ? scale_inv(native.value(), 0.25) : native.value();
        std::optional<WorldScalar> closest;
        for (const auto& v : views)
            if (SCollision::collide(v.box, box.value()) && (!closest || v.inv < closest.value()))
                closest = v.inv;
        WorldScalar targetInv = closest.value_or(native.value());
        if (targetInv < finest) targetInv = finest;
        const WorldVec dim = box->dim();
        const WorldScalar minInvX = dim.x().divide_double(static_cast<double>(maxDim));
        const WorldScalar minInvY = dim.y().divide_double(static_cast<double>(maxDim));
        if (minInvX > targetInv) { targetInv = minInvX; cb.capped = true; }
        if (minInvY > targetInv) { targetInv = minInvY; cb.capped = true; }
        anyCapped = anyCapped || cb.capped;
        cb.coords = CoordSpaceHelper(box->min, targetInv, 0.0);
        const Vector2f resF = cb.coords.to_space(box->max);
        cb.resolution = Vector2i{
            std::clamp(static_cast<int>(std::ceil(resF.x())), 1, maxDim),
            std::clamp(static_cast<int>(std::ceil(resF.y())), 1, maxDim)};
    }

    // Draw one cluster's region [x0,y0, x0+w,y0+h) (bake pixels) onto `canvas`.
    DrawData baseDD = world.drawData;
    auto draw_region = [&](SkCanvas* canvas, const ClusterBake& cb, const WorldScalar& inv, Vector2f originPx, Vector2i size) {
        DrawData dd = baseDD;
        dd.takingScreenshot = true;   // draw every piece directly, full detail (no screen caches, no LOD)
        dd.cam.c = CoordSpaceHelper(cb.coords.from_space(originPx), inv, 0.0);
        dd.cam.set_viewing_area(size.cast<float>());
        dd.refresh_draw_optimizing_values();
        canvas->save();
        if (!maskSources.empty())
            drawP.drawCache.apply_layer_mask_clip(*editLayer, canvas, dd);
        for (size_t i : cb.members) {
            auto& container = *sources[i]->obj;
            container.draw_with_predraw_data(canvas, dd, container.calculate_predraw_data(dd));
        }
        canvas->restore();
    };
    auto make_surface = [&](Vector2i size) {
        sk_sp<SkSurface> surface = main.create_native_surface(size, false);
        // No graphics context (the headless --recover-canvas test aid): draw on the CPU.
        if (!surface) surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(size.x(), size.y()));
        return surface;
    };
    auto l2 = [](const WorldScalar& v) { const double d = static_cast<double>(v); return d > 0.0 ? std::log2(d) : 0.0; };

    // What it will cost: draw each cluster at 1/16 scale, where a 4x4 block is
    // one stored tile, and count the blocks with anything in them.
    uint64_t estimate = 0;
    {
        constexpr int DOWN = 16, BLOCK = HVYM::Brushes::LibMyPaintSkiaSurface::kTilePx / DOWN;
        for (const auto& cb : bakes) {
            const Vector2i small{std::max(1, (cb.resolution.x() + DOWN - 1) / DOWN), std::max(1, (cb.resolution.y() + DOWN - 1) / DOWN)};
            sk_sp<SkSurface> surface = make_surface(small);
            SkBitmap bmp;
            if (!surface || !bmp.tryAllocPixels(SkImageInfo::Make(small.x(), small.y(), kRGBA_8888_SkColorType, kUnpremul_SkAlphaType))) {
                estimate += uint64_t(cb.resolution.x()) * cb.resolution.y() * 8;   // can't tell: assume all of it
                continue;
            }
            surface->getCanvas()->clear(SkColor4f{0.0f, 0.0f, 0.0f, 0.0f});
            draw_region(surface->getCanvas(), cb, cb.coords.inverseScale.multiply_double(DOWN), Vector2f{0.0f, 0.0f}, small);
            if (!surface->readPixels(bmp, 0, 0)) continue;
            uint64_t tiles = 0;
            for (int by = 0; by < small.y(); by += BLOCK)
                for (int bx = 0; bx < small.x(); bx += BLOCK) {
                    bool any = false;
                    for (int y = by; y < std::min(by + BLOCK, small.y()) && !any; ++y)
                        for (int x = bx; x < std::min(bx + BLOCK, small.x()); ++x)
                            if (static_cast<const uint8_t*>(bmp.getAddr(x, y))[3] != 0) { any = true; break; }
                    if (any) ++tiles;
                }
            estimate += tiles * TILE_BYTES;
        }
    }
    auto mb = [](uint64_t b) { return std::to_string((b + (1u << 19)) >> 20) + " MB"; };
    Logger::get().log("INFO", "[flatten] \"" + editLayer->get_name() + "\": " + std::to_string(sources.size()) + " pieces in " +
        std::to_string(bakes.size()) + " area(s), now " + mb(bytesBefore) + ", estimated " + mb(estimate));

    if (!confirmed && estimate > CONFIRM_BYTES) {
        drawP.pendingFlatten = DrawingProgram::FlattenPlan{editLayer->get_name(), bytesBefore, estimate, sources.size()};
        return;
    }

    // Bake each cluster in CHUNK_PX squares, each into its own painted
    // component (which keeps only tiles with something in them; empty squares
    // are dropped).
    sk_sp<SkSurface> chunkSurface;
    SkBitmap chunk;
    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    auto fail = [&](const std::string& why) {
        Logger::get().log("WORLDFATAL", "Flatten: " + why);
        for (auto& tp : toPlace) delete tp.second;
    };
    uint64_t bytesAfter = 0;
    size_t piecesMade = 0;
    for (const auto& cb : bakes) {
        CanvasComponentContainer::ObjInfoIterator anchor = sources[cb.members.front()];
        for (size_t i : cb.members)
            if (sources[i]->pos > anchor->pos) anchor = sources[i];
        uint64_t bytes = 0;

        for (int y0 = 0; y0 < cb.resolution.y(); y0 += CHUNK_PX) {
            for (int x0 = 0; x0 < cb.resolution.x(); x0 += CHUNK_PX) {
                const Vector2i size{std::min(CHUNK_PX, cb.resolution.x() - x0), std::min(CHUNK_PX, cb.resolution.y() - y0)};
                if (!chunkSurface) {
                    chunkSurface = make_surface(Vector2i{CHUNK_PX, CHUNK_PX});
                    if (!chunkSurface) return fail("could not create a render surface.");
                    // Read back as 8bpc UNPREMULTIPLIED RGBA — what import_from_bitmap expects.
                    if (!chunk.tryAllocPixels(SkImageInfo::Make(CHUNK_PX, CHUNK_PX, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType)))
                        return fail("could not allocate the readback bitmap.");
                }
                SkCanvas* canvas = chunkSurface->getCanvas();
                canvas->clear(SkColor4f{0.0f, 0.0f, 0.0f, 0.0f});
                canvas->save();
                canvas->clipRect(SkRect::MakeWH(static_cast<float>(size.x()), static_cast<float>(size.y())));
                draw_region(canvas, cb, cb.coords.inverseScale, Vector2f{static_cast<float>(x0), static_cast<float>(y0)}, size);
                canvas->restore();
                SkBitmap part;
                if (!chunk.extractSubset(&part, SkIRect::MakeWH(size.x(), size.y())) || !chunkSurface->readPixels(part, 0, 0))
                    return fail("readback (readPixels) failed.");
                auto* piece = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::MYPAINTLAYER);
                piece->coords = CoordSpaceHelper(cb.coords.from_space(Vector2f{static_cast<float>(x0), static_cast<float>(y0)}),
                                                 cb.coords.inverseScale, 0.0);
                auto& layer = static_cast<MyPaintLayerCanvasComponent&>(piece->get_comp());
                layer.surface().import_from_bitmap(part, 0, 0);
                if (layer.surface().allocated_tile_count() == 0) { delete piece; continue; }   // nothing here
                layer.mark_dirty();
                bytes += layer.get_memory_size_bytes();
                toPlace.emplace_back(anchor, piece);   // owned by toPlace from here (fail deletes it)
                ++piecesMade;
            }
        }
        bytesAfter += bytes;
        Logger::get().log("INFO", "[flatten] area of " + std::to_string(cb.members.size()) + " piece(s): " +
            std::to_string(cb.resolution.x()) + "x" + std::to_string(cb.resolution.y()) + " px at 2^" + std::to_string(l2(cb.coords.inverseScale)) +
            " (view 2^" + std::to_string(l2(cam.c.inverseScale)) + "), " + mb(bytes) + (cb.capped ? ", capped" : ""));
    }

    const auto placed = drawP.layerMan.add_many_components_to_specific_layer(*editLayer, toPlace);
    for (auto& pit : placed)
        pit->obj->commit_update(drawP);

    std::vector<CanvasComponentContainer::ObjInfo*> toErase;
    toErase.reserve(sources.size() + maskSources.size());
    for (auto& it : sources) toErase.push_back(&(*it));
    for (auto& it : maskSources) toErase.push_back(&(*it));   // PHASE7: masks consumed by the bake
    drawP.layerMan.erase_component_container(toErase);

    std::string note = " Now " + std::to_string(piecesMade) + " painted pieces, " + mb(bytesAfter) + " (was " + mb(bytesBefore) + ").";
    if (bakes.size() > 1)
        note += " The layer has artwork in " + std::to_string(bakes.size()) +
                " places far apart; each was baked as its own image.";
    if (anyCapped)
        note += " Region very large — baked at reduced resolution.";
    if (skippedPendingImages)
        note += " Skipped " + std::to_string(skippedPendingImages) + " still-loading image(s).";
    Logger::get().log("USERINFO", "Flattened " + std::to_string(sources.size()) + " components." + note);
}

namespace {

// The bakeable content of one layer for a Merge Down: visual components to
// draw (z-ascending) + mask shapes to clip with.
struct MergeLayerBake {
    std::vector<CanvasComponentContainer::ObjInfoIterator> sources;   // z-ascending
    std::vector<CanvasComponentContainer::ObjInfoIterator> masks;     // clip shapes
};

}  // namespace

bool merge_down_baked(DrawingProgram& drawP,
                      DrawingProgramLayerListItem& upper,
                      DrawingProgramLayerListItem& lower) {
    auto& world = drawP.world;
    auto& main = world.main;
    const auto& cam = world.drawData.cam;

    // Collect both layers' bakeable content, accumulating the merged bounds and
    // finest raster scale across the pair (the bake must resolve the sharpest
    // source on either layer). Mirrors flatten_layer's skip-list, but where
    // flatten leaves un-bakeable items behind on the surviving layer, a merge
    // CONSUMES the layer — so anything that can't be baked (still downloading,
    // mid-edit) would be lost, and we REFUSE rather than silently skip. A
    // lambda (not a free helper) so it keeps merge_down_baked's friend access
    // to DrawingProgram::droppedDownloadingFiles.
    std::optional<SCollision::AABB<WorldScalar>> mergedAABB;
    std::optional<WorldScalar> finestInverseScale;
    bool hasVectorSource = false;
    auto collect = [&](DrawingProgramLayerListItem& layer, const char* label, MergeLayerBake& out) -> bool {
        auto& components = layer.get_layer().components;
        if (!components) return true;
        for (auto it = components->begin(); it != components->end(); ++it) {
            auto& container = *it->obj;
            const auto type = container.get_comp().get_type();
            // Functional marker, not artwork — left in place by the caller's
            // waypoint guard, never reached here (merge refuses on waypoints).
            if (type == CanvasComponentType::WAYPOINT) continue;
            const auto wb = container.get_world_bounds();
            if (!wb.has_value()) continue;
            if (type == CanvasComponentType::IMAGE) {
                auto& img = static_cast<ImageCanvasComponent&>(container.get_comp());
                const bool stillDownloading = std::any_of(
                    drawP.droppedDownloadingFiles.begin(), drawP.droppedDownloadingFiles.end(),
                    [&](const auto& df) { return df.comp == &(*it); });
                if (img.d.editing || stillDownloading ||
                    !world.drawData.rMan->get_display_data(img.d.imageID)) {
                    Logger::get().log("USERINFO",
                        std::string("Merge Down: the ") + label +
                        " layer has an image still loading or being cropped — finish that first.");
                    return false;
                }
            }
            if (type == CanvasComponentType::TEXTBOX &&
                static_cast<TextBoxCanvasComponent&>(container.get_comp()).d.editing) {
                Logger::get().log("USERINFO",
                    std::string("Merge Down: the ") + label +
                    " layer has a text box being edited — finish typing first.");
                return false;
            }

            if (container.get_comp().is_mask()) {
                out.masks.push_back(it);
                continue;
            }

            out.sources.push_back(it);
            if (!mergedAABB) mergedAABB = wb.value();
            else mergedAABB->include_aabb_in_bounds(wb.value());
            if (type == CanvasComponentType::MYPAINTLAYER || type == CanvasComponentType::IMAGE) {
                const WorldScalar inv = container.coords.inverseScale;
                if (!finestInverseScale || inv < finestInverseScale.value())
                    finestInverseScale = inv;
            } else {
                hasVectorSource = true;
            }
        }
        return true;
    };

    MergeLayerBake lowerBake, upperBake;
    if (!collect(lower, "lower", lowerBake)) return false;
    if (!collect(upper, "upper", upperBake)) return false;

    // The point of this path is to preserve the UPPER layer's blend — if it has
    // no paintable content, there's nothing to bake. Refuse rather than
    // needlessly rasterize the lower layer (the artist can just delete the
    // empty blend layer).
    if (upperBake.sources.empty()) {
        Logger::get().log("USERINFO",
            "Merge Down: the upper layer has no paintable content to merge (delete it instead).");
        return false;
    }
    if (!mergedAABB) {
        Logger::get().log("USERINFO", "Merge Down: nothing to bake.");
        return false;
    }

    // Bake scale — identical rules to flatten_layer: never coarser than the
    // finest raster source, never coarser than the current zoom once vectors
    // are in the mix (WYSIWYG floor), and coarsened only if the bitmap would
    // exceed the per-axis cap.
    const int maxFlattenDim = std::max(MAXIMUM_FLATTEN_SIZE_PX, 256);
    const WorldVec dim = mergedAABB->dim();
    WorldScalar targetInv = finestInverseScale.value_or(cam.c.inverseScale);
    if (hasVectorSource && cam.c.inverseScale < targetInv)
        targetInv = cam.c.inverseScale;
    const WorldScalar minInvX = dim.x().divide_double(static_cast<double>(maxFlattenDim));
    const WorldScalar minInvY = dim.y().divide_double(static_cast<double>(maxFlattenDim));
    bool downsampled = false;
    if (minInvX > targetInv) { targetInv = minInvX; downsampled = true; }
    if (minInvY > targetInv) { targetInv = minInvY; downsampled = true; }

    const CoordSpaceHelper targetCoords(mergedAABB->min, targetInv, 0.0);
    const Vector2f resF = targetCoords.to_space(mergedAABB->max);
    Vector2i resolution{
        std::clamp(static_cast<int>(std::ceil(resF.x())), 1, maxFlattenDim),
        std::clamp(static_cast<int>(std::ceil(resF.y())), 1, maxFlattenDim)};

    sk_sp<SkSurface> surface = main.create_native_surface(resolution, false);
    if (!surface) {
        Logger::get().log("WORLDFATAL", "Merge Down: could not create a render surface.");
        return false;
    }
    SkCanvas* canvas = surface->getCanvas();
    canvas->clear(SkColor4f{0.0f, 0.0f, 0.0f, 0.0f});

    DrawData dd = world.drawData;
    dd.takingScreenshot = true;   // draw every piece directly, full detail (no screen caches, no LOD)
    dd.cam.c = targetCoords;
    dd.cam.set_viewing_area(resolution.cast<float>());
    dd.refresh_draw_optimizing_values();

    auto draw_layer = [&](DrawingProgramLayerListItem& layer, const MergeLayerBake& bake) {
        canvas->save();
        if (!bake.masks.empty())
            drawP.drawCache.apply_layer_mask_clip(layer, canvas, dd);
        for (auto& it : bake.sources) {
            auto& container = *it->obj;
            container.draw_with_predraw_data(canvas, dd, container.calculate_predraw_data(dd));
        }
        canvas->restore();
    };

    // Lower layer = backdrop. The caller guarantees it's default alpha +
    // Source-Over, so drawing it straight onto the cleared surface reproduces
    // its live compositing over an empty backdrop.
    draw_layer(lower, lowerBake);

    // Upper layer composited with ITS alpha + blend mode — byte-for-byte the
    // saveLayer the live renderer uses (DrawingProgramLayerListItem::draw).
    SkPaint upperPaint;
    upperPaint.setAlphaf(upper.get_alpha());
    upperPaint.setBlendMode(serialized_blend_mode_to_sk_blend_mode(upper.get_blend_mode()));
    canvas->saveLayer(nullptr, &upperPaint);
    draw_layer(upper, upperBake);
    canvas->restore();

    // Read back as 8bpc UNPREMULTIPLIED RGBA (what import_from_bitmap expects).
    SkBitmap baked;
    if (!baked.tryAllocPixels(SkImageInfo::Make(
            resolution.x(), resolution.y(),
            kRGBA_8888_SkColorType, kUnpremul_SkAlphaType))) {
        Logger::get().log("WORLDFATAL", "Merge Down: could not allocate readback bitmap.");
        return false;
    }
    if (!surface->readPixels(baked, 0, 0)) {
        Logger::get().log("WORLDFATAL", "Merge Down: readback (readPixels) failed.");
        return false;
    }

    auto* merged = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::MYPAINTLAYER);
    merged->coords = targetCoords;
    auto& mergedLayer = static_cast<MyPaintLayerCanvasComponent&>(merged->get_comp());
    mergedLayer.surface().import_from_bitmap(baked, 0, 0);
    mergedLayer.mark_dirty();

    // Place the single baked raster on top of the lower layer, then erase every
    // component that went into the bake (from BOTH layers). Place-before-erase
    // reuses the same undo machinery as flatten (place-undo + erase-undo); the
    // caller then removes the now-empty upper layer (its own delete-undo).
    std::vector<std::pair<CanvasComponentContainer::ObjInfoIterator, CanvasComponentContainer*>> toPlace;
    toPlace.emplace_back(lower.get_layer().components->end(), merged);
    const auto placed = drawP.layerMan.add_many_components_to_specific_layer(lower, toPlace);
    for (auto& pit : placed)
        pit->obj->commit_update(drawP);

    std::vector<CanvasComponentContainer::ObjInfo*> toErase;
    toErase.reserve(lowerBake.sources.size() + lowerBake.masks.size() +
                    upperBake.sources.size() + upperBake.masks.size());
    for (auto& it : lowerBake.sources) toErase.push_back(&(*it));
    for (auto& it : lowerBake.masks)   toErase.push_back(&(*it));
    for (auto& it : upperBake.sources) toErase.push_back(&(*it));
    for (auto& it : upperBake.masks)   toErase.push_back(&(*it));
    drawP.layerMan.erase_component_container(toErase);

    std::string note;
    if (downsampled)
        note = " Region large — baked at reduced resolution.";
    Logger::get().log("USERINFO",
        "Merged '" + upper.get_name() + "' down into '" + lower.get_name() +
        "' as a baked raster (blend mode preserved)." + note);
    return true;
}

#else  // !HVYM_HAS_LIBMYPAINT

void flatten_layer(DrawingProgram&, bool) {
    // The merged result is a libmypaint surface (raster-erasable), so
    // flatten as a whole is gated on the ink feature.
    Logger::get().log("USERINFO", "Flatten: custom ink isn't available in this build.");
}

bool merge_down_baked(DrawingProgram&, DrawingProgramLayerListItem&, DrawingProgramLayerListItem&) {
    // The baked result is a libmypaint surface (raster-erasable), so the
    // blend-aware merge is gated on the ink feature like flatten.
    Logger::get().log("USERINFO",
        "Merge Down: merging a layer with a non-default blend mode bakes to a raster, which needs the custom-ink build.");
    return false;
}

#endif

}  // namespace RasterFlatten
