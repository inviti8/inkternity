#include "../../Diagnostics/RenderStats.hpp"
#include <Helpers/Logger.hpp>
#include <chrono>
#include "../../CanvasComponents/CanvasComponentContainer.hpp"
#include <include/core/SkSurface.h>
#include <functional>
#include "DrawingProgramLayerListItem.hpp"
#include "DrawingProgramLayerFolder.hpp"
#include <cereal/types/string.hpp>
#include "DrawingProgramLayer.hpp"
#include "../DrawingProgram.hpp"
#include "../../MainProgram.hpp"
#include "../../ReaderMode/ReaderMode.hpp"
#include "../../World.hpp"
#include "../../CanvasComponents/ParticleCanvasComponent.hpp"
#include "SerializedBlendMode.hpp"

using namespace NetworkingObjects;

void DrawingProgramLayerListItemUndoData::scale_up(const WorldScalar& scaleUpAmount) {
    // Group anchor is a world coordinate and refScale is a world-per-screen
    // scale — both rescale with the canvas; depth is dimensionless.
    metaInfo.parallaxAnchorX = metaInfo.parallaxAnchorX * scaleUpAmount;
    metaInfo.parallaxAnchorY = metaInfo.parallaxAnchorY * scaleUpAmount;
    metaInfo.parallaxRefScale = metaInfo.parallaxRefScale * scaleUpAmount;
    if(folderData) {
        for(auto& l : folderData.value())
            l.scale_up(scaleUpAmount);
    }
    else {
        for(auto& c : layerData.value())
            c.copyData->scale_up(scaleUpAmount);
    }
}

DrawingProgramLayerListItem::DrawingProgramLayerListItem() {}

DrawingProgramLayerListItem::DrawingProgramLayerListItem(NetworkingObjects::NetObjManager& netObjMan, const std::string& initName, bool isFolder, LayerKind initKind) {
    if(isFolder) {
        folderData = std::make_unique<DrawingProgramLayerFolder>();
        folderData->folderList = netObjMan.make_obj<NetworkingObjects::NetObjOrderedList<DrawingProgramLayerListItem>>();
    }
    else {
        layerData = std::make_unique<DrawingProgramLayer>();
        layerData->components = netObjMan.make_obj<CanvasComponentContainer::NetList>();
    }
    nameData = netObjMan.make_obj<NameData>();
    nameData->name = initName;
    displayData = netObjMan.make_obj<DisplayData>();
    kind = initKind;
}

DrawingProgramLayerListItem::DrawingProgramLayerListItem(World& w, const DrawingProgramLayerListItemUndoData& initData) {
    if(initData.folderData) {
        auto& initFolderList = initData.folderData.value();
        folderData = std::make_unique<DrawingProgramLayerFolder>();
        folderData->folderList = w.netObjMan.make_obj<NetworkingObjects::NetObjOrderedList<DrawingProgramLayerListItem>>();
        w.undo.register_new_netid_to_existing_undoid(initData.containerUndoID, folderData->folderList.get_net_id());
        for(auto& initFolder : initFolderList) {
            auto it = folderData->folderList->emplace_back_direct(folderData->folderList, w, initFolder);
            w.undo.register_new_netid_to_existing_undoid(initFolder.undoID, it->obj.get_net_id());
        }
    }
    else {
        auto& initComponentList = initData.layerData.value();
        layerData = std::make_unique<DrawingProgramLayer>();
        layerData->components = w.netObjMan.make_obj<CanvasComponentContainer::NetList>();
        w.undo.register_new_netid_to_existing_undoid(initData.containerUndoID, layerData->components.get_net_id());
        for(auto& initComponent : initComponentList) {
            auto it = layerData->components->emplace_back_direct(layerData->components, w.netObjMan, *initComponent.copyData);
            w.undo.register_new_netid_to_existing_undoid(initComponent.undoID, it->obj.get_net_id());
        }
    }
    nameData = w.netObjMan.make_obj<NameData>();
    nameData->name = initData.metaInfo.name;
    displayData = w.netObjMan.make_obj<DisplayData>();
    displayData->alpha = initData.metaInfo.alpha;
    displayData->blendMode = initData.metaInfo.blendMode;
}

DrawingProgramLayerListItemUndoData DrawingProgramLayerListItem::get_undo_data(WorldUndoManager& u) const {
    DrawingProgramLayerListItemUndoData toRet;
    toRet.metaInfo.name = nameData->name;
    toRet.metaInfo.blendMode = displayData->blendMode;
    toRet.metaInfo.alpha = displayData->alpha;
    if(folderData) {
        toRet.containerUndoID = u.get_undoid_from_netid(folderData->folderList.get_net_id());
        toRet.folderData = std::vector<DrawingProgramLayerListItemUndoData>();
        auto& folderListToRet = toRet.folderData.value();
        for(auto& f : *folderData->folderList) {
            folderListToRet.emplace_back(f.obj->get_undo_data(u));
            folderListToRet.back().undoID = u.get_undoid_from_netid(f.obj.get_net_id());
        }
    }
    else {
        toRet.containerUndoID = u.get_undoid_from_netid(layerData->components.get_net_id());
        toRet.layerData = std::vector<DrawingProgramComponentUndoData>();
        auto& layerListToRet = toRet.layerData.value();
        for(auto& c : *layerData->components)
            layerListToRet.emplace_back(u.get_undoid_from_netid(c.obj.get_net_id()), c.obj->get_data_copy());
    }
    return toRet;
}

DrawingProgramLayerListItem* DrawingProgramLayerListItem::deep_copy(NetObjManager& netObjMan) const {
    // Mirrors the (netObjMan, name, isFolder) + undoData constructors, but copies
    // from a LIVE item and keeps EVERY field (the undoData path is lossy for
    // folder-mode state). New objects get fresh ids via make_obj / get_data_copy.
    // Children are attached with push_back_and_send_create — the same net pattern
    // the undo-redo rebuild uses (send is a no-op offline; when hosting, the
    // parent's own create message re-serializes the whole subtree on insert).
    auto* c = new DrawingProgramLayerListItem();
    c->kind = kind;
    c->nameData = netObjMan.make_obj<NameData>();
    c->nameData->name = nameData->name;
    c->displayData = netObjMan.make_obj<DisplayData>();
    *c->displayData = *displayData;   // alpha/visible/blend/parallax/flip-book/anim-fx
    if(motionPath) {
        c->motionPath = netObjMan.make_obj<MotionPath>();
        *c->motionPath = *motionPath;
    }
    if(folderData) {
        c->folderData = std::make_unique<DrawingProgramLayerFolder>();
        c->folderData->folderList = netObjMan.make_obj<NetworkingObjects::NetObjOrderedList<DrawingProgramLayerListItem>>();
        c->folderData->isFolderOpen = folderData->isFolderOpen;
        for(auto& childInfo : *folderData->folderList) {
            DrawingProgramLayerListItem* childCopy = childInfo.obj->deep_copy(netObjMan);
            c->folderData->folderList->push_back_and_send_create(c->folderData->folderList, childCopy);
        }
    }
    else {
        c->layerData = std::make_unique<DrawingProgramLayer>();
        c->layerData->components = netObjMan.make_obj<CanvasComponentContainer::NetList>();
        for(auto& compInfo : *layerData->components) {
            auto copyData = compInfo.obj->get_data_copy();
            CanvasComponentContainer* compCopy = new CanvasComponentContainer(netObjMan, *copyData);
            c->layerData->components->push_back_and_send_create(c->layerData->components, compCopy);
        }
    }
    return c;
}

