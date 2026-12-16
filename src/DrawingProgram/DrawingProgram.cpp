#include <map>
#include <unordered_set>
#include <set>
#include "../GUIStuff/Elements/ScrollArea.hpp"
#include "DrawingProgram.hpp"
#include "Helpers/Networking/NetLibrary.hpp"
#include "Tools/DrawingProgramToolBase.hpp"
#include <include/core/SkPaint.h>
#include <include/core/SkFont.h>
#include <include/core/SkRect.h>
#include <include/core/SkVertices.h>
#include "../DrawCamera.hpp"
#include "Tools/EllipseDrawTool.hpp"
#include "Tools/EyeDropperTool.hpp"
#include "Tools/GridModifyTool.hpp"
#include "../InputManager.hpp"
#include "../SharedTypes.hpp"
#include "../CommandList.hpp"
#include <memory>
#include <optional>
#include <Helpers/ConvertVec.hpp>
#include <cereal/types/vector.hpp>
#include <include/core/SkImage.h>
#include <include/core/SkSurface.h>
#include "../World.hpp"
#include "../MainProgram.hpp"
#include "../Armature/ArmatureModalScreen.hpp"  // PHASE9 M7: load 3D model onto canvas
#include "../AI/ReangleFlow.hpp"                 // AI reangle: poll in-flight request each frame
#include "../AI/MeshFlow.hpp"                    // AI mesh reference: poll in-flight request each frame
#include "../Diagnostics/RenderStats.hpp"
#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>
#include <include/effects/SkDashPathEffect.h>
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
#include "../CanvasComponents/Particles/LegacyFxLibrary.hpp"
#include "../CanvasComponents/Particles/FxLibraryStore.hpp"
#include "../CanvasComponents/ParticleCanvasComponent.hpp"
#include <include/core/SkData.h>
#include <array>
#endif
#include <Helpers/FileDownloader.hpp>
#include <Helpers/NetworkingObjects/NetObjID.hpp>
#include <Helpers/StringHelpers.hpp>
#include "Tools/LassoSelectTool.hpp"
#include "../Brushes/BrushPresets.hpp"
#include <Helpers/Logger.hpp>
#include <Helpers/Parallel.hpp>
#include <cereal/types/unordered_set.hpp>
#include <include/core/SkPathEffect.h>
#include <include/effects/SkDashPathEffect.h>
#include <chrono>
#include "../CanvasComponents/ImageCanvasComponent.hpp"
#include "../CanvasComponents/ParticleCanvasComponent.hpp"
#include "../CanvasComponents/SkeletalCanvasComponent.hpp"
#include "../Export/PsdGroupExport.hpp"
#include <fstream>
#include "Layers/DrawingProgramLayer.hpp"
#include "Layers/DrawingProgramLayerListItem.hpp"
#include <Helpers/Parallel.hpp>
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/WaypointGraph.hpp"
#include <algorithm>
#include <cctype>
#include <format>
#include "../ScaleUpCanvas.hpp"

#include "Tools/EraserTool.hpp"

#include "../GUIStuff/Elements/LayoutElement.hpp"
#include "../GUIStuff/Elements/RotateWheel.hpp"
#include "../GUIStuff/Elements/PositionAdjustingPopupMenu.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"

DrawingProgram::DrawingProgram(World& initWorld):
    world(initWorld),
    drawCache(*this),
    layerMan(*this),
    selection(*this)
{
    drawTool = DrawingProgramToolBase::allocate_tool_type(*this, DrawingProgramToolType::BRUSH);
}

void DrawingProgram::on_tab_out() {
    tempMoveToolSwitch = TemporaryMoveToolSwitch::NONE;
    selection.deselect_all();
    controls.leftClickHeld = false;
    controls.middleClickHeld = false;
}

void DrawingProgram::input_paste_callback(const CustomEvents::PasteEvent& paste) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    if(paste.type == CustomEvents::PasteEvent::DataType::IMAGE)
        selection.paste_image_process_event(paste);
    else
        drawTool->input_paste_callback(paste);
}

void DrawingProgram::input_drop_file_callback(const InputManager::DropCallbackArgs& drop) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    if(std::filesystem::is_regular_file(drop.data)) {
        #ifdef __EMSCRIPTEN_
            add_file_to_canvas_by_path(drop.data, world.main.input.mouse.pos);
        #else
            add_file_to_canvas_by_path(drop.data, drop.pos);
        #endif
    }
}

void DrawingProgram::input_drop_text_callback(const InputManager::DropCallbackArgs& drop) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    if(is_valid_http_url(drop.data)) {
        CanvasComponentContainer* newContainer = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::IMAGE);
        ImageCanvasComponent& img = static_cast<ImageCanvasComponent&>(newContainer->get_comp());
        newContainer->coords = world.drawData.cam.c;
        Vector2f imDim = Vector2f{100.0f, 100.0f};
        img.d.p1 = drop.pos - imDim;
        img.d.p2 = drop.pos + imDim;
        img.d.imageID = {0, 0};
        auto newObjInfo = layerMan.add_component_to_layer_being_edited(newContainer);
        layerMan.add_undo_place_component(newObjInfo);
        droppedDownloadingFiles.emplace_back(newObjInfo, world.main.window.size.cast<float>(), FileDownloader::download_data_from_url(drop.data));
    }
}

void DrawingProgram::input_text_key_callback(const InputManager::KeyCallbackArgs& key) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    drawTool->input_text_key_callback(key);
}

void DrawingProgram::input_text_callback(const InputManager::TextCallbackArgs& text) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    drawTool->input_text_callback(text);
}

void DrawingProgram::input_mouse_button_callback(const InputManager::MouseButtonCallbackArgs& button) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    auto buttonCallbacks = [&](const InputManager::MouseButtonCallbackArgs& b) {
        drawTool->input_mouse_button_on_canvas_callback(b);
    };

    // PHASE4 Part A (§6 M1 policy): editing is locked to depth-0 layers.
    // Tools consume screen coordinates through the MAIN camera, but a
    // parallaxed layer renders through its DERIVED camera — a stroke
    // would land visibly offset from the cursor. Until M4's input remap,
    // block content tools (navigation/inspection tools stay live) and
    // tell the artist why. Checked at left-click-down only, so the toast
    // fires once per attempt, not per motion event.
    auto editing_blocked_by_parallax = [&]() -> bool {
        if(!layerMan.editing_layer_is_parallaxed()) return false;
        switch(drawTool->get_type()) {
            case DrawingProgramToolType::ZOOM:
            case DrawingProgramToolType::PAN:
            case DrawingProgramToolType::SCREENSHOT:
            case DrawingProgramToolType::EYEDROPPER:
            case DrawingProgramToolType::SQUARECANVASCAPTURE:
                return false;
            default:
                Logger::get().log("USERINFO",
                    "This layer has parallax depth — set its depth to 0 to edit it.");
                return true;
        }
    };

    if(button.down) {
        if(button.button == InputManager::MouseButton::RIGHT) {
            if(!controls.middleClickHeld && !controls.leftClickHeld) {
                if(rightClickPopupLocation.has_value())
                    clear_right_click_popup();
                else
                    set_right_click_popup_location(world.main.input.mouse.pos / world.main.g.final_gui_scale());
            }
        }
        else {
            if(!world.main.g.gui.cursor_obstructed()) {
                if(button.button == InputManager::MouseButton::LEFT && !controls.middleClickHeld) {
                    if(editing_blocked_by_parallax())
                        return;
                    controls.leftClickHeld = true;
                    buttonCallbacks(button);
                }
                else if(button.button == InputManager::MouseButton::MIDDLE) {
                    if(controls.leftClickHeld) {
                        controls.leftClickHeld = false;
                        InputManager::MouseButtonCallbackArgs leftReleaseCallback;
                        leftReleaseCallback.clicks = 0;
                        leftReleaseCallback.down = false;
                        leftReleaseCallback.pos = button.pos;
                        leftReleaseCallback.button = InputManager::MouseButton::LEFT;
                        buttonCallbacks(leftReleaseCallback);
                    }
                    controls.middleClickHeld = true;
                    buttonCallbacks(button);
                }
            }
        }
    }
    else if(!button.down) {
        if(controls.leftClickHeld && button.button == InputManager::MouseButton::LEFT) {
            controls.leftClickHeld = false;
            buttonCallbacks(button);
        }
        else if(controls.middleClickHeld && button.button == InputManager::MouseButton::MIDDLE) {
            controls.middleClickHeld = false;
            buttonCallbacks(button);
        }
    }

    if(toolToSwitchToAfterUpdate) {
        switch_to_tool_ptr(std::move(toolToSwitchToAfterUpdate));
        toolToSwitchToAfterUpdate = nullptr;
    }
}

void DrawingProgram::input_mouse_motion_callback(const InputManager::MouseMotionCallbackArgs& motion) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    drawTool->input_mouse_motion_callback(motion);
}

