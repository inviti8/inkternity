#include "Toolbar.hpp"
#include "AvatarStore.hpp"
#include "CustomEvents.hpp"
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
#include "CanvasComponents/Particles/FxLibraryStore.hpp"
#include "CanvasComponents/Particles/LegacyFxLibrary.hpp"
#endif
#include "DrawingProgram/Tools/DrawingProgramToolBase.hpp"
#include "DrawingProgram/Tools/SquareCanvasCaptureTool.hpp"
#include "DrawingProgram/RasterFlatten.hpp"
#include "DrawingProgram/RasterResolution.hpp"
#include "Armature/ArmatureModalScreen.hpp"  // PHASE9: armature editor + add/load actions
#include "AI/ReangleFlow.hpp"                 // AI reangle: capture selection → 3D proxy
#include "AI/MeshFlow.hpp"                     // AI mesh reference: sketch → untextured 3D
#include "AI/WarmLease.hpp"                    // AI inference warm-lease (header toggle)
#include "AI/PacksClient.hpp"                  // prepaid value for the AI tools
#include "C2PA/QrCodeRender.hpp"
#include "C2PA/SharedStellarCli.hpp"           // shared stellar CLI for the 402 pay path
#include "C2PA/StellarCli.hpp"
#include "Diagnostics/RenderStats.hpp"
#include "FileHelpers.hpp"
#include "GUIStuff/Elements/MemoryImageDisplay.hpp"
#include "GUIStuff/ElementHelpers/CheckBoxHelpers.hpp"
#include "GUIStuff/ElementHelpers/LayoutHelpers.hpp"
#include "GUIStuff/ElementHelpers/PopupHelpers.hpp"
#include "GUIStuff/ElementHelpers/RadioButtonHelpers.hpp"
#include "GUIStuff/Elements/ManyElementScrollArea.hpp"
#include "Helpers/CanvasShareId.hpp"
#include "Helpers/ConvertVec.hpp"
#include "Helpers/FileDownloader.hpp"
#include "Helpers/MathExtras.hpp"
#include "Helpers/Networking/NetLibrary.hpp"
#include "Helpers/NetworkingObjects/NetObjGenericSerializedClass.hpp"
#include "MainProgram.hpp"
#include "InputManager.hpp"
#include "ResourceDisplay/ImageResourceDisplay.hpp"
#include "RichText/TextStyleModifier.hpp"
#include "VersionConstants.hpp"
#include "World.hpp"
#include "Events/EventsGUI.hpp"
#ifndef __EMSCRIPTEN__
#include "Export/WebExportJob.hpp"
#include "Export/WebPublish.hpp"
#include "Distribution/ProcessTests.hpp"
#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_misc.h>
#endif
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_cpuinfo.h>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <Helpers/Logger.hpp>
#include <Helpers/StringHelpers.hpp>
#include <Helpers/VersionNumber.hpp>

#include <modules/skparagraph/src/ParagraphBuilderImpl.h>
#include <modules/skparagraph/include/ParagraphStyle.h>
#include <modules/skparagraph/include/FontCollection.h>
#include <modules/skparagraph/include/TextStyle.h>
#include <include/core/SkFontStyle.h>
#include <include/core/SkSurface.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkStream.h>
#include <include/core/SkData.h>
#include <include/encode/SkJpegEncoder.h>
#include <modules/skunicode/include/SkUnicode_icu.h>

#include <modules/svg/include/SkSVGNode.h>
#include <include/core/SkStream.h>

#include "GUIStuff/GUIManager.hpp"
#include "GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include "GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "GUIStuff/ElementHelpers/PopupHelpers.hpp"
#include "GUIStuff/ElementHelpers/TextBoxHelpers.hpp"
#include "GUIStuff/ElementHelpers/ColorPickerHelpers.hpp"
#include "GUIStuff/ElementHelpers/RadioButtonHelpers.hpp"
#include "GUIStuff/ElementHelpers/NumberSliderHelpers.hpp"
#include "GUIStuff/Elements/ScrollArea.hpp"
#include "GUIStuff/Elements/LayoutElement.hpp"
#include "GUIStuff/Elements/DropDown.hpp"
#include "GUIStuff/Elements/SVGIcon.hpp"
#include "GUIStuff/Elements/MovableTabList.hpp"
#include "GUIStuff/Elements/TextParagraph.hpp"

#define UPDATE_DOWNLOAD_URL "https://infinipaint.com/download.html"
#define UPDATE_NOTIFICATION_URL "https://infinipaint.com/updateNotificationVersion.txt"

#ifdef __EMSCRIPTEN__
    #include <EmscriptenHelpers/emscripten_browser_file.h>
#endif

Toolbar::NativeFilePicker Toolbar::nativeFilePicker;

using namespace GUIStuff;
using namespace ElementHelpers;

Toolbar::Toolbar(MainProgram& initMain):
    main(initMain)
{}

// You can't trust that filter wont be -1 on the platform youre on, so dont use the extension from the callback
void Toolbar::sdl_open_file_dialog_callback(void* userData, const char * const * fileList, int filter) {
    if(!fileList) {
        nativeFilePicker.isOpen = false;
        return;
    }
    if(!(*fileList)) {
        nativeFilePicker.isOpen = false;
        return;
    }
    // Not on the main thread here (Windows runs the dialog on its own thread):
    // saving from this thread raced the frame being drawn and used the graphics
    // context from a thread that does not own it. Only leave the answer.
    std::scoped_lock l{nativeFilePicker.pendingMutex};
    nativeFilePicker.pending = std::pair<std::string, int>{fileList[0], filter};
}

void Toolbar::run_pending_file_pick() {
    std::optional<std::pair<std::string, int>> picked;
    {
        std::scoped_lock l{nativeFilePicker.pendingMutex};
        picked.swap(nativeFilePicker.pending);
    }
    if(!picked) return;
    ExtensionFilter e;
    if(picked->second >= 0 && static_cast<size_t>(picked->second) < nativeFilePicker.extensionFiltersComplete.size())
        e = nativeFilePicker.extensionFiltersComplete[picked->second];
    // The callback may open another dialog: take it out and reopen the gate first.
    auto func = std::move(nativeFilePicker.postSelectionFunc);
    nativeFilePicker.postSelectionFunc = nullptr;
    nativeFilePicker.isOpen = false;
    if(func) func(std::filesystem::u8path(picked->first), e);
    main.g.gui.set_to_layout();
}

void Toolbar::open_file_selector(const std::string& filePickerName, const std::vector<ExtensionFilter>& extensionFilters, OpenFileSelectorCallback postSelectionFunc, const std::string& fileName, bool isSaving) {
    if(main.conf.useNativeFilePicker) {
        if(!nativeFilePicker.isOpen) {
            nativeFilePicker.postSelectionFunc = postSelectionFunc;
            nativeFilePicker.extensionFiltersComplete = extensionFilters;
            nativeFilePicker.sdlFileFilters.clear();
            for(auto& e : nativeFilePicker.extensionFiltersComplete)
                nativeFilePicker.sdlFileFilters.emplace_back(e.name.c_str(), e.extensions.c_str());
            if(isSaving)
                SDL_ShowSaveFileDialog(sdl_open_file_dialog_callback, nullptr, main.window.sdlWindow, nativeFilePicker.sdlFileFilters.data(), nativeFilePicker.sdlFileFilters.size(), nullptr);
            else
                SDL_ShowOpenFileDialog(sdl_open_file_dialog_callback, nullptr, main.window.sdlWindow, nativeFilePicker.sdlFileFilters.data(), nativeFilePicker.sdlFileFilters.size(), nullptr, false);
        }
    }
    else {
        filePicker.isOpen = true;
        filePicker.extensionFiltersComplete = extensionFilters;
        filePicker.extensionFilters.clear();
        for(auto& [name, exList] : extensionFilters)
            filePicker.extensionFilters.emplace_back(exList);
        filePicker.extensionSelected = extensionFilters.size() - 1;
        filePicker.filePickerWindowName = filePickerName;
        filePicker.postSelectionFunc = postSelectionFunc;
        filePicker.fileName = "";
        filePicker.isSaving = isSaving;
        filePicker.entriesScrollArea = nullptr;
        file_picker_gui_refresh_entries();
    }
}

void Toolbar::color_button_left(const char* id, Vector4f* color, const ColorSelectorButtonData& colorSelectorData) {
    auto& gui = main.g.gui;
    color_button(gui, id, color, {
        .isSelected = colorLeft == color,
        .onClickButton = [&, colorSelectorData, color] (SelectableButton* b) {
            if(colorSelectorData.onSelectorButtonClick) colorSelectorData.onSelectorButtonClick();
            color_selector_left(b, color, {
                .onChange = colorSelectorData.onChange,
                .onSelect = colorSelectorData.onSelect,
                .onDeselect = colorSelectorData.onDeselect,
            });
        }
    });
}

void Toolbar::color_button_right(const char* id, Vector4f* color, const ColorSelectorButtonData& colorSelectorData) {
    auto& gui = main.g.gui;
    color_button(gui, id, color, {
        .isSelected = colorRight == color,
        .onClickButton = [&, colorSelectorData, color] (SelectableButton* b) {
            if(colorSelectorData.onSelectorButtonClick) colorSelectorData.onSelectorButtonClick();
            color_selector_right(b, color, {
                .onChange = colorSelectorData.onChange,
                .onSelect = colorSelectorData.onSelect,
                .onDeselect = colorSelectorData.onDeselect,
            });
        }
    });
}

void Toolbar::color_selector_left(Element* button, Vector4f* color, const ColorSelectorData& colorSelectorData) {
    if(colorLeft != color) {
        colorLeft = color;
        colorLeftData = colorSelectorData;
        colorLeftButton = button;
    }
    else
        colorLeft = nullptr;
    main.g.gui.set_to_layout();
}

void Toolbar::color_selector_right(Element* button, Vector4f* color, const ColorSelectorData& colorSelectorData) {
    if(colorRight != color) {
        colorRight = color;
        colorRightData = colorSelectorData;
        colorRightButton = button;
    }
    else
        colorRight = nullptr;
    main.g.gui.set_to_layout();
}

void Toolbar::update() {
    run_pending_file_pick();
#ifndef __EMSCRIPTEN__
    // The AI state (leases, payments, the Add value popup) changes on other
    // threads and is only read during a layout pass, and a layout pass cannot
    // ask for the next one (the flag is cleared when it ends). Without this
    // the popup waited for a mouse move to notice a payment.
    if (addValueOpen || aiConsentPopoverOpen || aiAwaitingCli || AI::WarmLease::any_enabled()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - aiTickAt > std::chrono::milliseconds(250)) {
            aiTickAt = now;
            main.g.gui.set_to_layout();
        }
    }
#endif
    std::erase_if(main.logMessages, [&](auto& logM) {
        logM.time.update_time_since();
        if(logM.time > UserLogMessage::FADE_START_TIME) {
            main.g.gui.set_to_layout();
            return logM.time >= UserLogMessage::DISPLAY_TIME;
        }
        return false;
    });
#ifndef __EMSCRIPTEN__
    if(webExportGui.open) {
        // The export runs on its own thread; lay out again when it has news.
        const uint64_t rev = WebExportJob::snapshot().revision;
        if(rev != webExportGui.seenRevision) {
            webExportGui.seenRevision = rev;
            main.g.gui.set_to_layout();
        }
    }
#endif
    if(!chatboxOpen) {
        for(auto& chatMessage : main.world->chatMessages) {
            bool wasShown = chatMessage.time < ChatMessage::DISPLAY_TIME;
            chatMessage.time.update_time_since();
            bool isShown = chatMessage.time < ChatMessage::DISPLAY_TIME;
            bool isFading = chatMessage.time >= ChatMessage::FADE_START_TIME;
            if((isFading && isShown) || (wasShown && !isShown))
                main.g.gui.set_to_layout();
        }
    }
}

void Toolbar::open_chatbox() {
    if(!chatboxOpen) {
        chatMessageInput.clear();
        chatboxOpen = true;
        main.g.gui.set_to_layout();
    }
}

void Toolbar::close_chatbox() {
    if(chatboxOpen) {
        chatboxOpen = false;
        main.g.gui.set_to_layout();
    }
}

void Toolbar::layout_run() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

#ifndef __EMSCRIPTEN__
    update_notification_check();
#endif

    if(drawGui) {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            }
        }) {
            top_toolbar();
            // Reader mode hides the editor palette (tool buttons, color
            // pickers, tool options, tree-view) so the canvas reads as
            // a finished surface. Mirrors PhoneDrawingProgramScreen's
            // gating of bottom_toolbar(). The top toolbar stays so the
            // reader-mode toggle remains reachable.
            const bool inReaderMode = main.world->readerMode.is_active();
            if(!main.world->clientStillConnecting && !inReaderMode)
                drawing_program_gui();
            if(!closePopupData.worldsToClose.empty())
                close_popup_gui();
            if(main.conf.viewWebVersionWelcome)
                web_version_welcome();
#ifndef __EMSCRIPTEN__
            else if(updateCheckerData.showGui)
                update_notification_gui();
#endif
            else if(filePicker.isOpen)
                file_picker_gui();
#ifndef __EMSCRIPTEN__
            else if(webExportGui.open)
                web_export_gui();
#endif
            else if(main.world->drawProg.pendingFxImport)
                fx_import_confirm_gui();
            else if(main.world->drawProg.pendingFlatten)
                flatten_confirm_gui();
            else if(eventsPanelOpen)
                center_obstructing_window_gui("Events panel GUI", CLAY_SIZING_FIXED(520), CLAY_SIZING_FIT(0, 640), [&] {
                    gui.clipping_element<ScrollArea>("events panel scroll", ScrollArea::Options{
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
                                EventsGUI::events_panel(gui, *main.world, [this](std::function<void(const std::filesystem::path&)> done) {
                                    open_file_selector("Event sound", {{"MP3 audio", "mp3"}}, [done](const std::filesystem::path& p, const auto&) { done(p); });
                                });
                            }
                        }
                    });
                    text_button(gui, "events close", "Close", {
                        .wide = true,
                        .onClick = [&] { eventsPanelOpen = false; gui.set_to_layout(); }
                    });
                });
            else if(optionsMenuOpen)
                options_menu();
            else if(main.world->clientStillConnecting)
                still_connecting_center_message();
            else if(playerMenuOpen)
                player_list();
            else if(!main.world->drawProg.layerMan.is_a_layer_being_edited())
                no_layers_being_edited_message();

            if(showPerformance)
                performance_metrics();
        }
        if(!main.world->clientStillConnecting)
            chat_box();
    }
    else {
        if(!closePopupData.worldsToClose.empty()) // Should still show close popup if gui is disabled
            close_popup_gui();
    }

    if(!main.world->clientStillConnecting)
        main.world->drawProg.right_click_popup_gui(*this);
}

bool Toolbar::app_close_requested() {
    for(auto& w : main.worlds) {
        if(w->should_ask_before_closing())
            add_world_to_close_popup_data(w);
    }
    closePopupData.closeAppWhenDone = true;
    main.g.gui.set_to_layout();
    return closePopupData.worldsToClose.empty();
}

void Toolbar::add_world_to_close_popup_data(const std::shared_ptr<World>& w) {
    auto it = std::find_if(closePopupData.worldsToClose.begin(), closePopupData.worldsToClose.end(), [&](auto& wStruct) {
        return wStruct.w.lock() == w;
    });
    if(it == closePopupData.worldsToClose.end())
        closePopupData.worldsToClose.emplace_back(w, true);
    main.g.gui.set_to_layout();
}

void Toolbar::close_popup_gui() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    std::erase_if(closePopupData.worldsToClose, [](auto& wPair) {
        return wPair.w.expired();
    });
    center_obstructing_window_gui("Close program popup GUI", CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0, 600), [&] {
        text_label(gui, "Files may contain unsaved changes");
        gui.clipping_element<ScrollArea>("close file popup gui scroll area", ScrollArea::Options{
            .scrollVertical = true,
            .clipVertical = true,
            .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
            .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                CLAY_AUTO_ID({
                    .layout = {
                        .childGap = io.theme->childGap1,
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                    }
                }) {
                    size_t i = 0;
                    for(auto& [w, setToSave] : closePopupData.worldsToClose) {
                        auto wLock = w.lock();
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                                .layoutDirection = CLAY_LEFT_TO_RIGHT
                            },
                            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                        }) {
                            gui.new_id(i, [&] {
                                checkbox_boolean(gui, "set to save checkbox", &setToSave);
                                CLAY_AUTO_ID({
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
                                        .childGap = 0,
                                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                                    }
                                }) {
                                    text_label(gui, wLock->name);
                                    text_label_light(gui, wLock->filePath.empty() ? "Autosave in " + main.documentsPath.string() : wLock->filePath.string());
                                }
                            });
                        }
                        ++i;
                    }
                }
            }
        });
        text_button(gui, "Save", "Save", {
            .wide = true,
            .onClick = [&] {
                for(auto& [w, setToSave] : closePopupData.worldsToClose) {
                    auto wLock = w.lock();
                    if(setToSave) {
                        if(wLock->filePath.empty())
                            wLock->autosave_to_directory(main.documentsPath);
                        else
                            wLock->save_to_file(wLock->filePath);
                    }
                    main.set_tab_to_close(wLock.get());
                }
                closePopupData.worldsToClose.clear();
                if(closePopupData.closeAppWhenDone)
                    main.setToQuit = true;
            }
        });
        text_button(gui, "Discard All", "Discard All", {
            .wide = true,
            .onClick = [&] {
                for(auto& [w, setToSave] : closePopupData.worldsToClose) {
                    auto wLock = w.lock();
                    if(wLock)
                        main.set_tab_to_close(wLock.get());
                }
                closePopupData.worldsToClose.clear();
                if(closePopupData.closeAppWhenDone)
                    main.setToQuit = true;
            }
        });
        text_button(gui, "Cancel", "Cancel", {
            .wide = true,
            .onClick = [&] {
                closePopupData.worldsToClose.clear();
                closePopupData.closeAppWhenDone = false;
            }
        });
    });
}

#ifndef __EMSCRIPTEN__
namespace {
// What the artist chose for each canvas last time (title, site name, landscape,
// icon), so publishing again goes to the same site. Keyed by the canvas file.
std::filesystem::path web_export_memory_file(const std::filesystem::path& configPath) { return configPath / "web-publish" / "canvases.json"; }
nlohmann::json web_export_memory_load(const std::filesystem::path& configPath) {
    try {
        std::ifstream f(web_export_memory_file(configPath));
        if(f) { nlohmann::json j = nlohmann::json::parse(f, nullptr, false); if(j.is_object()) return j; }
    } catch(...) {}
    return nlohmann::json::object();
}
}