void DrawingProgramLayerListItem::reassign_netobj_ids_call() {
    if(folderData)
        folderData->folderList.reassign_ids();
    else
        layerData->components.reassign_ids();
    nameData.reassign_ids();
    displayData.reassign_ids();
    if(motionPath)
        motionPath.reassign_ids();
}

void DrawingProgramLayerListItem::set_to_erase() {
    if(folderData)
        folderData->set_to_erase();
    else
        layerData->set_to_erase();
}

void DrawingProgramLayerListItem::set_component_list_callbacks(DrawingProgramLayerManager &layerMan) {
    if(folderData)
        folderData->set_component_list_callbacks(layerMan);
    else
        layerData->set_component_list_callbacks(*this, layerMan);
}

void DrawingProgramLayerListItem::get_flattened_component_list(std::vector<CanvasComponentContainer::ObjInfo*>& objList) const {
    if(folderData)
        folderData->get_flattened_component_list(objList);
    else
        layerData->get_flattened_component_list(objList);
}

void DrawingProgramLayerListItem::get_flattened_layer_list(std::vector<DrawingProgramLayerListItem*>& objList) {
    if(folderData) {
        for(auto& c : *folderData->folderList)
            c.obj->get_flattened_layer_list(objList);
    }
    else
        objList.emplace_back(this);
}

void DrawingProgramLayerListItem::get_flattened_static_layer_list(std::vector<DrawingProgramLayerListItem*>& objList) {
    if(folderData) {
        if(is_flipbook_group() || is_anim_fx_group() || is_parallax_group()) return;
        for(auto& c : *folderData->folderList)
            c.obj->get_flattened_static_layer_list(objList);
    }
    else
        objList.emplace_back(this);
}

uint32_t DrawingProgramLayerListItem::get_component_count() const {
    if(folderData) {
        uint32_t toRet = 0;
        for(auto& c : *folderData->folderList)
            toRet += c.obj->get_component_count();
        return toRet;
    }
    else
        return layerData->components->size();
}

uint64_t DrawingProgramLayerListItem::get_total_memory_bytes() const {
    uint64_t toRet = 0;
    if(folderData) {
        for(auto& c : *folderData->folderList)
            toRet += c.obj->get_total_memory_bytes();
    }
    else if(layerData->components) {
        for(auto& p : *layerData->components)
            toRet += p.obj->get_comp().get_memory_size_bytes();
    }
    return toRet;
}

void DrawingProgramLayerListItem::scale_up(const WorldScalar& scaleUpAmount) {
    // World rescale moves every world coordinate — the group anchor and its
    // reference scale included. Depth is a dimensionless ratio and stays put.
    if(displayData) {
        displayData->parallaxAnchorX = displayData->parallaxAnchorX * scaleUpAmount;
        displayData->parallaxAnchorY = displayData->parallaxAnchorY * scaleUpAmount;
        displayData->parallaxRefScale = displayData->parallaxRefScale * scaleUpAmount;
    }
    if(folderData)
        folderData->scale_up(scaleUpAmount);
    else
        layerData->scale_up(scaleUpAmount);
}

bool DrawingProgramLayerListItem::is_folder() const {
    return folderData != nullptr;
}

DrawingProgramLayerFolder& DrawingProgramLayerListItem::get_folder() const {
    return *folderData;
}

DrawingProgramLayer& DrawingProgramLayerListItem::get_layer() const {
    return *layerData;
}

void DrawingProgramLayerListItem::load_file(cereal::PortableBinaryInputArchive& a, VersionNumber version, DrawingProgramLayerManager& layerMan) {
    nameData = layerMan.drawP.world.netObjMan.make_obj<NameData>();
    a(*nameData);

    displayData = layerMan.drawP.world.netObjMan.make_obj<DisplayData>();
    if(version >= VersionNumber(0, 39, 0))
        a(*displayData);  // Current layout: + flip-book play/stop events (EVENTS.md)
    else if(version >= VersionNumber(0, 31, 0)) {
        // INFPNT000032-39 (0.31-0.38): everything up to autoTriggerMinScreenPx,
        // but no flip-book event ids. Read the thirteen explicitly.
        a(displayData->alpha, displayData->visible, displayData->blendMode,
          displayData->parallaxDepth, displayData->parallaxAnchorX, displayData->parallaxAnchorY,
          displayData->parallaxRefScale,
          displayData->flipbookFps, displayData->flipbookPlayStyle, displayData->flipbookTriggerMode,
          displayData->flipbookInvert, displayData->animFxGroup, displayData->autoTriggerMinScreenPx);
    }
    else if(version >= VersionNumber(0, 29, 0)) {
        // INFPNT000030-31 (0.29-0.30): parallax + flip-book + animFxGroup, but
        // no autoTriggerMinScreenPx. Read the twelve explicitly so the stream
        // stays aligned; autoTriggerMinScreenPx keeps its default (0 = disabled).
        a(displayData->alpha, displayData->visible, displayData->blendMode,
          displayData->parallaxDepth, displayData->parallaxAnchorX, displayData->parallaxAnchorY,
          displayData->parallaxRefScale,
          displayData->flipbookFps, displayData->flipbookPlayStyle, displayData->flipbookTriggerMode,
          displayData->flipbookInvert, displayData->animFxGroup);
    }
    else if(version >= VersionNumber(0, 27, 0)) {
        // INFPNT000028-29 (0.27-0.28): parallax + flip-book fields, but no
        // animFxGroup. Read the eleven explicitly so the stream stays aligned;
        // animFxGroup keeps its default (false).
        a(displayData->alpha, displayData->visible, displayData->blendMode,
          displayData->parallaxDepth, displayData->parallaxAnchorX, displayData->parallaxAnchorY,
          displayData->parallaxRefScale,
          displayData->flipbookFps, displayData->flipbookPlayStyle, displayData->flipbookTriggerMode,
          displayData->flipbookInvert);
    }
    else if(version >= VersionNumber(0, 20, 0)) {
        // PARALLAX-SCENES layout (INFPNT000021-27, 0.20-0.26): parallax fields
        // present, but no flip-book fields. Read the seven explicitly to keep
        // the stream aligned; flip-book fields keep their defaults (fps 0 =
        // not a flip-book group).
        a(displayData->alpha, displayData->visible, displayData->blendMode,
          displayData->parallaxDepth, displayData->parallaxAnchorX, displayData->parallaxAnchorY,
          displayData->parallaxRefScale);
    }
    else if(version >= VersionNumber(0, 12, 0)) {
        // INFPNT000013-20: parallax depth + per-layer anchor present, but no
        // refScale. Consume those six fields to keep the stream aligned;
        // refScale stays 0 → parallax inactive. Per the no-back-compat
        // decision (zynx, 2026-06-22) the old per-layer anchor is NOT
        // migrated to a group — depth survives but renders flat until the
        // layer is put in a parallax group.
        a(displayData->alpha, displayData->visible, displayData->blendMode,
          displayData->parallaxDepth, displayData->parallaxAnchorX, displayData->parallaxAnchorY);
    }
    else {
        // Pre-INFPNT000013 files stored only these three fields (no
        // parallax). Reading them individually replicates the old
        // struct's byte layout exactly; parallax stays at zero defaults.
        a(displayData->alpha, displayData->visible, displayData->blendMode);
    }

    if(version >= VersionNumber(0, 8, 0)) {
        uint8_t kindByte;
        a(kindByte);
        kind = static_cast<LayerKind>(kindByte);
    }
    // Pre-0.8 layers stay LayerKind::DEFAULT (the ctor default).

    // MOTION-PATH.md (INFPNT000029 / 0.28.0): optional animation path. Older
    // files have none → motionPath stays null.
    if(version >= VersionNumber(0, 28, 0)) {
        bool hasMotionPath;
        a(hasMotionPath);
        if(hasMotionPath) {
            motionPath = layerMan.drawP.world.netObjMan.make_obj<MotionPath>();
            a(*motionPath);
        }
    }

    bool isFolder;
    a(isFolder);
    if(isFolder) {
        folderData = std::make_unique<DrawingProgramLayerFolder>();
        folderData->load_file(a, version, layerMan);
    }
    else {
        layerData = std::make_unique<DrawingProgramLayer>();
        layerData->load_file(a, version, layerMan);
    }
}

