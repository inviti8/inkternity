#pragma once
#include "Screen.hpp"
#include "nlohmann/json.hpp"
#include "../GUIStuff/GUIFloatAnimation.hpp"
#include "../GUIStuff/Elements/ScrollArea.hpp"
#include "../C2PA/RegistrationFlow.hpp"
#include "../C2PA/WalletPanel.hpp"
#include "../Lobby/Projects.hpp"

class FileSelectScreen : public Screen {
    public:
        FileSelectScreen(MainProgram& m);
        virtual void gui_layout_run() override;
        virtual void update() override;
        virtual void draw(SkCanvas* canvas) override;
        virtual void input_open_infinipaint_file_callback(const CustomEvents::OpenInfiniPaintFileEvent& openFile) override;
        virtual void input_global_back_button_callback() override;
        virtual void input_app_about_to_go_to_background_callback() override;

        struct TrashInfo {
            struct TrashFile {
                SDL_Time trashTime;
                std::string origin;   // the folder it was trashed from (utf-8); "" = the default project
                NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(TrashFile, trashTime, origin)
            };
            std::unordered_map<std::string, TrashFile> files;
            NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(TrashInfo, files)
        };
        ~FileSelectScreen();

    private:
        std::filesystem::path savePath;
        std::filesystem::path trashPath;
        std::filesystem::path trashInfoPath;
        // Hidden subdir of savePath where Worlds drop periodic in-progress
        // autosaves (World::autosave_tick). Entries that survive a clean
        // save get deleted by World::delete_autosave_file; what remains is
        // work the artist hasn't yet committed to a real file. Rendered
        // inline at the top of the main file list with a "Recovered" badge.
        std::filesystem::path autosavePath;

        void save_files();

        struct FileInfo {
            std::string fileName;
            // Extension stored as found on disk (e.g. ".inkternity" or
            // legacy ".infpnt"); operations that touch the file must
            // append this rather than the canonical DOT_FILE_EXTENSION.
            std::string fileExtension;
            SDL_Time lastModifyTime;
            std::string lastModifyDate;
            bool selected = false;
            // Directory the entry lives in. Set per-entry so autosave
            // entries (under savePath/.autosave) and regular saves
            // (under savePath) can coexist in one list without the
            // open path being inferred from selectedMenu alone.
            std::filesystem::path basePath;
            // True for entries scanned out of autosavePath. Disables
            // edit-mode select / trash / duplicate (those operations
            // would silently fail since they assume savePath), and
            // triggers the "Recovered" badge in the file tile.
            bool isAutosave = false;
        };

        void update_file_list(std::vector<FileInfo>& fL, const std::filesystem::path& savePath, bool trashUpdate);
        // Repopulate fileList for the FILES tab — regular saves plus
        // any leftover autosave-recovery entries prepended. Replaces
        // bare update_file_list(fileList, savePath, false) calls so the
        // autosave breadcrumbs don't vanish on tab switch or edit-mode
        // refresh.
        void refresh_main_file_list();

        // Projects (src/Lobby/Projects.hpp): the folder the FILES tab shows.
        Lobby::Projects projects;
        std::filesystem::path project_path() const;
        std::string project_title() const;
        void open_project(const std::string& path);
        void add_project(const std::filesystem::path& folder, bool linked);
        void refresh_recent_list();
        void move_chooser();
        bool moveChooserOpen = false;
        std::string newProjectName;

        TrashInfo trashInfo;
        std::vector<FileInfo> fileList;

        GUIStuff::GUIFloatAnimation* mainMenuOpenAnim = nullptr;
        GUIStuff::GUIFloatAnimation* actionBarOpenAnim = nullptr;

        GUIStuff::ScrollArea* fileViewScrollArea = nullptr;

