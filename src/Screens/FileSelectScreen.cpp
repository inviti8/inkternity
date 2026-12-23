#include "FileSelectScreen.hpp"
#include "../MainProgram.hpp"
#include "../GUIHolder.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "Helpers/ConvertVec.hpp"
#include "Helpers/MathExtras.hpp"
#include "../GUIStuff/Elements/GridScrollArea.hpp"
#include "../GUIStuff/Elements/ManyElementScrollArea.hpp"
#include "../GUIStuff/Elements/ScrollArea.hpp"
#include "../GUIStuff/Elements/ImageDisplay.hpp"
#include "../GUIStuff/Elements/LayoutElement.hpp"
#include "../GUIStuff/Elements/SVGIcon.hpp"
#include "../GUIStuff/Elements/TextParagraph.hpp"
#include "../GUIStuff/ElementHelpers/LayoutHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/CheckBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/RadioButtonHelpers.hpp"
#include "../GUIStuff/Elements/PositionAdjustingPopupMenu.hpp"
#include "../World.hpp"
#include "Helpers/StringHelpers.hpp"
#include "PhoneDrawingProgramScreen.hpp"
#include "DesktopDrawingProgramScreen.hpp"
#include "LoadingScreen.hpp"
#include <Helpers/Logger.hpp>
#include <SDL3/SDL_dialog.h>
#include <optional>
#include <map>
#include <mutex>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_clipboard.h>
#include "../AppKeyBackup.hpp"
#include "../AI/RequestSigner.hpp"
#include "../C2PA/QrCodeRender.hpp"
#include "../GUIStuff/Elements/MemoryImageDisplay.hpp"
#include <SDL3/SDL_time.h>
#include <SDL3/SDL_timer.h>

#define MAIN_MENU_SIZE 300

using namespace GUIStuff;
using namespace ElementHelpers;

namespace {
// A folder chosen in the system dialog. The dialog may answer on another thread,
// so it only leaves the path here; update() picks it up.
std::mutex g_pendingFolderMutex;
std::optional<std::string> g_pendingFolder;
}

FileSelectScreen::FileSelectScreen(MainProgram& m): Screen(m) {
    savePath = main.conf.configPath / "saves";
    trashPath = main.conf.configPath / "trash";
    trashInfoPath = main.conf.configPath / "trashInfo.json";
    autosavePath = savePath / ".autosave";

    SDL_CreateDirectory(savePath.string().c_str());
    SDL_CreateDirectory(trashPath.string().c_str());
    SDL_CreateDirectory(autosavePath.string().c_str());

    try {
        nlohmann::json j(nlohmann::json::parse(read_file_to_string(trashInfoPath)));
        j.get_to(trashInfo);
    }
    catch(...) {}

    projects.load(main.conf.configPath);
    // A project whose folder has gone is kept in the list but not opened.
    if(!projects.current.empty()) {
        std::error_code pec;
        if(!projects.current_project() || !std::filesystem::is_directory(Lobby::from_utf8(projects.current), pec))
            projects.current.clear();
    }

    refresh_main_file_list();

    // Update trash list once to get trash info up to date
    std::vector<FileInfo> trashListTemp;
    update_file_list(trashListTemp, trashPath, true);
}

std::filesystem::path FileSelectScreen::project_path() const {
    return projects.current.empty() ? savePath : Lobby::from_utf8(projects.current);
}

std::string FileSelectScreen::project_title() const {
    const Lobby::Project* p = projects.current_project();
    return p ? p->name : std::string("Files");
}

void FileSelectScreen::open_project(const std::string& path) {
    projects.current = path;
    projects.save(main.conf.configPath);
    selectedMenu = SelectedMenu::FILES;
    editMode = false;
    refresh_main_file_list();
    if(fileViewScrollArea) fileViewScrollArea->reset_scroll();
}

void FileSelectScreen::add_project(const std::filesystem::path& folder, bool linked) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if(!std::filesystem::is_directory(folder, ec)) {
        Logger::get().log("WORLDFATAL", "Could not use that folder as a project.");
        return;
    }
    const std::string path = Lobby::to_utf8(folder);
    if(Lobby::is_inside(savePath, folder) && Lobby::is_inside(folder, savePath)) { open_project(""); return; }   // the default project itself
    if(!projects.has_path(path)) {
        std::string name = folder.filename().string();
        if(name.empty()) name = path;
        projects.projects.push_back(Lobby::Project{name, path, linked});
    }
    open_project(path);
}

void FileSelectScreen::update() {
    std::optional<std::string> folder;
    {
        std::scoped_lock l{g_pendingFolderMutex};
        folder.swap(g_pendingFolder);
    }
    if(folder) {
        add_project(Lobby::from_utf8(*folder), true);
        mainMenuOpenAnim->animation_trigger_reverse();
        main.g.gui.set_to_layout();
    }
}

void FileSelectScreen::refresh_recent_list() {
    fileList.clear();
    for(const std::string& r : projects.recent) {
        const std::filesystem::path p = Lobby::from_utf8(r);
        SDL_PathInfo pathInfo;
        if(!SDL_GetPathInfo(r.c_str(), &pathInfo)) continue;   // moved or deleted since
        FileInfo f;
        f.fileName = p.stem().string();
        f.fileExtension = p.extension().string();
        f.basePath = p.parent_path();
        f.lastModifyTime = pathInfo.modify_time;
        SDL_DateTime dt;
        if(SDL_TimeToDateTime(pathInfo.modify_time, &dt, true))
            f.lastModifyDate = sdl_time_to_nice_access_time(dt, main.conf.dateFormat, main.conf.timeFormat);
        fileList.emplace_back(f);
    }
}

void FileSelectScreen::refresh_main_file_list() {
    update_file_list(fileList, project_path(), false);
    // Surface any autosaves left behind by a previous session (process
    // crash, force-quit, OS reboot). Prepended so the artist sees their
    // unprotected work before anything else in the file list.
    std::vector<FileInfo> recovered;
    update_file_list(recovered, autosavePath, false);
    for(auto& e : recovered)
        e.isAutosave = true;
    fileList.insert(fileList.begin(),
        std::make_move_iterator(recovered.begin()),
        std::make_move_iterator(recovered.end()));
}

void FileSelectScreen::gui_layout_run() {
    main_display();
}

void FileSelectScreen::update_file_list(std::vector<FileInfo>& fL, const std::filesystem::path& savePath, bool trashUpdate) {
    constexpr SDL_Time NS_IN_DAY = SDL_SECONDS_TO_NS(24 * 3600);
    constexpr int64_t DAYS_TO_DELETION = 30;

    SDL_Time currentTime;
    SDL_GetCurrentTime(&currentTime);

    fL.clear();
    int globCount;
    char** filesInPath = SDL_GlobDirectory(savePath.string().c_str(), "*", 0, &globCount);
    if(filesInPath) {
        for(int i = 0; i < globCount; i++) {
            std::filesystem::path p = filesInPath[i];
            std::string fExt = p.extension().string();
            if(fExt == World::DOT_FILE_EXTENSION || fExt == World::LEGACY_DOT_FILE_EXTENSION) {
                std::filesystem::path fullPath = savePath / filesInPath[i];
                FileInfo fileInfoToAdd;
                fileInfoToAdd.fileName = p.stem().string();
                fileInfoToAdd.fileExtension = fExt;
                fileInfoToAdd.basePath = savePath;

                if(trashUpdate) {
                    auto it = trashInfo.files.find(fileInfoToAdd.fileName);
                    if(it == trashInfo.files.end()) {
                        trashInfo.files[fileInfoToAdd.fileName].trashTime = currentTime;
                        fileInfoToAdd.lastModifyTime = currentTime;
                    }
                    else
                        fileInfoToAdd.lastModifyTime = it->second.trashTime;

                    int64_t daysSinceMovedToTrash = (currentTime - fileInfoToAdd.lastModifyTime) / NS_IN_DAY;

                    if(daysSinceMovedToTrash >= DAYS_TO_DELETION) {
                        // Remove file and thumbnail
                        SDL_RemovePath(fullPath.string().c_str());
                        SDL_RemovePath((savePath / fileInfoToAdd.fileName / ".jpg").string().c_str());
                        trashInfo.files.erase(it);
                        continue;
                    }
                    else if(daysSinceMovedToTrash == 29)
                        fileInfoToAdd.lastModifyDate = "Today";
                    else if(daysSinceMovedToTrash == 28)
                        fileInfoToAdd.lastModifyDate = "Tomorrow";
                    else
                        fileInfoToAdd.lastModifyDate = std::to_string(DAYS_TO_DELETION - daysSinceMovedToTrash - 1) + " days";
                }
                else {
                    SDL_PathInfo pathInfo;
                    if(SDL_GetPathInfo(fullPath.string().c_str(), &pathInfo)) {
                        SDL_DateTime pathDt;
                        fileInfoToAdd.lastModifyTime = pathInfo.modify_time;
                        if(SDL_TimeToDateTime(pathInfo.modify_time, &pathDt, true)) {
                            fileInfoToAdd.lastModifyDate = sdl_time_to_nice_access_time(pathDt, main.conf.dateFormat, main.conf.timeFormat);
                        }
                    }
                }

                fL.emplace_back(fileInfoToAdd);
            }
        }
    }
    else
        SDL_CreateDirectory(savePath.string().c_str());
}

