#pragma once
#include <mutex>
#include "BrushCustomizationDrawer.hpp"
#include "SavedPresetsDrawer.hpp"
#include "HostMode.hpp"
#include "C2PA/WalletPanel.hpp"
#include <include/core/SkImage.h>
#include <include/core/SkRefCnt.h>
#include "GUIStuff/Elements/ScrollArea.hpp"
#include "DrawData.hpp"
#include "TimePoint.hpp"
#include "Helpers/FileDownloader.hpp"
#include <filesystem>
#include <chrono>
#include <optional>
#include <modules/skparagraph/include/Paragraph.h>
#include <nlohmann/json.hpp>
#include <Helpers/Serializers.hpp>
#include <SDL3/SDL_dialog.h>
#include <Helpers/VersionNumber.hpp>

class MainProgram;

class Toolbar {
    public:
        struct ChatMessage {
            static constexpr float DISPLAY_TIME = 8.0f;
            static constexpr float FADE_START_TIME = 7.0f;
            std::string name;
            std::string message;
            enum Type {
                NORMAL = 0,
                JOIN 
            } type;
            TimePoint time;
        };

        struct ExtensionFilter {
            std::string name;
            std::string extensions;
        };

        std::string chatMessageInput;

        Toolbar(MainProgram& initMain);
        void update();
        void layout_run();
        struct ColorSelectorData {
            std::function<void()> onChange;
            std::function<void()> onSelect;
            std::function<void()> onDeselect;
        };
        struct ColorSelectorButtonData {
            std::function<void()> onSelectorButtonClick;
            std::function<void()> onChange;
            std::function<void()> onSelect;
            std::function<void()> onDeselect;
        };
        void color_selector_left(GUIStuff::Element* button, Vector4f* color, const ColorSelectorData& colorSelectorData = {});
        void color_selector_right(GUIStuff::Element* button, Vector4f* color, const ColorSelectorData& colorSelectorData = {});
        void color_button_left(const char* id, Vector4f* color, const ColorSelectorButtonData& colorSelectorData = {});
        void color_button_right(const char* id, Vector4f* color, const ColorSelectorButtonData& colorSelectorData = {});

        void paint_popup(Vector2f popupPos);

        typedef std::function<void(const std::filesystem::path&, const ExtensionFilter& extensionSelected)> OpenFileSelectorCallback;
        void open_file_selector(const std::string& filePickerName, const std::vector<ExtensionFilter>& extensionFilters, OpenFileSelectorCallback postSelectionFunc, const std::string& fileName = "", bool isSaving = false);
        void save_func();
        void save_as_func();

        void open_chatbox();
        void close_chatbox();

        GUIStuff::Element* colorLeftButton; 
        Vector4f* colorLeft = nullptr;
        ColorSelectorData colorLeftData;

        GUIStuff::Element* colorRightButton; 
        Vector4f* colorRight = nullptr;
        ColorSelectorData colorRightData;

        bool drawGui = true;

        bool app_close_requested();

        // Accessor for nested-view components (e.g. BrushCustomizationDrawer)
        // that need to walk back to MainProgram. Returning the reference
        // keeps callers from having to re-plumb MainProgram everywhere.
        MainProgram& main_program() { return main; }

        // PHASE3 A1.M6 -- the drawer closes itself while capture-from-
        // canvas runs (so the user can drag a square on the canvas), then
        // re-opens itself when the capture callback fires. Setter flips
        // the bool + invalidates layout in one call. Body in .cpp so
        // this header doesn't need a full MainProgram include.
        void set_brush_customization_menu_open(bool open);
    private:
        static void sdl_open_file_dialog_callback(void* userData, const char * const * fileList, int filter);

