#pragma once
// docs/design/WEB_EXPORT.md 3.9 — publish a web export folder to GitHub Pages
// from the artist's own GitHub account.
//
// Works by running two outside tools, the way C2PA runs the `stellar` CLI:
//   gh  (GitHub's command-line tool)  signs in, creates the repository, turns on Pages
//   git                               uploads the files (one push, only changes travel)
// Each is used from the system if installed, else from a copy this code downloads
// into <configPath>/web-publish/tools/ (gh on every platform; git on Windows only,
// as the portable MinGit — macOS and Linux are expected to have git).
//
// Nothing is changed in the artist's global git or gh settings: the upload is
// authorised through the environment of the one git process that pushes.
//
// Everything here blocks; call it from a worker thread.

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace WebPublish {

// Runs a program and waits for it; no shell, no console window. Output (stdout
// and stderr together) is collected and also handed over as it arrives.
struct ProgramResult {
    int exitCode = -1;
    bool spawnFailed = false;
    std::string out;
    bool ok() const { return !spawnFailed && exitCode == 0; }
};
ProgramResult run_program(const std::vector<std::string>& args, const std::function<void(const std::string&)>& onOutput = {});

struct Callbacks {
    // A short line about what is happening now, for a progress display.
    std::function<void(const std::string&)> status;
    // GitHub wants the artist to approve the sign-in: show `code` and open `url`.
    std::function<void(const std::string& code, const std::string& url)> signInCode;
    // Upload progress, 0..1.
    std::function<void(float)> progress;
};

struct Result {
    bool ok = false;
    std::string error;      // what went wrong, in plain words
    std::string account;    // the GitHub account signed in
    std::string repo;       // "account/name"
    std::string url;        // where the site is served
    bool siteLive = false;  // false: uploaded, but GitHub had not finished building it yet
    bool listedInFeed = false;  // the feed topic was set on this publish
};

// Opt-in listing at feed.heavymeta.art (docs/design/FEED-AGENT-BRIEF.md).
// `list` writes feed.json into the site and adds the "inkternity-feed" topic;
// without it the topic is removed and feed.json / cover.jpg are left out.
struct FeedListing {
    bool list = false;
    std::string description;   // optional, shown up to 280 characters
    bool mature = false;       // contains nudity: the feed blurs the cover
};

// A name GitHub accepts for a repository, made from any title.
std::string repo_name_from_title(const std::string& title);

// Looks only: are the tools there (or downloadable), is the artist signed in,
// does the repository exist. Changes nothing, downloads nothing.
Result check(const std::filesystem::path& configPath, const std::string& repoName, const Callbacks& cb);

// Downloads the tools if missing, signs in if needed, creates the repository if
// it does not exist, uploads `siteFolder` as the whole content of its main branch
// (replacing what was there), and turns on GitHub Pages.
// An existing repository is only written to if an earlier publish made it
// (it carries the "inkternity-site" topic).
Result publish(const std::filesystem::path& configPath, const std::filesystem::path& siteFolder,
               const std::string& repoName, const std::string& title, const Callbacks& cb,
               const FeedListing& feed = {});

}  // namespace WebPublish