        void main_display();
        void main_menu();
        void file_view();
        // Lobby-side App Key surface (DISTRIBUTION-PHASE0.md): renders
        // the Inkternity app pubkey + Copy button when dev keys are
        // loaded; instructions to set up dev keys when not. Lives on
        // the Settings tab because the keypair is per-install (not
        // per-canvas) and persists across all canvases.
        //
        // DISTRIBUTION-PHASE1.md §3.3 added two on-demand sub-sections
        // gated by exportKeyOpen / restoreKeyOpen — Export App Key
        // (reveal S... + mnemonic) and Restore App Key (paste S... or
        // mnemonic, destructive overwrite). Both stay collapsed by
        // default per the crypto-averse UX direction.
        void settings_view();
        void export_app_key_section();
        void restore_app_key_section();
        // docs/design/C2PA.md §3.1 — the "Verifiable publishing" gateway
        // section. Visible only inside settings_view; toggle state lives
        // on GlobalConfig::verifiablePublishingEnabled. Future tasks
        // (I7 wallet panel, I10 walkthrough) attach below the toggle
        // when it's ON.
        void verifiable_publishing_section();
        // Backup of this app to the HEAVYMETA phone app, and restore from it
        // (../heavymeta/docs/APP-KEY-BACKUP.md; codec in AppKeyBackup). Shown
        // without Advanced: it is the backup for artists who never see a
        // recovery phrase, so its wording has no "key", "wallet" or "phrase".
        void phone_backup_section();
        struct PhoneBackup {
            bool open = false;
            int mode = 0;                 // 0 none, 1 back up, 2 restore
            std::string code;             // typed from the phone's screen
            std::string message;          // result or error of the last action
            sk_sp<SkImage> qr;            // backup: the ciphertext to scan
            std::string blob;             // restore: pasted from the phone's share
            std::string pendingSecret;    // restore: decrypted, waiting for the confirmation
            std::string pendingPub;
        } phoneBackup;
        C2PA::WalletPanel c2paWalletPanel;
        // Lazy-constructed on first toggle-ON so the StellarCli PATH
        // probe + KeyStore init are paid only when the artist opts in.
        std::unique_ptr<C2PA::RegistrationFlow> c2paFlow;
        // Tracks the previous toggle state so the first frame after
        // OFF→ON kicks off an initial balance probe (matches the
        // "Horizon polling: on Settings-open only" decision from
        // DISTRIBUTION-PHASE1.md §8.6, generalized to "on first reveal").
        bool c2paWalletPrevEnabled = false;
        // Section-fold state for the Settings sidebar. Both sections
        // grew large enough (App Key reveals + Verifiable Publishing
        // walkthrough cards) to overflow the visible sidebar; folding
        // restores access to everything by letting the artist collapse
        // what they aren't using. App Key defaults open (small, often
        // glanced at — pubkey for funding / sharing); Verifiable
        // Publishing defaults closed (multi-card opt-in flow).
        bool appKeyOpen = true;
        bool verifiablePublishingOpen = false;
        bool exportKeyOpen = false;
        bool restoreKeyOpen = false;
        std::string restoreKeyInput;
        bool restoreConfirmStage = false;
        // Transient feedback after a Restore attempt — shown until
        // the artist closes/reopens the section.
        std::string restoreFeedback;
        void create_file_button();
        void file_view_edit();
        // USERINFO / WORLDFATAL toast overlay. Mirrors the canvas-mode
        // renderer at Toolbar.cpp:1433 so toasts (e.g. "Received 10
        // XLM" from the Fund popup, file save errors, restore feedback)
        // surface outside canvas mode too. Floating, top-right of the
        // screen, fades out per UserLogMessage::DISPLAY_TIME.
        void global_log();
        void menu_black_box();
        void edit_action_bar();
        void edit_title_bar();
        void title_bar();
        void text_transparent_option_button(const char* id, const char* text, const std::function<void()>& onClick);
        void icon_text_transparent_option_selected_button(const char* id, const std::string& svgPath, const char* text, bool isSelected, const std::function<void()>& onClick);
        void edit_action_bar_button(const char* id, const std::string& svgPath, const char* text, const std::function<void()>& onClick);

        enum class TrashMoveType {
            NONE,
            MOVE_TO_TRASH,
            MOVE_OUT_OF_TRASH
        };
        void move_selected_files(const std::filesystem::path& fromPath, const std::filesystem::path& toPath, TrashMoveType trashMoveType);
        void duplicate_selected_files(const std::filesystem::path& inPath);
        void delete_selected_files_in_trash();

        enum class FileViewType {
            LARGE_GRID,
            MEDIUM_GRID,
            SMALL_GRID,
            LIST
        } fileViewType = FileViewType::LARGE_GRID;

        enum class MoreOptionsMenu {
            CLOSED,
            MAIN,
            VIEW
        } moreOptionsMenu = MoreOptionsMenu::CLOSED;

        enum class SelectedMenu {
            FILES,
            RECENT,
            TRASH,
            SETTINGS
        } selectedMenu = SelectedMenu::FILES;

        void start_edit_mode();
        size_t numberOfSelectedEntries;
        bool editMode = false;
};