void FileSelectScreen::main_display() {
    auto& gui = main.g.gui;
    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
            .layoutDirection = CLAY_LEFT_TO_RIGHT
        },
    }) {
        mainMenuOpenAnim = gui.float_animation("main menu animation", {
            .duration = 0.1f,
            .easing = BezierEasing(0.36f, 0.0f, 0.64f, 1.0f)
        });
        actionBarOpenAnim = gui.float_animation("action bar animation", {
            .duration = 0.1f,
            .easing = BezierEasing(0.36f, 0.0f, 0.64f, 1.0f)
        });
        main_menu();
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                .layoutDirection = CLAY_TOP_TO_BOTTOM,
            },
        }) {
            if(editMode) {
                numberOfSelectedEntries = std::count_if(fileList.begin(), fileList.end(), [] (const FileInfo& f) { return f.selected; });
                if(numberOfSelectedEntries == 0)
                    actionBarOpenAnim->animation_trigger_reverse();
                else
                    actionBarOpenAnim->animation_trigger();
                edit_title_bar();
            }
            else {
                actionBarOpenAnim->animation_trigger_reverse();
                title_bar();
            }
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                    .layoutDirection = CLAY_LEFT_TO_RIGHT
                },
            }) {
                window_gap_side_bar(gui, WindowFillSideBarConfig::Direction::LEFT);
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                        .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                        .childGap = gui.io.theme->childGap1,
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    },
                }) {
                    if(moveChooserOpen && editMode) move_chooser();
                    else file_view();
                    switch(selectedMenu) {
                        case SelectedMenu::FILES:
                            if(!editMode)
                                create_file_button();
                            break;
                        case SelectedMenu::RECENT:
                        case SelectedMenu::TRASH:
                            break;
                        case SelectedMenu::SETTINGS:
                            settings_view();
                            break;
                    }
                }
                window_gap_side_bar(gui, WindowFillSideBarConfig::Direction::RIGHT);
            }
            window_gap_side_bar(gui, WindowFillSideBarConfig::Direction::BOTTOM);
            edit_action_bar();
            menu_black_box();
        }
        // Toast overlay last so it sits at the highest z within this
        // screen's layout. Floating-to-root anchors it to the window
        // corner regardless of the surrounding tree.
        global_log();
    }
}

void FileSelectScreen::global_log() {
    auto& gui = main.g.gui;
    auto& io  = gui.io;

    // Mirror of Toolbar::global_log (Toolbar.cpp:1433) for screens
    // outside canvas mode. Pinned to the top-right of the root, with
    // a small inset so it clears the title bar.
    gui.new_id("FileSelectScreen global log popup list", [&] {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIXED(300), .height = CLAY_SIZING_FIT(0)},
                .childGap = io.theme->childGap1,
                .childAlignment = { .x = CLAY_ALIGN_X_RIGHT, .y = CLAY_ALIGN_Y_TOP },
                .layoutDirection = CLAY_TOP_TO_BOTTOM,
            },
            .floating = {
                .offset = {-20, 60},
                .attachPoints = {
                    .element = CLAY_ATTACH_POINT_RIGHT_TOP,
                    .parent  = CLAY_ATTACH_POINT_RIGHT_TOP,
                },
                .attachTo = CLAY_ATTACH_TO_ROOT,
            }
        }) {
            for (size_t i = 0; i < main.logMessages.size(); i++) {
                auto& logM = main.logMessages[i];
                logM.time.update_time_since();
                if (logM.time < UserLogMessage::DISPLAY_TIME) {
                    float a = 1.0f - lerp_time<float>(
                        logM.time,
                        UserLogMessage::DISPLAY_TIME,
                        UserLogMessage::FADE_START_TIME);
                    // The fade requires a fresh layout each frame; the
                    // canvas Toolbar's update() drives this via
                    // logMessages erase + set_to_layout, but
                    // FileSelectScreen has no equivalent hook so we
                    // tick layout here while any toast is on screen.
                    gui.set_to_layout();
                    gui.new_id(i, [&] {
                        gui.element<LayoutElement>("Global log message", [&] (LayoutElement*, const Clay_ElementId& lId) {
                            CLAY(lId, {
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_FIT(300), .height = CLAY_SIZING_FIT(0)},
                                    .padding = CLAY_PADDING_ALL(io.theme->padding1),
                                    .childGap = 0,
                                    .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                                },
                                .backgroundColor = convert_vec4<Clay_Color>(color_mul_alpha(io.theme->backColor1, a)),
                                .cornerRadius = CLAY_CORNER_RADIUS(io.theme->windowCorners1),
                            }) {
                                SkColor4f c{0, 0, 0, 0};
                                switch (logM.color) {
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
                } else {
                    break;
                }
            }
        }
    });
}

void FileSelectScreen::settings_view() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    // Settings sidebar: fixed 700px wide column that fills the
    // available vertical space. The inner ScrollArea clips on the y
    // axis so all sections (App Key, Verifiable Publishing, Auto-
    // hosting) remain reachable even when content overflows the
    // viewport — wheel + drag scroll work, and a y-scrollbar appears
    // when needed.
    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_FIT(700), .height = CLAY_SIZING_GROW(0)},
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        }
    }) {
    gui.clipping_element<ScrollArea>("settings scroll area", ScrollArea::Options{
        .scrollVertical = true,
        .clipVertical = true,
        .scrollbarY = ScrollArea::ScrollbarType::NORMAL,
        .innerContent = [&](const ScrollArea::InnerContentParameters&) {
    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM
        }
    }) {
        // One switch for everything crypto. Off: no wallet, no verifiable
        // publishing, no key export/restore, and no such wording anywhere.
        checkbox_boolean_field(gui, "advanced enable", "Advanced", &main.conf.advancedEnabled);
        text_label_light(gui,
            "Shows this app's wallet, verifiable publishing, key backup, and "
            "paying for AI tools from the app's own wallet. Most artists can "
            "leave this off.");

        text_button(gui, "toggle app key section",
            appKeyOpen ? "[-] Inkternity App Key" : "[+] Inkternity App Key", {
            .wide = true,
            .onClick = [this] { appKeyOpen = !appKeyOpen; }
        });
        if (appKeyOpen) {
            text_label(gui,
                "This install's identity. Copy this pubkey into the Inkternity "
                "card in your Heavymeta Portal settings.");

            if (main.devKeys.is_loaded()) {
                // Display the pubkey in a read-only-ish text box so the user
                // can see + select it. Copy button does the one-click path.
                std::string pubkey = main.devKeys.app_pubkey();
                input_text_field(gui, "app pubkey display", "App pubkey", &pubkey, {
                    .immutable = true
                });
                text_button(gui, "copy app pubkey", "Copy public key", {
                    .wide = true,
                    .onClick = [this] {
                        main.input.set_clipboard_str(main.devKeys.app_pubkey());
                    }
                });

                // DISTRIBUTION-PHASE1.md §3.3 — on-demand crypto surface.
                // Per [[feedback-crypto-averse-users]] these stay collapsed by
                // default; toggling either button expands its inline section.
                // Shown only with Advanced on.
                if (main.conf.advancedEnabled) {
                text_button(gui, "toggle export app key",
                    exportKeyOpen ? "Hide secret" : "Export App Key", {
                    .wide = true,
                    .onClick = [this] {
                        exportKeyOpen = !exportKeyOpen;
                        if (exportKeyOpen) {
                            // Mutual exclusion — collapse the other section so
                            // the artist isn't looking at both at once.
                            restoreKeyOpen = false;
                            restoreConfirmStage = false;
                        }
                    }
                });
                if (exportKeyOpen) export_app_key_section();

                text_button(gui, "toggle restore app key",
                    restoreKeyOpen ? "Cancel restore" : "Restore App Key", {
                    .wide = true,
                    .onClick = [this] {
                        restoreKeyOpen = !restoreKeyOpen;
                        if (restoreKeyOpen) {
                            exportKeyOpen = false;
                            restoreConfirmStage = false;
                            restoreFeedback.clear();
                        } else {
                            restoreKeyInput.clear();
                            restoreConfirmStage = false;
                        }
                    }
                });
                if (restoreKeyOpen) restore_app_key_section();
                }  // advancedEnabled
            } else {
                text_label(gui, "Not configured. Set up via your Heavymeta Portal settings.");
            }
        }

        // docs/design/C2PA.md §3.1 — gateway toggle. The section is
        // always present in settings; what's revealed inside it depends
        // on the toggle state + (in future tasks) the registration
        // status. Per the crypto-averse UX constraint, the word
        // "Stellar" deliberately doesn't appear in the toggle copy.
        // The wallet has its own section: AI tools use it too, so it must not
        // depend on verifiable publishing being switched on.
        phone_backup_section();

        // Both are crypto surfaces: shown only with Advanced on.
        if (main.conf.advancedEnabled) {
            c2paWalletPanel.render(main);
            verifiable_publishing_section();
        }

        // DISTRIBUTION-PHASE1.md §4.3 — auto-hosting status.
        //
        // Each marked canvas gets its own headless `--host-only`
        // side-instance OS process, managed by `main.sideInstances`.
        // We surface:
        //   - how many side-instances this Inkternity currently runs
        //     (per-canvas detail is in the file-list badges)
        //   - total marker count in saves/, to clarify the
        //     "we run K of N" case
        text_label_centered(gui, "Auto-hosting");
        const auto managed = main.sideInstances
            ? main.sideInstances->managed()
            : std::vector<std::filesystem::path>{};
        if (!managed.empty()) {
            text_label(gui, ("This Inkternity hosts " +
                std::to_string(managed.size()) +
                " canvas(es) via side-instances:").c_str());
            for (const auto& p : managed) {
                text_label_light(gui,
                    ("  - " + p.filename().string()).c_str());
            }
        } else {
            text_label(gui, "This Inkternity hosts: nothing");
        }
        const auto allPublished = PublishedCanvases::scan_published(savePath);
        if (!allPublished.empty()) {
            text_label_light(gui,
                ("Marked published in saves/: " +
                 std::to_string(allPublished.size()) + " canvas(es).").c_str());
            if (managed.size() < allPublished.size()) {
                text_label_light(gui,
                    "Some markers are already locked by another running "
                    "Inkternity (or by a stale side-instance still flushing).");
            }
        } else {
            text_label(gui,
                "Nothing marked published. Open a canvas with portal "
                "subscription metadata, then Canvas Settings -> Publish.");
        }
    }
        }
    });
    }
}