void DrawingProgram::input_key_callback(const InputManager::KeyCallbackArgs& key) {
    // While an AI build's modal dim is up, the canvas is locked. Esc dismisses the
    // modal (keep working; the request still runs and places its result); every other
    // key is swallowed so no tool switch / shortcut leaks through the dim.
    if(ai_busy_modal_active()) {
        if(key.key == InputManager::KEY_GENERIC_ESCAPE && key.down)
            aiBusyModalDismissed = true;
        return;
    }
    switch(key.key) {
        case InputManager::KEY_DRAW_TOOL_BRUSH: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::BRUSH);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_ERASER: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::ERASER);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_RECTSELECT: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::RECTSELECT);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_RECTANGLE: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::RECTANGLE);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_ELLIPSE: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::ELLIPSE);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_TEXTBOX: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::TEXTBOX);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_EYEDROPPER: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::EYEDROPPER);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_SCREENSHOT: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::SCREENSHOT);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_ZOOM: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::ZOOM);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_LASSOSELECT: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::LASSOSELECT);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_PAN: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::PAN);
            break;
        }
        case InputManager::KEY_DRAW_TOOL_LINE: {
            if(key.down && !key.repeat)
                switch_to_tool(DrawingProgramToolType::LINE);
            break;
        }
        case InputManager::KEY_HOLD_TO_PAN: {
            if(key.down && !key.repeat && tempMoveToolSwitch == TemporaryMoveToolSwitch::NONE) {
                toolTypeAfterTempMove = drawTool->get_type();
                switch_to_tool(DrawingProgramToolType::PAN);
                tempMoveToolSwitch = TemporaryMoveToolSwitch::PAN;
            }
            else if(!key.down && tempMoveToolSwitch == TemporaryMoveToolSwitch::PAN) {
                switch_to_tool(toolTypeAfterTempMove);
                tempMoveToolSwitch = TemporaryMoveToolSwitch::NONE;
                pen_tool_switch_check();
            }
            break;
        }
        case InputManager::KEY_HOLD_TO_ZOOM: {
            if(key.down && !key.repeat && tempMoveToolSwitch == TemporaryMoveToolSwitch::NONE) {
                toolTypeAfterTempMove = drawTool->get_type();
                switch_to_tool(DrawingProgramToolType::ZOOM);
                tempMoveToolSwitch = TemporaryMoveToolSwitch::ZOOM;
            }
            else if(!key.down && tempMoveToolSwitch == TemporaryMoveToolSwitch::ZOOM) {
                switch_to_tool(toolTypeAfterTempMove);
                tempMoveToolSwitch = TemporaryMoveToolSwitch::NONE;
                pen_tool_switch_check();
            }
            break;
        }
    }
    selection.input_key_callback_display_selection(key);
    drawTool->input_key_callback(key);
}

void DrawingProgram::input_pen_button_callback(const InputManager::PenButtonCallbackArgs& button) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    pen_tool_switch_check();
    drawTool->input_pen_button_callback(button);
}

void DrawingProgram::input_pen_touch_callback(const InputManager::PenTouchCallbackArgs& touch) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    pen_tool_switch_check();
    drawTool->input_pen_touch_callback(touch);
}

void DrawingProgram::input_pen_motion_callback(const InputManager::PenMotionCallbackArgs& motion) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    pen_tool_switch_check();
    drawTool->input_pen_motion_callback(motion);
}

void DrawingProgram::input_pen_axis_callback(const InputManager::PenAxisCallbackArgs& axis) {
    if(ai_busy_modal_active()) return;   // canvas is modal while an AI build runs
    pen_tool_switch_check();
    drawTool->input_pen_axis_callback(axis);
}

std::optional<InputManager::TextBoxStartInfo> DrawingProgram::get_text_box_start_info() {
    return drawTool->get_text_box_start_info();
}

void DrawingProgram::server_init_no_file() {
    layerMan.server_init_no_file();
}

void DrawingProgram::scale_up(const WorldScalar& scaleUpAmount) {
    selection.deselect_all();
    layerMan.scale_up(scaleUpAmount);
    if(controls.lockedCameraScale.has_value())
        controls.lockedCameraScale.value() *= scaleUpAmount;
    rebuild_cache();
    switch_to_tool(drawTool->get_type() == DrawingProgramToolType::GRIDMODIFY ? DrawingProgramToolType::EDIT : drawTool->get_type(), true);
}

void DrawingProgram::write_components_server(cereal::PortableBinaryOutputArchive& a) {
    layerMan.write_components_server(a);
}

void DrawingProgram::read_components_client(cereal::PortableBinaryInputArchive& a) {
    layerMan.read_components_client(a);
    drawCache.build({});
}

void DrawingProgram::init_server_callbacks() {
    world.netServer->add_recv_callback(SERVER_TRANSFORM_MANY_COMPONENTS, [&](std::shared_ptr<NetServer::ClientData> client, cereal::PortableBinaryInputArchive& message) {
        if(world.is_origin_viewer(client)) return;  // viewer-mode: silently drop transforms
        std::vector<std::pair<NetworkingObjects::NetObjID, CoordSpaceHelper>> transforms;
        message(transforms);

        auto clientData = world.netObjMan.get_obj_temporary_ref_from_id<ClientData>(NetworkingObjects::NetObjID(client->customID));
        if(clientData->get_grid_size() < world.ownClientData->get_grid_size()) {
            WorldScalar scaleUpAmount = get_canvas_scale_up_amount(world.ownClientData->get_grid_size(), clientData->get_grid_size());
            for(auto& [netID, coord] : transforms)
                coord.scale_about(WorldVec{0, 0}, scaleUpAmount, true);
        }
        
        process_transform_message(transforms);
        world.netServer->send_items_to_all_clients(RELIABLE_COMMAND_CHANNEL, CLIENT_TRANSFORM_MANY_COMPONENTS, transforms);
    });
}

void DrawingProgram::init_client_callbacks() {
    world.netClient->add_recv_callback(CLIENT_TRANSFORM_MANY_COMPONENTS, [&](cereal::PortableBinaryInputArchive& message) {
        std::vector<std::pair<NetworkingObjects::NetObjID, CoordSpaceHelper>> transforms;
        message(transforms);
        process_transform_message(transforms);
    });
}

void DrawingProgram::process_transform_message(const std::vector<std::pair<NetworkingObjects::NetObjID, CoordSpaceHelper>>& transforms) {
    auto selectedSet = selection.get_selection_as_set();
    for(auto& [id, coords] : transforms) {
        auto objPtr = world.netObjMan.get_obj_temporary_ref_from_id<CanvasComponentContainer>(id);
        if(!objPtr || selectedSet.contains(&(*objPtr->objInfo))) // Whatever transformation we're doing right now will overwrite this transformation, so we can ignore this message
            continue;
        if(objPtr->coords == coords)
            continue;
        objPtr->coords = coords;
        objPtr->commit_transform(*this);
    }
    world.set_to_layout_gui_if_focus();
}

void DrawingProgram::send_transforms_for(const std::vector<CanvasComponentContainer::ObjInfo*>& objsToSendTransformsFor) {
    if(world.netObjMan.is_connected()) {
        std::vector<std::pair<NetworkingObjects::NetObjID, CoordSpaceHelper>> transforms;
        for(auto& obj : objsToSendTransformsFor)
            transforms.emplace_back(obj->obj.get_net_id(), obj->obj->coords);
        if(world.netObjMan.is_server())
            world.netServer->send_items_to_all_clients(RELIABLE_COMMAND_CHANNEL, CLIENT_TRANSFORM_MANY_COMPONENTS, transforms);
        else
            world.netClient->send_items_to_server(RELIABLE_COMMAND_CHANNEL, SERVER_TRANSFORM_MANY_COMPONENTS, transforms);
    }
}

void DrawingProgram::toolbar_gui(Toolbar& t) {
    using namespace GUIStuff;
    using namespace ElementHelpers;

    GUIManager& gui = world.main.g.gui;
    auto& io = gui.io;

    gui.new_id("Drawing Program Toolbar GUI", [&] {
        gui.element<LayoutElement>("Drawing Program Toolbar GUI", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0)},
                    .padding = CLAY_PADDING_ALL(static_cast<uint16_t>(io.theme->padding1 / 2)),
                    .childGap = static_cast<uint16_t>(io.theme->childGap1 / 2), 
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1)
            }) {

                auto tool_button = [&](const char* id, const std::string& svgPath, DrawingProgramToolType toolType) {
                    svg_icon_button(gui, id, svgPath, {
                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                        .isSelected = drawTool->get_type() == toolType,
                        .onClick = [&, toolType] {
                            switch_to_tool(toolType);
                        }
                    });
                };

                tool_button("Brush Toolbar Button", "data/icons/brush.svg", DrawingProgramToolType::BRUSH);

                // PHASE2 M3 follow-up: split MyPaint brush into two
                // category buttons. See PhoneDrawingProgramScreen for
                // full rationale. Gated on HVYM_HAS_LIBMYPAINT — see
                // BrushPresets.hpp + CMakeLists.txt libmypaint block.
#ifdef HVYM_HAS_LIBMYPAINT
                {
                    const auto& presets = HVYM::Brushes::curated_presets();
                    auto& cfg = world.main.toolConfig.myPaintBrush;
                    const HVYM::Brushes::BrushCategory activeCat =
                        (cfg.activePresetIndex >= 0 && cfg.activePresetIndex < static_cast<int>(presets.size()))
                            ? presets[cfg.activePresetIndex].category
                            : HVYM::Brushes::BrushCategory::SHARP;
                    const bool toolIsMyPaint = drawTool->get_type() == DrawingProgramToolType::MYPAINTBRUSH;
                    auto activate_category = [&](HVYM::Brushes::BrushCategory cat) {
                        switch_to_tool(DrawingProgramToolType::MYPAINTBRUSH);
                        const auto& ps = HVYM::Brushes::curated_presets();
                        auto& c = world.main.toolConfig.myPaintBrush;
                        if (c.activePresetIndex < 0 || c.activePresetIndex >= static_cast<int>(ps.size())
                            || ps[c.activePresetIndex].category != cat) {
                            for (int i = 0; i < static_cast<int>(ps.size()); ++i) {
                                if (ps[i].category == cat) { c.activePresetIndex = i; break; }
                            }
                        }
                    };
                    svg_icon_button(gui, "Ink Brushes Toolbar Button", "data/icons/ink.svg", {
                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                        .isSelected = toolIsMyPaint && activeCat == HVYM::Brushes::BrushCategory::SHARP,
                        .onClick = [activate_category] { activate_category(HVYM::Brushes::BrushCategory::SHARP); }
                    });
                    svg_icon_button(gui, "Textured Brushes Toolbar Button", "data/icons/pencil.svg", {
                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                        .isSelected = toolIsMyPaint && activeCat == HVYM::Brushes::BrushCategory::TEXTURED,
                        .onClick = [activate_category] { activate_category(HVYM::Brushes::BrushCategory::TEXTURED); }
                    });
                }
#endif // HVYM_HAS_LIBMYPAINT

                // Particle (FX) brush -- grouped with the other brushes, just
                // below the libmypaint brush category buttons.
                #ifdef HVYM_HAS_TIMELINEFX_LEGACY
                tool_button("Particle Brush Toolbar Button", "data/icons/fx-wand.svg", DrawingProgramToolType::PARTICLEBRUSH);
                #endif

                tool_button("Waypoint Toolbar Button", "data/icons/bookmark.svg", DrawingProgramToolType::WAYPOINT);
                tool_button("Button Select Toolbar Button", "data/icons/button-select.svg", DrawingProgramToolType::BUTTONSELECT);
                tool_button("Stroke Vectorize Toolbar Button", "data/icons/pixel-to-vector.svg", DrawingProgramToolType::STROKEVECTORIZE);
                tool_button("Eraser Toolbar Button", "data/icons/eraser.svg", DrawingProgramToolType::ERASER);
                tool_button("Line Toolbar Button", "data/icons/line.svg", DrawingProgramToolType::LINE);
                tool_button("Text Toolbar Button", "data/icons/text.svg", DrawingProgramToolType::TEXTBOX);
                tool_button("Ellipse Toolbar Button", "data/icons/circle.svg", DrawingProgramToolType::ELLIPSE);
                tool_button("Rect Toolbar Button", "data/icons/rectangle.svg", DrawingProgramToolType::RECTANGLE);
                tool_button("RectSelect Toolbar Button", "data/icons/rectselect.svg", DrawingProgramToolType::RECTSELECT);
                tool_button("LassoSelect Toolbar Button", "data/icons/lassoselect.svg", DrawingProgramToolType::LASSOSELECT);
                tool_button("Edit Toolbar Button", "data/icons/cursor.svg", DrawingProgramToolType::EDIT);
                tool_button("Eyedropper Toolbar Button", "data/icons/eyedropper.svg", DrawingProgramToolType::EYEDROPPER);
                tool_button("Zoom Canvas Toolbar Button", "data/icons/zoom.svg", DrawingProgramToolType::ZOOM);
                tool_button("Pan Canvas Toolbar Button", "data/icons/hand.svg", DrawingProgramToolType::PAN);

                // PHASE9: "Add Armature" lives in the top toolbar (Toolbar.cpp) as an
                // icon button — it's an insert action, not a drawing tool.

                std::shared_ptr<double> newRotationAngle = std::make_shared<double>(world.drawData.cam.c.rotation);
                gui.element<RotateWheel>("Canvas Rotate Wheel", newRotationAngle.get(), [&, newRotationAngle] {
                    world.drawData.cam.c.rotate_about(world.drawData.cam.c.from_space(world.main.window.size.cast<float>() * 0.5f), *newRotationAngle - world.drawData.cam.c.rotation);
                    *newRotationAngle = world.drawData.cam.c.rotation;
                });

                t.color_button_left("Brush color (primary)", &world.main.toolConfig.globalConf.foregroundColor);
                // The legacy name for this is "background color" -- inherited
                // from classic paint apps where fg/bg meant primary/secondary
                // tool color. Modern users read "background" as "canvas
                // background," which this is NOT (canvas background lives on
                // CanvasTheme and is set via the Canvas Settings menu). This
                // swatch is the SECONDARY tool color, used as the fill color
                // for shape tools (Ellipse, Rectangle) and as the second slot
                // on the eye-dropper. Labeled accordingly. Reported by zynx.
                t.color_button_left("Fill color (secondary)", &world.main.toolConfig.globalConf.backgroundColor);

                // The tree-view toggle and the reader-mode toggle both used to
                // live here in the editor palette. The palette had grown too
                // full (a button was getting clipped), and desktop reader mode
                // hides this palette entirely, so both now live in the top
                // toolbar -- see Toolbar::top_toolbar.
            }
        });
    });
}