void DrawingProgramLayerListItem::save_file(cereal::PortableBinaryOutputArchive& a) const {
    a(*nameData);
    a(*displayData);
    a(static_cast<uint8_t>(kind));
    // MOTION-PATH.md (INFPNT000029 / 0.28.0): optional per-folder animation path.
    bool hasMotionPath = static_cast<bool>(motionPath);
    a(hasMotionPath);
    if(hasMotionPath)
        a(*motionPath);
    a(static_cast<bool>(folderData));
    if(folderData)
        folderData->save_file(a);
    else
        layerData->save_file(a);
}

void DrawingProgramLayerListItem::get_used_resources(std::unordered_set<NetworkingObjects::NetObjID>& resourceSet) const {
    if(folderData)
        folderData->get_used_resources(resourceSet);
    else
        layerData->get_used_resources(resourceSet);
}

void DrawingProgramLayerListItem::draw(SkCanvas* canvas, const DrawData& drawData) const {
    // Reader mode hides SKETCH-kind layers (raster-only rough scratch
    // surface; not part of the published comic). COLOR + INK + DEFAULT
    // render normally.
    if(kind == LayerKind::SKETCH && drawData.main && drawData.main->world && drawData.main->world->readerMode.is_active())
        return;
    if(displayData->visible) {
        // PARALLAX-SCENES (docs/design/PARALLAX-SCENES.md §3/§5): parallax is
        // group-anchored. A parallax-group FOLDER injects its anchor/scale
        // into the subtree; each depth!=0 LAYER inside renders through a
        // derived camera pulled toward that anchor. Pure world-space
        // translation → affine → works for the SVG path too.
        const DrawData* dd = &drawData;
        std::optional<DrawData> derived;
        if(folderData) {
            if(is_parallax_group()) {
                // Nearest ancestor wins: a nested group fully replaces the
                // context for its own subtree.
                derived = drawData;
                derived->parallaxGroup.active = true;
                derived->parallaxGroup.anchorX = displayData->parallaxAnchorX;
                derived->parallaxGroup.anchorY = displayData->parallaxAnchorY;
                derived->parallaxGroup.refScale = displayData->parallaxRefScale;
                dd = &derived.value();
            }
        }
        else if(displayData->parallaxDepth != 0.0f && drawData.parallaxGroup.active) {
            // derived.pos = anchor + (cam.pos − anchor)·(1 − pull), where
            //   pull = r·(1 − f(d)),  f(d) = 1/(1+d),  r = min(1, invScale/refScale)
            // The min(1,·) clamp freezes the on-screen magnitude once zoomed
            // in past the scene scale; the zoomed-out branch (r==1) reduces to
            // the original parallax law (offset diminishes with distance).
            // Zoom and rotation are deliberately untouched (uniform → no
            // parallax). NB: scale the WorldVec delta with a direct WorldScalar
            // multiply, NOT divide_double/multiply_double — those invert their
            // argument for |a|<1 (wrong scaling), which is exactly our range.
            const double depth = static_cast<double>(displayData->parallaxDepth);
            const double f = 1.0 / (1.0 + depth);
            double r = static_cast<double>(drawData.cam.c.inverseScale / drawData.parallaxGroup.refScale);
            if(!(r < 1.0)) r = 1.0;   // r = min(1, ratio); also pins inf/NaN to 1
            if(r < 0.0) r = 0.0;
            const WorldScalar keep{1.0 - r * (1.0 - f)};
            const WorldScalar& ax = drawData.parallaxGroup.anchorX;
            const WorldScalar& ay = drawData.parallaxGroup.anchorY;
            derived = drawData;
            derived->cam.c.pos = WorldVec{
                ax + (drawData.cam.c.pos.x() - ax) * keep,
                ay + (drawData.cam.c.pos.y() - ay) * keep};
            derived->refresh_draw_optimizing_values();
            dd = &derived.value();
        }

        const bool isolate = !drawData.isSVGRender && needs_isolation();
        if(isolate) {
            SkPaint layerPaint;
            layerPaint.setAlphaf(displayData->alpha);
            layerPaint.setBlendMode(serialized_blend_mode_to_sk_blend_mode(displayData->blendMode));
            canvas->saveLayer(nullptr, &layerPaint);
        }

        if(folderData) {
            // PHASE10 Feature B — a flip-book group draws one frame at a time
            // (chosen by its runtime frameIndex), not the full composite. Only
            // reachable on the direct-draw path (the cache is bypassed while a
            // flip-book is live — see DrawingProgramLayerManager::any_visible_flipbook_layer).
            if(is_flipbook_group() && folderData->frame_count() > 1) {
                // MOTION-PATH.md P3 — if a motion path exists, the whole group
                // travels it (translate + scale) as it plays. At progress 0 the
                // sample is the start node + scale from node 0, so the transform
                // is identity (no offset) — static/editing looks unchanged.
                MotionPath* mp = get_motion_path();
                if(mp && mp->points.size() >= 2) {
                    const MotionPath::Sample smp = mp->sample(mp->pathProgress);
                    const Vector2f startScr = dd->cam.c.to_space(mp->coords.from_space(mp->points[0]));
                    const Vector2f curScr   = dd->cam.c.to_space(mp->coords.from_space(smp.pos));
                    const Vector2f delta = curScr - startScr;
                    canvas->save();
                    // Rotate (along-tangent) + scale about the current sample
                    // position, then shift the frame so its origin (node 0) follows
                    // the sampled point.
                    canvas->translate(curScr.x(), curScr.y());
                    canvas->rotate(smp.rotationDeg);
                    canvas->scale(smp.scale, smp.scale);
                    canvas->translate(-curScr.x(), -curScr.y());
                    canvas->translate(delta.x(), delta.y());
                    folderData->draw_flipbook_frame(canvas, *dd);
                    canvas->restore();
                }
                else
                    folderData->draw_flipbook_frame(canvas, *dd);
            }
            else
                folderData->draw(canvas, *dd);
        }
        else {
            // PHASE7: this is the direct draw path (screenshots, SVG export, and
            // the parallax bypass) — apply the layer's mask clip here too, not
            // just in the cached compositor. Own save/restore so it's scoped even
            // on the SVG path (which skips the saveLayer above).
            canvas->save();
            if(drawData.main && drawData.main->world)
                drawData.main->world->drawProg.drawCache.apply_layer_mask_clip(*this, canvas, *dd);
            const auto t0 = std::chrono::steady_clock::now();
            if(!draw_from_reader_cache(canvas, *dd))
                layerData->draw(canvas, *dd);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if(ms > 150.0 && !drawData.takingScreenshot)
                Logger::get().log("INFO", "[draw] layer \"" + get_name() + "\" took " + std::to_string(static_cast<int>(ms)) + " ms");
            canvas->restore();
        }

        if(isolate)
            canvas->restore();
    }
}