namespace {
// The cover of a web export (cover.jpg, the picture the Inkternity feed lists the
// canvas with): the view of the waypoint ticked "Use as cover picture", else of
// the first waypoint, else what is on screen now. Cropped from the centre to
// 16:9 and drawn at 1200 x 675. False when nothing could be drawn or written.
bool write_web_cover(MainProgram& main, const std::filesystem::path& out) {
    if(!main.world) return false;
    World& w = *main.world;
    CoordSpaceHelper coords = w.drawData.cam.c;
    float winW = w.drawData.cam.viewingArea.x(), winH = w.drawData.cam.viewingArea.y();
    if(auto& nodes = w.wpGraph.get_nodes()) {
        bool have = false;
        for(auto& info : *nodes) {
            const bool flagged = info.obj->is_cover();
            if(have && !flagged) continue;
            const auto ws = info.obj->get_window_size();
            if(ws.x() < 1 || ws.y() < 1) continue;
            coords = info.obj->get_coords();
            winW = static_cast<float>(ws.x());
            winH = static_cast<float>(ws.y());
            have = true;
            if(flagged) break;
        }
    }
    if(winW < 1.f || winH < 1.f) return false;

    constexpr int outW = 1200, outH = 675;
    Vector2f camMin{0.f, 0.f}, camMax{winW, winH};
    if(winW * outH > winH * outW) {          // wider than 16:9: trim the sides
        const float cw = winH * outW / outH;
        camMin.x() = (winW - cw) * 0.5f;
        camMax.x() = camMin.x() + cw;
    }
    else {                                   // taller: trim top and bottom
        const float ch = winW * outH / outW;
        camMin.y() = (winH - ch) * 0.5f;
        camMax.y() = camMin.y() + ch;
    }

    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::Make(outW, outH, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
    if(!surface) return false;

    // Same camera set-up as ButtonSelectTool::capture_skin_to_selected.
    const WorldVec topLeft     = coords.from_space({camMin.x(), camMin.y()});
    const WorldVec topRight    = coords.from_space({camMax.x(), camMin.y()});
    const WorldVec bottomLeft  = coords.from_space({camMin.x(), camMax.y()});
    const WorldVec bottomRight = coords.from_space({camMax.x(), camMax.y()});
    const WorldVec camCenter = (topLeft + bottomRight) / WorldScalar(2);
    const WorldScalar distX = (camCenter - (topLeft + bottomLeft) * WorldScalar(0.5)).norm();
    const WorldScalar distY = (camCenter - (topLeft + topRight) * WorldScalar(0.5)).norm();
    const WorldScalar inverseScale = (distX / WorldScalar(outW * 0.5) + distY / WorldScalar(outH * 0.5)) * WorldScalar(0.5);

    DrawData dd = w.drawData;
    dd.cam.set_based_on_properties(w, topLeft, inverseScale, coords.rotation);
    dd.cam.set_viewing_area(Vector2f(static_cast<float>(outW), static_cast<float>(outH)));
    dd.takingScreenshot = true;
    dd.transparentBackground = false;
    dd.refresh_draw_optimizing_values();
    main.draw_world(surface->getCanvas(), main.world, dd);

    SkPixmap pix;
    if(!surface->peekPixels(&pix)) return false;
    SkDynamicMemoryWStream stream;
    SkJpegEncoder::Options opts;
    opts.fQuality = 85;
    if(!SkJpegEncoder::Encode(&stream, pix, opts)) return false;
    const sk_sp<SkData> data = stream.detachAsData();
    if(!data || data->size() == 0) return false;
    std::error_code ec;
    std::filesystem::create_directories(out.parent_path(), ec);
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    if(!f) return false;
    f.write(reinterpret_cast<const char*>(data->data()), static_cast<std::streamsize>(data->size()));
    return static_cast<bool>(f);
}
}

void Toolbar::open_web_export_gui() {
    webExportGui.open = true;
    if(!WebExportJob::snapshot().running) {
        WebExportJob::clear();
        webExportGui.title = main.world->name;
        webExportGui.siteName = WebPublish::repo_name_from_title(main.world->name);
        webExportGui.landscape = false;
        webExportGui.iconFile.clear();
        webExportGui.feed = false;
        webExportGui.feedDescription.clear();
        webExportGui.feedMature = false;
        const nlohmann::json all = web_export_memory_load(main.conf.configPath);
        const auto it = all.find(main.world->filePath.generic_string());
        if(!main.world->filePath.empty() && it != all.end() && it->is_object()) {
            webExportGui.title = it->value("title", webExportGui.title);
            webExportGui.siteName = it->value("siteName", webExportGui.siteName);
            webExportGui.landscape = it->value("landscape", false);
            webExportGui.iconFile = it->value("icon", std::string());
            webExportGui.feed = it->value("feed", false);
            webExportGui.feedDescription = it->value("feedDescription", std::string());
            webExportGui.feedMature = it->value("feedMature", false);
        }
    }
    main.g.gui.set_to_layout();
}

void Toolbar::start_web_export(int kind, const std::filesystem::path& destination) {
    if(!main.world || main.world->filePath.empty()) return;
    WebExportJob::Request rq;
    rq.kind = static_cast<WebExportJob::Kind>(kind);
    rq.canvasFile = main.world->filePath;
    rq.destination = destination;
    rq.title = webExportGui.title.empty() ? main.world->name : webExportGui.title;
    rq.siteName = WebPublish::repo_name_from_title(webExportGui.siteName.empty() ? rq.title : webExportGui.siteName);
    rq.landscape = webExportGui.landscape;
    rq.listInFeed = webExportGui.feed && rq.kind == WebExportJob::Kind::Publish;
    if(webExportGui.feedDescription.size() > 280) webExportGui.feedDescription.resize(280);
    rq.feedDescription = webExportGui.feedDescription;
    rq.feedMature = webExportGui.feedMature;
    {
        std::error_code ec;
        if(!webExportGui.iconFile.empty() && std::filesystem::exists(webExportGui.iconFile, ec)) rq.iconFile = webExportGui.iconFile;
        else if(AvatarStore::has_avatar(main.conf.configPath)) rq.iconFile = AvatarStore::master_path(main.conf.configPath);
        // Remember the choices for this canvas.
        nlohmann::json all = web_export_memory_load(main.conf.configPath);
        all[main.world->filePath.generic_string()] = {{"title", rq.title}, {"siteName", rq.siteName}, {"landscape", rq.landscape}, {"icon", webExportGui.iconFile},
            {"feed", webExportGui.feed}, {"feedDescription", webExportGui.feedDescription}, {"feedMature", webExportGui.feedMature}};
        std::filesystem::create_directories(web_export_memory_file(main.conf.configPath).parent_path(), ec);
        std::ofstream f(web_export_memory_file(main.conf.configPath), std::ios::trunc);
        if(f) f << all.dump(2);
    }
    if(rq.listInFeed) {
        const std::filesystem::path cover = main.conf.configPath / "web-publish" / "cover.jpg";
        if(write_web_cover(main, cover)) rq.coverFile = cover;
        else Logger::get().log("INFO", "[web export] no cover picture could be drawn");
    }
    rq.configPath = main.conf.configPath;
    rq.selfExe = ProcessTests::self_exe_path();
    if(rq.selfExe.empty()) { Logger::get().log("USERINFO", "Web export: could not find the program's own file."); return; }
    WebExportJob::start(rq);
    main.g.gui.set_to_layout();
}

void Toolbar::web_export_gui() {
    auto& gui = main.g.gui;
    const WebExportJob::Snapshot job = WebExportJob::snapshot();
    using Kind = WebExportJob::Kind;

    center_obstructing_window_gui("Web export GUI", CLAY_SIZING_FIXED(520), CLAY_SIZING_FIT(0), [&] {
        gui.new_id("web export gui", [&] {
            text_label_centered(gui, "Export to GitHub");

            if(job.running) {
                text_label(gui, job.status);
                if(!job.signInCode.empty()) {
                    text_label_size(gui, job.signInCode, 2.0f);
                    text_button(gui, "open sign in", "Open the GitHub sign-in page again", {
                        .wide = true,
                        .onClick = [] { SDL_OpenURL("https://github.com/login/device"); }
                    });
                }
                if(job.progress >= 0.f)
                    text_label_light(gui, "Uploaded " + std::to_string(static_cast<int>(job.progress * 100.f)) + "%");
                if(!job.detail.empty()) text_label_light(gui, job.detail);
                text_button(gui, "hide", "Hide (keeps working)", {
                    .wide = true,
                    .onClick = [&] { webExportGui.open = false; gui.set_to_layout(); }
                });
                return;
            }

            if(job.finished) {
                if(!job.ok) {
                    text_label(gui, "That did not work.");
                    text_label_light(gui, job.error);
                }
                else if(job.kind == Kind::Publish) {
                    text_label(gui, job.siteLive ? "Your canvas is online at:" : "Uploaded. GitHub is still preparing the site; in a few minutes it will be at:");
                    text_label(gui, job.url);
                    text_button(gui, "open site", "Open in browser", {
                        .wide = true,
                        .onClick = [url = job.url] { SDL_OpenURL(url.c_str()); }
                    });
                    text_button(gui, "copy link", "Copy link", {
                        .wide = true,
                        .onClick = [url = job.url] { SDL_SetClipboardText(url.c_str()); Logger::get().log("USERINFO", "Link copied."); }
                    });
                    if(job.listedInFeed)
                        text_label_light(gui, "Listed in the feed: it appears at https://feed.heavymeta.art within about an hour and a half. To take it off, untick the feed box and export again.");
                }
                else {
                    text_label(gui, job.kind == Kind::Zip ? "Zip written:" : "Site folder written:");
                    text_label_light(gui, job.output.string());
                    text_button(gui, "show output", "Show in file manager", {
                        .wide = true,
                        .onClick = [dir = (job.kind == Kind::Zip ? job.output.parent_path() : job.output)] {
                            SDL_OpenURL(("file:///" + dir.generic_string()).c_str());
                        }
                    });
                    if(job.kind == Kind::Folder)
                        text_label_light(gui, "Upload the folder to any web host. Opening index.html straight from disk does not work; browsers need it served.");
                }
                if(!job.detail.empty()) text_label_light(gui, job.detail);
                text_button(gui, "back", "Back", {
                    .wide = true,
                    .onClick = [&] { WebExportJob::clear(); gui.set_to_layout(); }
                });
                text_button(gui, "close", "Close", {
                    .wide = true,
                    .onClick = [&] { webExportGui.open = false; gui.set_to_layout(); }
                });
                return;
            }

            if(main.world->filePath.empty()) {
                text_label(gui, "Save the canvas first. The export is made from the saved file.");
                text_button(gui, "save first", "Save…", { .wide = true, .onClick = [&] { save_as_func(); } });
            }
            else {
                if(main.world->has_unsaved_local_changes()) {
                    text_label(gui, "Changes since the last save will not be included.");
                    text_button(gui, "save now", "Save now", { .wide = true, .onClick = [&] { save_func(); gui.set_to_layout(); } });
                }
                input_text_field(gui, "web title", "Title", &webExportGui.title);
                checkbox_boolean_field(gui, "web landscape", "Landscape on phones", &webExportGui.landscape);
                // The icon readers get when they add the site to their home screen.
                text_label_light(gui, "Home-screen icon: " + (!webExportGui.iconFile.empty() ? std::filesystem::path(webExportGui.iconFile).filename().string()
                    : AvatarStore::has_avatar(main.conf.configPath) ? std::string("your profile picture") : std::string("the Inkternity icon")));
                text_button(gui, "web icon choose", "Choose an icon picture…", {
                    .wide = true,
                    .onClick = [&] {
                        open_file_selector("Icon picture", {{"Picture", "png;jpg;jpeg"}}, [this](const std::filesystem::path& p, const auto&) {
                            webExportGui.iconFile = p.string();
                            main.g.gui.set_to_layout();
                        });
                    }
                });
                if(!webExportGui.iconFile.empty())
                    text_button(gui, "web icon reset", "Use the default icon", {
                        .wide = true,
                        .onClick = [&] { webExportGui.iconFile.clear(); gui.set_to_layout(); }
                    });

                text_label_light(gui, "Puts the canvas online for free in your own GitHub account. Anyone with the link can view it. You need a GitHub account; the first time, your browser opens to sign in.");
                input_text_field(gui, "web site name", "Site name", &webExportGui.siteName);
                text_label_light(gui, "Address: https://<your account>.github.io/" + WebPublish::repo_name_from_title(webExportGui.siteName.empty() ? webExportGui.title : webExportGui.siteName) + "/");
                // Opt-in listing at feed.heavymeta.art.
                checkbox_boolean_field(gui, "web feed", "List in the Inkternity feed", &webExportGui.feed);
                if(webExportGui.feed) {
                    text_label_light(gui, "Shows this canvas at feed.heavymeta.art with a cover picture: the waypoint ticked \"Use as cover picture\", or the first waypoint. Untick and export again to take it off.");
                    input_text_field(gui, "web feed description", "Description (optional)", &webExportGui.feedDescription);
                    checkbox_boolean_field(gui, "web feed mature", "Contains nudity (the feed blurs the cover)", &webExportGui.feedMature);
                    text_label_light(gui, "No pornography. Artistic nudity is fine, and must be marked here.");
                    text_button(gui, "web feed policy", "Read the feed's content rules", {
                        .wide = true,
                        .onClick = [] { SDL_OpenURL("https://github.com/inviti8/feed.heavymeta.art/blob/main/POLICY.md"); }
                    });
                }
                text_button(gui, "publish github", "Export to GitHub", {
                    .wide = true,
                    .onClick = [&] { start_web_export(static_cast<int>(WebExportJob::Kind::Publish), {}); }
                });

                text_label_light(gui, "Or keep the same web site as files, to host anywhere:");
                text_button(gui, "export zip", "Save as zip…", {
                    .wide = true,
                    .onClick = [&] {
                        open_file_selector("Save the web site as a zip", {{"Zip archive", "zip"}}, [this](const std::filesystem::path& p, const auto&) {
                            std::filesystem::path zip = p;
                            if(zip.extension() != ".zip") zip += ".zip";
                            start_web_export(static_cast<int>(WebExportJob::Kind::Zip), zip);
                        }, "", true);
                    }
                });
                text_button(gui, "export folder", "Save as folder…", {
                    .wide = true,
                    .onClick = [&] {
                        // The name typed in the dialog becomes the folder.
                        open_file_selector("Save the web site (name the new folder)", {{"Any File", "*"}}, [this](const std::filesystem::path& p, const auto&) {
                            std::filesystem::path dir = p;
                            dir.replace_extension();
                            std::error_code ec;
                            if(std::filesystem::is_regular_file(dir, ec)) { Logger::get().log("USERINFO", "Web export: a file with that name already exists."); return; }
                            start_web_export(static_cast<int>(WebExportJob::Kind::Folder), dir);
                        }, "", true);
                    }
                });

            }
            text_button(gui, "close", "Close", {
                .wide = true,
                .onClick = [&] { webExportGui.open = false; gui.set_to_layout(); }
            });
        });
    });
}
#endif

void Toolbar::save_func() {
    if(main.world->filePath == std::filesystem::path())
        save_as_func();
    else
        main.world->save_to_file(main.world->filePath);
}

void Toolbar::save_as_func() {
    #ifdef __EMSCRIPTEN__
        optionsMenuOpen = true;
        optionsMenuType = SET_DOWNLOAD_NAME;
    #else
        open_file_selector("Save", {{"Inkternity Canvas", World::FILE_EXTENSION}}, [w = make_weak_ptr(main.world)](const std::filesystem::path& p, const auto& e) {
            auto world = w.lock();
            if(world)
                world->save_to_file(p);
        }, "", true);
    #endif
}

void Toolbar::paint_popup(Vector2f popupPos) {
    using namespace GUIStuff;
    auto& gui = main.g.gui;

    std::shared_ptr<double> newRotationAngle = std::make_shared<double>(main.world->drawData.cam.c.rotation);

    gui.set_z_index(-1, [&] {
        paint_circle_popup_menu(gui, "paint circle popup", popupPos, {
            .rotationAngle = newRotationAngle.get(),
            .selectedColor = main.world->drawProg.get_foreground_color_ptr(),
            .palette = main.conf.palettes[paletteData.selectedPalette].colors,
            .onRotate = [&, newRotationAngle] {
                main.world->drawData.cam.c.rotate_about(main.world->drawData.cam.c.from_space(main.window.size.cast<float>() * 0.5f), *newRotationAngle - main.world->drawData.cam.c.rotation);
                *newRotationAngle = main.world->drawData.cam.c.rotation;
                gui.set_to_layout();
            },
            .onPaletteClick = [&] {
                gui.set_to_layout();
            },
            .mouseButton = [&](const InputManager::MouseButtonCallbackArgs& button, bool mouseHovering) {
                if(!mouseHovering && button.down && button.button != InputManager::MouseButton::RIGHT)
                    main.world->drawProg.clear_right_click_popup();
            }
        });
    });
}

void Toolbar::update_memory_readout() {
    // O(components), so recompute at ~2 Hz and cache — never per frame (we just
    // spent effort removing per-frame O(components) costs; don't add one back).
    auto now = std::chrono::steady_clock::now();
    if(lastMemoryCalcTime_ && now - *lastMemoryCalcTime_ < std::chrono::milliseconds(500))
        return;
    lastMemoryCalcTime_ = now;

    const uint64_t bytes = main.world->drawProg.layerMan.total_component_memory_bytes();
    const int ramMB = SDL_GetSystemRAM();               // total physical RAM, MB
    const uint64_t ramBytes = static_cast<uint64_t>(ramMB > 0 ? ramMB : 1) * 1024ull * 1024ull;
    const double frac = static_cast<double>(bytes) / static_cast<double>(ramBytes);

    auto human = [](uint64_t b) {
        char buf[32];
        const double mb = static_cast<double>(b) / (1024.0 * 1024.0);
        if(mb >= 1024.0) std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
        else             std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
        return std::string(buf);
    };

    char pct[16];
    std::snprintf(pct, sizeof(pct), "%.0f%%", frac * 100.0);
    // e.g. "Canvas 1.42 GB / 15.9 GB (9%)" — absolute (the number to act on),
    // the system limit, and the fraction that drives the color.
    memoryReadout_ = "Canvas " + human(bytes) + " / " + human(ramBytes) + " (" + pct + ")";

    // Uncompressed raster is also duplicated by undo snapshots + GPU upload, so
    // one canvas eating a large slice of system RAM is the danger signal.
    memorySeverity_ = frac >= 0.40 ? 2 : (frac >= 0.20 ? 1 : 0);
}

void Toolbar::top_toolbar() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.element<LayoutElement>("top menu bar", [&] (LayoutElement*, const Clay_ElementId& lId) {
        CLAY(lId, {
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                .padding = CLAY_PADDING_ALL(static_cast<uint16_t>(io.theme->padding1 / 2)),
                .childGap = static_cast<uint16_t>(io.theme->childGap1 / 2),
                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                .layoutDirection = CLAY_LEFT_TO_RIGHT
            },
            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1)
        }) {
            global_log();

            auto icon_button_top_toolbar = [&](const char* id, const std::string& svgPath, bool isSelected, const std::function<void()>& onClick) {
                return svg_icon_button(gui, id, svgPath, {
                    .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                    .isSelected = isSelected,
                    .onClick = onClick
                });
            };

            Element* mainMenuButton = icon_button_top_toolbar("Main Menu Button", "data/icons/menu.svg", menuPopUpOpen, [&] {
                menuPopUpOpen = !menuPopUpOpen;
                if(!menuPopUpOpen)
                    openFileSubmenu = FileMenuSubmenu::NONE;
            });

            std::vector<MovableTabListData::IconNamePair> tabNames;
            for(size_t i = 0; i < main.worlds.size(); i++) {
                auto& w = main.worlds[i];
                bool shouldAddStarNextToName = w->should_ask_before_closing() && !w->netServer && !w->netClient;
                tabNames.emplace_back(w->netObjMan.is_connected() ? "data/icons/network.svg" : "", w->name + (shouldAddStarNextToName ? "*" : ""));
            }

            gui.element<MovableTabList>("file tab list", MovableTabListData{
                .tabNames = tabNames,
                .selectedTab = main.worldIndex,
                .changeSelectedTab = [&] (size_t i) {
                    main.switch_to_tab(i);
                },
                .closeTab = [&] (size_t i) {
                    if(main.worlds[i]->should_ask_before_closing())
                        add_world_to_close_popup_data(main.worlds[i]);
                    else
                        main.set_tab_to_close(main.worlds[i].get());
                }
            });

            // Reader mode + subscriber/viewer gating: editing-related
            // buttons hide so a read-only session can't surface controls
            // that mutate the canvas (undo, redo, grid, layer). Mirrors
            // the phone-UI gating pattern. The reader-mode toggle stays
            // visible regardless so the artist can exit.
            const bool inReaderMode = main.world->readerMode.is_active();
            const bool isViewer = main.world->ownClientData && main.world->ownClientData->is_viewer();
            const bool showEditButtons = !inReaderMode && !isViewer;

            if(!main.world->clientStillConnecting) {
                if(main.world->netObjMan.is_connected()) {
                    icon_button_top_toolbar("Player List Toggle Button", "data/icons/list.svg", playerMenuOpen, [&] {
                        playerMenuOpen = !playerMenuOpen;
                    });
                }
                if (showEditButtons) {
                    icon_button_top_toolbar("Menu Undo Button", "data/icons/undo.svg", false, [&] {
                        main.world->undo_with_checks();
                    });
                    icon_button_top_toolbar("Menu Redo Button", "data/icons/redo.svg", false, [&] {
                        main.world->redo_with_checks();
                    });
                    // Duplicate the current selection in place (no-op if nothing is
                    // selected). A standard drawing-app action; undoable.
                    icon_button_top_toolbar("Duplicate Selection Button", "data/icons/RemixIcon/file-copy-line.svg", false, [&] {
                        main.world->drawProg.duplicate_selection();
                    });
                }
                Element* gridMenuButton = nullptr;
                Element* layerMenuButton = nullptr;
                if (showEditButtons) {
                    gridMenuButton = icon_button_top_toolbar("Grids Button", "data/icons/grid.svg", gridMenu.popupOpen, [&] {
                        if(gridMenu.popupOpen)
                            stop_displaying_grid_menu();
                        else
                            gridMenu.popupOpen = true;
                    });
                    layerMenuButton = icon_button_top_toolbar("Layer Menu Button", "data/icons/layer.svg", layerMenuPopupOpen, [&] {
                        if(layerMenuPopupOpen)
                            stop_displaying_layer_menu();
                        else
                            layerMenuPopupOpen = true;
                    });
                    // Tree-view (waypoint node graph) toggle. Moved here from the
                    // editor palette, which had grown too full to fit it. Edit-mode
                    // only (grouped with the other panel toggles).
                    icon_button_top_toolbar("Tree View Toggle Button", "data/icons/list.svg",
                                            main.world->treeView.is_visible(), [&] {
                        main.world->treeView.toggle();
                    });
                    // PHASE9: drop a re-editable armature on the canvas. An action
                    // (not a tool mode), so isSelected stays false; the icon at the
                    // path below is swappable. Edit-mode only, grouped with the
                    // other canvas-mutating buttons.
                    icon_button_top_toolbar("Add Armature Button", "data/icons/armature.svg",
                                            false, [&] {
                        ArmatureModalScreen::add_armature_to_canvas(main.world->drawProg);
                    });
                    // PHASE9 M7 -- Load an external 3D model (glTF/.glb) as a drawing
                    // reference (poseable if it matches our rig, else a flattened
                    // static mesh). Sits just right of the Add Armature button. The
                    // native file-dialog callback can fire off the main/GL thread, so
                    // defer the load to the main loop via the add-file event (handled
                    // GL-current; .glb/.gltf is routed to the 3D-model loader there).
                    icon_button_top_toolbar("Load Model Button", "data/icons/model.svg", false, [&] {
                        open_file_selector("Load 3D Model", {{"glTF Model", "glb;gltf"}},
                            [&](const std::filesystem::path& p, const auto&) {
                                CustomEvents::emit_event<CustomEvents::AddFileToCanvasEvent>({
                                    .type = CustomEvents::AddFileToCanvasEvent::Type::PATH,
                                    .filePath = p,
                                    .pos = main.window.size.cast<float>() / 2.0f
                                });
                            });
                    });
                } else {
                    // Tool button hidden mid-popup: auto-close so the
                    // popup body doesn't render attached to a vanished
                    // trigger element.
                    if (gridMenu.popupOpen)     gridMenu.popupOpen     = false;
                    if (layerMenuPopupOpen)     layerMenuPopupOpen     = false;
                }
                // Reader-mode toggle: lives in the top toolbar (mirrors the
                // phone-UI placement) so it remains reachable once the
                // editor palette below disappears on toggle-on.
                icon_button_top_toolbar("Reader Mode Toggle Button",
                                        "data/icons/RemixIcon/book-open-line.svg",
                                        main.world->readerMode.is_active(), [&] {
                    main.world->readerMode.toggle();
                });
                // Particle effects and rigs play while drawing; switch them off when
                // they slow the canvas down. Reader mode always plays them.
                if(!main.world->readerMode.is_active())
                    icon_button_top_toolbar("Animate While Drawing Button", "data/icons/animplay.svg",
                                            main.conf.animateWhileDrawing, [&] {
                        main.conf.animateWhileDrawing = !main.conf.animateWhileDrawing;
                        Logger::get().log("USERINFO", main.conf.animateWhileDrawing
                            ? "Effects and rigs play while drawing"
                            : "Effects and rigs rest while drawing (they still play in reader mode)");
                        main.g.gui.set_to_layout();
                    });

                // PHASE3 A1.M4 -- brush customization drawer toggle. Visible
                // only when the active tool is the MyPaint brush; the drawer
                // exclusively edits libmypaint base values, so for any other
                // tool there's nothing to surface.
                Element* brushCustomizationMenuButton = nullptr;
                Element* savedPresetsMenuButton = nullptr;
                #ifdef HVYM_HAS_TIMELINEFX_LEGACY
                Element* fxLibraryMenuButton = nullptr;
                #endif
                if(showEditButtons && main.world && main.world->drawProg.drawTool
                   && main.world->drawProg.drawTool->get_type() == DrawingProgramToolType::MYPAINTBRUSH) {
                    brushCustomizationMenuButton = icon_button_top_toolbar(
                        "Brush Customization Button",
                        "data/icons/live-brush.svg",
                        brushCustomizationMenuPopupOpen, [&] {
                        if(brushCustomizationMenuPopupOpen)
                            stop_displaying_brush_customization_menu();
                        else
                            brushCustomizationMenuPopupOpen = true;
                    });
                    // PHASE3 A2.M2 -- saved presets browser. Same MyPaintBrush
                    // gating as the customization drawer; both pre-suppose
                    // a live MyPaintBrush to apply onto.
                    savedPresetsMenuButton = icon_button_top_toolbar(
                        "Saved Presets Button",
                        "data/icons/brush-library.svg",
                        savedPresetsMenuPopupOpen, [&] {
                        if(savedPresetsMenuPopupOpen)
                            stop_displaying_saved_presets_menu();
                        else
                            savedPresetsMenuPopupOpen = true;
                    });
                } else {
                    // Tool switched away while a popup was open -- auto-close.
                    if(brushCustomizationMenuPopupOpen) brushCustomizationMenuPopupOpen = false;
                    if(savedPresetsMenuPopupOpen)       savedPresetsMenuPopupOpen       = false;
                }

                // PHASE5.1 M1 -- FX Library button (imported .eff effect picker).
                // Not tool-gated: it's a library browser, available whenever the
                // legacy particle path is compiled in.
                #ifdef HVYM_HAS_TIMELINEFX_LEGACY
                fxLibraryMenuButton = icon_button_top_toolbar(
                    "FX Library Button", "data/icons/fx-library.svg",
                    fxLibraryMenuPopupOpen, [&] {
                        if(fxLibraryMenuPopupOpen) stop_displaying_fx_library_menu();
                        else                       fxLibraryMenuPopupOpen = true;
                    });
                #endif

                // PHASE3 §4 B.M2 -- avatar tile (always visible; not
                // tool-gated since the avatar is a per-artist identity
                // surface, not a tool-specific control).
                Element* avatarTile = avatar_tile();

                if(gridMenu.popupOpen)
                    grid_menu(gridMenuButton);
                if(layerMenuPopupOpen)
                    layer_menu(layerMenuButton);
                if(brushCustomizationMenuPopupOpen && brushCustomizationMenuButton)
                    brush_customization_menu(brushCustomizationMenuButton);
                if(savedPresetsMenuPopupOpen && savedPresetsMenuButton)
                    saved_presets_menu(savedPresetsMenuButton);
                #ifdef HVYM_HAS_TIMELINEFX_LEGACY
                if(fxLibraryMenuPopupOpen && fxLibraryMenuButton)
                    fx_library_menu(fxLibraryMenuButton);
                #endif
                if(avatarPopoverOpen && avatarTile)
                    avatar_popover(avatarTile);
            }

            // AI inference (warm-lease) — global toggle + status indicator. Holding
            // a lease keeps a GPU worker awake so reangle pays the cold start once
            // per session instead of on every idle gap (REANGLE_API.md §11). It is a
            // lease, not a switch: it auto-releases if the app crashes/closes.
            {
                using WL = AI::WarmLease;
                // reangle and mesh are separate GPU endpoints; the toggle warms BOTH
                // (each its own lease) so either tool is ready. The indicator is the
                // COMBINED state — "ready" only once both leases are warm.
                ai_frame_update();
                const WL::State aiState = WL::combined_state();
                const std::string aiLabel =
                    aiAwaitingCli                 ? "AI: setting up\xE2\x80\xA6" :
                    aiState == WL::State::WARM    ? "AI: ready" :
                    aiState == WL::State::WARMING ? "AI: warming\xE2\x80\xA6" :
                    aiState == WL::State::PAYING  ? "AI: paying\xE2\x80\xA6" :
                    aiState == WL::State::FAILED  ? "AI: error" : "AI: off";
                // Wrap the toggle in a tile so the consent popover can anchor under
                // it (attachTo PARENT) and use the tile as its outside-click target.
                gui.element<LayoutElement>(
                    "ai inference toggle tile",
                    [&](LayoutElement* tileEl, const Clay_ElementId& lId) {
                        CLAY(lId, {.layout = {.sizing = {.width = CLAY_SIZING_FIT(0),
                                                          .height = CLAY_SIZING_GROW(0)}}}) {
                            text_button(gui, "ai inference toggle", aiLabel, {
                                .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                .isSelected = (aiState != WL::State::OFF && aiState != WL::State::FAILED),
                                .onClick = [this] { on_ai_inference_toggle(); }
                            });
                            // The wallet that pays for AI: balance at a glance,
                            // click for the address, QR code and funding steps.
                            if (!main.conf.advancedEnabled) {
                                // Value at a glance; click to add more.
                                const AI::PacksClient::Snapshot ps = AI::PacksClient::snapshot();
                                if (ps.balanceKnown && !ps.unavailable)
                                    text_button(gui, "ai value button", AI::PacksClient::dollars(ps.balance), {
                                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                        .isSelected = addValueOpen,
                                        .onClick = [this] { open_add_value_popup(); }
                                    });
                            }
                            if (main.conf.advancedEnabled && main.devKeys.is_loaded()) {
                                const std::string usdc = aiWallet.usdc_label();
                                text_button(gui, "ai wallet button", usdc.empty() ? std::string("Wallet") : usdc, {
                                    .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                    .isSelected = aiWallet.fund_popup_open(),
                                    .onClick = [this] {
                                        aiConsentPopoverOpen = false;
                                        aiWallet.open_fund_popup(main);
                                    }
                                });
                            }
                            if (aiConsentPopoverOpen) ai_consent_popover(tileEl);
                        }
                    });
            }

            // Right-aligned live canvas-memory readout. The GROW spacer pushes it
            // to the far edge of the top bar; its color escalates (white ->
            // amber -> red) as uncompressed layer RAM climbs toward the system
            // ceiling, cueing the artist to Reduce Layer Resolution.
            update_memory_readout();
            if(!memoryReadout_.empty()) {
                CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0)}}}) {}
                if(memorySeverity_ == 2)      text_label_color(gui, memoryReadout_, SkColor4f{1.0f, 0.32f, 0.32f, 1.0f});
                else if(memorySeverity_ == 1) text_label_color(gui, memoryReadout_, SkColor4f{1.0f, 0.72f, 0.20f, 1.0f});
                else                          text_label(gui, memoryReadout_);
            }

            if(menuPopUpOpen) {
                // Reset per layout pass; the build below sets it to the open
                // flyout submenu's element (if any) so the outside-click handler
                // can tell a click ON the floating submenu (which sits outside
                // the main panel's bounds) apart from a click truly outside the
                // whole menu. This is a MEMBER (openFileSubmenuElem), not a stack
                // local, because the handler's onClick is stored and fires on a
                // later input pass — a by-ref capture of a local would dangle.
                openFileSubmenuElem = nullptr;
                gui.set_z_index(5, [&] {
                    gui.element<LayoutElement>("main menu popup", [&] (LayoutElement*, const Clay_ElementId& id) {
                        CLAY(id, {
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_FIT(100), .height = CLAY_SIZING_FIT(0) },
                                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                .childGap = 1,
                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            },
                            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                            .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
                        }) {
                            auto menu_popup_text_button = [&](const char* id, const char* str, const std::function<void()>& onClick) {
                                text_button(gui, id, str, {
                                    .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                    .wide = true,
                                    .centered = false,
                                    .onClick = [&, onClick]{
                                        onClick();
                                        menuPopUpOpen = false;
                                        openFileSubmenu = FileMenuSubmenu::NONE;
                                    }
                                });
                            };
                            // A collapsible group row ("Import ›", "Edit ›", …).
                            // Clicking it toggles a flyout child popup that floats
                            // to the RIGHT of the main menu, top-aligned with the
                            // row, holding the group's leaf items (each built with
                            // menu_popup_text_button, so a leaf click runs its
                            // action and closes the whole menu). Only one group is
                            // open at a time. gui.new_id namespaces the reused
                            // inner ids per group so sibling rows don't collide
                            // (same fix the fx/brush menus needed).
                            auto menu_group_button = [&](FileMenuSubmenu which, const char* label, const std::function<void()>& buildItems) {
                                gui.new_id(8200 + static_cast<int>(which), [&] {
                                    gui.element<LayoutElement>("file menu group row", [&] (LayoutElement*, const Clay_ElementId& gid) {
                                        CLAY(gid, {
                                            .layout = {
                                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                                            }
                                        }) {
                                            text_button(gui, "file menu group button", std::string(label) + "   \xE2\x80\xBA", {
                                                .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                                .isSelected = (openFileSubmenu == which),
                                                .wide = true,
                                                .centered = false,
                                                .onClick = [&, which]{
                                                    openFileSubmenu = (openFileSubmenu == which)
                                                        ? FileMenuSubmenu::NONE : which;
                                                }
                                            });
                                            if(openFileSubmenu == which) {
                                                gui.set_z_index(gui.get_z_index() + 1, [&] {
                                                    gui.element<LayoutElement>("file menu submenu popup", [&] (LayoutElement* submenuElem, const Clay_ElementId& sid) {
                                                        openFileSubmenuElem = submenuElem;
                                                        CLAY(sid, {
                                                            .layout = {
                                                                .sizing = {.width = CLAY_SIZING_FIT(160), .height = CLAY_SIZING_FIT(0) },
                                                                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                                                .childGap = 1,
                                                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                                                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                                                            },
                                                            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                                                            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                                                            .floating = {.offset = {.x = static_cast<float>(io.theme->padding1), .y = 0}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_TOP}, .attachTo = CLAY_ATTACH_TO_PARENT}
                                                        }) {
                                                            buildItems();
                                                        }
                                                    });
                                                });
                                            }
                                        }
                                    });
                                });
                            };
                            menu_popup_text_button("new file local", "New File", [&] {
                                CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                                    .isClient = false
                                });
                            });
                            menu_popup_text_button("open file", "Open", [&] { open_world_file(false, "", ""); });
                            if(!main.world->clientStillConnecting) {
                                menu_popup_text_button("save file", "Save", [&] { save_func(); });
                                menu_popup_text_button("save as file", "Save As", [&] { save_as_func(); });

                                // Import ›  — bring outside content into the canvas.
                                menu_group_button(FileMenuSubmenu::IMPORT, "Import", [&] {
                                    menu_popup_text_button("add image or file to canvas", "Add Image/File to Canvas", [&] {
                                        #ifdef __EMSCRIPTEN__
                                            emscripten_browser_file::upload("*", [](std::string const& fileName, std::string const& mimeType, std::string_view buffer, void* callbackData) {
                                                if(!buffer.empty()) {
                                                    CustomEvents::emit_event<CustomEvents::AddFileToCanvasEvent>({
                                                        .type = CustomEvents::AddFileToCanvasEvent::Type::BUFFER,
                                                        .name = fileName,
                                                        .buffer = std::string(buffer)
                                                    });
                                                }
                                            }, &main);
                                        #else
                                            open_file_selector("Open File", {{"Any File", "*"}}, [&](const std::filesystem::path& p, const auto& e) {
                                                CustomEvents::emit_event<CustomEvents::AddFileToCanvasEvent>({
                                                    .type = CustomEvents::AddFileToCanvasEvent::Type::PATH,
                                                    .filePath = p,
                                                    .pos = main.window.size.cast<float>() / 2.0f
                                                });
                                            });
                                        #endif
                                    });
                                    #ifdef HVYM_HAS_TIMELINEFX_LEGACY
                                    menu_popup_text_button("import fx library", "Import FX Library (.eff)", [&] {
                                        open_file_selector("Import FX Library", {{"TimelineFX Library", "eff"}}, [&](const std::filesystem::path& p, const auto& e) {
                                            main.world->drawProg.import_fx_library(p);
                                        });
                                    });
                                    #endif
                                    #ifndef __EMSCRIPTEN__
                                    // Import a single layer group (folder or layer) from a
                                    // .inkgroup sidecar — drop a group lifted from another
                                    // canvas into this one (e.g. recover a group deleted
                                    // from a later working file).
                                    menu_popup_text_button("import layer group", "Import Layer Group…", [&] {
                                        open_file_selector("Import Layer Group", {{"Inkternity Layer Group", World::GROUP_FILE_EXTENSION}}, [w = make_weak_ptr(main.world)](const std::filesystem::path& p, const auto& e) {
                                            auto world = w.lock();
                                            if(world)
                                                world->drawProg.layerMan.listGUI.import_group_from_file(p);
                                        }, "", false);
                                    });
                                    #endif
                                    #if !defined(__EMSCRIPTEN__) && defined(HVYM_HAS_DRAGONBONES)
                                    // ANIMATED_IMPORTS — import a rigged 2D skeleton
                                    // (DragonBones "<base>_ske.json" + sibling
                                    // "<base>_tex.json"/"_tex.png") as a live, animated
                                    // component on the active layer. The native dialog can
                                    // fire off the GL thread, so defer to the main loop via
                                    // the add-file event (routed to the rig loader there).
                                    menu_popup_text_button("import skeletal rig", "Import 2D Skeletal Rig (DragonBones)…", [&] {
                                        open_file_selector("Import Skeletal Rig", {{"DragonBones Skeleton", "json"}}, [&](const std::filesystem::path& p, const auto& e) {
                                            CustomEvents::emit_event<CustomEvents::AddFileToCanvasEvent>({
                                                .type = CustomEvents::AddFileToCanvasEvent::Type::PATH,
                                                .filePath = p,
                                                .pos = main.window.size.cast<float>() / 2.0f
                                            });
                                        });
                                    });
                                    #endif
                                });

                                menu_popup_text_button("events panel", "Events…", [&] { eventsPanelOpen = true; main.g.gui.set_to_layout(); });
                                menu_popup_text_button("animate while drawing", main.conf.animateWhileDrawing ? "Rest effects and rigs while drawing" : "Play effects and rigs while drawing", [&] {
                                    main.conf.animateWhileDrawing = !main.conf.animateWhileDrawing;
                                    main.g.gui.set_to_layout();
                                });

                                // Export ›  — take content out of the canvas.
                                menu_group_button(FileMenuSubmenu::EXPORT, "Export", [&] {
                                    menu_popup_text_button("screenshot", "Screenshot", [&] { main.world->drawProg.switch_to_tool(DrawingProgramToolType::SCREENSHOT); });
                                    #ifndef __EMSCRIPTEN__
                                    // Export a single layer group (folder or layer) to a
                                    // .inkgroup sidecar. Needs one selected item.
                                    menu_popup_text_button("export layer group", "Export Layer Group…", [&] {
                                        open_file_selector("Export Layer Group", {{"Inkternity Layer Group", World::GROUP_FILE_EXTENSION}}, [w = make_weak_ptr(main.world)](const std::filesystem::path& p, const auto& e) {
                                            auto world = w.lock();
                                            if(world)
                                                world->drawProg.layerMan.listGUI.export_selected_group(p);
                                        }, "", true);
                                    });
                                    // ANIMATED_IMPORTS Phase 3 — export the selected group as a
                                    // layered PSD (one PSD layer per child layer) for rigging in
                                    // an external tool. Needs one selected group/layer.
                                    // The whole canvas as a web site: a folder, a zip, or
                                    // published to GitHub Pages (WEB_EXPORT.md 3.9).
                                    menu_popup_text_button("export web", "Export to GitHub…", [&] { open_web_export_gui(); });
                                    menu_popup_text_button("export psd", "Export PSD…", [&] {
                                        open_file_selector("Export PSD", {{"Photoshop Document", "psd"}}, [w = make_weak_ptr(main.world)](const std::filesystem::path& p, const auto& e) {
                                            auto world = w.lock();
                                            if(world)
                                                world->drawProg.layerMan.listGUI.export_selected_group_psd(p);
                                        }, "", true);
                                    });
                                    #endif
                                });

                                // Edit ›  — consolidating / rasterizing layer operations.
                                menu_group_button(FileMenuSubmenu::EDIT, "Edit", [&] {
                                    menu_popup_text_button("flatten layer", "Flatten Layer", [&] {
                                        RasterFlatten::flatten_layer(main.world->drawProg);
                                    });
                                    menu_popup_text_button("consolidate vectors", "Consolidate Vector Strokes", [&] {
                                        RasterFlatten::consolidate_vectors(main.world->drawProg);
                                    });
                                    menu_popup_text_button("optimize vectors", "Optimize Vector Object", [&] {
                                        RasterFlatten::optimize_vectors(main.world->drawProg);
                                    });
                                    menu_popup_text_button("reduce layer resolution", "Reduce Layer Resolution (\xc2\xbd)", [&] {
                                        RasterResolution::halve_layer(main.world->drawProg);
                                    });
                                });

                                // AI ›  — generative helpers. Each tool is gated on ITS
                                // OWN endpoint's warmth — reangle and mesh are separate
                                // RunPod endpoints, so a single global "warm" would
                                // un-gate a cold tool (the WARM_LEASE_FIX_PROMPT.md bug).
                                // Also gated while a call of that tool is already in flight.
                                menu_group_button(FileMenuSubmenu::AI, "AI", [&] {
                                    const bool aiBusy = AI::ReangleFlow::is_busy();
                                    const bool reangleReady = AI::WarmLease::state("reangle") == AI::WarmLease::State::WARM;
                                    const char* reangleLabel =
                                        aiBusy       ? "AI Reangle (working\xE2\x80\xA6)" :
                                        reangleReady ? "AI Reangle (3D)"
                                                     : "AI Reangle (enable AI inference first)";
                                    menu_popup_text_button("ai reangle", reangleLabel, [&] {
                                        if (AI::ReangleFlow::is_busy()) {
                                            Logger::get().log("USERINFO", "A reangle is already in progress.");
                                            return;
                                        }
                                        if (AI::WarmLease::state("reangle") != AI::WarmLease::State::WARM) {
                                            Logger::get().log("USERINFO",
                                                "Turn on AI inference (top bar) and wait for \"ready\" before reangling.");
                                            return;
                                        }
                                        AI::ReangleFlow::begin_capture(main.world->drawProg);
                                    });

                                    // Mesh reference (MESH_REFERENCE.md): sketch → untextured
                                    // orbitable 3D to draw over. Gated on the MESH endpoint.
                                    // Four entries: three detail levels of bare geometry, and
                                    // a coloured one (High detail + a baked texture).
                                    const bool meshBusy = AI::MeshFlow::is_busy();
                                    const bool meshReady = AI::WarmLease::state("mesh") == AI::WarmLease::State::WARM;
                                    struct MeshEntry { const char* id; const char* label; AI::MeshFlow::Mode mode; };
                                    static const MeshEntry meshEntries[] = {
                                        {"ai mesh reference",        "AI 3D Reference (standard, ~6 s)",  AI::MeshFlow::Mode::Standard},
                                        {"ai mesh reference high",   "AI 3D Reference (high, ~15 s)",     AI::MeshFlow::Mode::High},
                                        {"ai mesh reference ultra",  "AI 3D Reference (ultra, ~1 min)",   AI::MeshFlow::Mode::Ultra},
                                        {"ai mesh reference colour", "AI 3D Reference (colour, ~1 min)",  AI::MeshFlow::Mode::Colour},
                                    };
                                    if (meshBusy || !meshReady) {
                                        text_label_light(gui, meshBusy
                                            ? "3D Reference: working\xE2\x80\xA6"
                                            : "3D Reference: enable AI inference first");
                                    }
                                    for (const MeshEntry& e : meshEntries) {
                                        const AI::MeshFlow::Mode mode = e.mode;
                                        menu_popup_text_button(e.id, e.label, [this, mode] {
                                            if (AI::MeshFlow::is_busy()) {
                                                Logger::get().log("USERINFO", "A 3D reference is already being built.");
                                                return;
                                            }
                                            if (AI::WarmLease::state("mesh") != AI::WarmLease::State::WARM) {
                                                Logger::get().log("USERINFO",
                                                    "Turn on AI inference (top bar) and wait for \"ready\" before building a reference.");
                                                return;
                                            }
                                            AI::MeshFlow::begin_capture(main.world->drawProg, mode);
                                        });
                                    }
                                });

                                // Network ›  — session sharing. Connect stays reachable
                                // even mid-connect (see the else branch below); Host and
                                // Lobby Info require the not-still-connecting context, so
                                // they live only here.
                                menu_group_button(FileMenuSubmenu::NETWORK, "Network", [&] {
                                    menu_popup_text_button("start connecting", "Connect", [&] {
                                        serverToConnectTo.clear();
                                        optionsMenuOpen = true;
                                        optionsMenuType = CONNECT_MENU;
                                    });
                                    menu_popup_text_button("start hosting", "Host", [&] {
                                        // Default to SUBSCRIPTION when the canvas is portal-published —
                                        // that's the artist's likely intent for a published canvas — and
                                        // COLLAB otherwise. Artist can still flip in the menu.
                                        hostMenuMode = main.world->has_subscription_metadata()
                                            ? HostMode::SUBSCRIPTION : HostMode::COLLAB;
                                        if (hostMenuMode == HostMode::SUBSCRIPTION) {
                                            // DISTRIBUTION-PHASE0.md §12.5: stable share code derived
                                            // from (app_seed_bytes, canvas_id). World::start_hosting will
                                            // install the same globalID on NetLibrary before connect,
                                            // so the preview here matches the actual WSS path.
                                            std::string previewGlobal;
                                            if (main.devKeys.is_loaded()) {
                                                previewGlobal = CanvasShareId::derive_global_id(main.devKeys.app_seed_bytes(), main.world->canvasId);
                                                serverLocalID = CanvasShareId::derive_local_id(main.devKeys.app_seed_bytes(), main.world->canvasId);
                                            }
                                            if (previewGlobal.empty() || serverLocalID.empty()) {
                                                // Fallback: degraded path with localID-only stability
                                                // (matches pre-§12.5 behavior). World::start_hosting
                                                // logs why; the lobby code will rotate per launch.
                                                previewGlobal = NetLibrary::get_global_id();
                                                serverLocalID = NetLibrary::deterministic_local_id_from_seed(main.world->canvasId);
                                            }
                                            serverToConnectTo = previewGlobal + serverLocalID;
                                        } else {
                                            // Ephemeral: fresh random for ad-hoc collab sessions.
                                            serverLocalID = NetLibrary::get_random_server_local_id();
                                            serverToConnectTo = NetLibrary::get_global_id() + serverLocalID;
                                        }
                                        optionsMenuOpen = true;
                                        optionsMenuType = HOST_MENU;
                                    });
                                    if(main.world->netObjMan.is_connected()) {
                                        menu_popup_text_button("lobby info", "Lobby Info", [&] {
                                            optionsMenuOpen = true;
                                            optionsMenuType = LOBBY_INFO_MENU;
                                        });
                                    }
                                });

                                menu_popup_text_button("canvas specific settings", "Canvas Settings", [&] {
                                    optionsMenuOpen = true;
                                    optionsMenuType = CANVAS_SETTINGS_MENU;
                                });
                            } else {
                                // Still connecting as a client: only Connect is offered
                                // (matches the prior always-visible Connect entry).
                                menu_popup_text_button("start connecting", "Connect", [&] {
                                    serverToConnectTo.clear();
                                    optionsMenuOpen = true;
                                    optionsMenuType = CONNECT_MENU;
                                });
                            }
                            menu_popup_text_button("open options", "Settings", [&] {
                                optionsMenuOpen = true;
                                optionsMenuType = GENERAL_SETTINGS_MENU;
                            });
                            menu_popup_text_button("about menu button", "About", [&] {
                                optionsMenuOpen = true;
                                optionsMenuType = ABOUT_MENU;
                            });
                            #ifndef __EMSCRIPTEN__
                                menu_popup_text_button("quit button", "Quit", [&] {
                                    if(main.app_close_requested())
                                        main.setToQuit = true;
                                });
                            #endif
                        }
                    }, LayoutElement::Callbacks {
                        .onClick = [&, mainMenuButton](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                            // A leaf/group in an open flyout submenu floats OUTSIDE this
                            // panel's bounds, so a click there registers as "outside" here.
                            // Only treat it as a dismiss when the click is also outside the
                            // open submenu — otherwise using a submenu would slam the whole
                            // menu shut before its own leaf handler runs.
                            const bool overSubmenu = openFileSubmenuElem &&
                                (openFileSubmenuElem->mouseHovering || openFileSubmenuElem->childMouseHovering);
                            if(!l->mouseHovering && button.down && !mainMenuButton->mouseHovering
                               && !overSubmenu) {
                                menuPopUpOpen = false;
                                openFileSubmenu = FileMenuSubmenu::NONE;
                                gui.set_to_layout();
                            }
                        }
                    });
                });
            }
        }
    });
}