void DrawingProgram::right_click_popup_gui(Toolbar& t) {
    if(rightClickPopupLocation.has_value())
        drawTool->right_click_popup_gui(t, rightClickPopupLocation.value());
}

void DrawingProgram::set_right_click_popup_location(const Vector2f& newLoc) {
    if(!rightClickPopupLocation.has_value() || rightClickPopupLocation.value() != newLoc) {
        rightClickPopupLocation = newLoc;
        world.main.g.gui.set_to_layout();
    }
}

void DrawingProgram::clear_right_click_popup() {
    if(rightClickPopupLocation.has_value()) {
        rightClickPopupLocation = std::nullopt;
        world.main.g.gui.set_to_layout();
    }
}

void DrawingProgram::popup_menu_action_button(const char* id, const char* text, const std::function<void()>& onClick) {
    GUIStuff::GUIManager& gui = world.main.g.gui;

    GUIStuff::ElementHelpers::text_button(gui, id, text, {
        .drawType = GUIStuff::SelectableButton::DrawType::TRANSPARENT_ALL,
        .wide = true,
        .centered = false,
        .onClick = [&, onClick] {
            onClick();
            clear_right_click_popup();
        }
    });
}

// Should only be used in selection allowing tools
void DrawingProgram::selection_action_menu(Vector2f popupPos) {
    using namespace GUIStuff;
    using namespace ElementHelpers;

    GUIStuff::GUIManager& gui = world.main.g.gui;

    right_click_action_menu(popupPos, [&] {
        text_label_light(gui, "Selection menu");
        popup_menu_action_button("Paste", "Paste", [&, popupPos] {
            selection.deselect_all();
            selection.paste_clipboard(popupPos * world.main.g.final_gui_scale());
        });
        popup_menu_action_button("Paste Image", "Paste Image", [&, popupPos] {
            selection.deselect_all();
            world.main.input.call_paste(CustomEvents::PasteEvent::DataType::IMAGE, {
                .pastePosition = popupPos * world.main.g.final_gui_scale()
            });
        });
        if(selection.is_something_selected()) {
            popup_menu_action_button("Copy", "Copy", [&] {
                selection.selection_to_clipboard();
            });
            popup_menu_action_button("Cut", "Cut", [&] {
                selection.selection_to_clipboard();
                selection.delete_all();
            });
            popup_menu_action_button("Delete", "Delete", [&] {
                selection.delete_all();
            });
            popup_menu_action_button("Bring to front of layer", "Bring to front of layer", [&] {
                selection.push_selection_to_front();
            });
            popup_menu_action_button("Send to back of layer", "Send to back of layer", [&] {
                selection.push_selection_to_back();
            });
        }
    });
}

void DrawingProgram::right_click_action_menu(Vector2f popupPos, const std::function<void()>& innerContent) {
    using namespace GUIStuff;
    using namespace ElementHelpers;

    GUIStuff::GUIManager& gui = world.main.g.gui;

    gui.set_z_index(-1, [&] {
        gui.element<PositionAdjustingPopupMenu>("Selection popup menu", popupPos, [&] {
            CLAY_AUTO_ID({
                .layout = { 
                    .sizing = {.width = CLAY_SIZING_FIT(100), .height = CLAY_SIZING_FIT(0)},
                    .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                    .childGap = 1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(gui.io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(gui.io.theme->windowCorners1)
            }) {
                innerContent();
            }
        }, LayoutElement::Callbacks{
            .onClick = [&](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(button.down && button.button != InputManager::MouseButton::RIGHT && !l->mouseHovering)
                    clear_right_click_popup();
            }
        });
    });
}

void DrawingProgram::tool_options_gui(Toolbar& t) {
    using namespace GUIStuff;

    GUIStuff::GUIManager& gui = world.main.g.gui;
    auto& io = gui.io;

    const auto activeToolType = drawTool->get_type();
    float minGUIWidth = (activeToolType == DrawingProgramToolType::SCREENSHOT
                       || activeToolType == DrawingProgramToolType::WAYPOINT) ? 400 : 200;
    gui.element<LayoutElement>("Drawing program tool options gui", [&] (LayoutElement*, const Clay_ElementId& lId) {
        CLAY(lId, {
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIT(minGUIWidth), .height = CLAY_SIZING_FIT(0)},
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1)
        }) {
            if (activeToolType == DrawingProgramToolType::WAYPOINT) {
                // The waypoint panel is tall: keep it inside the window and let it scroll.
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_FIXED(minGUIWidth), .height = CLAY_SIZING_FIT(0, std::max(240.0f, io.windowSize.y() - 150.0f))},
                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                    }
                }) {
                    gui.clipping_element<ScrollArea>("tool options scroll", ScrollArea::Options{
                        .scrollVertical = true,
                        .clipVertical = true,
                        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                            CLAY_AUTO_ID({
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                    .childGap = io.theme->childGap1,
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                                }
                            }) {
                                drawTool->gui_toolbox(t);
                            }
                        }
                    });
                }
            }
            else
                drawTool->gui_toolbox(t);
        }
    });
}

void DrawingProgram::modify_grid(const NetworkingObjects::NetObjWeakPtr<WorldGrid>& gridToModify) {
    std::unique_ptr<GridModifyTool> newTool(std::make_unique<GridModifyTool>(*this));
    newTool->set_grid(gridToModify);
    switch_to_tool_ptr(std::move(newTool));
}

void DrawingProgram::update() {
    RenderStats& stats = RenderStats::get();
    const auto updateStart = std::chrono::steady_clock::now();

    selection.update();
    drawTool->tool_update();

    process_pending_psd_export();   // GL-current: run any queued group→PSD export here
    process_pending_reskin();       // main-thread: run any queued rig atlas hot-swap
    update_downloading_dropped_files();
    AI::ReangleFlow::tick(*this);   // poll any in-flight AI reangle → place on success
    AI::MeshFlow::tick(*this);      // poll any in-flight AI mesh reference → place on success
    check_updateable_components();

    if(drawCache.check_rebuild_needed_from_framerate()) {
        stats.live.bvhRebuiltThisFrame = true;
        rebuild_cache();
    }
    else if(drawCache.should_rebuild()) {
        // Fold the accumulated strokes into the existing BVH cheaply — this
        // preserves every cached surface, so it doesn't stall the way the full
        // rebuild does. Only if it can't drain the backlog (empty-tree bootstrap,
        // or a batch of strokes drawn beyond the current canvas extent) do we
        // fall back to the full rebuild.
        drawCache.absorb_unsorted_incrementally();
        if(drawCache.should_rebuild()) {
            stats.live.bvhRebuiltThisFrame = true;
            rebuild_cache();
        }
    }

    stats.live.updateMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStart).count();
}