void FileSelectScreen::export_app_key_section() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
    }) {
        text_label(gui,
            "Your private key. Anyone with this can host canvases as you. "
            "Keep it safe; treat it like a password.");

        std::string secret = main.devKeys.app_secret();
        input_text_field(gui, "app secret display", "Secret key (S...)", &secret, {
            .immutable = true
        });
        text_button(gui, "copy app secret", "Copy secret key", {
            .wide = true,
            .onClick = [this] {
                main.input.set_clipboard_str(main.devKeys.app_secret());
            }
        });

        if (!main.devKeys.app_mnemonic().empty()) {
            text_label(gui, "Recovery phrase (12 words):");
            std::string mnemo = main.devKeys.app_mnemonic();
            input_text_field(gui, "app mnemonic display", "Mnemonic", &mnemo, {
                .immutable = true
            });
            text_button(gui, "copy app mnemonic", "Copy recovery phrase", {
                .wide = true,
                .onClick = [this] {
                    main.input.set_clipboard_str(main.devKeys.app_mnemonic());
                }
            });
        } else {
            // Migrated-from-hex installs never had a mnemonic generated.
            // Surface this so the artist isn't confused by its absence.
            text_label(gui,
                "(No recovery phrase — this identity predates mnemonic "
                "generation. The secret key above is your only backup.)");
        }
    }
}

void FileSelectScreen::restore_app_key_section() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
        .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor1),
    }) {
        text_label(gui,
            "Paste a secret key (S...) or a 12-word recovery phrase. "
            "This will REPLACE your current identity — the share codes "
            "for canvases hosted under your current keys will become "
            "unreachable until you restore those keys again.");

        input_text_field(gui, "restore key input",
            "Secret key (S...) or 12-word phrase",
            &restoreKeyInput);

        if (!restoreFeedback.empty()) {
            text_label(gui, restoreFeedback.c_str());
        }

        if (!restoreConfirmStage) {
            text_button(gui, "restore app key step 1", "Restore (continue)", {
                .wide = true,
                .onClick = [this] {
                    if (restoreKeyInput.empty()) {
                        restoreFeedback = "Paste a secret key or recovery phrase first.";
                        return;
                    }
                    restoreConfirmStage = true;
                    restoreFeedback.clear();
                }
            });
        } else {
            text_label(gui,
                "Confirm: replace the current app keypair with the one "
                "derived from the input above? This cannot be undone.");
            text_button(gui, "restore app key confirm", "Yes, replace my keys", {
                .wide = true,
                .onClick = [this] {
                    const bool ok = main.devKeys.restore_from_input(
                        restoreKeyInput, main.conf.configPath);
                    if (ok) {
                        restoreFeedback = "Restored. New app pubkey: " +
                            main.devKeys.app_pubkey();
                        restoreKeyInput.clear();
                        restoreConfirmStage = false;
                    } else {
                        restoreFeedback =
                            "Restore failed. Input did not parse as a "
                            "valid S... key or 12/24-word BIP-39 phrase.";
                        restoreConfirmStage = false;
                    }
                }
            });
        }
    }
}