void Toolbar::web_version_welcome() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_FIXED(700), .height = CLAY_SIZING_FIT(0) },
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
            .layoutDirection = CLAY_TOP_TO_BOTTOM
        },
        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
        .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
        .floating = {.attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER}, .attachTo = CLAY_ATTACH_TO_PARENT}
    }) {
        gui.new_id("web version welcome gui", [&] {
            text_label_centered(gui, "Welcome to the web version of Inkternity!");
            text_label(gui,
R"(This version contains more known issues than the native version of the app. This includes:
- Rare crashes
- If this browser tab is unfocused, or the window is minimized, any Inkternity tabs connected online (whether host or client) will be disconnected
- 4GB memory limit. Might be a problem if you're uploading many files/images
- Not multithreaded
- Can't access local fonts

If you like this app, consider downloading the native version for your system)");
            text_button(gui, "got it", "Got It", {
                .wide = true,
                .onClick = [&] {
                    main.conf.viewWebVersionWelcome = false;
                }
            });
        });
    }
}

void Toolbar::still_connecting_center_message() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
            .layoutDirection = CLAY_TOP_TO_BOTTOM
        },
        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
        .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
        .floating = {.attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER}, .attachTo = CLAY_ATTACH_TO_PARENT}
    }) {
        text_label(gui, "Connecting to server...");
    }
}