bool DrawingProgramLayerListItem::draw_from_reader_cache(SkCanvas* canvas, const DrawData& dd) const {
    if(RenderStats::get().disableDrawCaches) return false;
    if(dd.takingScreenshot || dd.isSVGRender || !dd.main || !dd.main->world) return false;
    const ReaderMode& rm = dd.main->world->readerMode;
    if(!rm.is_active() || !layerData || !layerData->components) { readerCache = ReaderCache{}; return false; }
    if(!canvas->recordingContext()) return false;   // GPU only
    // Heavy and still: only kinds that never change on their own, and enough
    // of them (or a vector group) to be worth an image.
    size_t n = 0;
    bool vectors = false;
    for(auto& ci : *layerData->components) {
        switch(ci.obj->get_comp().get_type()) {
            case CanvasComponentType::MYPAINTLAYER: case CanvasComponentType::BRUSHSTROKE:
            case CanvasComponentType::RECTANGLE: case CanvasComponentType::ELLIPSE:
            case CanvasComponentType::TEXTBOX: case CanvasComponentType::WAYPOINT:
                ++n; break;
            case CanvasComponentType::VECTORGROUP:
                ++n; vectors = true; break;
            default:
                readerCache = ReaderCache{};
                return false;   // images (gifs), particles, rigs: drawn live
        }
    }
    if(n < 16 && !vectors) { readerCache = ReaderCache{}; return false; }

    const CoordSpaceHelper& C = dd.cam.c;
    const Vector2f V = dd.cam.viewingArea;
    if(!(V.x() > 0.0f && V.y() > 0.0f)) return false;
    ReaderCache& rc = readerCache;
    const bool zoomingIn = rc.lastInverseScale && C.inverseScale < rc.lastInverseScale.value();
    rc.lastInverseScale = C.inverseScale;

    // Screen pixels per cached pixel; the screen view's corners in cached pixels.
    // While the camera moves a slightly soft image is fine (fewer redraws);
    // once it settles the image must be at least as sharp as the screen.
    const bool settled = rm.choice_buttons_alpha() > 0.0f;
    auto fits = [&]() {
        if(!rc.image || rc.epoch != rm.content_epoch()) return false;
        const double r = static_cast<double>(rc.cam.inverseScale / C.inverseScale);
        if(!(r <= (settled ? 1.02 : 1.7) && r >= 0.45)) return false;
        for(const Vector2f& p : {Vector2f{0.0f, 0.0f}, Vector2f{V.x(), 0.0f}, Vector2f{0.0f, V.y()}, V}) {
            const Vector2f q = rc.cam.to_space(C.from_space(p));
            if(!(q.x() >= 0.0f && q.y() >= 0.0f && q.x() <= rc.size.x() && q.y() <= rc.size.y())) return false;
        }
        return true;
    };
    if(!fits()) {
        // Zooming in: finer than the screen, little margin. Otherwise (zooming
        // out, panning, still): screen resolution, a wide margin.
        double k = zoomingIn ? 1.3 : 1.0;
        const float m = zoomingIn ? 0.15f : 0.35f;
        constexpr float MAX_SIDE = 6144.0f;
        const float side = std::max(V.x(), V.y()) * (1.0f + 2.0f * m);
        if(side * k > MAX_SIDE) k = MAX_SIDE / side;
        if(k < 0.75) { rc = ReaderCache{}; return false; }   // screen too large to cache sensibly
        const WorldVec origin = C.from_space(Vector2f{-m * V.x(), -m * V.y()});
        const CoordSpaceHelper R(origin, k == 1.0 ? C.inverseScale : C.inverseScale.divide_double(k), C.rotation);
        const Vector2i size{static_cast<int>(std::ceil(V.x() * (1.0f + 2.0f * m) * k)),
                            static_cast<int>(std::ceil(V.y() * (1.0f + 2.0f * m) * k))};
        sk_sp<SkSurface> surf = canvas->makeSurface(SkImageInfo::MakeN32Premul(size.x(), size.y()));
        if(!surf) { rc = ReaderCache{}; return false; }
        DrawData rd = dd;
        rd.cam.c = R;
        rd.cam.set_viewing_area(size.cast<float>());
        rd.refresh_draw_optimizing_values();
        rd.takingScreenshot = true;   // components draw themselves directly (no caches of their own)
        SkCanvas* c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        layerData->draw(c, rd);
        rc.image = surf->makeImageSnapshot();
        rc.cam = R;
        rc.size = size;
        rc.epoch = rm.content_epoch();
        if(!rc.image) return false;
    }
    // Cached pixel q sits at screen C.to_space(R.from_space(q)), a similarity
    // (scale, rotation, offset): take it from three mapped points.
    const float L = static_cast<float>(std::max(rc.size.x(), rc.size.y()));
    const SkPoint src[3] = {{0.0f, 0.0f}, {L, 0.0f}, {0.0f, L}};
    SkPoint dst[3];
    for(int i = 0; i < 3; ++i) {
        const Vector2f q = C.to_space(rc.cam.from_space(Vector2f{src[i].x(), src[i].y()}));
        dst[i] = {q.x(), q.y()};
    }
    const SkMatrix toScreen = SkMatrix::MakeAll(
        (dst[1].x() - dst[0].x()) / L, (dst[2].x() - dst[0].x()) / L, dst[0].x(),
        (dst[1].y() - dst[0].y()) / L, (dst[2].y() - dst[0].y()) / L, dst[0].y(),
        0.0f, 0.0f, 1.0f);
    canvas->save();
    canvas->concat(toScreen);
    canvas->drawImage(rc.image, 0.0f, 0.0f, SkSamplingOptions(SkFilterMode::kLinear));
    canvas->restore();
    return true;
}