void FileSelectScreen::phone_backup_section() {
    auto& gui = main.g.gui;
    auto& io = gui.io;
    auto& pb = phoneBackup;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
    }) {
        text_button(gui, "toggle phone backup section",
            pb.open ? "[-] Back up with the HEAVYMETA app" : "[+] Back up with the HEAVYMETA app", {
            .wide = true,
            .onClick = [this] { phoneBackup.open = !phoneBackup.open; }
        });
        // The body is a lambda so its early returns leave the lambda, not the
        // CLAY block above (returning out of that would skip closing it).
        auto body = [&] {
        auto reset = [this](int mode) {
            auto& p = phoneBackup;
            p.mode = mode;
            p.code.clear();
            p.message.clear();
            p.qr.reset();
            p.blob.clear();
            p.pendingSecret.clear();
            p.pendingPub.clear();
        };

        // The code as the app will read it (uppercase, O/I/L forgiven, grouped
        // in fours), so a slip shows before anything is made from it.
        auto code_echo = [&] {
            const std::string n = AppKeyBackup::normalise_code(pb.code);
            if (n.empty()) return;
            std::string shown;
            for (size_t k = 0; k < n.size(); ++k) {
                if (k && k % 4 == 0) shown += '-';
                shown += n[k];
            }
            std::string note;
            if (n.size() < 12) note = "  (" + std::to_string(12 - n.size()) + " more to type)";
            else if (!AppKeyBackup::code_is_well_formed(pb.code)) note = "  (this does not look like a code from the phone)";
            else note = "  (check it matches the phone)";
            text_label(gui, "Code: " + shown + note);
        };

        if (!main.devKeys.is_loaded()) {
            text_label(gui, "This app's identity is not available, so there is nothing to back up.");
            return;
        }

        text_label(gui,
            "Your HEAVYMETA app can keep a copy of this app's identity. If you "
            "reinstall Inkternity or move to a new computer, it gives you back "
            "the same app, with anything you paid for.");

        if (pb.mode == 0) {
            text_button(gui, "phone backup start", "Back up this app to your HEAVYMETA app", {
                .wide = true, .onClick = [reset] { reset(1); }
            });
            text_button(gui, "phone restore start", "Restore from HEAVYMETA app", {
                .wide = true, .onClick = [reset] { reset(2); }
            });
            if (!pb.message.empty()) text_label(gui, pb.message.c_str());
            return;
        }

        if (pb.mode == 1) {
            if (!pb.qr) {
                text_label(gui,
                    "1. On your phone, open the HEAVYMETA app. In Settings, under \"Apps backed up here\", choose \"Back up an app\". It shows a code.\n"
                    "2. Type that code here.");
                input_text_field(gui, "phone backup code", "Code from the phone (XXXX-XXXX-XXXX)", &pb.code);
                code_echo();
                text_button(gui, "phone backup make", "Show the picture to scan", {
                    .wide = true,
                    .onClick = [this] {
                        auto& p = phoneBackup;
                        AppKeyBackup::Payload pl;
                        pl.pub = main.devKeys.app_pubkey();
                        pl.secret = main.devKeys.app_mnemonic().empty() ? main.devKeys.app_secret()
                                                                        : main.devKeys.app_mnemonic();
                        std::string err;
                        const std::string qrText = AppKeyBackup::seal_backup(pl, p.code, err);
                        pl.secret.clear();
                        if (qrText.empty()) { p.message = err; return; }
                        // The backup is a dense code (about 97 modules). If phones
                        // struggle to scan it, raise this: it sets the pixels per module.
                        constexpr int kBackupQrPx = 320;   // 3 px per module for a 97-module code plus the quiet zone; 640 scanned first time but filled the screen
                        p.qr = C2PA::render_qr_image(qrText, kBackupQrPx);
                        p.message = p.qr ? std::string() : std::string("Could not draw the picture to scan.");
                    }
                });
            } else {
                text_label(gui,
                    "3. Scan this with the HEAVYMETA app. It is locked with the code "
                    "on your phone, so it is safe for it to be on this screen.");
                // Above the picture: it is tall, and buttons under it can be off screen.
                text_button(gui, "phone backup retype", "Start over with a different code", {
                    .wide = true, .onClick = [reset] { reset(1); }
                });
                text_button(gui, "phone backup done top", "Done", {
                    .wide = true, .onClick = [reset] { reset(0); }
                });
                const float side = static_cast<float>(pb.qr->width());
                CLAY_AUTO_ID({
                    .layout = { .sizing = { .width = CLAY_SIZING_FIXED(side), .height = CLAY_SIZING_FIXED(side) } },
                    .backgroundColor = convert_vec4<Clay_Color>(io.theme->backColor2),
                }) {
                    gui.element<MemoryImageDisplay>("phone backup qr",
                        MemoryImageDisplay::Data{ .img = pb.qr, .radius = 0.0f });
                }
                text_label_light(gui, "The phone shows what it scanned. Tap \"Keep a copy\" there, then close this.");
            }
            if (!pb.message.empty()) text_label(gui, pb.message.c_str());
            if (!pb.qr)
                text_button(gui, "phone backup done", "Cancel", {
                    .wide = true, .onClick = [reset] { reset(0); }
                });
            return;
        }

        // Restore.
        if (pb.pendingSecret.empty()) {
            text_label(gui,
                "1. On your phone, open the HEAVYMETA app, pick this app and choose \"Send to my computer\". "
                "Email the backup to yourself. The phone also shows a code: keep it on screen.\n"
                "2. On this computer, open that email, copy the whole backup text, and press the button below.\n"
                "3. Type the code from the phone.");
            text_button(gui, "phone restore paste",
                pb.blob.empty() ? "Paste the backup" : "Backup pasted. Paste again", {
                .wide = true,
                .onClick = [this] {
                    char* clip = SDL_GetClipboardText();
                    phoneBackup.blob = clip ? clip : "";
                    if (clip) SDL_free(clip);
                    phoneBackup.message = phoneBackup.blob.empty() ? "Nothing is copied yet. Copy the backup text from the email first." : "";
                }
            });
            input_text_field(gui, "phone restore code", "Code from the phone (XXXX-XXXX-XXXX)", &pb.code);
            code_echo();
            text_button(gui, "phone restore open", "Open the backup", {
                .wide = true,
                .onClick = [this] {
                    auto& p = phoneBackup;
                    if (p.blob.empty()) { p.message = "Paste the backup first."; return; }
                    AppKeyBackup::Payload pl;
                    std::string err;
                    if (!AppKeyBackup::open_backup(p.blob, p.code, pl, err)) { p.message = err; return; }
                    if (pl.pub == main.devKeys.app_pubkey()) {
                        p.message = "This computer already is that app. Nothing to restore.";
                        p.blob.clear();
                        return;
                    }
                    p.pendingSecret = pl.secret;
                    p.pendingPub = pl.pub;
                    p.message.clear();
                }
            });
        } else {
            text_label(gui,
                "The backup opened. Restoring replaces this app's identity with the "
                "one from your phone. Links to canvases you are sharing from this "
                "computer now will stop working until you share them again.");
            text_button(gui, "phone restore confirm", "Yes, restore from my phone", {
                .wide = true,
                .onClick = [this] {
                    auto& p = phoneBackup;
                    const bool ok = main.devKeys.restore_from_input(p.pendingSecret, main.conf.configPath)
                                    && main.devKeys.app_pubkey() == p.pendingPub;
                    p.pendingSecret.clear();
                    p.pendingPub.clear();
                    p.blob.clear();
                    p.code.clear();
                    if (ok) {
                        // Requests to the AI service are signed with this identity.
                        AI::RequestSigner::init(main.devKeys.app_seed_bytes(), main.devKeys.app_pubkey());
                        p.mode = 0;
                        p.message = "Restored. This is the same app as before.";
                    } else {
                        p.message = "The restore did not work. Nothing was changed.";
                    }
                }
            });
        }
        if (!pb.message.empty()) text_label(gui, pb.message.c_str());
        text_button(gui, "phone restore cancel", "Cancel", {
            .wide = true, .onClick = [reset] { reset(0); }
        });
        };
        if (pb.open) body();
    }
}

void FileSelectScreen::verifiable_publishing_section() {
    auto& gui = main.g.gui;
    auto& io = gui.io;

    CLAY_AUTO_ID({
        .layout = {
            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
            .padding = CLAY_PADDING_ALL(io.theme->padding1),
            .childGap = io.theme->childGap1,
            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_TOP },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
    }) {
        text_button(gui, "toggle verifiable publishing section",
            verifiablePublishingOpen
                ? "[-] Verifiable publishing"
                : "[+] Verifiable publishing", {
            .wide = true,
            .onClick = [this] {
                verifiablePublishingOpen = !verifiablePublishingOpen;
            }
        });
        if (verifiablePublishingOpen) {
            checkbox_boolean_field(gui,
                "verifiable publishing enable",
                "Enable verifiable publishing",
                &main.conf.verifiablePublishingEnabled);
            text_label(gui,
                "Adds a tamper-evident provenance signature to canvases and "
                "exported images. Verifiable against the Heavymeta cooperative's "
                "on-chain trust list. Free to read; requires a one-time on-chain "
                "registration (about 5 XLM) to write.");

            // Network selector hidden for release — mainnet only.
            // Dev override: set STELLAR_NETWORK=testnet env var.
            //
            // if (main.conf.verifiablePublishingEnabled) {
            //     text_label(gui, "Network:");
            //     radio_button_selector<GlobalConfig::StellarNetwork>(
            //         gui, "c2pa network select",
            //         &main.conf.stellarNetwork,
            //         {
            //             { "Mainnet (production)",        GlobalConfig::StellarNetwork::Mainnet },
            //             { "Testnet (pre-release test)", GlobalConfig::StellarNetwork::Testnet },
            //         });
            // }

            if (main.conf.verifiablePublishingEnabled) {
                // First frame after the artist flips the toggle ON: kick off
                // a Horizon balance probe so the wallet panel has data to
                // show without waiting for an explicit Refresh click.
                if (!c2paWalletPrevEnabled && main.devKeys.is_loaded()) {
                    c2paWalletPanel.refresh_balance(main, main.devKeys.app_pubkey());
                }
                text_label_light(gui,
                    "Registration is paid from this app's wallet: see the "
                    "Wallet section above to fund it.");

                // Registration walkthrough (I10). Lazy-built — first
                // toggle-ON pays the StellarCli PATH probe + KeyStore init;
                // subsequent renders are cheap. ensure_ca_loaded inside
                // render handles the CA gen-or-load on first call.
                if (!c2paFlow) {
                    c2paFlow = std::make_unique<C2PA::RegistrationFlow>(
                        main.conf.configPath);
                }
                c2paFlow->render(main, c2paWalletPanel);
            }
            c2paWalletPrevEnabled = main.conf.verifiablePublishingEnabled;
        }
    }
}

void FileSelectScreen::create_file_button() {
    auto& gui = main.g.gui;
    gui.set_z_index(gui.get_z_index() + 2, [&] {
        gui.element<LayoutElement>("create file button floating area", [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {
                .layout = {.sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0)}, .childGap = 6, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                .floating = {
                    .offset = {-5, -5},
                    .zIndex = gui.get_z_index(),
                    .attachPoints = {
                        .element = CLAY_ATTACH_POINT_RIGHT_BOTTOM,
                        .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM
                    },
                    .attachTo = CLAY_ATTACH_TO_PARENT
                }
            }) {
#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
                // Open a canvas from anywhere on disk, without first opening one from this list.
                svg_icon_button(gui, "open file button", "data/icons/folder.svg", {
                    .onClick = [&] {
                        static const SDL_DialogFileFilter filters[] = {
                            {"Inkternity Canvas", "inkternity"},
                            {"InfiniPaint Canvas (legacy)", "infpnt"},
                            {"Any File", "*"}
                        };
                        // The answer may arrive on another thread: only post an event from it.
                        SDL_ShowOpenFileDialog([](void*, const char* const* fileList, int) {
                            if(!fileList || !*fileList) return;
                            CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                                .isClient = false,
                                .saveThumbnail = true,
                                .filePathSource = std::filesystem::u8path(fileList[0])
                            });
                        }, nullptr, main.window.sdlWindow, filters, 3, nullptr, false);
                    }
                });
#endif
                svg_icon_button(gui, "add button", "data/icons/plus.svg", {
                    .onClick = [&] {
                        CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                            .isClient = false,
                            .saveThumbnail = true,
                            .filePathEmptyAutoSaveDir = project_path()
                        });
                    }
                });
            }
        });
    });
}