void Toolbar::no_layers_being_edited_message() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
            .layoutDirection = CLAY_TOP_TO_BOTTOM
        },
        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
        .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
        .floating = {.attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER}, .attachTo = CLAY_ATTACH_TO_PARENT}
    }) {
        text_label(gui, "Select a layer to edit");
    }
}

#ifndef __EMSCRIPTEN__
void Toolbar::update_notification_check() {
    if(!updateCheckerData.updateCheckDone) {
        if(main.conf.checkForUpdates) {
            if(!updateCheckerData.versionFile)
                updateCheckerData.versionFile = FileDownloader::download_data_from_url(UPDATE_NOTIFICATION_URL);
            else {
                switch(updateCheckerData.versionFile->status) {
                    case FileDownloader::DownloadData::Status::IN_PROGRESS:
                        break;
                    case FileDownloader::DownloadData::Status::SUCCESS: {
                        updateCheckerData.updateCheckDone = true;
                        std::optional<VersionNumber> newVersion = version_str_to_version_numbers(updateCheckerData.versionFile->str);
                        std::optional<VersionNumber> currentVersion = VersionConstants::CURRENT_VERSION_NUMBER;
                        if(newVersion.has_value() && currentVersion.has_value()) {
                            VersionNumber& newV = newVersion.value();
                            VersionNumber& currentV = currentVersion.value();
                            updateCheckerData.newVersionStr = version_numbers_to_version_str(newV);
                            Logger::get().log("INFO", "Latest online version is v" + updateCheckerData.newVersionStr);
                            if(newV > currentV) {
                                updateCheckerData.showGui = true;
                                main.g.gui.set_to_layout();
                            }
                            else if(newV == currentV)
                                Logger::get().log("INFO", "Current version is up to date");
                            else
                                Logger::get().log("INFO", "Local version has larger version number than the latest online one");
                        }
                        else
                            Logger::get().log("INFO", "Update notification file couldn't be converted to version numbers");
                        updateCheckerData.versionFile = nullptr;
                        break;
                    }
                    case FileDownloader::DownloadData::Status::FAILURE:
                        Logger::get().log("INFO", "Failed to check for updates");
                        updateCheckerData.updateCheckDone = true;
                        updateCheckerData.versionFile = nullptr;
                        break;
                }
            }
        }
        else
            updateCheckerData.updateCheckDone = true;
    }
}

void Toolbar::update_notification_gui() {
    auto& gui = main.g.gui;

    center_obstructing_window_gui("Update notifications GUI", CLAY_SIZING_FIXED(700), CLAY_SIZING_FIT(0), [&] {
        gui.new_id("update notification gui", [&] {
            text_label_centered(gui, "Update v" + updateCheckerData.newVersionStr + " available!");
            text_button(gui, "download", "Open download page in web browser", {
                .wide = true,
                .onClick = [&]{
                    SDL_OpenURL(UPDATE_DOWNLOAD_URL);
                    updateCheckerData.showGui = false;
                }
            });
            text_button(gui, "ignore forever", "Ignore and don't notify again (can be changed in settings)", {
                .wide = true,
                .onClick = [&]{
                    main.conf.checkForUpdates = false;
                    updateCheckerData.showGui = false;
                }
            });
            text_button(gui, "ignore for now", "Ignore for now", {
                .wide = true,
                .onClick = [&]{
                    updateCheckerData.showGui = false;
                }
            });
        });
    });
}
#endif

void Toolbar::grid_menu(Element* gridMenuButton) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    if(main.world->gridMan.grids) {
        gui.set_z_index(gui.get_z_index() + 1, [&] {
            gui.element<LayoutElement>("grid menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
                CLAY(lId, {
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0, 600) },
                        .padding = CLAY_PADDING_ALL(io.theme->padding1),
                        .childGap = io.theme->childGap1,
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                    },
                    .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                    .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                    .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
                }) {
                    text_label_centered(gui, "Grids");
                    float ENTRY_HEIGHT = 25.0f;
                    if(main.world->gridMan.grids->empty())
                        text_label_centered(gui, "No grids yet...");
                    gui.element<ManyElementScrollArea>("grid menu entries", ManyElementScrollArea::Options{
                        .entryHeight = ENTRY_HEIGHT,
                        .entryCount = main.world->gridMan.grids->size(),
                        .clipHorizontal = true,
                        .elementContent = [&](size_t i) {
                            auto& grid = main.world->gridMan.grids->at(i)->obj;
                            bool selectedEntry = gridMenu.selectedGrid == i;
                            gui.element<LayoutElement>("elem", [&] (LayoutElement*, const Clay_ElementId& lId2) {
                                CLAY(lId2, {
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIXED(ENTRY_HEIGHT)},
                                        .childGap = 2,
                                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT 
                                    },
                                    .backgroundColor = selectedEntry ? convert_vec4<Clay_Color>(io.theme->backColor1) : convert_vec4<Clay_Color>(io.theme->backColor2)
                                }) {
                                    text_label(gui, grid->get_display_name());
                                    CLAY_AUTO_ID({
                                        .layout = {
                                            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                                            .childGap = 1,
                                            .childAlignment = {.x = CLAY_ALIGN_X_RIGHT, .y = CLAY_ALIGN_Y_CENTER},
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT
                                        }
                                    }) {
                                        auto list_button = [&](const char* id, const char* svgPath, const std::function<void()>& onClick) {
                                            gui.set_z_index_keep_clipping_region(gui.get_z_index() + 1, [&] {
                                                svg_icon_button(gui, id, svgPath, {
                                                    .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                                    .size = ENTRY_HEIGHT,
                                                    .onClick = onClick
                                                });
                                            });
                                        };
                                        list_button("visibility eye", grid->visible ? "data/icons/eyeopen.svg" : "data/icons/eyeclose.svg", [&] {
                                            grid->visible = !grid->visible;
                                            NetworkingObjects::generic_serialized_class_send_update_to_all<WorldGrid>(grid);
                                        });
                                        list_button("edit pencil", "data/icons/pencil.svg", [&] {
                                            main.world->drawProg.modify_grid(grid);
                                            stop_displaying_grid_menu();
                                        });
                                        list_button("delete trash", "data/icons/trash.svg", [&, i] {
                                            main.world->gridMan.remove_grid(i);
                                        });
                                    }
                                }
                            }, LayoutElement::Callbacks {
                                .onClick = [&, i] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                                    if(l->mouseHovering && button.down && button.button == InputManager::MouseButton::LEFT) {
                                        gridMenu.selectedGrid = i;
                                        if(button.clicks == 2) {
                                            main.world->drawProg.modify_grid(grid);
                                            stop_displaying_grid_menu();
                                        }
                                        gui.set_to_layout();
                                    }
                                }
                            });
                        }
                    });
                    left_to_right_line_layout(gui, [&]() {
                        input_text(gui, "grid text input", &gridMenu.newName, {
                            .onEnter = [&]() { add_grid(); }
                        });
                        svg_icon_button(gui, "grid add button", "data/icons/plusbold.svg", {
                            .size = SMALL_BUTTON_SIZE,
                            .onClick = [&] { add_grid(); }
                        });
                    });
                }
            }, LayoutElement::Callbacks {
                .onClick = [&, gridMenuButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                    if(!l->mouseHovering && !l->childMouseHovering && !gridMenuButton->mouseHovering && button.down)
                        stop_displaying_grid_menu();
                }
            });
        });
    }
}

void Toolbar::add_grid() {
    if(!gridMenu.newName.empty()) {
        main.world->gridMan.add_default_grid(gridMenu.newName);
        main.world->drawProg.modify_grid(main.world->gridMan.grids->at(main.world->gridMan.grids->size() - 1)->obj);
        stop_displaying_grid_menu();
    }
}

void Toolbar::stop_displaying_grid_menu() {
    gridMenu.newName.clear();
    gridMenu.popupOpen = false;
    gridMenu.selectedGrid = std::numeric_limits<uint32_t>::max();
    main.g.gui.set_to_layout();
}

void Toolbar::stop_displaying_bookmark_menu() {
    main.world->bMan.refresh_gui_data();
    bookmarkMenuPopupOpen = false;
    main.g.gui.set_to_layout();
}

void Toolbar::stop_displaying_brush_customization_menu() {
    brushCustomizationMenuPopupOpen = false;
    main.g.gui.set_to_layout();
}

void Toolbar::set_brush_customization_menu_open(bool open) {
    brushCustomizationMenuPopupOpen = open;
    main.g.gui.set_to_layout();
}

void Toolbar::stop_displaying_saved_presets_menu() {
    savedPresetsMenuPopupOpen = false;
    main.g.gui.set_to_layout();
}

void Toolbar::stop_displaying_layer_menu() {
    main.world->drawProg.layerMan.listGUI.refresh_gui_data();
    layerMenuPopupOpen = false;
    main.g.gui.set_to_layout();
}

void Toolbar::bookmark_menu(Element* bookmarkMenuButton) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("bookmark menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0, 600) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                text_label_centered(gui, "Bookmarks");
                main.world->bMan.setup_list_gui();
            }
        }, LayoutElement::Callbacks {
            .onClick = [&, bookmarkMenuButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !bookmarkMenuButton->mouseHovering && button.down)
                    stop_displaying_bookmark_menu();
            }
        });
    });
}

void Toolbar::refresh_avatar_from_disk() {
    avatarImage = AvatarStore::load_master(main.conf.configPath);
    avatarLoaded = true;
}

Element* Toolbar::avatar_tile() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    // Lazy load on first render -- Toolbar's constructor runs before
    // main.conf is fully initialized so we can't load there.
    if (!avatarLoaded) refresh_avatar_from_disk();

    const float side = 30.0f;
    Element* result = nullptr;
    gui.new_id("Avatar Tile", [&] {
        result = gui.element<LayoutElement>("tile", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = { .width = CLAY_SIZING_FIXED(side), .height = CLAY_SIZING_FIXED(side) }
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                .cornerRadius = CLAY_CORNER_RADIUS(4.0f)
            }) {
                gui.element<MemoryImageDisplay>("img", MemoryImageDisplay::Data{
                    .img    = avatarImage,
                    .radius = 4.0f
                });
            }
        }, LayoutElement::Callbacks{
            .onClick = [this, &gui](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if (l->mouseHovering && button.down
                    && button.button == InputManager::MouseButton::LEFT) {
                    avatarPopoverOpen = !avatarPopoverOpen;
                    gui.set_to_layout();
                }
            }
        });
    });
    return result;
}

void Toolbar::avatar_popover(Element* triggerTile) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("avatar popover", [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = { .width = CLAY_SIZING_FIT(180), .height = CLAY_SIZING_FIT(0) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                using namespace GUIStuff::ElementHelpers;
                text_button(gui, "avatar capture", "Capture from canvas...", TextButtonOptions{
                    .wide    = true,
                    .onClick = [this]() { start_avatar_capture(); }
                });
                // "Choose from file..." is reserved for a future polish
                // phase per PHASE3.md §4 Surface shape. Not rendered
                // here to avoid the misleading "looks clickable, does
                // nothing" affordance -- when it ships, this is the
                // place to wire it in.
                if (avatarImage) {
                    text_button(gui, "avatar clear", "Clear", TextButtonOptions{
                        .wide    = true,
                        .onClick = [this, &gui]() {
                            AvatarStore::clear(main.conf.configPath);
                            avatarImage = nullptr;
                            avatarPopoverOpen = false;
                            gui.set_to_layout();
                        }
                    });
                }
            }
        }, LayoutElement::Callbacks{
            .onClick = [&, triggerTile](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if (!l->mouseHovering && !l->childMouseHovering && !triggerTile->mouseHovering && button.down) {
                    avatarPopoverOpen = false;
                    main.g.gui.set_to_layout();
                }
            }
        });
    });
}

void Toolbar::on_ai_inference_toggle() {
    using WL = AI::WarmLease;
    auto& gui = main.g.gui;
    if (aiAwaitingCli) {            // cancel a pending enable
        aiAwaitingCli = false;
        return;
    }
    if (WL::any_enabled()) {
        WL::disable_all();
        Logger::get().log("USERINFO", "AI inference leases released.");
        return;
    }
    std::string key, endpoint;
    if (!AI::ReangleFlow::resolve_config(main.conf, key, endpoint)) {
        Logger::get().log("USERINFO",
            "AI tools need this app's identity key, which isn't available.");
        return;
    }
    if (!main.conf.advancedEnabled) {
        // The default way to pay: value added with the HEAVYMETA app
        // (AI_BILLING_PACKS.md). No crypto wording on this path. The first
        // switch-on in a session shows the card, which says value is spent
        // automatically while AI is on.
        AI::PacksClient::refresh_balance(endpoint, key);
        if (aiValueConsented && !AI::PacksClient::snapshot().unavailable) {
            enable_ai_value(endpoint, key);
            return;
        }
        aiConsentPopoverOpen = true;
        gui.set_to_layout();
        return;
    }
    if (!aiPaymentConsented) {
        // "Confirm first": show the one-time cost card; enabling happens on Enable.
        aiConsentPopoverOpen = true;
        if (main.devKeys.is_loaded())
            aiWallet.refresh_balance(main, main.devKeys.app_pubkey());
        gui.set_to_layout();
        return;
    }
    enable_ai_inference(endpoint, key);
}

