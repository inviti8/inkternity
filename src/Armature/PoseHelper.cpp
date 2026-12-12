#include "PoseHelper.hpp"

#include <Helpers/Logger.hpp>
#include <Helpers/Random.hpp>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <SDL3/SDL_process.h>
    #include <SDL3/SDL_properties.h>
    #include <SDL3/SDL_stdinc.h>
#endif

namespace Armature {

namespace {

std::string u8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

#if defined(_WIN32)
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// CommandLineToArgvW-compatible quoting of one argument.
std::wstring quote_arg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t i = 0;
    while (i < a.size()) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { ++bs; ++i; }
        if (i == a.size()) { out.append(bs * 2, L'\\'); break; }
        if (a[i] == L'"') { out.append(bs * 2 + 1, L'\\'); out.push_back(L'"'); }
        else { out.append(bs, L'\\'); out.push_back(a[i]); }
        ++i;
    }
    out.push_back(L'"');
    return out;
}
#endif

// Run a program and wait for it. Arguments are UTF-8. Returns the exit code, or
// -1 if it could not be started. No console window, no shell (so paths with
// spaces or non-ASCII characters are safe), output discarded.
int run_process(const std::vector<std::string>& args) {
    if (args.empty()) return -1;
    const auto t0 = std::chrono::steady_clock::now();
    int rc = -1;
#if defined(_WIN32)
    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) cmd.push_back(L' ');
        cmd += quote_arg(widen(args[i]));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        if (GetExitCodeProcess(pi.hProcess, &code)) rc = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    std::vector<const char*> argv;
    for (const auto& a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)argv.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    if (SDL_Process* p = SDL_CreateProcessWithProperties(props)) {
        int code = -1;
        if (SDL_WaitProcess(p, true, &code)) rc = code;
        SDL_DestroyProcess(p);
    }
    SDL_DestroyProperties(props);
#endif
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    Logger::get().log("INFO", "[PoseHelper] ran " + args[0] + " exit=" + std::to_string(rc) +
                                  " in " + std::to_string(ms) + "ms");
    return rc;
}

}  // namespace

const char* PoseHelper::platform_tag() noexcept {
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    return "windows-x64";
#elif defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
    return "macos-arm64";
#elif defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
    return "linux-x64";
#else
    return "";
#endif
}

const char* PoseHelper::binary_name() noexcept {
#if defined(_WIN32)
    return "pose_helper.exe";
#else
    return "pose_helper";
#endif
}

std::string PoseHelper::release_url() {
    if (const char* env = std::getenv("INKTERNITY_POSE_HELPER_URL"); env && *env) return env;
    return std::string("https://github.com/inviti8/inkternity/releases/download/pose-helper-v") +
           PINNED_VERSION + "/inkternity-pose-helper-" + PINNED_VERSION + "-" + platform_tag() + ".tar.gz";
}

PoseHelper::PoseHelper(std::filesystem::path configPath)
    : rootDir_(std::move(configPath) / "pose_helper") {}

std::filesystem::path PoseHelper::install_dir() const { return rootDir_ / PINNED_VERSION; }
std::filesystem::path PoseHelper::cached_binary() const {
    return install_dir() / "pose_helper" / binary_name();
}

void PoseHelper::fail(const std::string& why) {
    lastError_ = why;
    state_ = State::INSTALL_FAILED;
    stage_ = Stage::FAILED;
    download_.reset();
    Logger::get().log("INFO", "[PoseHelper] install failed: " + why);
}

PoseHelper::State PoseHelper::probe() {
    if (state_ == State::INSTALLING) return state_;
    std::error_code ec;
    if (const char* env = std::getenv("INKTERNITY_POSE_HELPER"); env && *env) {
        const std::string s(env);
        const std::filesystem::path p{std::u8string(s.begin(), s.end())};
        if (std::filesystem::exists(p, ec)) {
            binaryPath_ = p;
            return state_ = State::READY;
        }
    }
    // The marker is written last, so a half-extracted folder is never trusted.
    if (std::filesystem::exists(install_dir() / "installed.ok", ec) &&
        std::filesystem::exists(cached_binary(), ec)) {
        binaryPath_ = cached_binary();
        return state_ = State::READY;
    }
    if (state_ != State::INSTALL_FAILED) state_ = State::NOT_INSTALLED;
    return state_;
}