void FileSelectScreen::edit_action_bar_button(const char* id, const std::string& svgPath, const char* text, const std::function<void()>& onClick) {
    auto& gui = main.g.gui;
    CLAY_AUTO_ID({
        .layout = {.sizing = {.width = CLAY_SIZING_FIXED(70), .height = CLAY_SIZING_GROW(0)}}
    }) {
        gui.element<SelectableButton>(id, SelectableButton::Data{
            .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
            .onClick = onClick,
            .innerContent = [&](const SelectableButton::InnerContentCallbackParameters&) {
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_FIT(0)},
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    }
                }) {
                    CLAY_AUTO_ID({
                        .layout = {.sizing = {.width = CLAY_SIZING_FIXED(20), .height = CLAY_SIZING_FIXED(20)}}
                    }) {
                        gui.element<SVGIcon>("icon", svgPath, false);
                    }
                    text_label(gui, text);
                }
            }
        });
    }
}

void FileSelectScreen::move_selected_files(const std::filesystem::path& fromPath, const std::filesystem::path& toPath, TrashMoveType trashMoveType) {
    SDL_Time currentTime;
    SDL_GetCurrentTime(&currentTime);

    // Names already taken, per destination folder (a restore may go to several).
    std::map<std::filesystem::path, std::vector<std::string>> takenByFolder;
    auto taken = [&](const std::filesystem::path& dir) -> std::vector<std::string>& {
        auto [it, fresh] = takenByFolder.try_emplace(dir);
        if(fresh) {
            try {
                it->second = glob_path_as_string_list(dir, "*", 0, [&](const auto& p){ return p.stem().string();});
            } catch(...) {
                SDL_CreateDirectory(dir.string().c_str());
            }
        }
        return it->second;
    };

    for(const FileInfo& f : fileList) {
        if(f.selected) {
            // Source dir is per-entry via f.basePath, not the caller's
            // fromPath, so autosave entries (rooted at autosavePath)
            // and regular saves can be mixed in one selection.
            const std::filesystem::path entryBase =
                f.basePath.empty() ? fromPath : f.basePath;
            // Out of the trash, a canvas goes back to the project it came from
            // when that folder still exists.
            std::filesystem::path dest = toPath;
            if(trashMoveType == TrashMoveType::MOVE_OUT_OF_TRASH) {
                auto it = trashInfo.files.find(f.fileName);
                std::error_code ec;
                if(it != trashInfo.files.end() && !it->second.origin.empty() &&
                   std::filesystem::is_directory(Lobby::from_utf8(it->second.origin), ec))
                    dest = Lobby::from_utf8(it->second.origin);
            }
            auto& names = taken(dest);
            std::string newFileName = ensure_string_unique(names, f.fileName);
            names.emplace_back(newFileName);
            // The extension is kept on a move, so legacy .infpnt files
            // don't silently change format-by-association.
            std::filesystem::path filePath = entryBase / (f.fileName + f.fileExtension);
            std::filesystem::path newFilePath = dest / (newFileName + f.fileExtension);
            // The thumbnail sits beside the canvas inside Inkternity's own folders,
            // and in <config>/thumbs for a canvas anywhere else.
            const std::filesystem::path thumbnailPath = Lobby::thumb_path(main.conf.configPath, filePath);
            const std::filesystem::path newThumbnailPath = Lobby::thumb_path(main.conf.configPath, newFilePath);
            if(!SDL_RenamePath(filePath.string().c_str(), newFilePath.string().c_str())) {
                // Another drive: copy, then remove the original only if the copy landed.
                if(SDL_CopyFile(filePath.string().c_str(), newFilePath.string().c_str()))
                    SDL_RemovePath(filePath.string().c_str());
                else {
                    Logger::get().log("WORLDFATAL", "Could not move " + f.fileName);
                    continue;
                }
            }
            if(!SDL_RenamePath(thumbnailPath.string().c_str(), newThumbnailPath.string().c_str())) {
                if(SDL_CopyFile(thumbnailPath.string().c_str(), newThumbnailPath.string().c_str()))
                    SDL_RemovePath(thumbnailPath.string().c_str());
            }
            switch(trashMoveType) {
                case TrashMoveType::NONE:
                    break;
                case TrashMoveType::MOVE_TO_TRASH:
                    trashInfo.files[newFileName] = TrashInfo::TrashFile{
                        .trashTime = currentTime,
                        .origin = (f.isAutosave || entryBase == savePath) ? std::string() : Lobby::to_utf8(entryBase)
                    };
                    break;
                case TrashMoveType::MOVE_OUT_OF_TRASH:
                    trashInfo.files.erase(f.fileName);
                    break;
            }
        }
    }
}

void FileSelectScreen::duplicate_selected_files(const std::filesystem::path& inPath) {
    std::vector<std::string> toFolderListNames;
    try {
        toFolderListNames = glob_path_as_string_list(inPath, "*", 0, [&](const auto& p){ return p.stem().string();});
    } catch(...) {
        SDL_CreateDirectory(inPath.string().c_str());
    }

    for(const FileInfo& f : fileList) {
        if(f.selected) {
            // Duplicating an orphaned autosave makes no sense — it'd
            // produce a second orphan with no original to recover.
            if(f.isAutosave) continue;
            std::string newFileName = ensure_string_unique(toFolderListNames, f.fileName);
            toFolderListNames.emplace_back(newFileName);
            std::filesystem::path filePath = inPath / (f.fileName + f.fileExtension);
            std::filesystem::path newFilePath = inPath / (newFileName + f.fileExtension);
            SDL_CopyFile(filePath.string().c_str(), newFilePath.string().c_str());
            SDL_CopyFile(Lobby::thumb_path(main.conf.configPath, filePath).string().c_str(),
                         Lobby::thumb_path(main.conf.configPath, newFilePath).string().c_str());
        }
    }
}

// Edit mode's "Move": pick the project the selected canvases go to.
void FileSelectScreen::move_chooser() {
    auto& gui = main.g.gui;
    fileViewScrollArea = nullptr;
    gui.new_id("move chooser", [&] {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_FIXED(360), .height = CLAY_SIZING_FIT(0)},
                .childGap = gui.io.theme->childGap1,
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            }
        }) {
            text_label(gui, "Move " + std::to_string(numberOfSelectedEntries) + (numberOfSelectedEntries == 1 ? " canvas to:" : " canvases to:"));
            auto target = [&](size_t i, const std::string& name, const std::string& path) {
                if(path == projects.current) return;
                gui.new_id(i, [&] {
                    text_button(gui, "target", name, {
                        .wide = true,
                        .onClick = [this, path] {
                            const std::filesystem::path to = path.empty() ? savePath : Lobby::from_utf8(path);
                            move_selected_files(project_path(), to, TrashMoveType::NONE);
                            refresh_main_file_list();
                            editMode = false;
                            moveChooserOpen = false;
                            main.g.gui.set_to_layout();
                        }
                    });
                });
            };
            target(0, "Files", "");
            for(size_t i = 0; i < projects.projects.size(); i++)
                target(i + 1, projects.projects[i].name, projects.projects[i].path);
            if(projects.projects.empty())
                text_label_light(gui, "There are no other projects yet. Make one from the menu at the top left.");
            text_button(gui, "cancel move", "Cancel", {
                .wide = true,
                .onClick = [this] { moveChooserOpen = false; main.g.gui.set_to_layout(); }
            });
        }
    });
}

void FileSelectScreen::delete_selected_files_in_trash() {
    for(const FileInfo& f : fileList) {
        if(f.selected) {
            std::filesystem::path filePath = trashPath / (f.fileName + f.fileExtension);
            std::filesystem::path thumbnailPath = trashPath / (f.fileName + ".jpg");
            SDL_RemovePath(filePath.string().c_str());
            SDL_RemovePath(thumbnailPath.string().c_str());
            trashInfo.files.erase(f.fileName);
        }
    }
}