void Toolbar::enable_ai_inference(const std::string& endpoint, const std::string& apiKey) {
    using WL = AI::WarmLease;
    // Paying needs the stellar CLI. It is fetched on first use; hold the enable
    // until it lands (ai_frame_update finishes the job) so the renewal thread
    // never sees a half-installed tool.
    if (main.devKeys.is_loaded()) {
        auto& cli = C2PA::shared_stellar_cli(main.conf.configPath);
        using Av = C2PA::StellarCli::Availability;
        if (cli.availability() != Av::SystemPath && cli.availability() != Av::Cached) {
            if (cli.availability() != Av::InstallInProgress && !cli.start_install()) {
                Logger::get().log("USERINFO",
                    "Could not set up AI payments: " + cli.last_error());
                return;
            }
            aiAwaitingCli     = true;
            aiPendingEndpoint = endpoint;
            aiPendingKey      = apiKey;
            Logger::get().log("USERINFO",
                "Setting up AI payments (one-time download)\xE2\x80\xA6");
            main.g.gui.set_to_layout();
            return;
        }
    }
    // Hand the renewal thread the wallet identity + shared stellar CLI so it can
    // answer a 402 by buying a warm window on-chain (payer == identity).
    if (main.devKeys.is_loaded()) {
        AI::PayContext ctx;
        ctx.cli    = &C2PA::shared_stellar_cli(main.conf.configPath);
        ctx.pubkey = main.devKeys.app_pubkey();
        ctx.secret = main.devKeys.app_secret();
        ctx.expectedNetwork =
            (main.conf.stellarNetwork == GlobalConfig::StellarNetwork::Testnet)
                ? "testnet" : "public";
        WL::set_billing(ctx);
    }
    WL::enable(endpoint, apiKey, "reangle");
    WL::enable(endpoint, apiKey, "mesh");
    Logger::get().log("USERINFO",
        "Warming AI inference\xE2\x80\xA6 both tools unlock once it reads \"ready\".");
}

void Toolbar::enable_ai_value(const std::string& endpoint, const std::string& apiKey) {
    using WL = AI::WarmLease;
    WL::clear_billing();   // no own-wallet payment on this path: the server spends value
    WL::enable(endpoint, apiKey, "reangle");
    WL::enable(endpoint, apiKey, "mesh");
    Logger::get().log("USERINFO",
        "Warming AI\xE2\x80\xA6 both tools unlock once it reads \"ready\".");
}

void Toolbar::open_add_value_popup() {
    std::string key, endpoint;
    if (!AI::ReangleFlow::resolve_config(main.conf, key, endpoint)) return;
    addValueOpen = true;
    addValuePick = -1;
    addValueQr.reset();
    addValueQrFor.clear();
    addValueDone.clear();
    aiConsentPopoverOpen = false;
    AI::PacksClient::request_order(endpoint, key);
    main.g.gui.set_to_layout();
}

void Toolbar::add_value_popup() {
    if (!addValueOpen) return;
    using namespace GUIStuff;
    using namespace GUIStuff::ElementHelpers;
    auto& gui = main.g.gui;
    auto& io = gui.io;
    const AI::PacksClient::Snapshot s = AI::PacksClient::snapshot();

    std::string key, endpoint;
    AI::ReangleFlow::resolve_config(main.conf, key, endpoint);

    // A payment landed: say so, and switch AI on if that is what was waiting.
    if (s.paid && addValueDone.empty()) {
        addValueDone = "Added. You now have " + AI::PacksClient::dollars(s.balance) + " value.";
        addValuePick = -1;
        addValueQr.reset();
        AI::PacksClient::refresh_balance(endpoint, key);
        if (aiEnableAfterValue) {
            aiEnableAfterValue = false;
            aiValueConsented = true;
            enable_ai_value(endpoint, key);
        }
    }
    // While a code is on screen, ask every few seconds whether it was paid.
    if (addValuePick >= 0 && !s.paid) {
        const auto now = std::chrono::steady_clock::now();
        if (now - addValuePolledAt > std::chrono::seconds(3)) {
            addValuePolledAt = now;
            AI::PacksClient::poll_order(endpoint, key);
        }
    }
    if (addValuePick >= 0 && addValuePick < static_cast<int>(s.amounts.size())) {
        const std::string& uri = s.amounts[addValuePick].payUri;
        if (addValueQrFor != uri) {            // drawn exactly as the server gave it
            addValueQr = C2PA::render_qr_image(uri, 360);
            addValueQrFor = uri;
        }
    }

    gui.set_z_index(gui.get_z_index() + 100, [&] {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIT(420), .height = CLAY_SIZING_FIT(0)},
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                .layoutDirection = CLAY_TOP_TO_BOTTOM,
            },
            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
            .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
            .floating = {
                .zIndex = static_cast<int16_t>(gui.get_z_index()),
                .attachPoints = { .element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER },
                .attachTo = CLAY_ATTACH_TO_ROOT,
            },
        }) {
            text_label_centered(gui, "Add value");
            const std::string line = AI::PacksClient::balance_line(s);
            if (!line.empty()) text_label_light(gui, "You have " + line + ".");

            if (!addValueDone.empty()) {
                text_label(gui, addValueDone);
            }
            else if (s.orderLoading) {
                text_label(gui, "Getting ready\xE2\x80\xA6");
            }
            else if (!s.error.empty()) {
                text_label(gui, s.error);
                if (!s.unavailable)
                    text_button(gui, "add value retry", "Try again", TextButtonOptions{
                        .wide = true, .onClick = [this] { open_add_value_popup(); } });
            }
            else if (s.full) {
                text_label(gui, "You already hold the most value this app can keep. Use some first.");
            }
            else if (addValuePick < 0) {
                text_label(gui,
                    "AI tools are paid by the minute from value you add here. "
                    "Value is only used while AI is switched on. Choose an amount, "
                    "then scan the code with your HEAVYMETA app.");
                for (int i = 0; i < static_cast<int>(s.amounts.size()); ++i) {
                    gui.new_id(i, [&] {
                        text_button(gui, "add value amount", AI::PacksClient::dollars(s.amounts[i].amount), TextButtonOptions{
                            .wide = true,
                            .onClick = [this, i] { addValuePick = i; addValuePolledAt = {}; main.g.gui.set_to_layout(); }
                        });
                    });
                }
            }
            else {
                const std::string amt = addValuePick < static_cast<int>(s.amounts.size())
                    ? AI::PacksClient::dollars(s.amounts[addValuePick].amount) : std::string();
                text_label(gui, "Scan this with your HEAVYMETA app to add " + amt + " value.");
                if (addValueQr) {
                    const float side = static_cast<float>(addValueQr->width());
                    CLAY_AUTO_ID({
                        .layout = { .sizing = { .width = CLAY_SIZING_FIXED(side), .height = CLAY_SIZING_FIXED(side) } },
                        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                    }) {
                        gui.element<MemoryImageDisplay>("add value qr", MemoryImageDisplay::Data{ .img = addValueQr, .radius = 0.0f });
                    }
                }
                text_label_light(gui, "Waiting for the payment\xE2\x80\xA6 this closes by itself when it arrives.");
                text_label_light(gui, "The payment is publicly visible: anyone can see that a payment was made.");
                text_button(gui, "add value back", "Choose another amount", TextButtonOptions{
                    .wide = true, .onClick = [this] { addValuePick = -1; main.g.gui.set_to_layout(); } });
            }
            text_button(gui, "add value close", "Close", TextButtonOptions{
                .wide = true,
                .onClick = [this] {
                    addValueOpen = false;
                    addValuePick = -1;
                    addValueQr.reset();
                    addValueQrFor.clear();
                    aiEnableAfterValue = false;
                    AI::PacksClient::clear_order();
                    main.g.gui.set_to_layout();
                }
            });
        }
    });
}

void Toolbar::ai_frame_update() {
    using WL = AI::WarmLease;
    auto& gui = main.g.gui;
    aiWallet.pump(main);

    // Prepaid value (Advanced off): keep the balance fresh, react to running
    // out, and keep the popup ticking (its answers arrive off the main thread).
    if (!main.conf.advancedEnabled) {
        std::string key, endpoint;
        if (AI::ReangleFlow::resolve_config(main.conf, key, endpoint)) {
            const auto now = std::chrono::steady_clock::now();
            const auto every = WL::any_enabled() ? std::chrono::seconds(60) : std::chrono::minutes(10);
            if (now - packsBalanceAt > every) {
                packsBalanceAt = now;
                AI::PacksClient::refresh_balance(endpoint, key);
            }
        }
        if (WL::take_needs_value()) {
            WL::disable_all();
            Logger::get().log("USERINFO", "There is no value left for AI tools. Add value to carry on.");
            aiEnableAfterValue = true;
            open_add_value_popup();
            aiEnableAfterValue = true;
        }
        const AI::PacksClient::Snapshot s = AI::PacksClient::snapshot();
        if (s.balanceKnown && s.approxSeconds >= 0) {
            const bool low = s.approxSeconds < 5 * 60;
            if (low && !aiLowValueWarned && WL::any_enabled()) {
                aiLowValueWarned = true;
                Logger::get().log("USERINFO", "AI value is running low: about " +
                    std::to_string(static_cast<int>(s.approxSeconds / 60)) + " minutes left.");
            }
            if (!low) aiLowValueWarned = false;
        }
        if (addValueOpen || aiConsentPopoverOpen) gui.set_to_layout();
    }

    // Keep the balance on the wallet button current: once on entry, then
    // every minute while AI is on and spending (checked on layout passes).
    if (main.conf.advancedEnabled && main.devKeys.is_loaded() && !aiWallet.fund_popup_open()) {
        const auto now = std::chrono::steady_clock::now();
        const auto every = WL::any_enabled() ? std::chrono::seconds(60) : std::chrono::minutes(10);
        if (now - aiBalanceCheckedAt > every) {
            aiBalanceCheckedAt = now;
            aiWallet.refresh_balance(main, main.devKeys.app_pubkey());
        }
    }

    if (aiAwaitingCli) {
        auto& cli = C2PA::shared_stellar_cli(main.conf.configPath);
        cli.poll_install();
        using Av = C2PA::StellarCli::Availability;
        if (cli.availability() == Av::SystemPath || cli.availability() == Av::Cached) {
            aiAwaitingCli = false;
            enable_ai_inference(aiPendingEndpoint, aiPendingKey);
        } else if (cli.availability() != Av::InstallInProgress) {
            aiAwaitingCli = false;
            Logger::get().log("USERINFO",
                "Could not set up AI payments: " + cli.last_error());
        }
        gui.set_to_layout();   // the install finishes off the main thread
    }

    // A window purchase failed for lack of funds. Retrying every few seconds
    // cannot fix that: stop, and show the artist where to send funds.
    if (WL::take_needs_funds()) {
        WL::disable_all();
        Logger::get().log("USERINFO",
            "Your wallet needs USDC to run AI tools. AI is off until it is funded.");
        aiWallet.open_fund_popup(main);
    }

    if (WL::take_idle_stopped())
        Logger::get().log("USERINFO", main.conf.advancedEnabled
            ? "AI switched off: a paid window passed with no AI request, so no more "
              "time was bought. Switch AI on again when you need it."
            : "AI switched off after 15 minutes without an AI request, so it stops "
              "using value. Switch AI on again when you need it.");

    aiWallet.render_fund_popup(main);
    add_value_popup();
}

void Toolbar::ai_consent_popover(Element* triggerTile) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("ai consent popover", [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = { .width = CLAY_SIZING_FIXED(260), .height = CLAY_SIZING_FIT(0) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                using namespace GUIStuff::ElementHelpers;
                if (!main.conf.advancedEnabled) {
                    const AI::PacksClient::Snapshot ps = AI::PacksClient::snapshot();
                    text_label_centered(gui, "AI tools");
                    if (ps.unavailable) {
                        text_label(gui,
                            "AI tools are paid by the minute. An easy way to pay with the "
                            "HEAVYMETA app is coming soon.");
                        text_label_light(gui,
                            "There is a way to pay today for advanced users: switch on "
                            "Advanced in the settings on the start screen.");
                    } else {
                        text_label(gui,
                            "AI tools are paid by the minute from value you add with your "
                            "HEAVYMETA app. While AI is on, value is used automatically. "
                            "AI switches itself off after 15 minutes without an AI request.");
                        const std::string line = AI::PacksClient::balance_line(ps);
                        text_label_light(gui, line.empty() ? std::string("Checking your value\xE2\x80\xA6") : "You have " + line + ".");
                        text_button(gui, "ai value add", "Add value", TextButtonOptions{
                            .wide = true,
                            .onClick = [this] { open_add_value_popup(); }
                        });
                        text_button(gui, "ai value enable", "Switch AI on", TextButtonOptions{
                            .wide = true,
                            .onClick = [this, &gui] {
                                aiValueConsented = true;
                                aiConsentPopoverOpen = false;
                                std::string key, endpoint;
                                if (AI::ReangleFlow::resolve_config(main.conf, key, endpoint))
                                    enable_ai_value(endpoint, key);
                                gui.set_to_layout();
                            }
                        });
                    }
                    text_button(gui, "ai consent close", "Close", TextButtonOptions{
                        .wide = true,
                        .onClick = [this, &gui] {
                            aiConsentPopoverOpen = false;
                            gui.set_to_layout();
                        }
                    });
                } else {
                text_label_centered(gui, "Enable AI generation?");
                text_label(gui,
                    "AI tools run on a GPU you pay for from your wallet \xE2\x80\x94 about "
                    "$0.05 a minute while it's on. Time is bought automatically as you "
                    "work; switch AI off any time to stop. It also switches itself off "
                    "after 15 minutes without an AI request.");
                {
                    const std::string bal = aiWallet.balance_summary();
                    text_label_light(gui, bal.empty() ? std::string("Wallet: checking\xE2\x80\xA6")
                                                      : "Wallet: " + bal);
                }
                text_button(gui, "ai consent fund", "Fund wallet", TextButtonOptions{
                    .wide = true,
                    .onClick = [this, &gui] {
                        aiConsentPopoverOpen = false;
                        aiWallet.open_fund_popup(main);
                        gui.set_to_layout();
                    }
                });
                text_button(gui, "ai consent enable", "Enable", TextButtonOptions{
                    .wide = true,
                    .onClick = [this, &gui] {
                        aiPaymentConsented = true;
                        aiConsentPopoverOpen = false;
                        std::string key, endpoint;
                        if (AI::ReangleFlow::resolve_config(main.conf, key, endpoint))
                            enable_ai_inference(endpoint, key);
                        gui.set_to_layout();
                    }
                });
                text_button(gui, "ai consent cancel", "Cancel", TextButtonOptions{
                    .wide = true,
                    .onClick = [this, &gui] {
                        aiConsentPopoverOpen = false;
                        gui.set_to_layout();
                    }
                });
                }  // advancedEnabled
            }
        }, LayoutElement::Callbacks{
            .onClick = [this, triggerTile](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if (!l->mouseHovering && !l->childMouseHovering && !triggerTile->mouseHovering && button.down) {
                    aiConsentPopoverOpen = false;
                    main.g.gui.set_to_layout();
                }
            }
        });
    });
}

void Toolbar::start_avatar_capture() {
    if (!main.world) return;
    auto& drawP = main.world->drawProg;
    const auto previousToolType = drawP.drawTool ? drawP.drawTool->get_type()
                                                 : DrawingProgramToolType::BRUSH;
    avatarPopoverOpen = false;
    main.g.gui.set_to_layout();

    auto onCapture = [this](sk_sp<SkImage> image, const SquareCanvasCaptureTool::CaptureRegion&) {
        if (!image) return;
        if (AvatarStore::save(main.conf.configPath, image))
            refresh_avatar_from_disk();
        main.g.gui.set_to_layout();
    };
    auto tool = std::make_unique<SquareCanvasCaptureTool>(
        drawP, /*targetSize=*/AvatarStore::MASTER_SIDE_PX,
        previousToolType, std::move(onCapture));
    drawP.switch_to_tool_ptr(std::move(tool));
}

void Toolbar::saved_presets_menu(Element* triggerButton) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("saved presets menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIXED(340), .height = CLAY_SIZING_FIXED(500) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                gui.clipping_element<ScrollArea>("saved presets scroll area", ScrollArea::Options{
                    .scrollVertical = true,
                    .clipVertical = true,
                    .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                    .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            }
                        }) {
                            savedPresetsDrawer.render_body();
                        }
                    }
                });
            }
        }, LayoutElement::Callbacks {
            .onClick = [&, triggerButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !triggerButton->mouseHovering && button.down)
                    stop_displaying_saved_presets_menu();
            }
        });
    });
}

void Toolbar::stop_displaying_fx_library_menu() {
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    fxLibraryMenuPopupOpen = false;
#endif
}

// PHASE5.1 M1 -- FX Library panel. Lists the imported .eff libraries' effects
// by name with a single active selection (radio-like; ●=active, ○=inactive).
// Mirrors saved_presets_menu's floating-popup structure. Thumbnails deferred
// (matching the brush library's name-first approach).
void Toolbar::fx_import_confirm_gui() {
    auto& gui = main.g.gui;
    auto& plan = main.world->drawProg.pendingFxImport;
    if(!plan) return;
    center_obstructing_window_gui("FX import confirm GUI", CLAY_SIZING_FIXED(560), CLAY_SIZING_FIT(0), [&] {
        gui.new_id("fx import confirm", [&] {
            text_label_centered(gui, "Replace " + plan->libName + "?");
            text_label_light(gui, "This canvas already has a library called " + plan->libName + ". The file you chose:");
            text_label(gui, plan->file.parent_path().string());
            text_label(gui, std::to_string(plan->effects) + " effects");
            std::string added;
            for(const auto& n : plan->added) added += (added.empty() ? "" : ", ") + n;
            text_label(gui, added.empty() ? std::string("No new effects") : "New: " + added);
            if(!plan->missing.empty()) {
                std::string missing;
                for(const auto& n : plan->missing) missing += (missing.empty() ? "" : ", ") + n;
                text_label_color(gui, "Not in this file: " + missing + ". Is it an older copy?", gui.io.theme->errorColor);
                text_label_light(gui, "Those placed effects would keep the copy they use now.");
            }
            if(plan->moving)
                text_label(gui, std::to_string(plan->moving) + " placed effect(s) would switch to this file's version, with its settings.");
            text_label_light(gui, "This cannot be undone.");
            left_to_right_line_layout(gui, [&] {
                text_button(gui, "fx replace", "Replace", {
                    .onClick = [this] {
                        auto& p = main.world->drawProg.pendingFxImport;
                        if(!p) return;
                        const auto file = p->file;
                        p.reset();
                        main.world->drawProg.import_fx_library(file, true);
                        main.g.gui.set_to_layout();
                    }
                });
                text_button(gui, "fx cancel", "Cancel", {
                    .onClick = [this] {
                        main.world->drawProg.pendingFxImport.reset();
                        main.g.gui.set_to_layout();
                    }
                });
            });
        });
    });
}

void Toolbar::flatten_confirm_gui() {
    auto& gui = main.g.gui;
    auto& plan = main.world->drawProg.pendingFlatten;
    if(!plan) return;
    auto mb = [](uint64_t b) { return std::to_string((b + (1u << 19)) >> 20) + " MB"; };
    center_obstructing_window_gui("Flatten confirm GUI", CLAY_SIZING_FIXED(520), CLAY_SIZING_FIT(0), [&] {
        gui.new_id("flatten confirm", [&] {
            text_label_centered(gui, "Flatten " + plan->layerName + "?");
            text_label(gui, std::to_string(plan->pieces) + " pieces, " + mb(plan->bytesNow) + " now");
            text_label_color(gui, "As a painted image it would take about " + mb(plan->bytesEstimate) + ".", gui.io.theme->errorColor);
            text_label_light(gui, "It is baked sharp enough for the closest waypoint that shows it. Undo brings the pieces back.");
            left_to_right_line_layout(gui, [&] {
                text_button(gui, "flatten go", "Flatten", {
                    .onClick = [this] {
                        main.world->drawProg.pendingFlatten.reset();
                        RasterFlatten::flatten_layer(main.world->drawProg, true);
                        main.g.gui.set_to_layout();
                    }
                });
                text_button(gui, "flatten cancel", "Cancel", {
                    .onClick = [this] {
                        main.world->drawProg.pendingFlatten.reset();
                        main.g.gui.set_to_layout();
                    }
                });
            });
        });
    });
}