void DrawingProgram::pen_tool_switch_check() {
    auto& pen = world.main.input.pen;
    // Engage the stylus eraser-tip ONLY on a genuine pen contact (pen.isDown).
    // SDL sets pen.isEraser (SDL_PEN_INPUT_ERASER_TIP) on hover motion/axis events
    // as well, and it is never cleared on proximity-out — so a hovering / BLE /
    // phantom stylus reporting the eraser bit with no contact used to flip the tool
    // to ERASER and erase strokes with no real input (observed on a Surface Pen with
    // no touch and no session). Gating entry on contact kills that while keeping
    // deliberate eraser-tip use (the tip engages the moment it touches the surface).
    if(pen.isEraser && pen.isDown && !temporaryEraser && tempMoveToolSwitch == TemporaryMoveToolSwitch::NONE) {
        if(drawTool->get_type() == DrawingProgramToolType::BRUSH)
            switch_to_tool(DrawingProgramToolType::ERASER);
        temporaryEraser = true;
    }
    else if(!pen.isEraser && temporaryEraser && tempMoveToolSwitch == TemporaryMoveToolSwitch::NONE) {
        if(drawTool->get_type() == DrawingProgramToolType::ERASER)
            switch_to_tool(DrawingProgramToolType::BRUSH);
        temporaryEraser = false;
    }
}

void DrawingProgram::invalidate_cache_at_component(CanvasComponentContainer::ObjInfo* objToCheck) {
    if(!selection.is_selected(objToCheck))
        drawCache.invalidate_cache_at_optional_aabb(objToCheck->obj->get_world_bounds());
}

void DrawingProgram::preupdate_component(CanvasComponentContainer::ObjInfo* objToCheck) {
    if(!selection.is_selected(objToCheck))
        drawCache.preupdate_component(objToCheck);
}

bool DrawingProgram::animations_paused() const {
    return !world.main.conf.animateWhileDrawing && !world.readerMode.is_active();
}

void DrawingProgram::check_updateable_components() {
    for(auto& comp : updateableComponents)
        comp->obj->get_comp().update(*this);
}

bool DrawingProgram::is_actual_selection_tool(DrawingProgramToolType typeToCheck) {
    return typeToCheck == DrawingProgramToolType::RECTSELECT || typeToCheck == DrawingProgramToolType::LASSOSELECT || typeToCheck == DrawingProgramToolType::EDIT;
}

bool DrawingProgram::is_selection_allowing_tool(DrawingProgramToolType typeToCheck) {
    return is_actual_selection_tool(typeToCheck) || typeToCheck == DrawingProgramToolType::PAN || typeToCheck == DrawingProgramToolType::ZOOM;
}

void DrawingProgram::switch_to_tool_ptr(std::unique_ptr<DrawingProgramToolBase> newTool) {
    drawTool->switch_tool(newTool->get_type());
    drawTool = std::move(newTool);
    clear_right_click_popup();
    world.main.g.gui.set_to_layout();
}

void DrawingProgram::duplicate_selection() { selection.duplicate_selection(); }

void DrawingProgram::switch_to_tool(DrawingProgramToolType newToolType, bool force) {
    if(newToolType != drawTool->get_type() || force) {
        // Instrumentation: record every tool change with the pen state at the moment,
        // so a spurious eraser flip (Surface Pen hover/phantom events) is traceable in
        // log.txt after the fact. Cheap — tool switches are rare, human-paced events.
        const auto& pen = world.main.input.pen;
        Logger::get().log("INFO", "[tool] switch " +
            std::to_string(static_cast<int>(drawTool->get_type())) + " -> " +
            std::to_string(static_cast<int>(newToolType)) +
            " (pen isDown=" + std::to_string(pen.isDown) +
            " isEraser=" + std::to_string(pen.isEraser) +
            " inProximity=" + std::to_string(pen.inProximity) +
            " temporaryEraser=" + std::to_string(temporaryEraser) +
            (force ? " force" : "") + ")");
        drawTool->switch_tool(newToolType);
        drawTool = DrawingProgramToolBase::allocate_tool_type(*this, newToolType);
        clear_right_click_popup();
        world.main.g.gui.set_to_layout();
    }
}

bool DrawingProgram::prevent_undo_or_redo() {
    return drawTool->prevent_undo_or_redo();
}

std::pair<SkPaint, SkPaint> DrawingProgram::select_tool_line_paint(const DrawData& drawData) {
    constexpr uint64_t INTERVAL_LENGTH = 10;
    constexpr uint64_t INTERVAL_SUM = INTERVAL_LENGTH * 2;
    constexpr uint64_t DURATION_FACTOR = 10;

    SkScalar intervals[] = {INTERVAL_LENGTH, INTERVAL_LENGTH};
    uint64_t timeSinceEpoch = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % (INTERVAL_SUM * DURATION_FACTOR);
    sk_sp<SkPathEffect> lassoLineDashEffect1 = SkDashPathEffect::Make({intervals, 2}, -std::fmod(timeSinceEpoch / DURATION_FACTOR, INTERVAL_SUM));
    sk_sp<SkPathEffect> lassoLineDashEffect2 = SkDashPathEffect::Make({intervals, 2}, -std::fmod(timeSinceEpoch / DURATION_FACTOR, INTERVAL_SUM) + INTERVAL_LENGTH);

    std::pair<SkPaint, SkPaint> selectLinePaintPair;
    selectLinePaintPair.first.setStyle(SkPaint::kStroke_Style);
    selectLinePaintPair.first.setStrokeWidth(3);
    selectLinePaintPair.first.setColor4f(SkColor4f{1.0f, 1.0f, 1.0f, 1.0f});
    selectLinePaintPair.first.setPathEffect(lassoLineDashEffect1);
    selectLinePaintPair.first.setAntiAlias(drawData.skiaAA);

    selectLinePaintPair.second.setStyle(SkPaint::kStroke_Style);
    selectLinePaintPair.second.setStrokeWidth(3);
    selectLinePaintPair.second.setColor4f(SkColor4f{0.0f, 0.0f, 0.0f, 1.0f});
    selectLinePaintPair.second.setPathEffect(lassoLineDashEffect2);
    selectLinePaintPair.second.setAntiAlias(drawData.skiaAA);

    return selectLinePaintPair;
}

void DrawingProgram::rebuild_cache() {
    if(drawTool->get_type() == DrawingProgramToolType::ERASER) {
        EraserTool* eraserTool = static_cast<EraserTool*>(drawTool.get());
        drawCache.build(eraserTool->erasedComponents);
    }
    else if(is_selection_allowing_tool(drawTool->get_type()))
        drawCache.build(selection.get_selection_as_set());
    else
        drawCache.build({});
}

void DrawingProgram::update_downloading_dropped_files() {
    std::erase_if(droppedDownloadingFiles, [&](auto& downFile) {
        switch(downFile.downData->status) {
            case FileDownloader::DownloadData::Status::SUCCESS: {
                ImageCanvasComponent& img = static_cast<ImageCanvasComponent&>(downFile.comp->obj->get_comp());
                Vector2f dropPos = (img.d.p1 + img.d.p2) * 0.5f;

                // Check before the bytes become a resource: a resource is
                // stored in the canvas and sent to every collab peer.
                if(!ResourceManager::is_canvas_image(downFile.downData->str)) {
                    Logger::get().log("WORLDFATAL", "The URL is not a PNG, JPEG or SVG image");
                    auto& parentLayerComponents = downFile.comp->obj->parentLayer->get_layer().components;
                    parentLayerComponents->erase(parentLayerComponents, downFile.comp->obj->objInfo);
                    return true;
                }
                ResourceData newResource;
                newResource.data = std::make_shared<std::string>(downFile.downData->str);
                newResource.name = downFile.downData->fileName;
                NetworkingObjects::NetObjID imageID = world.rMan.add_resource(newResource).get_net_id();
                ResourceDisplay* display = world.rMan.get_display_data(imageID);
                if(display->get_type() == ResourceDisplay::Type::FILE) {
                    Logger::get().log("WORLDFATAL", "Failed to parse image from URL");
                    auto& parentLayerComponents = downFile.comp->obj->parentLayer->get_layer().components;
                    parentLayerComponents->erase(parentLayerComponents, downFile.comp->obj->objInfo);
                }
                else {
                    Vector2f imTrueDim = display->get_dimensions();

                    float imWidth = imTrueDim.x() / (imTrueDim.x() + imTrueDim.y());
                    float imHeight = imTrueDim.y() / (imTrueDim.x() + imTrueDim.y());
                    Vector2f imDim = Vector2f{downFile.windowSizeWhenDropped.x() * imWidth, downFile.windowSizeWhenDropped.x() * imHeight} * display->get_dimension_scale();
                    img.d.p1 = dropPos - imDim;
                    img.d.p2 = dropPos + imDim;
                    img.d.imageID = imageID;
                    downFile.comp->obj->send_comp_update(*this, true);
                    downFile.comp->obj->commit_update(*this);
                }
                return true;
            }
            case FileDownloader::DownloadData::Status::FAILURE: {
                Logger::get().log("WORLDFATAL", "Failed to download data from URL");
                auto& parentLayerComponents = downFile.comp->obj->parentLayer->get_layer().components;
                parentLayerComponents->erase(parentLayerComponents, downFile.comp->obj->objInfo);
                return true;
            }
            case FileDownloader::DownloadData::Status::IN_PROGRESS:
                return false;
        }
        return false;
    });
}

void DrawingProgram::input_add_file_to_canvas_callback(const CustomEvents::AddFileToCanvasEvent& addFile) {
    add_file_to_canvas_by_path(addFile.filePath, addFile.pos);
}