void FileSelectScreen::edit_action_bar() {
    auto& gui = main.g.gui;
    if(actionBarOpenAnim->get_val()) {
    gui.set_z_index(gui.get_z_index() + 3, [&] {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                .layoutDirection = CLAY_TOP_TO_BOTTOM
            },
            .floating = {
                .zIndex = gui.get_z_index(),
                .attachPoints = {
                    .element = CLAY_ATTACH_POINT_LEFT_TOP,
                    .parent = CLAY_ATTACH_POINT_LEFT_TOP,
                },
                .attachTo = CLAY_ATTACH_TO_PARENT,
            }
        }) {
            CLAY_AUTO_ID({
                .layout = { .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)}},
            }) {}
            gui.element<LayoutElement>("edit action bar bottom fill", [&](LayoutElement*, const Clay_ElementId& lId) {
                CLAY(lId, {}) {
                    window_fill_side_bar(gui, {
                        .dir = WindowFillSideBarConfig::Direction::BOTTOM,
                        .backgroundColor = gui.io.theme->backColor1
                    }, [&] {
                        gui.element<LayoutElement>("edit action bar", [&](LayoutElement*, const Clay_ElementId& lId) {
                            CLAY(lId, {
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIXED(50 * actionBarOpenAnim->get_val())},
                                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                                    .layoutDirection = CLAY_LEFT_TO_RIGHT,
                                }
                            }) {
                                if(actionBarOpenAnim->is_at_end()) {
                                    if(selectedMenu == SelectedMenu::FILES) {
                                        edit_action_bar_button("trash", "data/icons/trash.svg", "Trash", [&] {
                                            move_selected_files(project_path(), trashPath, TrashMoveType::MOVE_TO_TRASH);
                                            refresh_main_file_list();
                                            editMode = false;
                                        });
                                        edit_action_bar_button("duplicate", "data/icons/RemixIcon/file-copy-line.svg", "Duplicate", [&] {
                                            duplicate_selected_files(project_path());
                                            refresh_main_file_list();
                                            editMode = false;
                                        });
                                        edit_action_bar_button("move", "data/icons/folder.svg", "Move", [&] {
                                            moveChooserOpen = true;
                                            main.g.gui.set_to_layout();
                                        });
                                    }
                                    else if(selectedMenu == SelectedMenu::TRASH) {
                                        edit_action_bar_button("restore", "data/icons/RemixIcon/refresh-line.svg", "Restore", [&] {
                                            move_selected_files(trashPath, savePath, TrashMoveType::MOVE_OUT_OF_TRASH);
                                            update_file_list(fileList, trashPath, true);
                                            editMode = false;
                                        });
                                        edit_action_bar_button("delete", "data/icons/trash.svg", "Delete", [&] {
                                            delete_selected_files_in_trash();
                                            update_file_list(fileList, trashPath, true);
                                            editMode = false;
                                        });
                                    }
                                }
                            }
                        });
                    });
                }
            });
        }
    });
    }
}

void FileSelectScreen::edit_title_bar() {
    auto& gui = main.g.gui;
    gui.element<LayoutElement>("edit top toolbar", [&](LayoutElement*, const Clay_ElementId& lId) {
        CLAY(lId, {}) {
            window_fill_side_bar(gui, {
                .dir = WindowFillSideBarConfig::Direction::TOP,
                .backgroundColor = gui.io.theme->backColor0
            }, [&] {
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                        .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                        .childGap = gui.io.theme->childGap1,
                        .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER },
                        .layoutDirection = CLAY_LEFT_TO_RIGHT,
                    }
                }) {
                    svg_icon_button(gui, "close edit mode button", "data/icons/close.svg", {
                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                        .onClick = [&] {
                            editMode = false;
                        }
                    });
                    mutable_text_label(gui, "select files label", (numberOfSelectedEntries == 0) ? "Select files" : (std::to_string(numberOfSelectedEntries) + " selected"));
                }
            });
        }
    });
}

void FileSelectScreen::title_bar() {
    auto& gui = main.g.gui;
    gui.element<LayoutElement>("top toolbar", [&](LayoutElement*, const Clay_ElementId& lId) {
        CLAY(lId, {}) {
            window_fill_side_bar(gui, {
                .dir = WindowFillSideBarConfig::Direction::TOP,
                .backgroundColor = gui.io.theme->backColor0
            }, [&] {
                CLAY_AUTO_ID({
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                        .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                        .childGap = gui.io.theme->childGap1,
                        .childAlignment = {.x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER},
                        .layoutDirection = CLAY_LEFT_TO_RIGHT
                    }
                }) {
                    svg_icon_button(gui, "main settings button", "data/icons/menu.svg", {
                        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                        .onClick = [&] {
                            mainMenuOpenAnim->animation_trigger();
                        }
                    });
                    switch(selectedMenu) {
                        case SelectedMenu::FILES:
                            mutable_text_label(gui, "main screen header text", project_title());
                            break;
                        case SelectedMenu::RECENT:
                            mutable_text_label(gui, "main screen header text", "Recent");
                            break;
                        case SelectedMenu::TRASH:
                            mutable_text_label(gui, "main screen header text", "Trash");
                            break;
                        case SelectedMenu::SETTINGS:
                            mutable_text_label(gui, "main screen header text", "Settings");
                            break;
                    }
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                        }
                    }) {}

                    // "$$ publish your art" CTA — links to heavymeta.art portal
                    // where artists enroll in the cooperative + publish canvases
                    // for paid subscription distribution. Uses the hvym_logo PNG
                    // (ImageDisplay rather than SVGIcon) to match HEAVYMETA
                    // branding. Persistently visible across Files/Trash/Settings.
                    gui.new_id("hvym publish cta", [&] {
                        SelectableButton::Data publishData;
                        publishData.drawType = SelectableButton::DrawType::TRANSPARENT_BORDER;
                        publishData.onClick = [] { SDL_OpenURL("https://heavymeta.art"); };
                        publishData.innerContent = [&gui] (const SelectableButton::InnerContentCallbackParameters&) {
                            gui.element<LayoutElement>("publish cta inner", [&] (LayoutElement* l, const Clay_ElementId& lId) {
                                CLAY(lId, {
                                    .layout = {
                                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                                        .padding = { 8, 8, 0, 0 },
                                        .childGap = gui.io.theme->childGap1,
                                        .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}
                                    }
                                }) {
                                    if (l->get_bb().has_value()) {
                                        const float iconSize = l->get_bb().value().height() - 4.0f;
                                        CLAY_AUTO_ID({
                                            .layout = {.sizing = {.width = CLAY_SIZING_FIXED(iconSize), .height = CLAY_SIZING_FIXED(iconSize)}},
                                            .aspectRatio = {.aspectRatio = 1.0f}
                                        }) {
                                            gui.element<ImageDisplay>("hvym logo", ImageDisplay::Data{
                                                .imgPath = "data/icons/hvym_logo.png"
                                            });
                                        }
                                    }
                                    text_label(gui, "$$ publish your art");
                                }
                            });
                        };
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_FIT(0), .height = CLAY_SIZING_GROW(0)},
                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}
                            }
                        }) {
                            gui.element<SelectableButton>("button", publishData);
                        }
                    });

                    if(selectedMenu == SelectedMenu::FILES || selectedMenu == SelectedMenu::TRASH) {
                        SelectableButton* moreButton = svg_icon_button(gui, "more settings button", "data/icons/RemixIcon/more-2-fill.svg", {
                            .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
                            .onClick = [&] {
                                moreOptionsMenu = MoreOptionsMenu::MAIN;
                            }
                        });
                        if(moreButton->get_bb().has_value() && moreOptionsMenu != MoreOptionsMenu::CLOSED) {
                            gui.set_z_index(gui.get_z_index() + 10, [&] {
                                gui.element<PositionAdjustingPopupMenu>("more options popup", moreButton->get_bb().value().top_right(), [&] {
                                    CLAY_AUTO_ID({
                                        .layout = {
                                            .sizing = {.width = CLAY_SIZING_FIT(200), .height = CLAY_SIZING_FIT(0)},
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM
                                        },
                                        .backgroundColor = convert_vec4<Clay_Color>(gui.io.theme->backColor1),
                                        .cornerRadius = CLAY_CORNER_RADIUS(4)
                                    }) {
                                        if(moreOptionsMenu == MoreOptionsMenu::MAIN) {
                                            text_transparent_option_button("Edit", "Edit", [&] {
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                                start_edit_mode();
                                            });
                                            text_transparent_option_button("View", "View", [&] {
                                                moreOptionsMenu = MoreOptionsMenu::VIEW;
                                            });
                                        }
                                        else if(moreOptionsMenu == MoreOptionsMenu::VIEW) {
                                            text_transparent_option_button("Large Grid", "Large Grid", [&] {
                                                fileViewType = FileViewType::LARGE_GRID;
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                            });
                                            text_transparent_option_button("Medium Grid", "Medium Grid", [&] {
                                                fileViewType = FileViewType::MEDIUM_GRID;
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                            });
                                            text_transparent_option_button("Small Grid", "Small Grid", [&] {
                                                fileViewType = FileViewType::SMALL_GRID;
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                            });
                                            text_transparent_option_button("List", "List", [&] {
                                                fileViewType = FileViewType::LIST;
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                            });
                                        }
                                    }
                                }, LayoutElement::Callbacks{
                                    .onClick = [&](LayoutElement* l, const InputManager::MouseButtonCallbackArgs& m) {
                                        if(!l->mouseHovering && !m.down) {
                                            gui.set_post_callback_func_high_priority([&] { // Cancel actions on other buttons
                                                moreOptionsMenu = MoreOptionsMenu::CLOSED;
                                                main.g.gui.set_to_layout();
                                            });
                                        }
                                    }
                                });
                            });
                        }
                    }
                }
            });
        }
    });
}