bool PoseHelper::start_install() {
    if (state_ == State::READY || state_ == State::INSTALLING) return false;
    if (!*platform_tag()) {
        fail("Pose from image is not available on this platform.");
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(rootDir_, ec);
    if (ec) {
        fail("Could not create " + u8(rootDir_) + ": " + ec.message());
        return false;
    }
    archivePath_ = rootDir_ / (std::string("pose-helper-") + PINNED_VERSION + ".tar.gz");
    const std::string url = release_url();
    Logger::get().log("INFO", "[PoseHelper] downloading " + url);
    download_ = FileDownloader::download_data_from_url(url);
    if (!download_) {
        fail("Could not start the download.");
        return false;
    }
    state_ = State::INSTALLING;
    stage_ = Stage::DOWNLOADING;
    progress_ = 0.0f;
    lastError_.clear();
    return true;
}

void PoseHelper::poll_install() {
    if (state_ != State::INSTALLING) return;

    if (stage_ == Stage::DOWNLOADING) {
        if (!download_) { fail("Internal: download handle vanished."); return; }
        progress_ = download_->progress.load() * 0.8f;
        const auto status = download_->status.load();
        if (status == FileDownloader::DownloadData::Status::FAILURE) {
            fail("Download failed. Check the internet connection and try again.");
            return;
        }
        if (status != FileDownloader::DownloadData::Status::SUCCESS) return;
        // A missing release comes back as a small HTML/text error page, not an archive.
        if (download_->str.size() < 1024 * 1024) {
            fail("The pose helper download was not found (version " + std::string(PINNED_VERSION) + ").");
            return;
        }
        // Unpack off the UI thread: ~230 MB of files.
        extract_ = std::async(std::launch::async,
            [body = std::move(download_->str), archive = archivePath_, dir = install_dir(),
             bin = cached_binary()]() -> std::string {
                std::error_code ec;
                {
                    std::ofstream f(archive, std::ios::binary | std::ios::trunc);
                    if (!f) return "Could not write " + u8(archive);
                    f.write(body.data(), static_cast<std::streamsize>(body.size()));
                    if (!f) return "Could not write " + u8(archive) + " (disk full?)";
                }
                std::filesystem::remove_all(dir, ec);
                std::filesystem::create_directories(dir, ec);
                if (ec) return "Could not create " + u8(dir);
                // bsdtar ships with Windows 10+; tar is standard on macOS/Linux.
#if defined(_WIN32)
                const char* tar = "tar.exe";
#else
                const char* tar = "tar";
#endif
                const int rc = run_process({tar, "-xzf", u8(archive), "-C", u8(dir)});
                std::filesystem::remove(archive, ec);
                if (rc != 0) return "Could not unpack the pose helper (tar exit " + std::to_string(rc) + ").";
                if (!std::filesystem::exists(bin, ec)) return "The pose helper archive is missing its program.";
                if (run_process({u8(bin), "--version"}) != 0) return "The pose helper did not start.";
                std::ofstream(dir / "installed.ok") << PINNED_VERSION;
                return {};
            });
        download_.reset();
        stage_ = Stage::EXTRACTING;
        progress_ = 0.85f;
        return;
    }

    if (stage_ == Stage::EXTRACTING) {
        if (!extract_.valid()) { fail("Internal: unpack task vanished."); return; }
        if (extract_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const std::string err = extract_.get();
        if (!err.empty()) { fail(err); return; }
        binaryPath_ = cached_binary();
        state_ = State::READY;
        stage_ = Stage::DONE;
        progress_ = 1.0f;
        Logger::get().log("INFO", "[PoseHelper] installed at " + u8(binaryPath_));
    }
}

std::filesystem::path PoseHelper::new_result_path() const {
    std::error_code ec;
    std::filesystem::create_directories(rootDir_ / "tmp", ec);
    return rootDir_ / "tmp" / ("targets_" + Random::get().alphanumeric_str(10) + ".json");
}

PoseHelper::Detection PoseHelper::detect(const std::filesystem::path& binary,
                                         const std::filesystem::path& out,
                                         const std::filesystem::path& image) {
    Detection d;
    std::error_code ec;
    const int rc = run_process({u8(binary), "--image", u8(image), "--out", u8(out)});
    if (rc == 0 || rc == 2) {
        std::ifstream f(out, std::ios::in | std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        std::string err;
        if (rc == 2) d.status = Detection::Status::NO_FIGURE;
        else if (f && IK::load_targets_json(ss.str(), d.targets, err) && !d.targets.joints.empty())
            d.status = Detection::Status::OK;
        else d.error = err.empty() ? "The pose helper wrote no result." : err;
    } else if (rc < 0) {
        d.error = "The pose helper could not be started.";
    } else {
        d.error = "The image could not be read.";
    }
    std::filesystem::remove(out, ec);
    return d;
}

int PoseHelper::run_install_test(const std::filesystem::path& configDir, const std::filesystem::path& report) {
    std::ofstream out(report, std::ios::out | std::ios::trunc);
    if (!out) return 2;
    FileDownloader::init();
    PoseHelper h(configDir);
    out << "url: " << release_url() << "\nprobe: " << (h.probe() == State::READY ? "READY" : "not installed") << "\n";
    const auto t0 = std::chrono::steady_clock::now();
    if (h.state() != State::READY) {
        if (!h.start_install()) out << "start_install refused: " << h.last_error() << "\n";
        while (h.state() == State::INSTALLING &&
               std::chrono::steady_clock::now() - t0 < std::chrono::minutes(15)) {
            h.poll_install();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
    out << "state: " << (h.state() == State::READY ? "READY" : h.state() == State::INSTALLING ? "TIMED OUT" : "FAILED")
        << " after " << secs << " s\nbinary: " << u8(h.binary_path()) << "\nerror: " << h.last_error() << "\n";
    out.flush();
    FileDownloader::cleanup();
    return h.state() == State::READY ? 0 : 1;
}

int PoseHelper::run_detect_test(const std::filesystem::path& binary, const std::filesystem::path& image,
                                const std::filesystem::path& report) {
    std::ofstream out(report, std::ios::out | std::ios::trunc);
    if (!out) return 2;
    std::filesystem::path tmp = report;
    tmp += ".targets.tmp";
    const Detection d = detect(binary, tmp, image);
    out << "helper: " << u8(binary) << "\nimage:  " << u8(image) << "\nurl:    " << release_url() << "\n";
    out << "status: " << (d.status == Detection::Status::OK ? "OK"
                          : d.status == Detection::Status::NO_FIGURE ? "NO_FIGURE" : "FAILED")
        << "\njoints: " << d.targets.joints.size() << "\nerror:  " << d.error << "\n";
    return d.status == Detection::Status::FAILED ? 1 : 0;
}

}  // namespace Armature