void DrawingProgram::add_file_to_canvas_by_path(const std::filesystem::path& filePath, Vector2f dropPos) {
    // AUDIO.md §4 — drop an mp3 onto the canvas while the Waypoint
    // tool is active and a waypoint is selected, and the file gets
    // attached to that waypoint as audio rather than embedded as an
    // image. Routes through a budget-aware path; on success the file
    // is consumed (no image fallthrough). On failure (budget exceeded
    // / no selection / wrong tool) we fall through to the regular
    // image-drop path so the user still gets something visible.
    if (try_attach_audio_to_selected_waypoint(filePath))
        return;

    // PHASE5 — a dropped .tfx particle package spawns a ParticleCanvasComponent
    // rather than embedding as an image.
    if (try_add_particle_effect(filePath, dropPos))
        return;

    // PHASE9 M7 — a dropped/loaded glTF/.glb becomes a 3D reference model
    // (poseable if it matches our rig, else a flattened static mesh). Runs here
    // (GL-current main loop) rather than in the file-dialog callback, which can
    // fire off the GL thread.
    {
        std::string ext = filePath.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".glb" || ext == ".gltf") {
            ArmatureModalScreen::load_model_into_canvas(*this, filePath);
            return;
        }
    }

    // ANIMATED_IMPORTS — a DragonBones skeleton (…_ske.json) becomes a live rig.
    if (try_import_skeletal_rig(filePath, dropPos))
        return;

    if(layerMan.is_a_layer_being_edited()) {
        // Only images go on the canvas. Any other file used to be embedded
        // as an opaque attachment (and sent to collab peers); it is refused.
        ResourceData fileResource;
        fileResource.name = filePath.filename().string();
        fileResource.data = std::make_shared<std::string>();
        try {
            *fileResource.data = read_file_to_string(filePath);
        }
        catch(...) {
            Logger::get().log("USERINFO", "Could not open " + fileResource.name);
            return;
        }
        if(!ResourceManager::is_canvas_image(*fileResource.data)) {
            Logger::get().log("USERINFO", fileResource.name + " is not a supported image. Use PNG, JPEG or SVG.");
            return;
        }
        NetworkingObjects::NetObjTemporaryPtr<ResourceData> imageTempPtr = world.rMan.add_resource(fileResource);
        if(imageTempPtr) {
            NetworkingObjects::NetObjID imageID = imageTempPtr.get_net_id();
            ResourceDisplay* display = world.rMan.get_display_data(imageID);
            Vector2f imTrueDim = display->get_dimensions();
            CanvasComponentContainer* newContainer = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::IMAGE);
            ImageCanvasComponent& img = static_cast<ImageCanvasComponent&>(newContainer->get_comp());
            newContainer->coords = world.drawData.cam.c;
            float imWidth = imTrueDim.x() / (imTrueDim.x() + imTrueDim.y());
            float imHeight = imTrueDim.y() / (imTrueDim.x() + imTrueDim.y());
            Vector2f imDim = Vector2f{world.main.window.size.x() * imWidth, world.main.window.size.x() * imHeight} * display->get_dimension_scale();
            img.d.p1 = dropPos - imDim;
            img.d.p2 = dropPos + imDim;
            img.d.imageID = imageID;
            auto newObjInfo = layerMan.add_component_to_layer_being_edited(newContainer);
            layerMan.add_undo_place_component(newObjInfo);
        }
    }
}

bool DrawingProgram::try_import_skeletal_rig(const std::filesystem::path& skeletonPath, Vector2f dropPos) {
#ifdef HVYM_HAS_DRAGONBONES
    // Only handle DragonBones skeletons: "<base>_ske.json". Anything else falls
    // through to the image-drop path.
    const std::string fn = skeletonPath.filename().string();
    const std::string suffix = "_ske.json";
    if (fn.size() <= suffix.size() ||
        fn.compare(fn.size() - suffix.size(), suffix.size(), suffix) != 0)
        return false;

    const std::string base = fn.substr(0, fn.size() - suffix.size());
    const auto dir = skeletonPath.parent_path();
    const auto texJsonPath = dir / (base + "_tex.json");
    const auto texPngPath  = dir / (base + "_tex.png");
    std::error_code ec;
    if (!std::filesystem::exists(texJsonPath, ec) || !std::filesystem::exists(texPngPath, ec)) {
        Logger::get().log("USERINFO",
            "Import rig: expected '" + base + "_tex.json' and '" + base + "_tex.png' beside the _ske.json.");
        return true;
    }
    auto skeRes     = world.rMan.add_resource_file(skeletonPath);
    auto texJsonRes = world.rMan.add_resource_file(texJsonPath);
    auto texPngRes  = world.rMan.add_resource_file(texPngPath);
    if (!skeRes || !texJsonRes || !texPngRes) {
        Logger::get().log("USERINFO", "Import rig: could not read the rig files.");
        return true;
    }
    auto* container = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::SKELETAL);
    auto& comp = static_cast<SkeletalCanvasComponent&>(container->get_comp());
    comp.d.skeletonResId  = skeRes.get_net_id();
    comp.d.atlasJsonResId = texJsonRes.get_net_id();
    comp.d.atlasPngResId  = texPngRes.get_net_id();
    comp.d.pos = dropPos;                        // draw the rig's local origin at the drop point
    container->coords = world.drawData.cam.c;    // world-anchored camera space (snapshot)
    // Each rig gets its own layer, named after it and inserted directly above the
    // selected layer, so it shows in the layer stack and can be re-sorted like any
    // other layer (it used to vanish into whichever layer happened to be selected).
    layerMan.listGUI.create_layer_above_editing_nested(base);
    auto newObjInfo = layerMan.add_component_to_layer_being_edited(container);
    layerMan.add_undo_place_component(newObjInfo);
    Logger::get().log("USERINFO", "Imported 2D skeletal rig: " + base + " (new layer '" + base + "')");
    return true;
#else
    (void)skeletonPath; (void)dropPos;
    return false;
#endif
}

bool DrawingProgram::try_attach_audio_to_selected_waypoint(const std::filesystem::path& filePath) {
    // Gate: only fire when the Waypoint tool is active AND a waypoint
    // is selected. Otherwise return false so the caller falls through
    // to the regular image-drop path.
    if (!drawTool || drawTool->get_type() != DrawingProgramToolType::WAYPOINT)
        return false;
    if (!world.wpGraph.has_selection())
        return false;

    // Case-insensitive .mp3 extension check. Drops of .wav / .ogg
    // etc. fall through to the image path for now (miniaudio could
    // decode them, but the design pins on mp3 for v1 to keep the
    // attach UX explicit).
    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".mp3")
        return false;

    // Budget check: file size on disk + current cumulative audio
    // bytes must stay under 30 MB. file_size can throw on weird
    // filesystem states (broken symlink, permission denied); catch
    // and bail to the image path which will surface its own error.
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(filePath, ec);
    if (ec) {
        Logger::get().log("WORLDFATAL",
            "[audio attach] file_size failed for " + filePath.string() +
            ": " + ec.message());
        return false;
    }
    const size_t current = Waypoint::compute_canvas_audio_total_bytes(world);
    if (current + static_cast<size_t>(fileSize) > Waypoint::TOTAL_AUDIO_BUDGET_BYTES) {
        const double cap_mb     = Waypoint::TOTAL_AUDIO_BUDGET_BYTES / (1024.0 * 1024.0);
        const double current_mb = current / (1024.0 * 1024.0);
        const double file_mb    = fileSize / (1024.0 * 1024.0);
        Logger::get().log("WORLDFATAL",
            std::format("Audio budget exceeded — canvas total is {:.1f} MB / {:.1f} MB, "
                        "file would add {:.1f} MB.",
                        current_mb, cap_mb, file_mb));
        // Return true so the caller does NOT fall through to image-
        // drop: the user clearly meant to attach audio, surfacing an
        // image of a refused mp3 would be weirder than just refusing.
        return true;
    }

    // Register the mp3 bytes as a ResourceData. add_resource_file
    // reads the file from disk and stores its bytes; returns a temp
    // pointer we can grab the NetObjID off.
    auto resourceTempPtr = world.rMan.add_resource_file(filePath);
    if (!resourceTempPtr) {
        Logger::get().log("WORLDFATAL",
            "[audio attach] add_resource_file failed for " + filePath.string());
        return true;  // user-intent was audio; don't fall through
    }
    const NetworkingObjects::NetObjID audioResourceId = resourceTempPtr.get_net_id();

    // Set the audio id on the currently-selected waypoint and
    // broadcast the change. Doesn't touch audioLoops / stopAudio —
    // artist toggles those separately on the panel.
    const auto selId = world.wpGraph.get_selected();
    auto wpRef = world.netObjMan.get_obj_temporary_ref_from_id<Waypoint>(selId);
    if (!wpRef) {
        Logger::get().log("WORLDFATAL",
            "[audio attach] selected waypoint went stale during attach");
        return true;
    }
    wpRef->set_audio_id(audioResourceId);
    Waypoint::publish_audio_id_update(wpRef);
    return true;
}

bool DrawingProgram::try_add_particle_effect(const std::filesystem::path& filePath, Vector2f dropPos) {
    (void)dropPos;
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    // PHASE5.1: dropping a .eff imports it as an FX library (same as
    // File > Import FX Library). Effects are then placed with the particle
    // brush, not dropped directly — so we consume the drop here.
    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".eff")
        return false;
    import_fx_library(filePath);   // host-gated inside
    return true;
#else
    (void)filePath;
    return false;
#endif
}

DrawingProgram::~DrawingProgram() = default;   // here FxLibraryStore is complete

#ifdef HVYM_HAS_TIMELINEFX_LEGACY
LegacyFxLibrary* DrawingProgram::resolve_fx_library(const NetworkingObjects::NetObjID& rid) {
    if (!fxStore) fxStore = std::make_unique<FxLibraryStore>();
    for (const auto& e : fxStore->entries())
        if (e.resourceId == rid) return e.lib.get();
    // Not imported this session — parse from the embedded resource + cache it.
    auto resPtr = world.netObjMan.get_obj_temporary_ref_from_id<ResourceData>(rid);
    if (!resPtr) return nullptr;
    const ResourceData& res = *resPtr;
    if (!res.data || res.data->empty()) return nullptr;
    auto lib = std::make_unique<LegacyFxLibrary>();
    if (!lib->loadFromEff(res.data->data(), res.data->size())) return nullptr;
    LegacyFxLibrary* raw = lib.get();
    // An older copy of a library that has since been imported again (kept for the
    // placed effects the new copy does not have): say so in the panel.
    std::string label = res.name;
    for (const auto& e : fxStore->entries())
        if (FxLibraryStore::same_name(e.name, res.name)) { label += " (older version)"; break; }
    fxStore->add(rid, label, std::move(lib));
    return raw;
}
#endif