void FileSelectScreen::text_transparent_option_button(const char* id, const char* text, const std::function<void()>& onClick) {
    auto& gui = main.g.gui;
    text_button(gui, id, text, {
        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
        .wide = true,
        .centered = false,
        .onClick = onClick
    });
}

void FileSelectScreen::icon_text_transparent_option_selected_button(const char* id, const std::string& svgPath, const char* text, bool isSelected, const std::function<void()>& onClick) {
    auto& gui = main.g.gui;
    text_button_with_icon(gui, id, svgPath, text, {
        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
        .isSelected = isSelected,
        .wide = true,
        .centered = false,
        .onClick = onClick
    });
}

void FileSelectScreen::main_menu() {
    if(!mainMenuOpenAnim->is_at_start()) {
        auto& gui = main.g.gui;
        gui.element<LayoutElement>("main menu popup layout element", [&](LayoutElement*, const Clay_ElementId& lId) {
            CLAY(lId, {}) {
                window_fill_side_bar(gui, {
                    .dir = WindowFillSideBarConfig::Direction::LEFT,
                    .backgroundColor = gui.io.theme->backColor0
                }, [&] {
                    gui.element<LayoutElement>("inner main menu element", [&] (LayoutElement*, const Clay_ElementId& lId) {
                        CLAY(lId, {
                            .layout = {
                                .sizing = {.width = CLAY_SIZING_FIXED(300.0f * mainMenuOpenAnim->get_val()), .height = CLAY_SIZING_GROW(0)},
                                .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                                .layoutDirection = CLAY_TOP_TO_BOTTOM,
                            },
                        }) {
                            if(mainMenuOpenAnim->is_at_end()) {
                                icon_text_transparent_option_selected_button("Files", "data/icons/folder.svg", "Files", selectedMenu == SelectedMenu::FILES && projects.current.empty(), [&] {
                                    open_project("");
                                    mainMenuOpenAnim->animation_trigger_reverse();
                                });
                                // Projects: each is a folder of canvases.
                                for(size_t pi = 0; pi < projects.projects.size(); pi++) {
                                    gui.new_id(pi, [&] {
                                        const std::string path = projects.projects[pi].path;
                                        icon_text_transparent_option_selected_button("project", "data/icons/folderbold.svg", projects.projects[pi].name.c_str(),
                                            selectedMenu == SelectedMenu::FILES && projects.current == path, [this, path] {
                                                std::error_code ec;
                                                if(!std::filesystem::is_directory(Lobby::from_utf8(path), ec)) {
                                                    Logger::get().log("WORLDFATAL", "That project's folder is not there any more.");
                                                    return;
                                                }
                                                open_project(path);
                                                mainMenuOpenAnim->animation_trigger_reverse();
                                            });
                                    });
                                }
                                icon_text_transparent_option_selected_button("Recent", "data/icons/RemixIcon/refresh-line.svg", "Recent", selectedMenu == SelectedMenu::RECENT, [&] {
                                    selectedMenu = SelectedMenu::RECENT;
                                    editMode = false;
                                    refresh_recent_list();
                                    mainMenuOpenAnim->animation_trigger_reverse();
                                    if(fileViewScrollArea) fileViewScrollArea->reset_scroll();
                                });
                                input_text_field(gui, "new project name", "New project", &newProjectName);
                                text_button(gui, "create project", "Create project", {
                                    .wide = true,
                                    .onClick = [this] {
                                        std::string name = newProjectName;
                                        // A folder name: drop what a file system will not take.
                                        std::erase_if(name, [](char ch) { return std::string_view("\\/:*?\"<>|").find(ch) != std::string_view::npos || static_cast<unsigned char>(ch) < 32; });
                                        while(!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
                                        while(!name.empty() && name.front() == ' ') name.erase(name.begin());
                                        if(name.empty()) { Logger::get().log("WORLDFATAL", "Give the project a name first."); return; }
                                        add_project(savePath / Lobby::from_utf8(name), false);
                                        newProjectName.clear();
                                        mainMenuOpenAnim->animation_trigger_reverse();
                                        main.g.gui.set_to_layout();
                                    }
                                });
#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
                                text_button(gui, "add folder", "Add a folder as a project…", {
                                    .wide = true,
                                    .onClick = [this] {
                                        SDL_ShowOpenFolderDialog([](void*, const char* const* list, int) {
                                            if(!list || !*list) return;
                                            std::scoped_lock l{g_pendingFolderMutex};
                                            g_pendingFolder = std::string(list[0]);
                                        }, nullptr, main.window.sdlWindow, nullptr, false);
                                    }
                                });
#endif
                                if(!projects.current.empty()) {
                                    // Only the entry goes; the folder and its canvases stay on disk.
                                    text_button(gui, "remove project", "Remove this project from the list", {
                                        .wide = true,
                                        .onClick = [this] {
                                            const std::string cur = projects.current;
                                            std::erase_if(projects.projects, [&](const Lobby::Project& p) { return p.path == cur; });
                                            open_project("");
                                            main.g.gui.set_to_layout();
                                        }
                                    });
                                }
                                icon_text_transparent_option_selected_button("Trash", "data/icons/trash.svg", "Trash", selectedMenu == SelectedMenu::TRASH, [&] {
                                    selectedMenu = SelectedMenu::TRASH;
                                    update_file_list(fileList, trashPath, true);
                                    mainMenuOpenAnim->animation_trigger_reverse();
                                    if(fileViewScrollArea) fileViewScrollArea->reset_scroll();
                                });
                                icon_text_transparent_option_selected_button("Settings", "data/icons/RemixIcon/settings-3-line.svg", "Settings", selectedMenu == SelectedMenu::SETTINGS, [&] {
                                    selectedMenu = SelectedMenu::SETTINGS;
                                    mainMenuOpenAnim->animation_trigger_reverse();
                                    if(fileViewScrollArea) fileViewScrollArea->reset_scroll();
                                });
                            }
                        }
                    });
                });
            }
        });
    }
}

void FileSelectScreen::file_view() {
    if(selectedMenu == SelectedMenu::SETTINGS) {
        fileViewScrollArea = nullptr;
        return;
    }

    auto& gui = main.g.gui;
    std::filesystem::path folderPath = (selectedMenu == SelectedMenu::TRASH) ? trashPath : project_path();

    auto fileButton = [&] (size_t i, bool isList, const Vector2f& iconSize) {
        // Per-entry basePath wins so autosave entries (rooted at
        // autosavePath) open from their own dir without polluting the
        // selectedMenu-keyed folderPath.
        const std::filesystem::path entryDir = fileList[i].basePath.empty()
            ? folderPath
            : fileList[i].basePath;
        std::filesystem::path filePath = entryDir / (fileList[i].fileName + fileList[i].fileExtension);
        const bool isAutosaveEntry = fileList[i].isAutosave;
        const bool isPublished = !isAutosaveEntry && PublishedCanvases::is_published(filePath);
        const bool isHostedByUs = isPublished && PublishedCanvases::is_locked_by_us(filePath);
        const bool isHostedByOther = isPublished && !isHostedByUs && PublishedCanvases::is_locked_by_anyone(filePath);
        gui.element<SelectableButton>("file button", SelectableButton::Data{
            .isSelected = editMode && fileList[i].selected,
            .onClick = [&, filePath, i, isAutosaveEntry] {
                // Edit mode selection. Autosave entries used to be
                // gated out here (the assumption was "operations
                // assume savePath"), but artists hit the bug of having
                // no way to clear orphaned autosaves — they have to
                // be selectable so Trash can route them to the trash
                // bin like regular saves. move_selected_files uses
                // each entry's basePath so the source path is right
                // for both kinds. Duplicate still skips autosave
                // entries (duplicating an orphan makes no sense).
                if(editMode)
                    fileList[i].selected = !fileList[i].selected;
                else if(!editMode) {
                    CustomEvents::emit_event<CustomEvents::OpenInfiniPaintFileEvent>({
                        .isClient = false,
                        .saveThumbnail = true,
                        .filePathSource = filePath
                    });
                }
            },
            .innerContent = [&](const SelectableButton::InnerContentCallbackParameters& c){
                if(isList) {
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = { .width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                            .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                            .childGap = 6,
                            .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER },
                            .layoutDirection = CLAY_LEFT_TO_RIGHT
                        }
                    }) {
                        CLAY_AUTO_ID({
                            .layout = { .sizing = {.width = CLAY_SIZING_FIXED(iconSize.x()), .height = CLAY_SIZING_FIXED(iconSize.y()) }},
                        }) {
                            gui.element<ImageDisplay>("ico", ImageDisplay::Data{
                                .imgPath = Lobby::thumb_path(main.conf.configPath, filePath),
                                .radius = 20
                            });
                        }
                        CLAY_AUTO_ID({
                            .layout = {
                                .sizing = { .width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                .childGap = 6,
                                .childAlignment = { .x = CLAY_ALIGN_X_LEFT, .y = CLAY_ALIGN_Y_CENTER },
                                .layoutDirection = CLAY_TOP_TO_BOTTOM
                            }
                        }) {
                            text_label(gui, isAutosaveEntry ? "Recovered unsaved work" : fileList[i].fileName);
                            text_label_light(gui, fileList[i].lastModifyDate);
                            if (isAutosaveEntry)      text_label(gui, "* Open to recover");
                            else if (isHostedByUs)         text_label(gui, "* Hosting (this instance)");
                            else if (isHostedByOther) text_label(gui, "* Hosting (another instance)");
                            else if (isPublished)     text_label(gui, "* Published (idle)");
                        }
                    }
                }
                else {
                    CLAY_AUTO_ID({
                        .layout = {
                            .sizing = { .width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                            .padding = CLAY_PADDING_ALL(gui.io.theme->padding1),
                            .childGap = 6,
                            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                            .layoutDirection = CLAY_TOP_TO_BOTTOM
                        }
                    }) {
                        CLAY_AUTO_ID({
                            .layout = { .sizing = {.width = CLAY_SIZING_FIXED(iconSize.x()), .height = CLAY_SIZING_FIXED(iconSize.y()) }},
                        }) {
                            gui.element<ImageDisplay>("ico", ImageDisplay::Data{
                                .imgPath = Lobby::thumb_path(main.conf.configPath, filePath),
                                .radius = 20
                            });
                        }
                        gui.element<LayoutElement>("file name layout elem", [&](LayoutElement* l, const Clay_ElementId& lId) {
                            CLAY(lId, {
                                .layout = {
                                    .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_FIT(0)},
                                    .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_TOP },
                                },
                            }) {
                                if(l->get_bb()) {
                                    RichText::TextData fileNameText;
                                    fileNameText.paragraphs.emplace_back(isAutosaveEntry ? "Recovered" : fileList[i].fileName);
                                    gui.element<TextParagraph>("file name", TextParagraph::Data{
                                        .text = fileNameText,
                                        .maxGrowX = l->get_bb().value().width(),
                                        .maxGrowY = 0.0f
                                    });
                                }
                            }
                        });
                        text_label_light(gui, fileList[i].lastModifyDate);
                        if (isAutosaveEntry)   text_label(gui, "* Unsaved");
                        else if (isPublished)  text_label(gui, "* Published");
                    }
                }
            }
        });
    };

    if(fileViewType == FileViewType::LIST) {
        fileViewScrollArea = gui.element<ManyElementScrollArea>("File selector list", ManyElementScrollArea::Options{
            .entryHeight = 150.0f,
            .entryCount = fileList.size(),
            .clipHorizontal = true,
            .xElementSize = CLAY_SIZING_GROW(0),
            .elementContent = [&](size_t i) {
                fileButton(i, true, Vector2f{100.0f, 100.0f});
            }
        })->scrollArea;
    }
    else {
        Vector2f entrySize{0.0f, 0.0f};
        Vector2f iconSize{0.0f, 0.0f};
        switch(fileViewType) {
            case FileViewType::LARGE_GRID:
                entrySize = {170.0f, 210.0f};
                iconSize = {130.0f, 130.0f};
                break;
            case FileViewType::MEDIUM_GRID:
                entrySize = {140.0f, 180.0f};
                iconSize = {100.0f, 100.0f};
                break;
            case FileViewType::SMALL_GRID:
                entrySize = {110.0f, 150.0f};
                iconSize = {70.0f, 70.0f};
                break;
            default:
                break;
        }
        fileViewScrollArea = gui.element<GridScrollArea>("File selector grid", GridScrollArea::Options{
            .entryWidth = entrySize.x(),
            .childAlignmentX = CLAY_ALIGN_X_LEFT,
            .entryHeight = entrySize.y(),
            .entryCount = fileList.size(),
            .entryWidthIsMinimum = true,
            .elementContent = [&](size_t i) {
                fileButton(i, false, iconSize);
            }
        })->scrollArea;
    }
}

