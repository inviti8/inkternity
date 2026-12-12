#pragma once
// docs/design/ARMATURE_PHOTO_POSE.md — the photo→pose detector runs OUTSIDE the
// app, as a frozen Python executable (tools/pose_helper) that Inkternity
// downloads on first use and runs as a subprocess. Same shape as
// C2PA::StellarCli: probe → (download → extract → verify) → run.
//
// Resolution order:
//   1. $INKTERNITY_POSE_HELPER — full path to a pose_helper executable (dev).
//   2. Cached install under <configPath>/pose_helper/<version>/pose_helper/.
//   3. Download the pinned archive from this repo's GitHub Releases
//      ($INKTERNITY_POSE_HELPER_URL overrides the address, for testing an
//      archive before it is published).
//
// Threading: probe(), start_install(), poll_install() and the accessors are
// UI-thread only. detect() is blocking and touches no mutable state — call it
// from a worker thread.

#include "ArmatureIK.hpp"

#include <Helpers/FileDownloader.hpp>

#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace Armature {

class PoseHelper {
public:
    // Bump together with HELPER_VERSION in tools/pose_helper/pose_helper.py and
    // publish the matching `pose-helper-v<version>` release first.
    static constexpr const char* PINNED_VERSION = "1.0.1";

    enum class State { UNKNOWN, READY, NOT_INSTALLED, INSTALLING, INSTALL_FAILED };
    enum class Stage { IDLE, DOWNLOADING, EXTRACTING, DONE, FAILED };

    explicit PoseHelper(std::filesystem::path configPath);

    State probe();          // cheap: env override, then the cache
    bool start_install();   // true iff a download was started by this call
    void poll_install();    // once per frame while state() == INSTALLING

    State state() const noexcept { return state_; }
    Stage stage() const noexcept { return stage_; }
    float progress() const noexcept { return progress_; }   // 0..1 across the install
    const std::string& last_error() const noexcept { return lastError_; }
    const std::filesystem::path& binary_path() const noexcept { return binaryPath_; }

    struct Detection {
        enum class Status { OK, NO_FIGURE, FAILED };
        Status status = Status::FAILED;
        IK::PoseTargets targets;
        std::string error;
    };
    // Runs `binary --image <image> --out <outFile>`, parses the result and
    // deletes outFile. Static and self-contained so a worker thread can call it
    // without touching UI-thread state; get outFile from new_result_path().
    static Detection detect(const std::filesystem::path& binary, const std::filesystem::path& outFile,
                            const std::filesystem::path& image);
    std::filesystem::path new_result_path() const;   // unique file under <root>/tmp (UI thread)

    // Dev flag `--pose-helper-detect <helper-exe> <image> <report.txt>`: run a
    // helper on one image through the same code the editor uses, and report.
    static int run_detect_test(const std::filesystem::path& binary, const std::filesystem::path& image,
                               const std::filesystem::path& report);

    // Dev flag `--pose-helper-install <config-dir> <report.txt>`: run the whole
    // first-use install (download → unpack → verify) into <config-dir>.
    static int run_install_test(const std::filesystem::path& configDir, const std::filesystem::path& report);

    static const char* platform_tag() noexcept;   // "windows-x64" / "macos-arm64" / …; "" = unsupported
    static const char* binary_name() noexcept;    // "pose_helper.exe" / "pose_helper"
    static std::string release_url();

private:
    std::filesystem::path install_dir() const;    // <root>/<version>
    std::filesystem::path cached_binary() const;  // <root>/<version>/pose_helper/<binary>
    void fail(const std::string& why);

    std::filesystem::path rootDir_;      // <configPath>/pose_helper
    std::filesystem::path binaryPath_;
    std::filesystem::path archivePath_;
    State state_ = State::UNKNOWN;
    Stage stage_ = Stage::IDLE;
    float progress_ = 0.0f;
    std::string lastError_;
    std::shared_ptr<FileDownloader::DownloadData> download_;
    std::future<std::string> extract_;   // error text, empty = success
};

}  // namespace Armature