void DrawingProgram::trigger_touch_particles(Vector2f camPos) {
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    using namespace SCollision;
    // A small collider at the tap point (cam space) -> world.
    ColliderCollection<float> cC;
    const float r = 4.0f;
    Vector2f lo = camPos - Vector2f{r, r};
    Vector2f hi = camPos + Vector2f{r, r};
    std::array<Vector2f, 4> t = triangle_from_rect_points(lo, hi);
    cC.triangle.emplace_back(t[0], t[1], t[2]);
    cC.triangle.emplace_back(t[2], t[3], t[0]);
    auto cCWorld = world.drawData.cam.c.collider_to_world<ColliderCollection<WorldScalar>, ColliderCollection<float>>(cC);

    // updateableComponents is the small set of animating components (particles +
    // GIFs); only ON_TOUCH particles under the tap get triggered.
    for (auto* info : updateableComponents) {
        if (!info) continue;
        CanvasComponent& comp = info->obj->get_comp();
        if (comp.get_type() != CanvasComponentType::PARTICLE) continue;
        ParticleCanvasComponent& pc = static_cast<ParticleCanvasComponent&>(comp);
        if (pc.d.playMode != PARTICLE_PLAY_ON_TOUCH) continue;
        if (info->obj->collides_with_world_coords(world.drawData.cam.c, cCWorld))
            pc.trigger_touch();
    }
#else
    (void)camPos;
#endif
}

void DrawingProgram::deliver_canvas_event(uint32_t eventId) {
    // Rigs are all in updateableComponents (the animating set).
    for (auto* info : updateableComponents) {
        if (!info) continue;
        CanvasComponent& comp = info->obj->get_comp();
        if (comp.get_type() == CanvasComponentType::SKELETAL)
            static_cast<SkeletalCanvasComponent&>(comp).on_event(eventId);
        else if (comp.get_type() == CanvasComponentType::PARTICLE)
            static_cast<ParticleCanvasComponent&>(comp).on_event(eventId);
    }
    layerMan.deliver_event(eventId);   // flip-book groups
}

void DrawingProgram::trigger_touch_skeletal(Vector2f camPos) {
#ifdef HVYM_HAS_DRAGONBONES
    using namespace SCollision;
    // A small collider at the tap point (cam space) -> world. Mirrors
    // trigger_touch_particles.
    ColliderCollection<float> cC;
    const float r = 4.0f;
    Vector2f lo = camPos - Vector2f{r, r};
    Vector2f hi = camPos + Vector2f{r, r};
    std::array<Vector2f, 4> t = triangle_from_rect_points(lo, hi);
    cC.triangle.emplace_back(t[0], t[1], t[2]);
    cC.triangle.emplace_back(t[2], t[3], t[0]);
    auto cCWorld = world.drawData.cam.c.collider_to_world<ColliderCollection<WorldScalar>, ColliderCollection<float>>(cC);

    // Only ON_TOUCH rigs under the tap get triggered (AUTO rigs already loop).
    for (auto* info : updateableComponents) {
        if (!info) continue;
        CanvasComponent& comp = info->obj->get_comp();
        if (comp.get_type() != CanvasComponentType::SKELETAL) continue;
        SkeletalCanvasComponent& sc = static_cast<SkeletalCanvasComponent&>(comp);
        // EVENTS.md: a tap fires the rig's "when tapped" rows whatever its play
        // mode; the ON_TOUCH play stays as it was and is independent of them.
        const bool tapPlays = sc.listens_to(EVENT_ID_TAPPED);   // a clip set to play "when tapped"
        if (sc.d.playMode != SKELETAL_PLAY_ON_TOUCH && sc.d.fireOnTap.empty() && !tapPlays) continue;
        if (!info->obj->collides_with_world_coords(world.drawData.cam.c, cCWorld)) continue;
        if (sc.d.playMode == SKELETAL_PLAY_ON_TOUCH) sc.trigger_touch();
        if (tapPlays) sc.on_event(EVENT_ID_TAPPED);
        world.readerMode.fire_rows(sc.d.fireOnTap);
    }
#else
    (void)camPos;
#endif
}

void DrawingProgram::request_psd_export(const std::filesystem::path& path, NetworkingObjects::NetObjID groupItemId) {
    // Stash only; the GPU render happens on the GL thread in process_pending_psd_export().
    pendingPsdExport.active = true;
    pendingPsdExport.path = path;
    pendingPsdExport.groupItemId = groupItemId;
}

void DrawingProgram::process_pending_psd_export() {
    if (!pendingPsdExport.active) return;
    pendingPsdExport.active = false;
    auto ref = world.netObjMan.get_obj_temporary_ref_from_id<DrawingProgramLayerListItem>(pendingPsdExport.groupItemId);
    if (!ref) {
        Logger::get().log("USERINFO", "Export PSD: the selected group is no longer available.");
        return;
    }
    try {
        PsdExport::export_group(*this, *ref, pendingPsdExport.path);
    }
    catch (const std::exception& e) {
        Logger::get().log("WORLDFATAL", std::string("Export PSD failed: ") + e.what());
    }
}

void DrawingProgram::request_reskin(const std::filesystem::path& atlasJsonPath, NetworkingObjects::NetObjID compId) {
    pendingReskin.active = true;
    pendingReskin.atlasJsonPath = atlasJsonPath;
    pendingReskin.compId = compId;
}

void DrawingProgram::process_pending_reskin() {
    if (!pendingReskin.active) return;
    pendingReskin.active = false;
    auto ref = world.netObjMan.get_obj_temporary_ref_from_id<CanvasComponentContainer>(pendingReskin.compId);
    if (!ref) {
        Logger::get().log("USERINFO", "Re-skin: the rig is no longer available.");
        return;
    }
    if (ref->get_comp().get_type() != CanvasComponentType::SKELETAL) {
        Logger::get().log("USERINFO", "Re-skin: the selected component is not a 2D rig.");
        return;
    }
    // The artist picks the new "<base>_tex.json"; its atlas image is the sibling
    // "<base>_tex.png".
    const std::filesystem::path jsonPath = pendingReskin.atlasJsonPath;
    std::filesystem::path pngPath = jsonPath;
    pngPath.replace_extension(".png");
    std::error_code ec;
    if (!std::filesystem::exists(pngPath, ec)) {
        Logger::get().log("USERINFO",
            "Re-skin: expected a sibling PNG (" + pngPath.filename().string() + ") next to the atlas JSON.");
        return;
    }
    auto jRes = world.rMan.add_resource_file(jsonPath);
    auto pRes = world.rMan.add_resource_file(pngPath);
    if (!jRes || !pRes) {
        Logger::get().log("USERINFO", "Re-skin: could not read the atlas files.");
        return;
    }
    auto& sk = static_cast<SkeletalCanvasComponent&>(ref->get_comp());
    sk.reskin(jRes.get_net_id(), pRes.get_net_id());
    ref->commit_update(*this);
    ref->send_comp_update(*this, true);
    Logger::get().log("USERINFO", "Re-skinned rig with a new atlas.");
}

void DrawingProgram::update_flipbook_playback(float deltaTime) {
    // PHASE10 Feature B — advance every live flip-book group's frame. Playback
    // only runs in viewer/reader mode or under a group's transient preview
    // override; the manager walk enforces that + holds the edit frame otherwise.
    if(!layerMan.layer_tree_root_exists())
        return;
    layerMan.update_flipbook_playback(deltaTime, world.readerMode.is_active(), world.drawData);
}

void DrawingProgram::trigger_touch_flipbooks(Vector2f camPos) {
    // PHASE10 Feature B — reader-mode tap starts any ON_TOUCH flip-book group
    // under the cursor. Mirrors trigger_touch_particles' tap collider.
    using namespace SCollision;
    if(!layerMan.layer_tree_root_exists())
        return;
    ColliderCollection<float> cC;
    const float r = 4.0f;
    Vector2f lo = camPos - Vector2f{r, r};
    Vector2f hi = camPos + Vector2f{r, r};
    std::array<Vector2f, 4> t = triangle_from_rect_points(lo, hi);
    cC.triangle.emplace_back(t[0], t[1], t[2]);
    cC.triangle.emplace_back(t[2], t[3], t[0]);
    auto cCWorld = world.drawData.cam.c.collider_to_world<ColliderCollection<WorldScalar>, ColliderCollection<float>>(cC);
    layerMan.trigger_touch_flipbooks(world.drawData.cam.c, cCWorld);
}