        void text_button_wide(const char* id, const char* str, const std::function<void()>& onClick);
        void reload_theme_list();
        void player_list();
        void chat_box();
        void global_log();
        void top_toolbar();
        // Live canvas-memory readout in the top bar: uncompressed layer RAM vs
        // system RAM, colored as it approaches the ceiling, so the artist can
        // reduce layer resolution before hitting it. Recompute is throttled
        // (walks every component) and the result cached in the members below.
        void update_memory_readout();
        std::string memoryReadout_;
        int memorySeverity_ = 0; // 0 normal, 1 warning, 2 danger (fraction of system RAM)
        std::optional<std::chrono::steady_clock::time_point> lastMemoryCalcTime_;
        void grid_menu(GUIStuff::Element* gridMenuButton);
        void add_grid();
        void stop_displaying_grid_menu();
        void stop_displaying_bookmark_menu();
        void stop_displaying_layer_menu();
        void stop_displaying_brush_customization_menu();
        void stop_displaying_saved_presets_menu();
        void stop_displaying_fx_library_menu();
        void bookmark_menu(GUIStuff::Element* bookmarkMenuButton);
        void layer_menu(GUIStuff::Element* layerMenuButton);
        void brush_customization_menu(GUIStuff::Element* triggerButton);
        void saved_presets_menu(GUIStuff::Element* triggerButton);
        void fx_library_menu(GUIStuff::Element* triggerButton);   // PHASE5.1 M1
        void fx_import_confirm_gui();   // replacing a particle library: confirm first
        void flatten_confirm_gui();     // a flatten that would take a lot of memory: confirm first
        // PHASE3 §4 B.M2 -- avatar tile (clickable image) lives in the
        // top toolbar; popover is its on-click submenu with capture /
        // clear controls. tile() returns the trigger Element so the
        // popover can attach to it.
        GUIStuff::Element* avatar_tile();
        void avatar_popover(GUIStuff::Element* triggerTile);

        // AI inference top-bar toggle (Phase 4 billing). on_ai_inference_toggle
        // handles off->on (with the "confirm first" consent popover) and on->off.
        // enable_ai_inference wires the wallet PayContext into WarmLease then
        // holds both leases. ai_consent_popover is the one-time consent card.
        void on_ai_inference_toggle();
        void enable_ai_inference(const std::string& endpoint, const std::string& apiKey);
        void ai_consent_popover(GUIStuff::Element* triggerTile);
        // Runs every layout pass beside the toggle: pumps the wallet, finishes
        // a pending payment-tool install, reacts to "out of funds", and draws
        // the Fund popup.
        void ai_frame_update();
        // Prepaid value (docs/design/AI_BILLING_PACKS.md): the default way to
        // pay for AI tools, used when Advanced is off. No wallet wording.
        void enable_ai_value(const std::string& endpoint, const std::string& apiKey);
        void open_add_value_popup();
        void add_value_popup();
        // Pulls the master avatar PNG off disk into avatarImage_. Called
        // lazily on first render and after every save (B.M3 capture
        // callback). No-op when no avatar file exists.
        void refresh_avatar_from_disk();
        // PHASE3 §4 B.M3 -- avatar capture entry point. Closes the
        // popover, switches the active tool to SquareCanvasCaptureTool
        // at 256x256, callback writes via AvatarStore and re-refreshes
        // the in-memory image.
        void start_avatar_capture();
        void drawing_program_gui();
        void options_menu();
        void file_picker_gui_refresh_entries();
        void file_picker_gui_done();
        void file_picker_gui();
        void performance_metrics();
        void color_picker_window(const char* id, Vector4f** color, GUIStuff::Element* b, const ColorSelectorData& colorSelectorData);
        void color_palette(const char* id, Vector4f* color, const std::function<void()>& onChange);
        void open_world_file(bool isClient, const std::string& netSource, const std::string& serverLocalID);
        void load_default_theme();
        void about_menu_inner_gui();
        void web_version_welcome();
        void still_connecting_center_message();
        void no_layers_being_edited_message();
        void close_popup_gui();
        void add_world_to_close_popup_data(const std::shared_ptr<World>& w);
        void general_settings_inner_gui();
        void center_obstructing_window_gui(const char* id, Clay_SizingAxis x, Clay_SizingAxis y, const std::function<void()>& innerContent);