void Toolbar::fx_library_menu(Element* triggerButton) {
#ifdef HVYM_HAS_TIMELINEFX_LEGACY
    auto& gui = main.g.gui;
    auto& io = gui.io;

    // Progressive thumbnails: generating one is ~tens of ms, so cap how many we
    // render per frame. This MUST live at fx_library_menu scope (called once per
    // frame), not inside the ScrollArea innerContent lambda — Clay re-invokes that
    // lambda several times per frame (measure + layout), and a counter declared
    // there would reset each time, generating them all in the first frame (the
    // stall we're avoiding). The app repaints continuously, so uncached tiles fill
    // in over the next few frames instead of freezing the panel on open.
    int thumbsThisFrame = 0;
    constexpr int kThumbBudgetPerFrame = 3;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("fx library menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIXED(300), .height = CLAY_SIZING_FIXED(460) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                gui.clipping_element<ScrollArea>("fx library scroll area", ScrollArea::Options{
                    .scrollVertical = true,
                    .clipVertical = true,
                    .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                    .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            }
                        }) {
                            FxLibraryStore* store = main.world->drawProg.fx_store();
                            if(!store || store->empty()) {
                                text_button(gui, "fx empty hint",
                                    std::string("No FX libraries.  File > Import FX Library (.eff)"),
                                    TextButtonOptions{ .drawType = SelectableButton::DrawType::TRANSPARENT_ALL, .wide = true, .centered = false, .onClick = []{} });
                            } else {
                                const auto& entries = store->entries();
                                for(int li = 0; li < static_cast<int>(entries.size()); ++li) {
                                    // Each row wrapped in a unique gui.new_id so the
                                    // reused "fx ..." ids don't collide (the fix the
                                    // brush menu needed — sibling buttons sharing an
                                    // id all resolve to one Clay element, killing
                                    // per-row click detection).
                                    gui.new_id(7000 + li, [&] {
                                        text_button(gui, "fx lib header", entries[li].name,
                                            TextButtonOptions{ .drawType = SelectableButton::DrawType::TRANSPARENT_ALL, .wide = true, .centered = false, .onClick = []{} });
                                    });
                                    const std::vector<std::string> names = entries[li].lib->topLevelEffectNames();
                                    for(const std::string& eff : names) {
                                        const bool active = store->isActive(li, eff);
                                        const int64_t rowId = 1000000 + static_cast<int64_t>(li) * 1000000 +
                                            static_cast<int64_t>(std::hash<std::string>{}(eff) & 0x7fffffff);
                                        gui.new_id(rowId, [&] {
                                            // Headless-rendered effect thumbnail (cached in the
                                            // store). Already-cached tiles cost nothing; uncached
                                            // ones are generated within a per-frame budget so the
                                            // panel never stalls. Row = [thumbnail tile][name].
                                            sk_sp<SkImage> thumb;
                                            if(store->thumbnail_cached(li, eff))
                                                thumb = store->thumbnail(li, eff);          // instant cache hit
                                            else if(thumbsThisFrame < kThumbBudgetPerFrame) {
                                                thumb = store->thumbnail(li, eff);          // generate now
                                                ++thumbsThisFrame;
                                            }                                               // else: fill in a later frame
                                            gui.element<LayoutElement>("fx row", [&](LayoutElement*, const Clay_ElementId& rId) {
                                                CLAY(rId, {
                                                    .layout = {
                                                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                                        .childGap = io.theme->childGap1,
                                                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER },
                                                        .layoutDirection = CLAY_LEFT_TO_RIGHT
                                                    }
                                                }) {
                                                    gui.element<LayoutElement>("fx thumb", [&](LayoutElement*, const Clay_ElementId& tId) {
                                                        CLAY(tId, {
                                                            .layout = {.sizing = {.width = CLAY_SIZING_FIXED(36), .height = CLAY_SIZING_FIXED(36) } },
                                                            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                                                            .cornerRadius = CLAY_CORNER_RADIUS(4.0f)
                                                        }) {
                                                            if(thumb)
                                                                gui.element<MemoryImageDisplay>("img", MemoryImageDisplay::Data{ .img = thumb, .radius = 4.0f });
                                                        }
                                                    });
                                                    text_button(gui, "fx effect row", eff, TextButtonOptions{
                                                        .isSelected = active,
                                                        .wide = true,
                                                        .centered = false,
                                                        .onClick = [store, li, eff, &gui] {
                                                            store->setActive(li, eff);
                                                            gui.set_to_layout();
                                                        }
                                                    });
                                                }
                                            });
                                        });
                                    }
                                }
                            }
                        }
                    }
                });
            }
        }, LayoutElement::Callbacks {
            .onClick = [&, triggerButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !triggerButton->mouseHovering && button.down)
                    stop_displaying_fx_library_menu();
            }
        });
    });
#else
    (void)triggerButton;
#endif
}

void Toolbar::brush_customization_menu(Element* triggerButton) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("brush customization menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    // FIXED, not FIT: the inner ScrollArea declares GROW
                    // sizing in both axes, and a GROW child inside a FIT
                    // parent is unresolvable (parent wants child's size,
                    // child wants parent's size). The general-settings
                    // window uses the same FIXED-outer + GROW-ScrollArea
                    // pattern via center_obstructing_window_gui.
                    .sizing = {.width = CLAY_SIZING_FIXED(380), .height = CLAY_SIZING_FIXED(500) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                // 57 params -> the body has to scroll. Same pattern as
                // close_popup_gui above.
                gui.clipping_element<ScrollArea>("brush customization scroll area", ScrollArea::Options{
                    .scrollVertical = true,
                    .clipVertical = true,
                    .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                    .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            }
                        }) {
                            brushCustomizationDrawer.render_body();
                        }
                    }
                });
            }
        }, LayoutElement::Callbacks {
            .onClick = [&, triggerButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !triggerButton->mouseHovering && button.down)
                    stop_displaying_brush_customization_menu();
            }
        });
    });
}

void Toolbar::layer_menu(Element* layerMenuButton) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(gui.get_z_index() + 1, [&] {
        gui.element<LayoutElement>("layer menu", [&] (LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0, std::max(600.0f, io.windowSize.y() - 120.0f)) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.offset = {.x = 0, .y = static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                text_label_centered(gui, "Layers");
                main.world->drawProg.layerMan.listGUI.setup_list_gui();
            }
        }, LayoutElement::Callbacks {
            .onClick = [&, layerMenuButton] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !layerMenuButton->mouseHovering && button.down)
                    stop_displaying_layer_menu();
            }
        });
    });
}

RichText::TextData Toolbar::build_paragraph_from_chat_message(const ChatMessage& message, float alpha) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    RichText::TextData toRet;

    auto& par = toRet.paragraphs.emplace_back();

    RichText::PositionedTextStyleMod& positionedModInit = toRet.tStyleMods.emplace_back();
    positionedModInit.pos = {0, 0};
    positionedModInit.mods[RichText::TextStyleModifier::ModifierType::WEIGHT] = std::make_shared<RichText::WeightTextStyleModifier>(SkFontStyle::Weight::kBold_Weight);
    positionedModInit.mods[RichText::TextStyleModifier::ModifierType::COLOR] = std::make_shared<RichText::ColorTextStyleModifier>(convert_vec4<Vector4f>(color_mul_alpha(message.type == ChatMessage::JOIN ? io.theme->warningColor : io.theme->frontColor1, alpha)));
    if(message.type == ChatMessage::JOIN)
        par.text += message.name + " ";
    else
        par.text += "[" + message.name + "] ";

    RichText::PositionedTextStyleMod& positionedModMessage = toRet.tStyleMods.emplace_back();
    positionedModMessage.pos = {0, par.text.size()};
    positionedModMessage.mods[RichText::TextStyleModifier::ModifierType::WEIGHT] = std::make_shared<RichText::WeightTextStyleModifier>(SkFontStyle::Weight::kNormal_Weight);
    par.text += message.message;

    return toRet;
}

void Toolbar::chat_box() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    constexpr float CHATBOX_WIDTH = 700;
    if(main.world->netObjMan.is_connected()) {
        gui.element<LayoutElement>("Infinipaint chat box open button", [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .layoutDirection = CLAY_LEFT_TO_RIGHT
                },
                .floating = {.offset = {static_cast<float>(io.theme->padding1), -static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_BOTTOM, .parent = CLAY_ATTACH_POINT_LEFT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                svg_icon_button(gui, "Chat open button", "data/icons/chat.svg", {
                    .onClick = [&] {
                        chatboxOpen = !chatboxOpen;
                        chatMessageInput.clear();
                    }
                });
            }
        });
    }
    gui.element<LayoutElement>("Infinipaint chat box", [&](LayoutElement*, const Clay_ElementId& lId) {
        CLAY(lId, {
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIXED(CHATBOX_WIDTH), .height = CLAY_SIZING_FIT(0) },
                .childGap = 0,
                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_BOTTOM},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .floating = {.offset = {60 + static_cast<float>(io.theme->padding1), -static_cast<float>(io.theme->padding1)}, .zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_BOTTOM, .parent = CLAY_ATTACH_POINT_LEFT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
        }) {
            if(chatboxOpen) {
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                        .padding = CLAY_PADDING_ALL(0),
                        .childGap = 0,
                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_BOTTOM},
                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                    },
                    .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1)
                }) {
                    int id = 0;
                    for(auto& chatMessage : main.world->chatMessages | std::views::reverse) {
                        gui.new_id(id++, [&] {
                            gui.element<TextParagraph>("text", TextParagraph::Data{
                                .text = build_paragraph_from_chat_message(chatMessage, 1.0f),
                                .maxGrowX = CHATBOX_WIDTH,
                                .ellipsis = false
                            });
                        });
                    }
                }

                left_to_right_line_layout(gui, [&] {
                    input_text(gui, "message input", &chatMessageInput, {
                        .onEnter = [&] {
                            if(!chatMessageInput.empty())
                                main.world->send_chat_message(chatMessageInput);
                            chatboxOpen = false;
                        },
                        .onDeselect = [&] {
                            chatboxOpen = false;
                            gui.set_to_layout();
                        }
                    })->select();
                    text_button(gui, "send button", "Send", {
                        .instantResponse = true,
                        .onClick = [&] {
                            if(!chatMessageInput.empty())
                                main.world->send_chat_message(chatMessageInput);
                            chatboxOpen = false;
                        }
                    });
                });
            }
            else {
                gui.new_id("Message popups", [&] {
                    int id = 0;
                    for(auto& chatMessage : main.world->chatMessages | std::views::reverse) {
                        chatMessage.time.update_time_since();
                        if(chatMessage.time < ChatMessage::DISPLAY_TIME) {
                            gui.new_id(id++, [&] {
                                float a = 1.0f - lerp_time<float>(chatMessage.time, ChatMessage::DISPLAY_TIME, ChatMessage::FADE_START_TIME);
                                gui.element<LayoutElement>("Chat message", [&](LayoutElement*, const Clay_ElementId& lId) {
                                    CLAY(lId, {
                                        .layout = {
                                            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                            .padding = CLAY_PADDING_ALL(0),
                                            .childGap = 0,
                                            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM
                                        },
                                        .backgroundColor = convert_vec4<Clay_Color>(color_mul_alpha(io.theme->backColor1, a)),
                                    }) {
                                        gui.element<TextParagraph>("message", TextParagraph::Data{
                                            .text = build_paragraph_from_chat_message(chatMessage, a),
                                            .maxGrowX = CHATBOX_WIDTH,
                                            .ellipsis = false
                                        });
                                    }
                                });
                            });
                        }
                    }
                });
            }
        }
    });
}

void Toolbar::global_log() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.new_id("Global log popup list", [&] {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIXED(300), .height = CLAY_SIZING_FIT(0) },
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_RIGHT, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .floating = {.offset = {0, 10}, .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_PARENT}
        }) {
            for(size_t i = 0; i < main.logMessages.size(); i++) {
                auto& logM = main.logMessages[i];
                logM.time.update_time_since();
                if(logM.time < UserLogMessage::DISPLAY_TIME) {
                    float a = 1.0f - lerp_time<float>(logM.time, UserLogMessage::DISPLAY_TIME, UserLogMessage::FADE_START_TIME);
                    gui.new_id(i, [&] {
                        gui.element<LayoutElement>("Global log message", [&] (LayoutElement*, const Clay_ElementId& lId) {
                            CLAY(lId, {
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0) },
                                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                    .childGap = 0,
                                    .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                                },
                                .backgroundColor = convert_vec4<Clay_Color>(color_mul_alpha(io.theme->backColor1, a)),
                                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1)
                            }) {
                                SkColor4f c{0, 0, 0, 0};
                                switch(logM.color) {
                                    case UserLogMessage::COLOR_NORMAL:
                                        c = io.theme->frontColor1;
                                        break;
                                    case UserLogMessage::COLOR_ERROR:
                                        c = io.theme->errorColor;
                                        break;
                                }
                                text_label_color(gui, logM.text, color_mul_alpha(c, a));
                            }
                        });
                    });
                }
                else
                    break;
            }
        }
    });
}

void Toolbar::drawing_program_gui() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0) },
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
            .layoutDirection = CLAY_LEFT_TO_RIGHT
        },
    }) {
        main.world->drawProg.toolbar_gui(*this);

        if(colorLeft)
            color_picker_window("Drawing program gui color picker left", &colorLeft, colorLeftButton, colorLeftData);
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)}
            }
        }) {}
        if(colorRight)
            color_picker_window("Drawing program gui color picker right", &colorRight, colorRightButton, colorRightData);

        main.world->drawProg.tool_options_gui(*this);
        main.world->treeView.gui(main.g.gui);
    }
}

void Toolbar::color_picker_window(const char* id, Vector4f** color, GUIStuff::Element* b, const ColorSelectorData& colorSelectorData) {
    auto& gui = main.g.gui;

    CLAY_AUTO_ID({
        .layout = {
            .padding = {.top = 40, .bottom = 40}
        }
    }) {
        main.g.gui.element<LayoutElement>(id, [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0)},
                    .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                    .childGap = gui.io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(gui.io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(gui.io.theme->windowCorners1)
            }) {
                color_picker_items(gui, "colorpicker", *color, {
                    .onEdit = colorSelectorData.onChange,
                    .onSelect = colorSelectorData.onSelect,
                    .onDeselect = colorSelectorData.onDeselect,
                });
                color_palette("colorpickerpalette", *color, [colorSelectorData] {
                    if(colorSelectorData.onSelect) colorSelectorData.onSelect();
                    if(colorSelectorData.onChange) colorSelectorData.onChange();
                    if(colorSelectorData.onDeselect) colorSelectorData.onDeselect();
                });
            }
        }, LayoutElement::Callbacks{
            .onClick = [&, b, color](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                if(!l->mouseHovering && !l->childMouseHovering && !b->mouseHovering && button.down) {
                    *color = nullptr;
                    main.g.gui.set_to_layout();
                }
            }
        });
    }
}

void Toolbar::color_palette(const char* id, Vector4f* color, const std::function<void()>& onChange) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    // The list always holds the built-in palette first; keep the selection inside it.
    if(main.conf.palettes.empty()) main.conf.load_palettes();
    if(paletteData.selectedPalette >= main.conf.palettes.size()) paletteData.selectedPalette = 0;
    // The buttons below run on a later pass, after this function has returned:
    // they look the palette up again instead of holding a reference from here.
    auto selected_colors = [this]() -> std::vector<Vector3f>* {
        if(paletteData.selectedPalette == 0 || paletteData.selectedPalette >= main.conf.palettes.size()) return nullptr;
        return &main.conf.palettes[paletteData.selectedPalette].colors;
    };

    gui.new_id(id, [&] {
        auto& palette = main.conf.palettes[paletteData.selectedPalette].colors;

        gui.clipping_element<ScrollArea>("color palette scroll area", ScrollArea::Options{
            .scrollVertical = true,
            .clipVertical = true,
            .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
            .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                        .childGap = io.theme->childGap1,
                        .layoutDirection = CLAY_TOP_TO_BOTTOM
                    }
                }) {
                    size_t i = 0;
                    size_t nextID = 0;
                    while(i < palette.size()) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIXED(BIG_BUTTON_SIZE)},
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                                .layoutDirection = CLAY_LEFT_TO_RIGHT
                            }
                        }) {
                            while(i < palette.size()) {
                                CLAY_AUTO_ID({
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_FIXED(BIG_BUTTON_SIZE), .height = CLAY_SIZING_FIXED(BIG_BUTTON_SIZE)}
                                    }
                                }) {
                                    auto newC = std::make_shared<Vector3f>(palette[i].x(), palette[i].y(), palette[i].z());
                                    gui.new_id(nextID++, [&] {
                                        color_button(gui, "c", newC.get(), {
                                            .isSelected = newC->x() == color->x() && newC->y() == color->y() && newC->z() == color->z(),
                                            .hasAlpha = false,
                                            .onClick = [newC, color, onChange] {
                                                // We want to keep the old color's alpha
                                                color->x() = newC->x();
                                                color->y() = newC->y();
                                                color->z() = newC->z();
                                                if(onChange) onChange();
                                            }
                                        });
                                    });
                                }
                                i++;
                                if(i % 6 == 0)
                                    break;
                            }
                        }
                    }
                }
            }
        });

        if(paletteData.selectedPalette != 0) {
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                    .padding = {.top = 3, .bottom = 3},
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                    .layoutDirection = CLAY_LEFT_TO_RIGHT
                }
            }) {
                svg_icon_button(gui, "addcolor", "data/icons/plus.svg", {
                    .onClick = [this, selected_colors, color] {
                        auto* colors = selected_colors();
                        if(!colors || !color) return;
                        const Vector3f c{color->x(), color->y(), color->z()};
                        std::erase(*colors, c);
                        colors->emplace_back(c);
                        main.g.gui.set_to_layout();
                    }
                });
                svg_icon_button(gui, "deletecolor", "data/icons/close.svg", {
                    .onClick = [this, selected_colors, color] {
                        auto* colors = selected_colors();
                        if(!colors || !color) return;
                        std::erase(*colors, Vector3f{color->x(), color->y(), color->z()});
                        main.g.gui.set_to_layout();
                    }
                });
            }
        }

        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                .padding = {.top = 3, .bottom = 3},
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                .layoutDirection = CLAY_LEFT_TO_RIGHT
            }
        }) {
            std::vector<std::string> paletteNames;
            for(auto& p : main.conf.palettes)
                paletteNames.emplace_back(p.name);
            gui.element<DropDown<size_t>>("paletteselector", &paletteData.selectedPalette, paletteNames, DropdownOptions{
                .onClick = [&] { gui.set_to_layout(); }
            });
            svg_icon_button(gui, "paletteadd", "data/icons/plus.svg", {
                .size = 25.0f,
                .onClick = [this] {
                    paletteData.addingPalette = !paletteData.addingPalette;
                    main.g.gui.set_to_layout();
                }
            });
            svg_icon_button(gui, "paletteremove", "data/icons/close.svg", {
                .size = 25.0f,
                .onClick = [this] {
                    // The built-in palette (the first) cannot be removed.
                    if(paletteData.selectedPalette != 0 && paletteData.selectedPalette < main.conf.palettes.size())
                        main.conf.palettes.erase(main.conf.palettes.begin() + paletteData.selectedPalette);
                    paletteData.selectedPalette = 0;
                    main.g.gui.set_to_layout();
                }
            });
        }
        if(paletteData.addingPalette) {
            input_text_field(gui, "paletteinputname", "Name", &paletteData.newPaletteStr);
            text_button_wide("addpalettebutton", "Create", [this] {
                if(!paletteData.newPaletteStr.empty()) {
                    main.conf.palettes.emplace_back();
                    main.conf.palettes.back().name = paletteData.newPaletteStr;
                    paletteData.selectedPalette = main.conf.palettes.size() - 1;
                    paletteData.addingPalette = false;
                    paletteData.newPaletteStr.clear();
                    main.g.gui.set_to_layout();
                }
            });
        }
    });
}