void DrawingProgram::import_fx_library(const std::filesystem::path& filePath, bool confirmed) {
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    // Host-authored, like dropped effects: a joined (non-server) client may not import.
    if (world.netObjMan.is_connected() && !world.netObjMan.is_server()) {
        Logger::get().log("WORLDFATAL", "[FxLibrary] only the host can import particle libraries");
        return;
    }
    sk_sp<SkData> bytes = SkData::MakeFromFileName(filePath.string().c_str());
    if (!bytes || bytes->isEmpty()) {
        Logger::get().log("WORLDFATAL", "[FxLibrary] could not read " + filePath.string());
        return;
    }
    // Parse + validate before embedding so we never store a junk asset.
    auto lib = std::make_unique<LegacyFxLibrary>();
    if (!lib->loadFromEff(bytes->data(), bytes->size())) {
        Logger::get().log("WORLDFATAL",
                          "[FxLibrary] not a valid .eff library: " + filePath.filename().string());
        return;
    }
    std::vector<std::string> names = lib->topLevelEffectNames();
    const std::string libName = filePath.filename().string();
    const std::string fromFolder = filePath.parent_path().string();
    if (!fxStore) fxStore = std::make_unique<FxLibraryStore>();

    // A library is known by its file name. Find the copies of this one already in
    // the canvas: in the panel, and behind every placed effect.
    std::vector<ParticleCanvasComponent*> placed;   // effects that use a copy of this library
    std::vector<CanvasComponentContainer::ObjInfo*> placedInfo;
    std::unordered_set<NetworkingObjects::NetObjID> oldIds;
    for (auto* oi : layerMan.get_flattened_component_list()) {
        if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::PARTICLE) continue;
        auto& pc = static_cast<ParticleCanvasComponent&>(oi->obj->get_comp());
        auto res = world.netObjMan.get_obj_temporary_ref_from_id<ResourceData>(pc.d.libraryResourceId);
        if (!res || !FxLibraryStore::same_name(res->name, libName)) continue;
        placed.push_back(&pc);
        placedInfo.push_back(oi);
        oldIds.insert(pc.d.libraryResourceId);
    }
    for (const auto& e : fxStore->entries())
        if (FxLibraryStore::same_name(e.name, libName)) oldIds.insert(e.resourceId);
    std::unordered_set<std::string> oldEffects;
    for (const auto& id : oldIds)
        if (LegacyFxLibrary* old = resolve_fx_library(id))
            for (auto& n : old->topLevelEffectNames()) oldEffects.insert(n);
    const std::string prevActive = fxStore->hasActive() ? fxStore->activeEffect() : std::string();

    // The same bytes as a copy already here: nothing to replace.
    for (const auto& id : oldIds) {
        auto r = world.netObjMan.get_obj_temporary_ref_from_id<ResourceData>(id);
        if (r && r->data && r->data->size() == bytes->size() &&
            std::memcmp(r->data->data(), bytes->data(), bytes->size()) == 0 && oldIds.size() == 1) {
            Logger::get().log("USERINFO", libName + " from " + fromFolder + " is the same as the copy already in this canvas; nothing changed.");
            return;
        }
    }
    // Replacing a library the canvas already has: ask first, showing what changes.
    if (!oldIds.empty() && !confirmed) {
        FxImportPlan plan;
        plan.file = filePath;
        plan.libName = libName;
        plan.effects = names.size();
        for (const auto& n : names)
            if (!oldEffects.contains(n)) plan.added.push_back(n);
        std::map<std::string, int> missingCount;
        for (ParticleCanvasComponent* pc : placed) {
            if (lib->GetEffect(pc->d.effectName.c_str())) ++plan.moving;
            else ++missingCount[pc->d.effectName];
        }
        for (const auto& [n, k] : missingCount)
            plan.missing.push_back(n + " (" + std::to_string(k) + " placed)");
        pendingFxImport = std::move(plan);
        return;
    }

    // Embed the bytes as a canvas asset (identical bytes give back the same asset).
    auto res = world.rMan.add_resource_file(filePath);
    if (!res) {
        Logger::get().log("WORLDFATAL", "[FxLibrary] could not embed " + libName);
        return;
    }
    const NetworkingObjects::NetObjID newId = res.get_net_id();
    if (oldIds.size() == 1 && oldIds.contains(newId)) {
        Logger::get().log("USERINFO", libName + " from " + fromFolder + " is the same as the copy already in this canvas; nothing changed.");
        return;
    }

    // Replace: the new copy takes the name's place in the panel, and every placed
    // effect moves to it when the new copy still has that effect.
    fxStore->remove_named_except(libName, newId);
    int idx = fxStore->add(newId, libName, std::move(lib));
    LegacyFxLibrary* newLib = fxStore->entries()[idx].lib.get();
    size_t moved = 0;
    std::set<std::string> missing;
    for (size_t i = 0; i < placed.size(); ++i) {
        ParticleCanvasComponent& pc = *placed[i];
        if (pc.d.libraryResourceId == newId) continue;
        if (!newLib->GetEffect(pc.d.effectName.c_str())) { missing.insert(pc.d.effectName); continue; }
        pc.set_library(newId);
        placedInfo[i]->obj->commit_update(*this);
        placedInfo[i]->obj->send_comp_update(*this, false);
        ++moved;
    }
    if (!fxStore->hasActive() && !names.empty()) {
        const bool keep = std::find(names.begin(), names.end(), prevActive) != names.end();
        fxStore->setActive(idx, keep ? prevActive : names.front());
    }

    std::string list;
    for (size_t i = 0; i < names.size(); ++i) list += (i ? ", " : "") + names[i];
    Logger::get().log("INFO", "[FxLibrary] imported " + std::to_string(names.size()) +
                      " effects from " + filePath.string() + ": " + list);
    if (oldIds.empty()) {
        Logger::get().log("USERINFO", "Imported " + libName + " from " + fromFolder + ": " + std::to_string(names.size()) + " effects.");
        return;
    }
    std::string added;
    for (const auto& n : names)
        if (!oldEffects.contains(n)) added += (added.empty() ? "" : ", ") + n;
    Logger::get().log("USERINFO", "Replaced " + libName + " in this canvas with the copy from " + fromFolder + ". " +
        std::to_string(names.size()) + " effects" + (added.empty() ? ", none new" : ", new: " + added) + ". " +
        std::to_string(moved) + " placed effect(s) now use the new copy.");
    if (!missing.empty()) {
        std::string m;
        for (const auto& n : missing) m += (m.empty() ? "" : ", ") + n;
        Logger::get().log("WORLDFATAL", "Not in the new " + libName + ": " + m +
            ". Those placed effects keep the older copy.");
    }
#else
    (void)filePath;
#endif
}

CanvasComponentContainer::ObjInfo* DrawingProgram::add_file_to_canvas_by_data(const std::string& fileName, std::string_view fileBuffer, Vector2f dropPos) {
    if(layerMan.is_a_layer_being_edited()) {
        ResourceData newResource;
        newResource.data = std::make_shared<std::string>(fileBuffer);
        newResource.name = fileName;
        if(!ResourceManager::is_canvas_image(*newResource.data)) {
            Logger::get().log("USERINFO", fileName + " is not a supported image. Use PNG, JPEG or SVG.");
            return nullptr;
        }
        NetworkingObjects::NetObjID imageID = world.rMan.add_resource(newResource).get_net_id();
        ResourceDisplay* display = world.rMan.get_display_data(imageID);
        Vector2f imTrueDim = display->get_dimensions();
        CanvasComponentContainer* newContainer = new CanvasComponentContainer(world.netObjMan, CanvasComponentType::IMAGE);
        ImageCanvasComponent& img = static_cast<ImageCanvasComponent&>(newContainer->get_comp());
        newContainer->coords = world.drawData.cam.c;
        float imWidth = imTrueDim.x() / (imTrueDim.x() + imTrueDim.y());
        float imHeight = imTrueDim.y() / (imTrueDim.x() + imTrueDim.y());
        Vector2f imDim = Vector2f{world.main.window.size.x() * imWidth, world.main.window.size.x() * imHeight} * display->get_dimension_scale();
        img.d.p1 = dropPos - imDim;
        img.d.p2 = dropPos + imDim;
        img.d.imageID = imageID;
        CanvasComponentContainer::ObjInfo* newObjInfo = layerMan.add_component_to_layer_being_edited(newContainer);
        layerMan.add_undo_place_component(newObjInfo);
        return newObjInfo;
    }
    return nullptr;
}

float DrawingProgram::drag_point_radius() {
    return 8.0f * world.main.g.final_gui_scale();
}

void DrawingProgram::draw_drag_circle(SkCanvas* canvas, const Vector2f& sPos, const SkColor4f& c, const DrawData& drawData, float radiusMultiplier) {
    float constantRadius = drag_point_radius() * radiusMultiplier;
    float constantThickness = constantRadius * 0.2f;
    canvas->drawCircle(sPos.x(), sPos.y(), constantRadius, SkPaint(c));
    SkPaint paintOutline(SkColor4f{0.95f, 0.95f, 0.95f, 1.0f});
    paintOutline.setStroke(true);
    paintOutline.setStrokeWidth(constantThickness);
    paintOutline.setAntiAlias(drawData.skiaAA);
    canvas->drawCircle(sPos.x(), sPos.y(), constantRadius, paintOutline);
}

void DrawingProgram::load_file(cereal::PortableBinaryInputArchive& a, VersionNumber version) {
    layerMan.load_file(a, version);
}

void DrawingProgram::save_file(cereal::PortableBinaryOutputArchive& a) const {
    layerMan.save_file(a);
}

void DrawingProgram::get_used_resources(std::unordered_set<NetworkingObjects::NetObjID>& resourceSet) {
    layerMan.get_used_resources(resourceSet);
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    // A library imported but not yet used by any placed effect is kept too (it
    // used to be dropped on save). Only the newest copy of a name is listed, so
    // an older copy goes once nothing placed uses it.
    if (fxStore)
        for (const auto& e : fxStore->entries())
            if (e.name.find(" (older version)") == std::string::npos) resourceSet.insert(e.resourceId);
#endif
}

void DrawingProgram::draw(SkCanvas* canvas, const DrawData& drawData) {
    if(drawData.takingScreenshot) {
        layerMan.draw(canvas, drawData);   // screenshots/exports are not real frames; skip stats
        return;
    }

    RenderStats& stats = RenderStats::get();
    ++stats.live.drawCalls;   // counters reset per real frame in SDL_AppIterate; accumulate here
    const auto drawStart = std::chrono::steady_clock::now();

    if(layerMan.any_visible_parallax_layer() || layerMan.any_visible_flipbook_layer()) {
        // PHASE10 Feature B shares this bypass: a live flip-book group draws one
        // frame of N, which the cache (composites all children) can't represent,
        // so the tree is walked directly each frame — DrawingProgramLayerFolder::
        // draw_flipbook_frame picks the active frame. Same rationale as parallax:
        // PHASE4 Part A M2: parallax bypass. The window/BVH caches bake
        // cross-layer composites under ONE camera; with per-layer derived
        // cameras those composites are wrong, so while any visible layer
        // has depth, the layer tree is walked directly each frame (the
        // same path screenshots use — LayerListItem::draw applies the
        // derived cameras). Perf note (PHASE4.md §5): parallaxed canvases
        // redraw uncached; Flatten Layer is the mitigation for
        // heavy layers. Depth-0-everywhere canvases never reach this
        // branch and keep the cache path bit-identically.
        canvas->saveLayer(nullptr, nullptr);
            canvas->clear(SkColor4f{0.0f, 0.0f, 0.0f, 0.0f});
            DrawData walkDD = drawData;
            walkDD.skipSelectedComponents = true;  // selection preview draws below
            layerMan.draw(canvas, walkDD);
            canvas->saveLayer(nullptr, nullptr);
                selection.draw_components(canvas, drawData);
            canvas->restore();
        canvas->restore();

        for(auto& droppedDownFile : droppedDownloadingFiles)
            static_cast<ImageCanvasComponent&>(droppedDownFile.comp->obj->get_comp()).draw_download_progress_bar(canvas, drawData, droppedDownFile.downData->progress);

        for(auto& c : updateableComponents) {
            if(c->obj->get_comp().get_type() == CanvasComponentType::IMAGE) {
                auto& img = static_cast<ImageCanvasComponent&>(c->obj->get_comp());
                float progress = drawData.main->world->rMan.get_resource_retrieval_progress(img.d.imageID);
                img.draw_download_progress_bar(canvas, drawData, progress);
            }
        }

        selection.draw_gui(canvas, drawData);
        drawTool->draw(canvas, drawData);
        draw_mask_outlines(canvas, drawData);
    }
    else {
        canvas->saveLayer(nullptr, nullptr);
            canvas->clear(SkColor4f{0.0f, 0.0f, 0.0f, 0.0f});
            drawCache.update_and_draw_cached_canvas(canvas, drawData);
            canvas->saveLayer(nullptr, nullptr);
                selection.draw_components(canvas, drawData);
            canvas->restore();
        canvas->restore();

        for(auto& droppedDownFile : droppedDownloadingFiles)
            static_cast<ImageCanvasComponent&>(droppedDownFile.comp->obj->get_comp()).draw_download_progress_bar(canvas, drawData, droppedDownFile.downData->progress);

        for(auto& c : updateableComponents) {
            if(c->obj->get_comp().get_type() == CanvasComponentType::IMAGE) {
                auto& img = static_cast<ImageCanvasComponent&>(c->obj->get_comp());
                float progress = drawData.main->world->rMan.get_resource_retrieval_progress(img.d.imageID);
                img.draw_download_progress_bar(canvas, drawData, progress);
            }
        }

        selection.draw_gui(canvas, drawData);
        drawTool->draw(canvas, drawData);
        draw_mask_outlines(canvas, drawData);
    }

    draw_ai_busy_overlay(canvas, drawData);   // dim + "Building…" while a request is in flight

    stats.live.drawMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart).count();
}