bool DrawingProgramLayerListItem::needs_isolation() const {
    if(!displayData || RenderStats::get().disableDrawCaches) return true;
    if(displayData->alpha < 1.0f || displayData->blendMode != SerializedBlendMode::BLEND_SRC_OVER)
        return true;
    if(folderData) {
        // A child with its own blend mode blends with its siblings inside this
        // folder, not with whatever is drawn under the folder.
        std::function<bool(const DrawingProgramLayerListItem&)> blended = [&](const DrawingProgramLayerListItem& f) {
            for(auto& ch : *f.folderData->folderList) {
                if(!ch.obj->displayData || ch.obj->displayData->blendMode != SerializedBlendMode::BLEND_SRC_OVER) return true;
                if(ch.obj->folderData && blended(*ch.obj)) return true;
            }
            return false;
        };
        return blended(*this);
    }
    if(layerData && layerData->components) {
        for(auto& ci : *layerData->components) {
            switch(ci.obj->get_comp().get_type()) {
                case CanvasComponentType::PARTICLE:   // additive sprites
                case CanvasComponentType::SKELETAL:   // slot blend modes
                case CanvasComponentType::ARMATURE:
                    return true;
                default: break;
            }
        }
    }
    return false;
}

void DrawingProgramLayerListItem::set_name(NetworkingObjects::DelayUpdateSerializedClassManager& delayedNetObjMan, const std::string& newName) const {
    if(nameData && nameData->name != newName) {
        nameData->name = newName;
        delayedNetObjMan.send_update_to_all<NameData>(nameData, false);
    }
}

const std::string& DrawingProgramLayerListItem::get_name() const {
    return nameData->name;
}

void DrawingProgramLayerListItem::set_alpha(DrawingProgramLayerManager& layerMan, float newAlpha) const {
    if(displayData && displayData->alpha != newAlpha) {
        displayData->alpha = newAlpha;
        // PERF: an alpha change only affects this layer's own footprint —
        // invalidate just that, not the whole cache (see set_visible).
        layerMan.drawP.drawCache.invalidate_layer_footprint(this);
        layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
    }
}

float DrawingProgramLayerListItem::get_alpha() const {
    return displayData->alpha;
}

void DrawingProgramLayerListItem::set_visible(DrawingProgramLayerManager& layerMan, bool newVisible) const {
    if(displayData && displayData->visible != newVisible) {
        displayData->visible = newVisible;
        // PERF: a visibility / alpha / blend-mode change only affects the screen
        // region this layer's own content covers, so invalidate just that
        // footprint instead of clear_own_cached_surfaces() (which threw away
        // EVERY cached node surface, forcing a full-canvas re-rasterize on each
        // toggle — and once per frame while dragging the alpha slider).
        layerMan.drawP.drawCache.invalidate_layer_footprint(this);
        layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
    }
}

bool DrawingProgramLayerListItem::get_visible() const {
    return displayData->visible;
}

void DrawingProgramLayerListItem::set_blend_mode(DrawingProgramLayerManager& layerMan, SerializedBlendMode newBlendMode) const {
    if(displayData && displayData->blendMode != newBlendMode) {
        displayData->blendMode = newBlendMode;
        // PERF: a blend-mode change only affects this layer's own footprint —
        // invalidate just that, not the whole cache (see set_visible).
        layerMan.drawP.drawCache.invalidate_layer_footprint(this);
        layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
    }
}

SerializedBlendMode DrawingProgramLayerListItem::get_blend_mode() const {
    return displayData->blendMode;
}

void DrawingProgramLayerListItem::set_parallax_depth(DrawingProgramLayerManager& layerMan, float newDepth) const {
    if(!displayData) return;
    newDepth = std::clamp(newDepth, -0.95f, 1000.0f);
    // PARALLAX-SCENES: depth is purely this layer's plane within its group;
    // the anchor/scale live on the group folder, so there's no per-layer
    // no-jump recompute. At the group's neutral viewpoint (cam.pos ==
    // anchor) a depth change is jump-free regardless.
    set_parallax_raw(layerMan, newDepth, displayData->parallaxRefScale, get_parallax_anchor());
}

void DrawingProgramLayerListItem::set_parallax_group(DrawingProgramLayerManager& layerMan, const WorldScalar& refScale, const WorldVec& anchor) const {
    if(!displayData) return;
    // Capturing at the current camera (refScale = inverseScale, anchor =
    // cam.pos) makes cam.pos == anchor at that instant → every child renders
    // at offset 0 → no jump. refScale == 0 disables the group.
    set_parallax_raw(layerMan, displayData->parallaxDepth, refScale, anchor);
}

void DrawingProgramLayerListItem::set_parallax_raw(DrawingProgramLayerManager& layerMan, float depth, const WorldScalar& refScale, const WorldVec& anchor) const {
    if(displayData && (displayData->parallaxDepth != depth ||
                       displayData->parallaxRefScale != refScale ||
                       displayData->parallaxAnchorX != anchor.x() ||
                       displayData->parallaxAnchorY != anchor.y())) {
        displayData->parallaxDepth = depth;
        displayData->parallaxRefScale = refScale;
        displayData->parallaxAnchorX = anchor.x();
        displayData->parallaxAnchorY = anchor.y();
        layerMan.drawP.drawCache.clear_own_cached_surfaces();
        layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
    }
}

float DrawingProgramLayerListItem::get_parallax_depth() const {
    return displayData->parallaxDepth;
}

WorldScalar DrawingProgramLayerListItem::get_parallax_ref_scale() const {
    return displayData->parallaxRefScale;
}

WorldVec DrawingProgramLayerListItem::get_parallax_anchor() const {
    return WorldVec{displayData->parallaxAnchorX, displayData->parallaxAnchorY};
}

bool DrawingProgramLayerListItem::is_parallax_group() const {
    return displayData && displayData->parallaxRefScale != WorldScalar{0};
}

bool DrawingProgramLayerListItem::has_active_parallax_descendant(bool ancestorGroupActive) const {
    // A hidden subtree doesn't draw, so it never needs the cache bypass.
    if(!displayData || !displayData->visible) return false;
    if(folderData) {
        const bool groupActive = ancestorGroupActive || is_parallax_group();
        for(auto& c : *folderData->folderList)
            if(c.obj->has_active_parallax_descendant(groupActive))
                return true;
        return false;
    }
    return ancestorGroupActive && displayData->parallaxDepth != 0.0f;
}

bool DrawingProgramLayerListItem::target_in_active_parallax_group(NetworkingObjects::NetObjID targetId, bool ancestorGroupActive) const {
    if(!folderData) return false;
    const bool groupActive = ancestorGroupActive || is_parallax_group();
    for(auto& c : *folderData->folderList) {
        if(c.obj.get_net_id() == targetId)
            return groupActive;
        if(c.obj->target_in_active_parallax_group(targetId, groupActive))
            return true;
    }
    return false;
}