void Toolbar::performance_metrics() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_BOTTOM},
            .layoutDirection = CLAY_LEFT_TO_RIGHT
        },
        .floating = {.offset = {-10, -10}, .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_BOTTOM, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH, .attachTo = CLAY_ATTACH_TO_PARENT}
    }) {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_RIGHT, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .backgroundColor = convert_vec4<Clay_Color>(color_mul_alpha(io.theme->backColor1, 0.7f)),
        }) {
            text_label(gui, "Undo queue");
            std::vector<std::string> undoList = main.world->undo.get_front_undo_queue_names(10);
            for(const std::string& u : undoList)
                text_label(gui, u);
        }
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0) },
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_RIGHT, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .backgroundColor = convert_vec4<Clay_Color>(color_mul_alpha(io.theme->backColor1, 0.7f)),
        }) {
            std::stringstream a;
            a << "FPS: " << std::fixed << std::setprecision(0) << (1.0 / main.deltaTime);
            text_label(gui, a.str());
            text_label(gui, "Item Count: " + std::to_string(main.world->drawProg.layerMan.total_component_count()));
            std::stringstream b;
            b << "Coord: " << main.world->drawData.cam.c.pos.x().display_int_str(5) << ", " << main.world->drawData.cam.c.pos.y().display_int_str(5);
            text_label(gui, b.str());
            std::stringstream c;
            c << "Zoom: " << main.world->drawData.cam.c.inverseScale.display_int_str(5);
            text_label(gui, c.str());
            std::stringstream d;
            d << "Rotation: " << main.world->drawData.cam.c.rotation;
            text_label(gui, d.str());

            // PHASE5.5 M0 render-perf counters (see docs/design/PHASE5.5.md).
            // Read the published (last-completed-frame) snapshot, never `live`.
            const RenderStats::Frame& rs = RenderStats::get().shown;
            const double frameMs = main.deltaTime * 1000.0;
            const double otherMs = frameMs - rs.drawMs - rs.updateMs;   // GPU flush + GUI + input + swap
            std::stringstream tm;
            tm << "ms frame/draw/update/other: " << std::fixed << std::setprecision(1)
               << frameMs << " / " << rs.drawMs << " / " << rs.updateMs << " / " << otherMs;
            text_label(gui, tm.str());
            std::stringstream ph;
            ph << "ms mainDraw/flush/swap: " << std::setprecision(1)
               << rs.mainDrawMs << " / " << rs.flushMs << " / " << rs.swapMs;
            text_label(gui, ph.str());
            std::stringstream up;
            up << "ms gui/focus(cam/reader/rMan): " << std::setprecision(1)
               << rs.guiUpdateMs << " / " << rs.focusUpdateMs
               << " (" << rs.camUpdateMs << "/" << rs.readerUpdateMs << "/" << rs.rManUpdateMs << ")";
            text_label(gui, up.str());
            std::stringstream lows;
            lows << "Frame ms 1%/0.1% low: " << std::setprecision(1)
                 << RenderStats::get().percentile_high(0.99f) << " / " << RenderStats::get().percentile_high(0.999f);
            text_label(gui, lows.str());
            text_label(gui, std::string("Window cache rebuilt: ") + (rs.windowCacheRebuilt ? "YES (F1)" : "no"));
            text_label(gui, std::string("BVH rebuilt this frame: ") + (rs.bvhRebuiltThisFrame ? "YES (heavy)" : "no"));
            text_label(gui, "Draw calls / tree walks: " + std::to_string(rs.drawCalls) + " / " + std::to_string(rs.treeWalks));
            text_label(gui, "Node blits / direct draws / rebuilds: " + std::to_string(rs.cachedNodeBlits) + " / " + std::to_string(rs.directComponentDraws) + " / " + std::to_string(rs.nodeRebuilds));
            text_label(gui, "saveLayers/frame: " + std::to_string(rs.saveLayersIssued));
            text_label(gui, "Unsorted (not in BVH) / node caches: " + std::to_string(rs.unsortedCount) + " / " + std::to_string(rs.nodeCacheCount));
            text_label(gui, "Layers visible / in-view: " + std::to_string(rs.visibleLayers) + " / " + std::to_string(rs.visibleLayersInView)
                            + " (waste " + std::to_string(rs.visibleLayers - rs.visibleLayersInView) + ")");
        }
    }
}

void Toolbar::player_list() {
    auto& gui = main.g.gui;

    center_obstructing_window_gui("player client list", CLAY_SIZING_FIT(500), CLAY_SIZING_FIT(0), [&] {
        gui.new_id("client list", [&] {
            text_label_centered(gui, "Player List");
            if(!main.world->clientStillConnecting) {
                left_to_right_line_layout(gui, [&]() {
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = {.width = CLAY_SIZING_FIXED(20), .height = CLAY_SIZING_FIXED(20)}
                        },
                        .backgroundColor = convert_vec4<Clay_Color>(SkColor4f{main.world->ownClientData->get_cursor_color().x(), main.world->ownClientData->get_cursor_color().y(), main.world->ownClientData->get_cursor_color().z(), 1.0f}),
                        .cornerRadius = CLAY_CORNER_RADIUS(3)
                    }) {}
                    text_label(gui, main.world->ownClientData->get_display_name());
                });
                size_t num = 0;
                for(auto& client : main.world->clients->get_data()) {
                    if(client != main.world->ownClientData) {
                        gui.new_id(num++, [&] {
                            left_to_right_line_layout(gui, [&]() {
                                CLAY_AUTO_ID({
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_FIXED(20), .height = CLAY_SIZING_FIXED(20)}
                                    },
                                    .backgroundColor = convert_vec4<Clay_Color>(SkColor4f{client->get_cursor_color().x(), client->get_cursor_color().y(), client->get_cursor_color().z(), 1.0f}),
                                    .cornerRadius = CLAY_CORNER_RADIUS(3)
                                }) {}
                                text_label(gui, client->get_display_name());
                                CLAY_AUTO_ID({.layout = {.sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)}}}) {}
                                text_button(gui, "teleport button", "Jump To", { .onClick = [&] {
                                    main.world->drawData.cam.smooth_move_to(*main.world, client->get_cam_coords(), client->get_window_size());
                                }});
                            });
                        });
                    }
                }
            }
            text_button(gui, "close list", "Done", { .wide = true, .onClick = [&] {
                playerMenuOpen = false;
            }});
        });
    });
}

void Toolbar::open_world_file(bool isClient, const std::string& netSource, const std::string& serverLocalID2) {
#ifdef __EMSCRIPTEN__
    static struct UploadData {
        bool iC;
        std::string nS;
        std::string sLID;
        MainProgram* main;
    } uploadData;
    uploadData.iC = isClient;
    uploadData.nS = netSource;
    uploadData.sLID = serverLocalID2;
    uploadData.main = &main;
    // Accept both the canonical and legacy extension in the browser picker.
    emscripten_browser_file::upload(World::DOT_FILE_EXTENSION + "," + World::LEGACY_DOT_FILE_EXTENSION, [](std::string const& fileName, std::string const& mimeType, std::string_view buffer, void* callbackData) {
        if(!buffer.empty()) {
            UploadData* uD = (UploadData*)callbackData;
            CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                .isClient = uD->iC,
                .filePathSource = std::filesystem::path(fileName),
                .netSource = uD->nS,
                .serverLocalID = uD->sLID,
                .fileDataBuffer = buffer
            });
        }
    }, &uploadData);
#else
    open_file_selector("Open", {{"Inkternity Canvas", World::FILE_EXTENSION}, {"InfiniPaint Canvas (legacy)", "infpnt"}, {"Any File", "*"}}, [&, isClient = isClient, netSource = netSource, serverLocalID2 = serverLocalID2](const std::filesystem::path& p, const auto& e) {
        CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
            .isClient = isClient,
            .filePathSource = p,
            .netSource = netSource,
            .serverLocalID = serverLocalID2
        });
    });
#endif
}

void Toolbar::center_obstructing_window_gui(const char* id, Clay_SizingAxis x, Clay_SizingAxis y, const std::function<void()>& innerContent) {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    gui.set_z_index(100, [&] {
        gui.element<LayoutElement>(id, [&] (LayoutElement*, const Clay_ElementId& id) {
            CLAY(id, {
                .layout = {
                    .sizing = {.width = x, .height = y },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childGap = io.theme->childGap1,
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                },
                .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                .floating = {.zIndex = gui.get_z_index(), .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER}, .attachTo = CLAY_ATTACH_TO_PARENT}
            }) {
                innerContent();
            }
        });
    });
}

void Toolbar::text_button_wide(const char* id, const char* str, const std::function<void()>& onClick) {
    auto& gui = main.g.gui;

    text_button(gui, id, str, {
        .wide = true,
        .onClick = onClick
    });
}

void Toolbar::options_menu() {
    auto& gui = main.g.gui;

    switch(optionsMenuType) {
        case HOST_MENU: {
            center_obstructing_window_gui("host menu", CLAY_SIZING_FIT(650), CLAY_SIZING_FIT(0), [&] {
                // Hosting-mode selector. SUBSCRIPTION is clickable when
                // the canvas already has portal metadata, OR when dev
                // keys can stand in for it (the auto-populate path in
                // World::start_hosting fills the three subscription
                // fields from devKeys at host time). Without either,
                // the button is rendered inert + a note explains why.
                const bool subEligible =
                    main.world->has_subscription_metadata() ||
                    (main.devKeys.is_loaded() &&
                     !main.devKeys.canvas_id().empty() &&
                     !main.devKeys.member_pubkey().empty() &&
                     !main.devKeys.app_pubkey().empty());
                text_label(gui, "Hosting mode:");
                left_to_right_line_layout(gui, [&]() {
                    text_button(gui, "collab mode", "Collab", {
                        .isSelected = (hostMenuMode == HostMode::COLLAB),
                        .wide = true,
                        .onClick = [&] {
                            if (hostMenuMode != HostMode::COLLAB) {
                                hostMenuMode = HostMode::COLLAB;
                                // Switching to COLLAB → fresh ephemeral lobby code.
                                serverLocalID = NetLibrary::get_random_server_local_id();
                                serverToConnectTo = NetLibrary::get_global_id() + serverLocalID;
                            }
                        }
                    });
                    text_button(gui, "sub mode", "Subscription", {
                        .drawType = subEligible
                            ? SelectableButton::DrawType::FILLED
                            : SelectableButton::DrawType::TRANSPARENT_ALL,
                        .isSelected = (hostMenuMode == HostMode::SUBSCRIPTION),
                        .wide = true,
                        .onClick = subEligible
                            ? std::function<void()>([&] {
                                if (hostMenuMode != HostMode::SUBSCRIPTION) {
                                    hostMenuMode = HostMode::SUBSCRIPTION;
                                    // DISTRIBUTION-PHASE0.md §12.5: stable share code derived
                                    // from (app_seed_bytes, canvas_id); preview-only here, install
                                    // on NetLibrary happens in World::start_hosting.
                                    //
                                    // Use the canvas's own canvasId if it has one; otherwise
                                    // fall back to devKeys.canvas_id() — same fallback the
                                    // auto-populate in start_hosting will apply at host time,
                                    // so the preview matches what subscribers will see.
                                    const std::string effectiveCanvasId =
                                        !main.world->canvasId.empty()
                                            ? main.world->canvasId
                                            : (main.devKeys.is_loaded()
                                                ? main.devKeys.canvas_id()
                                                : std::string{});
                                    std::string previewGlobal;
                                    if (main.devKeys.is_loaded()) {
                                        previewGlobal = CanvasShareId::derive_global_id(main.devKeys.app_seed_bytes(), effectiveCanvasId);
                                        serverLocalID = CanvasShareId::derive_local_id(main.devKeys.app_seed_bytes(), effectiveCanvasId);
                                    }
                                    if (previewGlobal.empty() || serverLocalID.empty()) {
                                        previewGlobal = NetLibrary::get_global_id();
                                        serverLocalID = NetLibrary::deterministic_local_id_from_seed(effectiveCanvasId);
                                    }
                                    serverToConnectTo = previewGlobal + serverLocalID;
                                }
                            })
                            : std::function<void()>{}
                    });
                });
                if(!subEligible) {
                    text_label(gui, "(Publish via portal first, or set dev keys, to enable Subscription mode)");
                }

                input_text_field(gui, "lobby", "Lobby", &serverToConnectTo);
                left_to_right_line_layout(gui, [&]() {
                    text_button_wide("copy lobby address", "Copy Lobby Address", [&] {
                        main.input.set_clipboard_str(serverToConnectTo);
                    });
                    text_button_wide("host file", "Host", [&] {
                        main.world->start_hosting(hostMenuMode, serverToConnectTo, serverLocalID);
                        optionsMenuOpen = false;
                    });
                    text_button_wide("cancel", "Cancel", [&] {
                        optionsMenuOpen = false;
                    });
                });
            });
            break;
        }
        case CONNECT_MENU: {
            center_obstructing_window_gui("connect menu", CLAY_SIZING_FIT(650), CLAY_SIZING_FIT(0), [&] {
                input_text_field(gui, "lobby", "Lobby", &serverToConnectTo);
                left_to_right_line_layout(gui, [&]() {
                    text_button_wide("connect", "Connect", [&] {
                        if(serverToConnectTo.length() != (NetLibrary::LOCALID_LEN + NetLibrary::GLOBALID_LEN))
                            Logger::get().log("USERINFO", "Connect issue: Incorrect address length");
                        else if(serverToConnectTo.substr(0, NetLibrary::GLOBALID_LEN) == NetLibrary::get_global_id())
                            Logger::get().log("USERINFO", "Connect issue: Can't connect to your own address");
                        else {
                            CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                                .isClient = true,
                                .netSource = serverToConnectTo
                            });
                            optionsMenuOpen = false;
                        }
                    });
                    text_button_wide("cancel", "Cancel", [&] {
                        optionsMenuOpen = false;
                    });
                });
            });
            break;
        }
        case GENERAL_SETTINGS_MENU: {
            center_obstructing_window_gui("gsettings", CLAY_SIZING_FIXED(600), CLAY_SIZING_FIXED(500), [&] {
                general_settings_inner_gui();
            });
            break;
        }
        case LOBBY_INFO_MENU: {
            center_obstructing_window_gui("lobby info menu", CLAY_SIZING_FIT(650), CLAY_SIZING_FIT(0), [&] {
                input_text_field(gui, "lobby", "Lobby", &main.world->netSource);
                left_to_right_line_layout(gui, [&]() {
                    text_button_wide("copy lobby address", "Copy Lobby Address", [&] {
                        main.input.set_clipboard_str(main.world->netSource);
                    });
                    text_button_wide("done", "Done", [&] {
                        optionsMenuOpen = false;
                    });
                });
            });
            break;
        }
        case CANVAS_SETTINGS_MENU: {
            center_obstructing_window_gui("canvas settings menu", CLAY_SIZING_FIT(500), CLAY_SIZING_FIT(0), [&] {
                auto newColorToSet = std::make_shared<SkColor4f>(main.world->canvasTheme.get_back_color());
                color_picker_button_field(gui, "canvasColor", "Canvas Color", newColorToSet.get(), {
                    .hasAlpha = false,
                    .onEdit = [&, newColorToSet] {
                        main.world->canvasTheme.set_back_color(convert_vec3<Vector3f>(*newColorToSet));
                    }
                });

                // DISTRIBUTION-PHASE1.md §4 — Publish toggle. Writes
                // a per-canvas `.publish` marker; hosting runtime is
                // delivered by a headless `--host-only` side-instance
                // OS process owned by MainProgram.sideInstances.
                //
                // Side-effect ordering with the foreground edit:
                //   - Toggle ON while this canvas is in foreground
                //     (the only situation this menu is reachable from):
                //     just write the marker. No immediate side-instance
                //     spawn — the foreground process owns the canvas
                //     right now; a side-instance would race for the
                //     same lock and broadcast a stale on-disk view
                //     of any unsaved edits. The side-instance spawn
                //     happens when the artist navigates back to
                //     file-select (§4.4 reverse-handoff hook,
                //     pending) or on the next app launch
                //     (main.cpp scan_and_spawn).
                //   - Toggle OFF: remove the marker. Defensively call
                //     sideInstances->stop(path) — if a side-instance
                //     is somehow running for this canvas (e.g. a stale
                //     one we forgot to kill at canvas-open time, or a
                //     race during a multi-tab session), this cleans it
                //     up. stop() is idempotent when we're not managing
                //     the path, so the common case is a no-op.
                // SUBSCRIPTION-eligible if the canvas has its own portal
                // metadata, OR if dev keys can supply it via the auto-
                // populate path in World::start_hosting. Same rule the
                // HOST_MENU uses for the SUBSCRIPTION button gate.
                const bool subEligible =
                    main.world->has_subscription_metadata() ||
                    (main.devKeys.is_loaded() &&
                     !main.devKeys.canvas_id().empty() &&
                     !main.devKeys.member_pubkey().empty() &&
                     !main.devKeys.app_pubkey().empty());
                const bool hasPath = !main.world->filePath.empty();
                const auto thisPath = main.world->filePath;
                const bool thisIsPublished = hasPath && PublishedCanvases::is_published(thisPath);

                if (!hasPath) {
                    text_label(gui, "Publish: save the canvas first.");
                } else if (!subEligible) {
                    text_label(gui, "Publish: requires portal-issued subscription metadata, or dev keys.");
                } else if (thisIsPublished) {
                    text_button_wide("unpublish canvas", "Stop publishing this canvas", [&, thisPath] {
                        PublishedCanvases::clear_published(thisPath);
                        if (main.sideInstances) {
                            main.sideInstances->stop(thisPath);
                        }
                    });
                    text_label(gui,
                        "Published. Hosting runs in a background process "
                        "when this canvas isn't open in the foreground.");
                } else {
                    text_button_wide("publish canvas", "Publish to subscribers", [&, thisPath] {
                        PublishedCanvases::set_published(thisPath);
                    });
                    text_label(gui,
                        "Background hosting starts when you close this "
                        "canvas, or on next app launch.");
                }

                text_button_wide("done", "Done", [&] {
                    optionsMenuOpen = false;
                });
            });
            break;
        }
        case SET_DOWNLOAD_NAME: {
            center_obstructing_window_gui("set download name menu", CLAY_SIZING_FIT(500), CLAY_SIZING_FIT(0), [&] {
                input_text_field(gui, "file name", "File Name", &downloadNameSet);
                left_to_right_line_layout(gui, [&]() {
                    text_button_wide("download save button", "Save", [&] {
                        main.world->save_to_file(downloadNameSet);
                        optionsMenuOpen = false;
                    });
                    text_button_wide("cancel", "Cancel", [&] {
                        optionsMenuOpen = false;
                    });
                });
            });
            break;
        }
        case ABOUT_MENU: {
            center_obstructing_window_gui("about menu", CLAY_SIZING_FIXED(650), CLAY_SIZING_FIXED(500), [&] {
                about_menu_inner_gui();
            });
            break;
        }
    }
}