        struct ClosePopupData {
            struct CloseWorldData {
                std::weak_ptr<World> w;
                bool setToSave = true;
            };
            std::vector<CloseWorldData> worldsToClose; // Using a vector to ensure that the worlds are in proper order
            bool closeAppWhenDone = false;
        } closePopupData;

        #ifndef __EMSCRIPTEN__
        void update_notification_gui();
        void update_notification_check();
        struct UpdateCheckerData {
            bool showGui = false;
            bool updateCheckDone = false;
            std::string newVersionStr;
            std::shared_ptr<FileDownloader::DownloadData> versionFile;
        } updateCheckerData;
        #endif

        int selectedLicense = -1;

        std::string downloadNameSet;

        struct PaletteData {
            size_t selectedPalette = 0;
            bool addingPalette = false;
            std::string newPaletteStr;
        } paletteData;

        struct ThemeData {
            std::vector<std::string> themeDirList;
            std::optional<size_t> selectedThemeIndex;
            bool openedSaveAsMenu = false;
        } themeData;

        bool showPerformance = false;

        bool menuPopUpOpen = false;
        // Which flyout submenu of the main (hamburger) menu is open, if any.
        // Only one is open at a time; reset to NONE whenever the main menu
        // closes. See the "main menu popup" block in Toolbar.cpp.
        enum class FileMenuSubmenu { NONE, IMPORT, EXPORT, EDIT, AI, NETWORK };
        FileMenuSubmenu openFileSubmenu = FileMenuSubmenu::NONE;
        // Element of the currently-open flyout submenu (if any). Reassigned
        // every layout pass (nullptr when no group is open) and read by the
        // main menu's outside-click handler, which fires on a LATER input
        // pass. It MUST be a member, not a build-time stack local: the stored
        // onClick outlives the layout stack frame, so a by-reference capture
        // of a local would dangle and crash on the next click. See Toolbar.cpp.
        GUIStuff::Element* openFileSubmenuElem = nullptr;
        bool optionsMenuOpen = false;
        bool playerMenuOpen = false;

        float finalCalculatedGuiScale = 1.0f;

        bool chatboxOpen = false;

        enum OptionsMenuType {
            HOST_MENU,
            CONNECT_MENU,
            GENERAL_SETTINGS_MENU,
            LOBBY_INFO_MENU,
            CANVAS_SETTINGS_MENU,
            SET_DOWNLOAD_NAME,
            ABOUT_MENU
        } optionsMenuType;
        enum GeneralSettingsOptions {
            GSETTINGS_GENERAL = 0,
            GSETTINGS_TABLET,
            GSETTINGS_THEME,
            GSETTINGS_KEYBINDS,
            GSETTINGS_DEBUG
        } generalSettingsOptions = GSETTINGS_GENERAL;

        bool bookmarkMenuPopupOpen = false;
        bool layerMenuPopupOpen = false;
        // PHASE3.md §3 A1.M4 -- toolbar toggle state for the brush
        // customization popup. Button + popup only render when the
        // active tool is MyPaintBrushTool (the drawer is meaningless
        // for any other tool).
        bool brushCustomizationMenuPopupOpen = false;
        BrushCustomizationDrawer brushCustomizationDrawer{*this};
        // PHASE3.md §3 A2.M2 -- toolbar toggle state for the saved-
        // presets browser popup. Same MyPaintBrush gating as the
        // customization drawer.
        bool savedPresetsMenuPopupOpen = false;
        SavedPresetsDrawer savedPresetsDrawer{*this};
        // PHASE5.1 M1 -- FX Library panel toggle (imported .eff effect picker).
        bool fxLibraryMenuPopupOpen = false;

        // PHASE3 §4 B.M2 -- in-memory copy of the master avatar PNG.
        // Loaded from disk on first render (avatarLoaded_=false until
        // then) and refreshed after every B.M3 capture so the tile
        // updates without an app relaunch. nullptr when the artist has
        // never captured an avatar.
        sk_sp<SkImage> avatarImage;
        bool avatarLoaded = false;
        bool avatarPopoverOpen = false;