void DrawingProgramLayerListItem::set_flipbook_fps(DrawingProgramLayerManager& layerMan, float fps) const {
    if(!displayData) return;
    if(fps < 0.0f) fps = 0.0f;
    if(displayData->flipbookFps == fps) return;
    // Crossing the fps 0 <-> >0 boundary flips the draw path (composite ALL
    // children vs. show ONE frame), so the cached composite must be rebuilt. A
    // pure rate change draws identically in the static/edit view, so it must
    // NOT clear — clearing on every slider tick is exactly the stall the
    // incremental-BVH work removed.
    const bool enabledChanged = (displayData->flipbookFps > 0.0f) != (fps > 0.0f);
    displayData->flipbookFps = fps;
    if(enabledChanged)
        layerMan.drawP.drawCache.clear_own_cached_surfaces();
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

void DrawingProgramLayerListItem::set_flipbook_play_style(DrawingProgramLayerManager& layerMan, FlipbookPlayStyle style) const {
    // Play style / trigger / invert only affect PLAYBACK (viewer mode or the
    // preview override), never the static edit-mode pixels, so no cache clear.
    if(!displayData || displayData->flipbookPlayStyle == style) return;
    displayData->flipbookPlayStyle = style;
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

void DrawingProgramLayerListItem::set_flipbook_trigger_mode(DrawingProgramLayerManager& layerMan, FlipbookTriggerMode trigger) const {
    if(!displayData || displayData->flipbookTriggerMode == trigger) return;
    displayData->flipbookTriggerMode = trigger;
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

void DrawingProgramLayerListItem::set_flipbook_invert(DrawingProgramLayerManager& layerMan, bool invert) const {
    if(!displayData || displayData->flipbookInvert == invert) return;
    displayData->flipbookInvert = invert;
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

void DrawingProgramLayerListItem::set_flipbook_events(DrawingProgramLayerManager& layerMan, uint32_t playEvent, uint32_t stopEvent) const {
    if(!displayData || (displayData->flipbookPlayEvent == playEvent && displayData->flipbookStopEvent == stopEvent)) return;
    displayData->flipbookPlayEvent = playEvent;
    displayData->flipbookStopEvent = stopEvent;
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}
uint32_t DrawingProgramLayerListItem::get_flipbook_play_event() const { return displayData ? displayData->flipbookPlayEvent : 0; }
uint32_t DrawingProgramLayerListItem::get_flipbook_stop_event() const { return displayData ? displayData->flipbookStopEvent : 0; }

void DrawingProgramLayerListItem::deliver_event(uint32_t eventId) {
    if(!folderData || eventId == 0) return;
    if(is_flipbook_group() && folderData->frame_count() > 1) {
        if(get_flipbook_stop_event() == eventId) {
            // Stop and reset: rest on the first frame.
            folderData->flipbook_begin(get_flipbook_invert());
            folderData->flipbookRuntime.playing = false;
            if(MotionPath* mp = get_motion_path()) mp->reset();
        }
        else if(get_flipbook_play_event() == eventId) {
            folderData->flipbook_begin(get_flipbook_invert());
            if(MotionPath* mp = get_motion_path()) mp->reset();
        }
    }
    for(auto& c : *folderData->folderList)
        c.obj->deliver_event(eventId);
}

float DrawingProgramLayerListItem::get_flipbook_fps() const {
    return displayData ? displayData->flipbookFps : 0.0f;
}

FlipbookPlayStyle DrawingProgramLayerListItem::get_flipbook_play_style() const {
    return displayData ? displayData->flipbookPlayStyle : FlipbookPlayStyle::ONCE;
}

FlipbookTriggerMode DrawingProgramLayerListItem::get_flipbook_trigger_mode() const {
    return displayData ? displayData->flipbookTriggerMode : FlipbookTriggerMode::AUTO;
}

bool DrawingProgramLayerListItem::get_flipbook_invert() const {
    return displayData && displayData->flipbookInvert;
}

bool DrawingProgramLayerListItem::is_flipbook_group() const {
    // Only meaningful on a folder; callers gate on is_folder()/folderData. The
    // fps > 0 sentinel doubles as the enable flag (like parallaxRefScale != 0).
    return displayData && displayData->flipbookFps > 0.0f;
}

void DrawingProgramLayerListItem::set_anim_fx_group(DrawingProgramLayerManager& layerMan, bool on) const {
    if(!displayData || displayData->animFxGroup == on) return;
    displayData->animFxGroup = on;
    // Enabling/disabling changes the folder's draw semantics (composite children
    // vs. drive the FX along the path), so rebuild the cached composite.
    layerMan.drawP.drawCache.clear_own_cached_surfaces();
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

bool DrawingProgramLayerListItem::is_anim_fx_group() const {
    return displayData && displayData->animFxGroup;
}

void DrawingProgramLayerListItem::set_auto_trigger_min_screen_px(DrawingProgramLayerManager& layerMan, float px) const {
    if(!displayData) return;
    const float clamped = px < 0.0f ? 0.0f : px;
    if(displayData->autoTriggerMinScreenPx == clamped) return;
    displayData->autoTriggerMinScreenPx = clamped;
    // Trigger-timing only — doesn't change how the group composites, so no
    // cache rebuild. Just sync the value to peers.
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<DisplayData>(displayData, false);
}

float DrawingProgramLayerListItem::get_auto_trigger_min_screen_px() const {
    return displayData ? displayData->autoTriggerMinScreenPx : 0.0f;
}

bool DrawingProgramLayerListItem::has_active_flipbook_descendant() const {
    // A hidden subtree doesn't draw, so it never needs the cache bypass. A
    // flip-book with 0 or 1 frames can't animate either.
    if(!displayData || !displayData->visible) return false;
    if(!folderData) return false;
    if(is_flipbook_group() && folderData->folderList->size() > 1)
        return true;
    for(auto& c : *folderData->folderList)
        if(c.obj->has_active_flipbook_descendant())
            return true;
    return false;
}

// Longest on-screen edge (screen px) of the union of this group's component
// world bounds, under the given camera. Returns 0 when no component overlaps
// the view (so `> 0` is the plain on-screen test) — which lets one helper serve
// both the legacy "any overlap" trigger and the scale-aware min-size gate. Uses
// cached worldAABBs (no recompute); O(components), one small vector alloc.
static float group_content_apparent_px(const DrawingProgramLayerListItem& item, const DrawData& drawData) {
    std::vector<CanvasComponentContainer::ObjInfo*> comps;
    item.get_flattened_component_list(comps);
    std::optional<SCollision::AABB<WorldScalar>> uni;
    bool anyOnScreen = false;
    for(auto* c : comps) {
        // Waypoint markers are editor chrome, not group content: one parked in a
        // frame layer must not stretch the group's bounds or count as "on screen".
        if(c->obj->get_comp().get_type() == CanvasComponentType::WAYPOINT) continue;
        const auto& wb = c->obj->get_world_bounds();
        if(!wb.has_value()) continue;
        if(SCollision::collide(wb.value(), drawData.cam.viewingAreaGenerousCollider))
            anyOnScreen = true;
        if(!uni) uni = wb.value();
        else uni->include_aabb_in_bounds(wb.value());
    }
    if(!uni || !anyOnScreen) return 0.0f;
    const WorldScalar longestEdge = uni->width() > uni->height() ? uni->width() : uni->height();
    return drawData.cam.c.scalar_to_space(longestEdge);
}

void DrawingProgramLayerListItem::update_flipbook_playback(float deltaTime, bool viewerActive, const DrawData& drawData, const DrawingProgramLayerListItem* editingLayer) {
    if(!folderData) return;
    if(is_flipbook_group() && folderData->frame_count() > 1) {
        auto& rt = folderData->flipbookRuntime;
        const bool invert = get_flipbook_invert();
        const bool playContext = viewerActive || rt.previewPlaying;
        // MOTION-PATH.md P3 — the path clock rides alongside the frame clock:
        // advance whenever frames advance, reset when the group (re)starts or
        // sits static. Its own playStyle governs how pathProgress wraps.
        MotionPath* mp = get_motion_path();
        if(!playContext) {
            // Drawing mode, no preview: static. Hold the "edit frame" — the
            // selected direct child, so the artist edits the frame they picked
            // in the layer panel. Reset the clock + AUTO rising-edge memory so
            // entering viewer mode / re-entering view re-triggers cleanly.
            rt.playing = false;
            rt.frameTimer = 0.0;
            rt.pingPongReversing = false;
            rt.onScreenLast = false;
            if(mp) mp->reset();   // sit at the path start (identity transform)
            if(editingLayer) {
                size_t p = 0;
                bool found = false;
                for(auto& c : *folderData->folderList) {
                    if(&(*c.obj) == editingLayer) { found = true; break; }
                    ++p;
                }
                if(found)
                    rt.frameIndex = p;
            }
        }
        else if(rt.previewPlaying) {
            // Drawing-mode debug preview ignores the trigger axis — just play.
            folderData->flipbook_advance(get_flipbook_play_style(), invert, get_flipbook_fps(), deltaTime);
            if(mp) mp->advance(deltaTime);
        }
        else if(get_flipbook_trigger_mode() == FlipbookTriggerMode::AUTO) {
            // Scale-aware "on view": a group technically in-frame but too small to
            // read (deep-zoom nesting) shouldn't fire. minPx == 0 keeps the legacy
            // "any overlap" behavior; otherwise require the content's apparent
            // longest edge >= minPx, with a 0.8x release margin so hovering at the
            // exact boundary zoom doesn't flicker on/off.
            const float minPx = get_auto_trigger_min_screen_px();
            const float apparentPx = group_content_apparent_px(*this, drawData);
            const bool onScreen = (minPx <= 0.0f)
                ? (apparentPx > 0.0f)
                : (apparentPx >= (rt.onScreenLast ? minPx * 0.8f : minPx));
            if(onScreen && !rt.onScreenLast) {
                folderData->flipbook_begin(invert);   // rising edge (re)starts
                if(mp) mp->reset();
            }
            rt.onScreenLast = onScreen;
            if(onScreen) {
                folderData->flipbook_advance(get_flipbook_play_style(), invert, get_flipbook_fps(), deltaTime);
                if(mp) mp->advance(deltaTime);
            }
        }
        else {
            // ON_TOUCH: playing is set by trigger_touch_flipbook; EVENTS: by
            // deliver_event. Either way it runs per style once started.
            folderData->flipbook_advance(get_flipbook_play_style(), invert, get_flipbook_fps(), deltaTime);
            if(mp) mp->advance(deltaTime);
        }
    }
    // PHASE10.1 — Anim-FX group: drive every particle effect inside it by the
    // shared world-space path delta (relative arrangement preserved; each trails),
    // and gate their AUTO playback by apparent on-screen size (scale-aware view).
    if(is_anim_fx_group()) {
        MotionPath* mp = get_motion_path();
        auto& rt = folderData->flipbookRuntime;   // reuse the transient preview flag
        // Scale-aware "on view" gate — independent of viewer mode (FX play live in
        // drawing mode too). minPx == 0 keeps the legacy always-on behavior; else
        // require apparent longest edge >= minPx, with a 0.8x release margin.
        const float minPx = get_auto_trigger_min_screen_px();
        bool gateOpen = true;
        if(minPx > 0.0f) {
            const float apparentPx = group_content_apparent_px(*this, drawData);
            gateOpen = apparentPx >= (rt.onScreenLast ? minPx * 0.8f : minPx);
        }
        rt.onScreenLast = gateOpen;
        // Motion drive only in a play context, with a real path, and while the
        // gate is open (below threshold the FX is stopped, so parking is moot).
        const bool playContext = viewerActive || rt.previewPlaying;
        WorldVec worldDelta{0, 0};
        if(mp && playContext && gateOpen && mp->points.size() >= 2) {
            mp->advance(deltaTime);   // the path's OWN play style over its seconds
            const MotionPath::Sample smp = mp->sample(mp->pathProgress);
            const Vector2f pathLocalDelta = smp.pos - mp->points[0];
            worldDelta = mp->coords.dir_from_space(pathLocalDelta);
        }
        else if(mp) {
            mp->reset();   // static → park the FX at their painted positions (delta 0)
        }
        std::vector<CanvasComponentContainer::ObjInfo*> comps;
        get_flattened_component_list(comps);
        for(auto* c : comps) {
            CanvasComponent& comp = c->obj->get_comp();
            if(comp.get_type() == CanvasComponentType::PARTICLE) {
                auto& pc = static_cast<ParticleCanvasComponent&>(comp);
                pc.set_auto_play_gate(gateOpen);   // suppress/stop AUTO play when too small
                if(mp) pc.drive_anim_fx(worldDelta);
            }
        }
    }
    for(auto& c : *folderData->folderList)
        c.obj->update_flipbook_playback(deltaTime, viewerActive, drawData, editingLayer);
}

void DrawingProgramLayerListItem::trigger_touch_flipbook(const CoordSpaceHelper& camCoords, const SCollision::ColliderCollection<WorldScalar>& tapCollider) {
    if(!folderData) return;
    if(get_visible() && is_flipbook_group() && folderData->frame_count() > 1 &&
       get_flipbook_trigger_mode() == FlipbookTriggerMode::ON_TOUCH) {
        std::vector<CanvasComponentContainer::ObjInfo*> comps;
        get_flattened_component_list(comps);
        for(auto* c : comps) {
            if(c->obj->collides_with_world_coords(camCoords, tapCollider)) {
                folderData->flipbook_begin(get_flipbook_invert());
                if(MotionPath* mp = get_motion_path()) mp->reset();   // MOTION-PATH.md P3
                break;
            }
        }
    }
    for(auto& c : *folderData->folderList)
        c.obj->trigger_touch_flipbook(camCoords, tapCollider);
}

bool DrawingProgramLayerListItem::has_motion_path() const {
    // A *usable* path needs at least a start + end node; an emptied path (after
    // remove_motion_path) keeps its NetObj but reads as "no path".
    return motionPath && motionPath->points.size() >= 2;
}

MotionPath* DrawingProgramLayerListItem::get_motion_path() const {
    return motionPath ? motionPath.get() : nullptr;
}

MotionPath& DrawingProgramLayerListItem::ensure_motion_path(DrawingProgramLayerManager& layerMan) {
    if(!motionPath)
        motionPath = layerMan.drawP.world.netObjMan.make_obj<MotionPath>();
    return *motionPath;
}

void DrawingProgramLayerListItem::remove_motion_path(DrawingProgramLayerManager& layerMan) {
    // NetObjOwnerPtr is create-once / destroy-with-holder (no runtime destroy),
    // so "remove" clears the path's content — the NetObj lingers, empty, and
    // has_motion_path() reads false. Re-adding reuses it.
    if(!motionPath) return;
    motionPath->points.clear();
    motionPath->controlIn.clear();
    motionPath->controlOut.clear();
    motionPath->nodeType.clear();
    motionPath->nodeSeconds.clear();
    motionPath->nodeScale.clear();
    motionPath->nodeEasing.clear();
    layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<MotionPath>(motionPath, false);
}

void DrawingProgramLayerListItem::commit_motion_path(DrawingProgramLayerManager& layerMan) const {
    if(motionPath)
        layerMan.drawP.world.delayedUpdateObjectManager.send_update_to_all<MotionPath>(motionPath, false);
}

void DrawingProgramLayerListItem::set_metainfo(DrawingProgramLayerManager& layerMan, const DrawingProgramLayerListItemMetaInfo& metaInfo) {
    set_blend_mode(layerMan, metaInfo.blendMode);
    set_alpha(layerMan, metaInfo.alpha);
    // Raw restore — undo must bring back the exact depth + refScale + anchor
    // tuple, not re-derive anything against wherever the camera is now.
    set_parallax_raw(layerMan, metaInfo.parallaxDepth, metaInfo.parallaxRefScale,
                     WorldVec{metaInfo.parallaxAnchorX, metaInfo.parallaxAnchorY});
    set_flipbook_fps(layerMan, metaInfo.flipbookFps);
    set_flipbook_play_style(layerMan, metaInfo.flipbookPlayStyle);
    set_flipbook_trigger_mode(layerMan, metaInfo.flipbookTriggerMode);
    set_flipbook_invert(layerMan, metaInfo.flipbookInvert);
    set_anim_fx_group(layerMan, metaInfo.animFxGroup);
    set_auto_trigger_min_screen_px(layerMan, metaInfo.autoTriggerMinScreenPx);
    set_flipbook_events(layerMan, metaInfo.flipbookPlayEvent, metaInfo.flipbookStopEvent);
    set_name(layerMan.drawP.world.delayedUpdateObjectManager, metaInfo.name);
}

DrawingProgramLayerListItemMetaInfo DrawingProgramLayerListItem::get_metainfo() const {
    return DrawingProgramLayerListItemMetaInfo{
        .name = get_name(),
        .alpha = get_alpha(),
        .blendMode = get_blend_mode(),
        .parallaxDepth = get_parallax_depth(),
        .parallaxAnchorX = displayData->parallaxAnchorX,
        .parallaxAnchorY = displayData->parallaxAnchorY,
        .parallaxRefScale = displayData->parallaxRefScale,
        .flipbookFps = displayData->flipbookFps,
        .flipbookPlayStyle = displayData->flipbookPlayStyle,
        .flipbookTriggerMode = displayData->flipbookTriggerMode,
        .flipbookInvert = displayData->flipbookInvert,
        .animFxGroup = displayData->animFxGroup,
        .autoTriggerMinScreenPx = displayData->autoTriggerMinScreenPx,
        .flipbookPlayEvent = displayData->flipbookPlayEvent,
        .flipbookStopEvent = displayData->flipbookStopEvent
    };
}

void DrawingProgramLayerListItem::erase_invalid_components() {
    if(folderData)
        folderData->erase_invalid_components();
    else
        layerData->erase_invalid_components();
}

void DrawingProgramLayerListItem::register_class(World& w) {
    w.netObjMan.register_class<DrawingProgramLayerListItem, DrawingProgramLayerListItem, DrawingProgramLayerListItem, DrawingProgramLayerListItem>({
        .writeConstructorFuncClient = write_constructor_func,
        .readConstructorFuncClient = read_constructor_func,
        .readUpdateFuncClient = nullptr,
        .writeConstructorFuncServer = write_constructor_func,
        .readConstructorFuncServer = read_constructor_func,
        .readUpdateFuncServer = nullptr,
    });
    w.delayedUpdateObjectManager.register_class<NameData>(w.netObjMan, NetworkingObjects::DelayUpdateSerializedClassManager::CustomConstructors<NameData>{
        .postUpdateFunc = [&](NameData& o) {
            w.set_to_layout_gui_if_focus();
        }
    });
    w.delayedUpdateObjectManager.register_class<DisplayData>(w.netObjMan, NetworkingObjects::DelayUpdateSerializedClassManager::CustomConstructors<DisplayData>{
        .postUpdateFunc = [&](DisplayData& o) {
            w.drawProg.drawCache.clear_own_cached_surfaces();
            w.set_to_layout_gui_if_focus();
        }
    });
    // MOTION-PATH.md P1 — the optional per-folder animation path syncs whole-
    // struct like DisplayData. A path edit changes playback/chrome, not the
    // static composite, so no cache clear — just relayout.
    w.delayedUpdateObjectManager.register_class<MotionPath>(w.netObjMan, NetworkingObjects::DelayUpdateSerializedClassManager::CustomConstructors<MotionPath>{
        .postUpdateFunc = [&](MotionPath& o) {
            w.set_to_layout_gui_if_focus();
        }
    });
}

void DrawingProgramLayerListItem::write_constructor_func(const NetworkingObjects::NetObjTemporaryPtr<DrawingProgramLayerListItem>& o, cereal::PortableBinaryOutputArchive& a) {
    a(o->is_folder());
    if(o->is_folder())
        o->folderData->folderList.write_create_message(a);
    else
        o->layerData->components.write_create_message(a);
    o->nameData.write_create_message(a);
    o->displayData.write_create_message(a);
    a(static_cast<uint8_t>(o->kind));
    // MOTION-PATH.md P1 — optional; presence bool then the create-message.
    bool hasMotionPath = static_cast<bool>(o->motionPath);
    a(hasMotionPath);
    if(hasMotionPath)
        o->motionPath.write_create_message(a);
}

void DrawingProgramLayerListItem::read_constructor_func(const NetworkingObjects::NetObjTemporaryPtr<DrawingProgramLayerListItem>& o, cereal::PortableBinaryInputArchive& a, const std::shared_ptr<NetServer::ClientData>& c) {
    bool isFolder;
    a(isFolder);
    if(isFolder) {
        o->folderData = std::make_unique<DrawingProgramLayerFolder>();
        o->folderData->folderList = o.get_obj_man()->read_create_message<NetworkingObjects::NetObjOrderedList<DrawingProgramLayerListItem>>(a, c);
    }
    else {
        o->layerData = std::make_unique<DrawingProgramLayer>();
        o->layerData->components = o.get_obj_man()->read_create_message<CanvasComponentContainer::NetList>(a, c);
    }
    o->nameData = o.get_obj_man()->read_create_message<NameData>(a, c);
    o->displayData = o.get_obj_man()->read_create_message<DisplayData>(a, c);
    uint8_t kindByte;
    a(kindByte);
    o->kind = static_cast<LayerKind>(kindByte);
    bool hasMotionPath;
    a(hasMotionPath);
    if(hasMotionPath)
        o->motionPath = o.get_obj_man()->read_create_message<MotionPath>(a, c);
}