void Toolbar::general_settings_inner_gui() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
            .layoutDirection = CLAY_LEFT_TO_RIGHT
        }
    }) {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIT(150), .height = CLAY_SIZING_GROW(0) },
                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                .childGap = 2,
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            }
        }) {
            auto category_button = [&](const char* id, const char* str, GeneralSettingsOptions opt) {
                text_button(gui, id, str, {
                    .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                    .isSelected = generalSettingsOptions == opt,
                    .wide = true,
                    .centered = false,
                    .onClick = [&, opt] {
                        main.g.load_theme(main.conf.configPath, main.conf.themeCurrentlyLoaded);
                        themeData.selectedThemeIndex = std::nullopt;
                        generalSettingsOptions = opt;
                        main.keybindWaiting = std::nullopt;
                    }
                });
            };
            category_button("Generalbutton", "General", GSETTINGS_GENERAL);
            category_button("Tabletbutton", "Tablet", GSETTINGS_TABLET);
            category_button("Themebutton", "Theme", GSETTINGS_THEME);
            category_button("Keybindsbutton", "Keybinds", GSETTINGS_KEYBINDS);
            category_button("Debugbutton", "Debug", GSETTINGS_DEBUG);
        }
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0) },
                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            }
        }) {
            auto general_scroll_area = [&](const char* id, const std::function<void()>& innerContent) {
                gui.clipping_element<ScrollArea>("general settings scroll area", ScrollArea::Options{
                    .scrollVertical = true,
                    .clipVertical = true,
                    .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                    .innerContent = [&, innerContent](const ScrollArea::InnerContentParameters&) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0) },
                                .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                .childGap = io.theme->childGap1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP},
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            }
                        }) {
                            innerContent();
                        }
                    }
                });
            };
            switch(generalSettingsOptions) {
                case GSETTINGS_GENERAL: {
                    general_scroll_area("general settings", [&] {
                        input_text_field(gui, "display name input", "Display name", &main.conf.displayName);
                        main.update_display_names();
                        color_picker_button_field(gui, "defaultCanvasBackgroundColor", "Default canvas background color", &main.conf.defaultCanvasBackgroundColor, { .hasAlpha = false });
                        #ifndef __EMSCRIPTEN__
                            checkbox_boolean_field(gui, "native file pick", "Use native file picker", &main.conf.useNativeFilePicker);
                            checkbox_boolean_field(gui, "update notifications enable", "Check for updates on startup", &main.conf.checkForUpdates);
                        #endif
                        slider_scalar_field(gui, "drag zoom slider", "Drag zoom speed", &main.conf.dragZoomSpeed, 0.0, 1.0, {.decimalPrecision = 3});
                        slider_scalar_field(gui, "scroll zoom slider", "Scroll zoom speed", &main.conf.scrollZoomSpeed, 0.0, 1.0, {.decimalPrecision = 3});
                        checkbox_boolean_field(gui, "flip zoom tool direction", "Flip zoom tool direction", &main.conf.flipZoomToolDirection);
                        checkbox_boolean_field(gui, "make all tools share same size", "Make all tools share size", &main.toolConfig.globalConf.useGlobalRelativeWidth);
                        #ifndef __EMSCRIPTEN__
                            checkbox_boolean_field(gui, "disable graphics driver workarounds", "Disable graphics driver workarounds (enabling or disabling this might fix some graphical glitches, requires restart)", &main.conf.disableGraphicsDriverWorkarounds);
                            input_scalar_field<int>(gui, "gpu resource cache budget mb", "GPU resource cache budget (MB, requires restart; raise for large flattened drawings)", &main.conf.gpuResourceCacheBudgetMB, 128, 65536);
                        #endif
                        input_scalar_field(gui, "jump transition time", "Jump transition time", &main.conf.jumpTransitionTime, 0.01f, 1000.0f, {.decimalPrecision = 2});
                        // PHASE4 §10 M0: per-axis bake cap for Flatten Layer
                        // (View). Production setting (not Debug) — it
                        // directly controls how much detail survives a
                        // flatten. Memory is why the range is bounded:
                        // 8192² is ~256 MB readback + up to ~512 MB
                        // transient 16-bit tiles; 16384² quadruples that.
                        input_scalar_field<int>(gui, "maximum flatten size", "Maximum flatten size (px per axis)", &RasterFlatten::MAXIMUM_FLATTEN_SIZE_PX, 2048, 16384);
                        // Consolidate Vectors → Optimize: RDP simplify strength as a
                        // fraction of each stroke's brush width. 0 = lossless (keep
                        // every point); higher drops more points for lighter geometry.
                        slider_scalar_field(gui, "vector optimize strength", "Vector optimize strength (0 = lossless)", &RasterFlatten::CONSOLIDATE_SIMPLIFY_STRENGTH, 0.0f, 2.0f, {.decimalPrecision = 2});
                        input_scalar_field(gui, "Max GUI Scale", "Max GUI Scale", &main.conf.guiScale, 0.5f, 5.0f, {
                            .decimalPrecision = 1,
                            .onEdit = [&] { main.g.window_update(); }
                        });
                        text_label(gui, "Anti-aliasing:");
                        radio_button_selector(gui, "Antialiasing selector", &main.conf.antialiasing, {
                            {"None", GlobalConfig::AntiAliasing::NONE},
                            {"Skia", GlobalConfig::AntiAliasing::SKIA},
                            {"Dynamic MSAA", GlobalConfig::AntiAliasing::DYNAMIC_MSAA}
                        }, [&] {
                            main.refresh_draw_surfaces();
                        });
                        text_label(gui, "VSync:");
                        radio_button_selector(gui, "VSync selector", &main.conf.vsyncValue, {
                            {"On", 1},
                            {"Off", 0},
                            {"Adaptive", -1}
                        }, [&] {
                            main.set_vsync_value(main.conf.vsyncValue);
                        });

                        #ifndef __EMSCRIPTEN__
                        checkbox_boolean_field(gui, "apply display scale", "Apply display scale", &main.conf.applyDisplayScale);
                        #endif
                    });
                    break;
                }
                case GSETTINGS_TABLET: {
                    general_scroll_area("tablet settings", [&] {
                        checkbox_boolean_field(gui, "pen pressure width", "Pen pressure affects brush size", &main.conf.tabletOptions.pressureAffectsBrushWidth);
                        slider_scalar_field(gui, "smoothing time", "Smoothing sampling time", &main.conf.tabletOptions.smoothingSamplingTime, 0.001f, 1.0f, {.decimalPrecision = 3});
                        input_scalar_field<uint8_t>(gui, "middle click", "Middle click pen button", &main.conf.tabletOptions.middleClickButton, 1, 255);
                        input_scalar_field<uint8_t>(gui, "right click", "Right click pen button", &main.conf.tabletOptions.rightClickButton, 1, 255);
                        slider_scalar_field(gui, "tablet brush minimum size", "Brush relative minimum size", &main.conf.tabletOptions.brushMinimumSize, 0.0f, 1.0f, {.decimalPrecision = 3});
                        checkbox_boolean_field(gui, "tablet zoom with button method", "Zoom when pen touching tablet and pen button assigned to middle click is held", &main.conf.tabletOptions.zoomWhilePenDownAndButtonHeld);
                        #ifdef _WIN32
                            checkbox_boolean_field(gui, "mouse ignore when pen proximity", "Ignore mouse movement when pen in proximity", &main.conf.tabletOptions.ignoreMouseMovementWhenPenInProximity);
                        #endif
                    });
                    break;
                }
                case GSETTINGS_THEME: {
                    general_scroll_area("theme", [&] {
                        if(!themeData.selectedThemeIndex)
                            reload_theme_list();

                        CLAY_AUTO_ID({.layout = { 
                              .childGap = io.theme->childGap1,
                              .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                              .layoutDirection = CLAY_LEFT_TO_RIGHT,
                        }
                        }) {
                            text_label(gui, "Theme: ");
                            gui.element<DropDown<size_t>>("dropdownSelectThemes", &themeData.selectedThemeIndex.value(), themeData.themeDirList, DropdownOptions{
                                .onClick = [&]() {
                                    main.conf.themeCurrentlyLoaded = themeData.themeDirList[themeData.selectedThemeIndex.value()];
                                    reload_theme_list();
                                }
                            });
                        }
                        left_to_right_line_layout(gui, [&]() {
                            if(themeData.selectedThemeIndex != 0) {
                                text_button_wide("savethemebutton", "Save", [&] {
                                    main.conf.themeCurrentlyLoaded = themeData.themeDirList[themeData.selectedThemeIndex.value()];
                                    main.g.save_theme(main.conf.configPath, main.conf.themeCurrentlyLoaded);
                                    reload_theme_list();
                                });
                            }
                            text_button_wide("saveasthemebutton", "Save As", [&]() {
                                themeData.openedSaveAsMenu = !themeData.openedSaveAsMenu;
                            });
                            text_button_wide("reloadthemebutton", "Reload", [&] {
                                main.conf.themeCurrentlyLoaded = themeData.themeDirList[themeData.selectedThemeIndex.value()];
                                reload_theme_list();
                            });
                            if(themeData.selectedThemeIndex != 0) {
                                text_button_wide("deletethemebutton", "Delete", [&] {
                                    try { std::filesystem::remove(main.conf.configPath / "themes" / (themeData.themeDirList[themeData.selectedThemeIndex.value()] + ".json")); } catch(...) { }
                                    main.conf.themeCurrentlyLoaded = "Default";
                                    reload_theme_list();
                                });
                            }
                        });
                        if(themeData.openedSaveAsMenu) {
                            input_text_field(gui, "Theme name:", "Theme name: ", &main.conf.themeCurrentlyLoaded);
                            left_to_right_line_layout(gui, [&]() {
                                text_button_wide("saveasdone", "Done", [&] {
                                    main.g.save_theme(main.conf.configPath, main.conf.themeCurrentlyLoaded);
                                    reload_theme_list();
                                });
                                text_button_wide("saveascancel", "Cancel", [&] {
                                    themeData.openedSaveAsMenu = false;
                                });
                            });
                        }
                        text_label(gui, "Edit theme:");
                        text_label_light(gui, "Note: Changes only remain if theme is saved");
                        auto theme_color_field = [&](const char* id, const char* name, SkColor4f* c) {
                            color_picker_button_field<SkColor4f>(gui, id, name, c, {});
                        };
                        theme_color_field("fillColor2", "Fill Color 2", &io.theme->fillColor2);
                        theme_color_field("backColor1", "Back Color 1", &io.theme->backColor1);
                        theme_color_field("backColor2", "Back Color 2", &io.theme->backColor2);
                        theme_color_field("frontColor1", "Front Color 1", &io.theme->frontColor1);
                        theme_color_field("frontColor2", "Front Color 2", &io.theme->frontColor2);
                        theme_color_field("warningColor", "Warning Color", &io.theme->warningColor);
                        theme_color_field("errorColor", "Error Color", &io.theme->errorColor);
                        //gui.slider_scalar_field("hoverExpandTime", "Hover Expand Time", &io.theme->hoverExpandTime, 0.001f, 1.0f);
                        input_scalar_field<uint16_t>(gui, "childGap1", "Gap between child elements", &io.theme->childGap1, 0, 30);
                        input_scalar_field<uint16_t>(gui, "padding1", "Window padding", &io.theme->padding1, 0, 30);
                        slider_scalar_field<float>(gui, "windowCorners1", "Window corner radius", &io.theme->windowCorners1, 0, 30);
                    });
                    break;
                }
                case GSETTINGS_KEYBINDS: {
                    general_scroll_area("keybind entries", [&] {
                        for(unsigned i = 0; i < InputManager::KEY_ASSIGNABLE_COUNT; i++) {
                            gui.new_id(i, [&] {
                                CLAY_AUTO_ID({
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                        .padding = CLAY_PADDING_ALL(0),
                                        .childGap = io.theme->childGap1,
                                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                                        .layoutDirection = CLAY_LEFT_TO_RIGHT 
                                    }
                                }) {
                                    text_label(gui, std::string(nlohmann::json(static_cast<InputManager::KeyCodeEnum>(i))));
                                    auto f = std::find_if(main.input.keyAssignments.begin(), main.input.keyAssignments.end(), [&](auto& p) {
                                        return p.second == i;
                                    });
                                    std::string assignedKeystrokeStr = f != main.input.keyAssignments.end() ? main.input.key_assignment_to_str(f->first) : "";
                                    text_button(gui, "keybind button", assignedKeystrokeStr, {
                                        .isSelected = main.keybindWaiting.has_value() && main.keybindWaiting.value() == i,
                                        .wide = true,
                                        .onClick = [&, i] {
                                            main.keybindWaiting = i;
                                        }
                                    });
                                }
                            });
                        }
                    });
                    break;
                }
                case GSETTINGS_DEBUG: {
                    general_scroll_area("debug settings menu", [&] {
                        checkbox_boolean_field(gui, "show performance metrics", "Show metrics", &showPerformance);
                        text_label_light(gui, "AI service overrides for developers (normally leave both blank)");
                        input_text_field(gui, "hvym tools key", "Legacy shared API key (no longer needed)", &main.conf.hvymToolsKey);
                        input_text_field(gui, "hvym tools endpoint", "HVYM Tools endpoint (blank = https://img.hvym.link)", &main.conf.hvymToolsEndpoint);
                        input_scalars_field(gui, "jump transition easing", "Jump easing", &main.conf.jumpTransitionEasing, 4, -10.0f, 10.0f, { .decimalPrecision = 2 });
                        input_scalar_field<int>(gui, "image load max threads", "Maximum image loading threads", &ImageResourceDisplay::IMAGE_LOAD_THREAD_COUNT_MAX, 1, 10000);
                        text_label_light(gui, "Cache related settings");
                        input_scalar_field<size_t>(gui, "cache node resolution", "Cache node resolution", &DrawingProgramCache::CACHE_NODE_RESOLUTION, 256, 8192);
                        input_scalar_field<size_t>(gui, "max cache nodes", "Maximum cached nodes", &DrawingProgramCache::MAXIMUM_DRAW_CACHE_SURFACES, 2, 10000);
                        size_t cacheVRAMConsumptionInMB =  ( DrawingProgramCache::MAXIMUM_DRAW_CACHE_SURFACES // Number of surfaces
                                                           * DrawingProgramCache::CACHE_NODE_RESOLUTION * DrawingProgramCache::CACHE_NODE_RESOLUTION // Number of pixels per cache surface
                                                           * 4) // 4 Channels per pixel (RGBA)
                                                           / (1024 * 1024); // Bytes -> Megabytes conversion
                        text_label_light(gui, "Cache max VRAM consumption (MB): " + std::to_string(cacheVRAMConsumptionInMB));
                        input_scalar_field<size_t>(gui, "max components in node", "Maximum components in single node", &DrawingProgramCache::MAXIMUM_COMPONENTS_IN_SINGLE_NODE, 2, 10000);
                        input_scalar_field<size_t>(gui, "components to force cache rebuild", "Number of components to force cache rebuild", &DrawingProgramCache::MINIMUM_COMPONENTS_TO_START_REBUILD, 1, 1000000);
                        input_scalar_field<size_t>(gui, "maximum frame time to force cache rebuild", "Maximum frame time to force cache rebuild (ms)", &DrawingProgramCache::MILLISECOND_FRAME_TIME_TO_FORCE_CACHE_REFRESH, 1, 1000000);
                        input_scalar_field<size_t>(gui, "minimum time to force cache rebuild", "Minimum time to check cache rebuild (ms)", &DrawingProgramCache::MILLISECOND_MINIMUM_TIME_TO_CHECK_FORCE_REFRESH, 1, 1000000);
                        input_scalar_field<size_t>(gui, "motion cache coarsen shift", "Motion cache coarsen shift (0=off)", &DrawingProgramCache::MOTION_CACHE_COARSEN_SHIFT, 0, 16);
                    });
                    break;
                }
            }
            text_button_wide("done menu", "Done", [&] {
                main.save_config();
                main.g.load_theme(main.conf.configPath, main.conf.themeCurrentlyLoaded);
                themeData.selectedThemeIndex = std::nullopt;
                main.keybindWaiting = std::nullopt;
                optionsMenuOpen = false;
            });
        }
    }
}

void Toolbar::about_menu_inner_gui() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    left_to_right_line_layout(gui, [&]() {
        gui.new_id("Menu Selector", [&] {
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {.width = CLAY_SIZING_FIT(200), .height = CLAY_SIZING_FIT(0) },
                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                    .layoutDirection = CLAY_TOP_TO_BOTTOM
                }
            }) {
                gui.clipping_element<ScrollArea>("About Menu Selector Scroll Area", ScrollArea::Options{
                    .scrollVertical = true,
                    .clipVertical = true,
                    .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
                    .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)}
                            }
                        }) {
                            text_button(gui, "infinipaintnoticebutton", "Inkternity", {
                                .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                .isSelected = selectedLicense == -1,
                                .wide = true,
                                .centered = false,
                                .onClick = [&] { selectedLicense = -1; }
                            });
                        }
                        text_label_light_centered(gui, "Third Party Components");
                        for(int i = 0; i < static_cast<int>(main.conf.thirdPartyLicenses.size()); i++) {
                            CLAY_AUTO_ID({
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0) },
                                    .padding = CLAY_PADDING_ALL(1)
                                }
                            }) {
                                gui.new_id(i, [&] {
                                    text_button(gui, "noticebutton", main.conf.thirdPartyLicenses[i].first, {
                                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                                        .isSelected = selectedLicense == i,
                                        .wide = true,
                                        .centered = false,
                                        .onClick = [&, i] { selectedLicense = i; }
                                    });
                                });
                            }
                        }
                    }
                });
            }
        });

        gui.clipping_element<ScrollArea>("About Menu Text Scroll Area", ScrollArea::Options{
            .scrollVertical = true,
            .clipVertical = true,
            .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
            .innerContent = [&](const ScrollArea::InnerContentParameters&) {
                text_label_size(gui, (selectedLicense == -1) ? main.conf.ownLicenseText : main.conf.thirdPartyLicenses[selectedLicense].second, 0.8f);
            }
        });
    });
    text_button_wide("done", "Done", [&] {
        optionsMenuOpen = false;
    });
}

void Toolbar::reload_theme_list() {
    themeData.selectedThemeIndex = 0;

    themeData.themeDirList.clear();
    themeData.themeDirList.emplace_back("Default");
    std::filesystem::path themeDir = main.conf.configPath / "themes";
    if(std::filesystem::exists(themeDir) && std::filesystem::is_directory(themeDir)) {
        for(auto& theme : std::filesystem::recursive_directory_iterator(themeDir)) {
            std::string name = theme.path().stem().string();
            if(name != "Default") {
                themeData.themeDirList.emplace_back(name);
                if(name == main.conf.themeCurrentlyLoaded)
                    themeData.selectedThemeIndex = themeData.themeDirList.size() - 1;
            }
        }
    }
    if(!main.g.load_theme(main.conf.configPath, main.conf.themeCurrentlyLoaded))
        themeData.selectedThemeIndex = 0;

    themeData.openedSaveAsMenu = false;
}

void Toolbar::file_picker_gui_refresh_entries() {
    auto& gui = main.g.gui;

    filePicker.entries.clear();
    for(;;) {
        try {
            for(const std::filesystem::path& entry : std::filesystem::directory_iterator(main.conf.currentSearchPath))
                filePicker.entries.emplace_back(entry);
            break;
        }
        catch(const std::exception& e) {
            Logger::get().log("INFO", e.what());
            if(main.conf.currentSearchPath == main.homePath) // The home path must exist. If we get errors on the home path, we have a real problem
                throw e;
            main.conf.currentSearchPath = main.homePath;
        }
    }

    std::vector<std::string> extensionList = split_string_by_token(filePicker.extensionFilters[filePicker.extensionSelected], ";");
    for(std::string& s : extensionList) {
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        s.insert(0, ".");
    }

    std::erase_if(filePicker.entries, [&](const std::filesystem::path& a) {
        if(extensionList.empty())
            return false;
        if(extensionList[0] == ".*")
            return false;
        std::string fExtension;
        if(a.has_extension()) {
            fExtension = a.extension().string();
            std::transform(fExtension.begin(), fExtension.end(), fExtension.begin(), ::tolower);
        }
        return std::filesystem::is_regular_file(a) && (fExtension.empty() || !std::ranges::contains(extensionList, fExtension));
    });

    std::sort(filePicker.entries.begin(), filePicker.entries.end(), [&](const std::filesystem::path& a, const std::filesystem::path& b) {
        bool aDir = std::filesystem::is_directory(a);
        bool bDir = std::filesystem::is_directory(b);
        const std::string& aStr = a.string();
        const std::string& bStr = b.string();
        if(aDir && !bDir)
            return true;
        if(!aDir && bDir)
            return false;
        return std::lexicographical_compare(aStr.begin(), aStr.end(), bStr.begin(), bStr.end());
    });

    if(filePicker.entriesScrollArea)
        filePicker.entriesScrollArea->reset_scroll();

    gui.set_to_layout();
}

void Toolbar::file_picker_gui_done() {
    if(!filePicker.fileName.empty()) {
        std::filesystem::path pathToRet = main.conf.currentSearchPath / filePicker.fileName;
        if(filePicker.isSaving)
            pathToRet = force_extension_on_path(pathToRet, filePicker.extensionFiltersComplete[filePicker.extensionSelected].extensions);
        filePicker.postSelectionFunc(pathToRet, filePicker.extensionFiltersComplete[filePicker.extensionSelected]);
    }
    filePicker.entriesScrollArea = nullptr;
    filePicker.isOpen = false;
}

void Toolbar::file_picker_gui() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    center_obstructing_window_gui("file picker gui window", CLAY_SIZING_FIXED(700), CLAY_SIZING_FIXED(500), [&] {
        text_label_centered(gui, filePicker.filePickerWindowName);
        left_to_right_line_layout(gui, [&]() {
            svg_icon_button(gui, "file picker back button", "data/icons/backarrow.svg", {
                .onClick = [&] {
                    main.conf.currentSearchPath = main.conf.currentSearchPath.parent_path();
                    file_picker_gui_refresh_entries();
                }
            });
            input_path_field(gui, "file picker path", "Path", &main.conf.currentSearchPath, {
                .fileTypeRestriction = std::filesystem::file_type::directory,
                .onEdit = [&] {
                    file_picker_gui_refresh_entries();
                }
            });
        });
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2)
        }) {
            constexpr float entryHeight = 25.0f;
            filePicker.entriesScrollArea = gui.element<ManyElementScrollArea>("file picker entries", ManyElementScrollArea::Options{
                .entryHeight = entryHeight,
                .entryCount = filePicker.entries.size(),
                .clipHorizontal = false,
                .elementContent = [&] (size_t i) {
                    const std::filesystem::path& entry = filePicker.entries[i];
                    bool selectedEntry = filePicker.currentSelectedPath == entry;
                    gui.element<LayoutElement>("elem", [&] (LayoutElement*, const Clay_ElementId& lId) {
                        CLAY(lId, {
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIXED(entryHeight)},
                                .childGap = 1,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                                .layoutDirection = CLAY_LEFT_TO_RIGHT 
                            },
                            .backgroundColor = selectedEntry ? convert_vec4<Clay_Color>(io.theme->backColor1) : convert_vec4<Clay_Color>(io.theme->backColor2)
                        }) {
                            CLAY_AUTO_ID({
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_FIXED(20), .height = CLAY_SIZING_FIXED(20)}
                                },
                            }) {
                                if(std::filesystem::is_directory(entry))
                                    gui.element<SVGIcon>("folder icon", "data/icons/folder.svg", selectedEntry);
                                else
                                    gui.element<SVGIcon>("file icon", "data/icons/file.svg", selectedEntry);
                            }
                            text_label(gui, entry.filename().string());
                        }
                    }, LayoutElement::Callbacks {
                        .onClick = [&, selectedEntry, entry](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& button) {
                            if(l->mouseHovering && button.button == InputManager::MouseButton::LEFT && button.down) {
                                gui.set_post_callback_func([&, button, selectedEntry, entry] {
                                    if(selectedEntry && button.clicks >= 2) {
                                        if(std::filesystem::is_directory(entry)) {
                                            main.conf.currentSearchPath = entry;
                                            file_picker_gui_refresh_entries();
                                        }
                                        else if(std::filesystem::is_regular_file(entry))
                                            file_picker_gui_done();
                                    }
                                    else {
                                        filePicker.currentSelectedPath = entry;
                                        if(std::filesystem::is_regular_file(entry))
                                            filePicker.fileName = entry.filename().string();
                                    }
                                });
                                gui.set_to_layout();
                            }
                        }
                    });
                }
            })->scrollArea;
        }
        left_to_right_line_layout(gui, [&]() {
            input_text(gui, "filepicker filename", &filePicker.fileName);
            gui.element<DropDown<size_t>>("filepicker select type", &filePicker.extensionSelected, filePicker.extensionFilters, DropdownOptions{
                .onClick = [&] { file_picker_gui_refresh_entries(); }
            });
        });
        left_to_right_line_layout(gui, [&]() {
            text_button_wide("filepicker done", "Done", [&] { file_picker_gui_done(); });
            text_button_wide("filepicker cancel", "Cancel", [&] { filePicker.isOpen = false; });
        });
    });
}