void FileSelectScreen::menu_black_box() {
    auto& gui = main.g.gui;
    if(!mainMenuOpenAnim->is_at_start()) {
        gui.set_z_index(gui.get_z_index() + 1, [&] {
            gui.element<LayoutElement>("file list disable fill", [&] (LayoutElement* l, const Clay_ElementId& lId) {
                CLAY(lId, {
                    .layout = {
                        .sizing = {.width = CLAY_SIZING_GROW(0), .height = CLAY_SIZING_GROW(0)},
                    },
                    .backgroundColor = {0.0f, 0.0f, 0.0f, 0.6f * mainMenuOpenAnim->get_val()},
                    .floating = {
                        .zIndex = gui.get_z_index(),
                        .attachPoints = {
                            .element = CLAY_ATTACH_POINT_LEFT_TOP,
                            .parent = CLAY_ATTACH_POINT_LEFT_TOP
                        },
                        .attachTo = CLAY_ATTACH_TO_PARENT
                    }
                }) {
                }
            }, LayoutElement::Callbacks{
                .onClick = [&] (LayoutElement* l, const InputManager::MouseButtonCallbackArgs& m) {
                    if(m.down && m.button == InputManager::MouseButton::LEFT && l->mouseHovering) {
                        mainMenuOpenAnim->animation_trigger_reverse();
                        gui.set_to_layout();
                    }
                }
            });
        });
    }
}

void FileSelectScreen::start_edit_mode() {
    for(auto& f : fileList)
        f.selected = false;
    moveChooserOpen = false;
    editMode = true;
}

void FileSelectScreen::input_open_infinipaint_file_callback(const CustomEvents::OpenInfiniPaintFileEvent& openFile) {
    // Large canvases take a few seconds to decompress + deserialize (a
    // synchronous, main-thread load). Route disk-path opens through a one-frame
    // "Loading…" interstitial so the window isn't a frozen file browser during
    // the load. A buffer-backed open carries a string_view we must consume this
    // frame, so it can't be deferred — fall through to the immediate path.
    // A canvas from outside the projects is remembered under "Recent".
    if(openFile.filePathSource.has_value() && !openFile.isClient) {
        const std::filesystem::path dir = openFile.filePathSource->parent_path();
        bool known = Lobby::is_inside(dir, main.conf.configPath);
        for(const auto& p : projects.projects)
            known = known || Lobby::is_inside(dir, Lobby::from_utf8(p.path));
        if(!known) {
            projects.note_recent(*openFile.filePathSource);
            projects.save(main.conf.configPath);
        }
    }
    if(openFile.filePathSource.has_value() && openFile.fileDataBuffer.empty()) {
        main.set_screen([this, openFile] (std::unique_ptr<Screen>) { return std::make_unique<LoadingScreen>(main, openFile); });
        return;
    }
    main.create_new_tab(openFile);
    // Phone UI is reserved for touch-first builds (Android, web). On
    // desktop OSes the Phone screen's condensed top/bottom toolbars hide
    // features that only the full Toolbar surfaces, and a Windows/macOS/
    // Linux user landing on the Phone UI by default loses access to
    // those. Gate the selection on platform: Android always gets phone,
    // Emscripten (web) stays phone-first since it commonly runs on
    // touch devices, everything else gets the desktop screen.
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    main.set_screen([&] (std::unique_ptr<Screen>) { return std::make_unique<PhoneDrawingProgramScreen>(main); });
#else
    main.set_screen([&] (std::unique_ptr<Screen>) { return std::make_unique<DesktopDrawingProgramScreen>(main); });
#endif
}

void FileSelectScreen::input_global_back_button_callback() {
    if(!mainMenuOpenAnim->is_at_start())
        mainMenuOpenAnim->animation_trigger_reverse();
    else if(editMode)
        editMode = false;
    else
        main.setToQuit = true;
    main.g.gui.set_to_layout();
}

void FileSelectScreen::draw(SkCanvas* canvas) {
    canvas->clear(main.g.gui.io.theme->backColor0);
}

void FileSelectScreen::save_files() {
    nlohmann::json j;
    nlohmann::to_json(j, trashInfo);
    std::string saveJson = nlohmann::to_string(j);
    SDL_SaveFile(trashInfoPath.string().c_str(), saveJson.c_str(), saveJson.size());
}

void FileSelectScreen::input_app_about_to_go_to_background_callback() {
    save_files();
}

FileSelectScreen::~FileSelectScreen() {
#ifndef __ANDROID__
    save_files();
#endif
}