        // AI billing consent (Phase 4). "Confirm first, then auto": the first
        // enable of a session opens a one-time consent card; once accepted,
        // windows auto-buy silently for the rest of the session.
        bool aiConsentPopoverOpen = false;
        bool aiPaymentConsented = false;
        // The wallet as the AI flow sees it: balance on the consent card and
        // the Fund popup. Separate instance from the settings screen's panel.
        C2PA::WalletPanel aiWallet;
        std::chrono::steady_clock::time_point aiBalanceCheckedAt{};
        // Enabling AI is waiting on the one-time stellar CLI download.
        bool aiAwaitingCli = false;
        std::chrono::steady_clock::time_point aiTickAt{};   // see Toolbar::update
        bool aiValueConsented = false;       // first-use confirmation for spending value
        bool aiEnableAfterValue = false;     // switch AI on once a payment lands
        bool aiLowValueWarned = false;
        bool addValueOpen = false;
        int  addValuePick = -1;              // index into the order's amounts
        sk_sp<SkImage> addValueQr;
        std::string addValueQrFor;           // the pay_uri the QR was drawn from
        std::string addValueDone;            // "Added..." line after a payment
        std::chrono::steady_clock::time_point addValuePolledAt{}, packsBalanceAt{};
        std::string aiPendingEndpoint, aiPendingKey;

        // File > Events… (docs/design/EVENTS.md 8).
        bool eventsPanelOpen = false;
        // File > Export > Export for Web (docs/design/WEB_EXPORT.md 3.9).
        struct WebExportGui {
            bool open = false;
            std::string title;
            std::string siteName;
            bool landscape = false;
            // "" = the profile picture when there is one, else the Inkternity icon.
            std::string iconFile;
            // Opt-in listing at feed.heavymeta.art (docs/design/FEED-AGENT-BRIEF.md).
            bool feed = false;
            std::string feedDescription;
            bool feedMature = false;
            uint64_t seenRevision = 0;
        } webExportGui;
        void open_web_export_gui();
        void web_export_gui();
        void start_web_export(int kind, const std::filesystem::path& destination);

        struct GridMenu {
            bool popupOpen = false;
            std::string newName;
            uint32_t selectedGrid = std::numeric_limits<uint32_t>::max();
        } gridMenu;

        struct FilePicker {
            bool isOpen = false;
            std::string filePickerWindowName;
            std::vector<ExtensionFilter> extensionFiltersComplete;
            std::vector<std::string> extensionFilters;
            std::vector<std::filesystem::path> entries;
            std::filesystem::path currentSelectedPath;
            std::string fileName = "";
            bool isSaving = false;
            size_t extensionSelected;
            GUIStuff::ScrollArea* entriesScrollArea = nullptr;
            OpenFileSelectorCallback postSelectionFunc;
        } filePicker;

        struct NativeFilePicker {
            std::atomic<bool> isOpen = false;
            std::vector<ExtensionFilter> extensionFiltersComplete;
            std::vector<SDL_DialogFileFilter> sdlFileFilters;
            OpenFileSelectorCallback postSelectionFunc;
            // The system dialog answers on a thread of its own. The answer waits
            // here and update() acts on it, on the main thread, where the canvas
            // and the graphics context may be touched.
            std::mutex pendingMutex;
            std::optional<std::pair<std::string, int>> pending;   // chosen path, filter index
        };
        static NativeFilePicker nativeFilePicker;
        void run_pending_file_pick();

        RichText::TextData build_paragraph_from_chat_message(const ChatMessage& message, float alpha);

        void load_icons_at(const std::filesystem::path& pathToLoad);

        std::string serverToConnectTo;
        std::string serverLocalID;
        // Selected hosting mode for the HOST_MENU dialog. Defaulted when
        // the menu opens (SUBSCRIPTION if the canvas has portal metadata,
        // COLLAB otherwise) and passed into World::start_hosting on Host.
        HostMode hostMenuMode = HostMode::COLLAB;

        MainProgram& main;
};