bool DrawingProgram::ai_busy_modal_active() const {
    // Both flows are UI-thread-only, so is_busy() is a plain read here.
    return (AI::ReangleFlow::is_busy() || AI::MeshFlow::is_busy()) && !aiBusyModalDismissed;
}

void DrawingProgram::draw_ai_busy_overlay(SkCanvas* canvas, const DrawData& drawData) {
    // Only while a reangle/mesh request is actually in flight. Both flows are UI-
    // thread-only, so is_busy() is a plain read here.
    const bool reangleBusy = AI::ReangleFlow::is_busy();
    const bool meshBusy = AI::MeshFlow::is_busy();
    if(!reangleBusy && !meshBusy) {
        // Idle frame: arm the modal again for the next build.
        aiBusyModalDismissed = false;
        return;
    }
    if(!drawData.main)
        return;

    const float w = static_cast<float>(drawData.main->window.size.x());
    const float h = static_cast<float>(drawData.main->window.size.y());
    if(w <= 0.0f || h <= 0.0f)
        return;

    const char* text = meshBusy ? "Building 3D reference\xE2\x80\xA6" : "Building model\xE2\x80\xA6";
    const size_t textLen = std::strlen(text);
    const bool modal = !aiBusyModalDismissed;

    // Gentle pulse for the leading dot so it reads as "working". Frame-based (no
    // clock dependency); ~stable across resizes.
    static uint32_t sBusyFrame = 0;
    ++sBusyFrame;
    const float pulse = 0.45f + 0.55f * (0.5f + 0.5f * std::sin(sBusyFrame * 0.11f));

    SkFont font;
    // MODAL: a larger, centred card — a generation is a commit-and-wait operation, so
    // the whole canvas dims and input is blocked (ai_busy_modal_active) until it lands.
    // DISMISSED (Esc): fall back to the small non-blocking bottom pill so a slow cold
    // start can't trap the artist — the request keeps running and still places.
    font.setSize(modal ? std::clamp(h * 0.034f, 20.0f, 34.0f)
                       : std::clamp(h * 0.024f, 14.0f, 24.0f));
    font.setEdging(SkFont::Edging::kAntiAlias);
    if(drawData.main->fonts) {
        auto it = drawData.main->fonts->map.find("Roboto");
        if(it != drawData.main->fonts->map.end())
            font.setTypeface(it->second);
    }
    const float textWidth = font.measureText(text, textLen, SkTextEncoding::kUTF8);
    SkFontMetrics fm;
    font.getMetrics(&fm);
    const float textH = fm.fDescent - fm.fAscent;
    const float fontSize = font.getSize();

    if(modal) {
        // Full-canvas dim so the card reads as a deliberate state over the drawing.
        SkPaint dim;
        dim.setColor4f(SkColor4f{0.05f, 0.05f, 0.07f, 0.55f});
        canvas->drawRect(SkRect::MakeXYWH(0.0f, 0.0f, w, h), dim);
    }

    // A hint line under the label (modal only) so the artist knows the wait is normal
    // and how to keep working.
    const char* hint = "This usually takes a few seconds \xE2\x80\x94 press Esc to keep working";
    const size_t hintLen = std::strlen(hint);
    SkFont hintFont;
    hintFont.setSize(std::clamp(fontSize * 0.46f, 11.0f, 16.0f));
    hintFont.setEdging(SkFont::Edging::kAntiAlias);
    if(drawData.main->fonts) {
        auto it = drawData.main->fonts->map.find("Roboto");
        if(it != drawData.main->fonts->map.end())
            hintFont.setTypeface(it->second);
    }
    const float hintWidth = modal ? hintFont.measureText(hint, hintLen, SkTextEncoding::kUTF8) : 0.0f;
    SkFontMetrics hfm;
    hintFont.getMetrics(&hfm);
    const float hintH = modal ? (hfm.fDescent - hfm.fAscent) : 0.0f;
    const float hintGap = modal ? fontSize * 0.45f : 0.0f;

    const float padX = fontSize * 0.85f;
    const float padY = fontSize * 0.55f;
    const float dotR = fontSize * 0.22f;
    const float dotGap = fontSize * 0.55f;
    const float rowW = dotR * 2.0f + dotGap + textWidth;
    const float bodyW = std::max(rowW, hintWidth);
    const float cardW = padX * 2.0f + bodyW;
    const float rowH = std::max(textH, dotR * 2.0f);
    const float cardH = padY * 2.0f + rowH + (modal ? hintGap + hintH : 0.0f);
    const float cardX = (w - cardW) * 0.5f;
    // MODAL: centred. DISMISSED: floats above the bottom edge (the old pill spot).
    const float cardY = modal ? (h - cardH) * 0.5f : (h - cardH - h * 0.06f);

    SkPaint cardBg;
    cardBg.setAntiAlias(true);
    cardBg.setColor4f(modal ? SkColor4f{0.12f, 0.12f, 0.15f, 0.96f}
                            : SkColor4f{0.10f, 0.10f, 0.12f, 0.86f});
    const float corner = modal ? std::clamp(fontSize * 0.5f, 12.0f, 22.0f) : cardH * 0.5f;
    canvas->drawRoundRect(SkRect::MakeXYWH(cardX, cardY, cardW, cardH), corner, corner, cardBg);

    // Leading pulsing dot, vertically centred on the label row.
    const float rowCy = cardY + padY + rowH * 0.5f;
    SkPaint dotPaint;
    dotPaint.setAntiAlias(true);
    dotPaint.setColor4f(SkColor4f{0.55f, 0.80f, 1.0f, pulse});
    const float dotCx = cardX + padX + dotR;
    canvas->drawCircle(dotCx, rowCy, dotR, dotPaint);

    // Label.
    SkPaint textPaint;
    textPaint.setAntiAlias(true);
    textPaint.setColor4f(SkColor4f{0.96f, 0.96f, 0.97f, 1.0f});
    const float textX = dotCx + dotR + dotGap;
    const float textY = rowCy - (fm.fAscent + fm.fDescent) * 0.5f;
    canvas->drawSimpleText(text, textLen, SkTextEncoding::kUTF8, textX, textY, font, textPaint);

    if(modal) {
        // Hint line, centred under the label row.
        SkPaint hintPaint;
        hintPaint.setAntiAlias(true);
        hintPaint.setColor4f(SkColor4f{0.72f, 0.74f, 0.80f, 1.0f});
        const float hintX = cardX + (cardW - hintWidth) * 0.5f;
        const float hintY = cardY + padY + rowH + hintGap - hfm.fAscent;
        canvas->drawSimpleText(hint, hintLen, SkTextEncoding::kUTF8, hintX, hintY, hintFont, hintPaint);
    }
}

void DrawingProgram::draw_mask_outlines(SkCanvas* canvas, const DrawData& drawData) {
    // Editing aid only: skip in exports and reader mode.
    if(drawData.takingScreenshot || world.readerMode.is_active())
        return;
    // Only outline masks on the layer currently being edited — on other layers
    // they clip silently so the art isn't cluttered with red dashes.
    auto editLayer = layerMan.get_editing_layer().lock();
    if(!editLayer || editLayer->is_folder() || !editLayer->get_visible())
        return;
    auto& components = editLayer->get_layer().components;
    if(!components)
        return;
    SkPaint paint;
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setColor4f(SkColor4f{0.95f, 0.12f, 0.12f, 0.9f});   // red
    paint.setAntiAlias(true);
    for(auto& p : *components) {
        CanvasComponentContainer& container = *p.obj;
        CanvasComponent& comp = container.get_comp();
        if(!comp.is_mask())
            continue;
        std::optional<SkPath> localPath = comp.get_mask_path();
        if(!localPath.has_value())
            continue;
        // Keep the dash ~constant in screen pixels: transform_sk_canvas scales
        // local->screen by `scale` screen px per local unit, so divide widths by it.
        const float scale = container.calculate_draw_transform(drawData).scale;
        if(scale <= 0.0f)
            continue;
        paint.setStrokeWidth(2.0f / scale);
        const SkScalar dash[2] = {7.0f / scale, 5.0f / scale};
        paint.setPathEffect(SkDashPathEffect::Make(SkSpan<const SkScalar>(dash, 2), 0.0f));
        canvas->save();
        container.coords.transform_sk_canvas(canvas, drawData);
        canvas->drawPath(localPath.value(), paint);
        canvas->restore();
    }
}

Vector4f* DrawingProgram::get_foreground_color_ptr() {
    return &world.main.toolConfig.globalConf.foregroundColor;
}
