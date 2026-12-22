#include "WebPublish.hpp"

#include <Helpers/Logger.hpp>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <ctime>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace WebPublish {
namespace {

// Versions downloaded when a tool is missing. Bump to ship newer ones.
constexpr const char* GH_VERSION = "2.87.3";
constexpr const char* MINGIT_VERSION = "2.49.0";
constexpr const char* SITE_TOPIC = "inkternity-site";
constexpr const char* FEED_TOPIC = "inkternity-feed";   // opt-in listing at feed.heavymeta.art

void say(const Callbacks& cb, const std::string& s) {
    Logger::get().log("INFO", "[WebPublish] " + s);
    if (cb.status) cb.status(s);
}

using Run = ProgramResult;

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    return s.substr(i);
}

// One environment variable set for the lifetime of the object (the child
// processes started meanwhile inherit it), then put back.
class ScopedEnv {
public:
    ScopedEnv(const std::string& name, const std::string& value) : name_(name) {
        if (const char* old = std::getenv(name.c_str())) { had_ = true; old_ = old; }
        set(name_, value);
    }
    ~ScopedEnv() { if (had_) set(name_, old_); else unset(name_); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
private:
    static void set(const std::string& n, const std::string& v) {
#if defined(_WIN32)
        _putenv_s(n.c_str(), v.c_str());
#else
        setenv(n.c_str(), v.c_str(), 1);
#endif
    }
    static void unset(const std::string& n) {
#if defined(_WIN32)
        _putenv_s(n.c_str(), "");
#else
        unsetenv(n.c_str());
#endif
    }
    std::string name_, old_;
    bool had_ = false;
};

#if defined(_WIN32)
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
// One argument quoted by the rules CommandLineToArgvW undoes.
std::string win_quote(const std::string& a) {
    if (!a.empty() && a.find_first_of(" \t\n\"") == std::string::npos) return a;
    std::string out = "\"";
    for (size_t i = 0; i < a.size();) {
        size_t bs = 0;
        while (i < a.size() && a[i] == '\\') { ++bs; ++i; }
        if (i == a.size()) { out.append(bs * 2, '\\'); break; }
        if (a[i] == '"') { out.append(bs * 2 + 1, '\\'); out.push_back('"'); }
        else { out.append(bs, '\\'); out.push_back(a[i]); }
        ++i;
    }
    out.push_back('"');
    return out;
}
#else
std::string sh_quote(const std::string& a) {
    std::string out = "'";
    for (char c : a) { if (c == '\'') out += "'\\''"; else out.push_back(c); }
    out.push_back('\'');
    return out;
}
#endif

// Runs a program and waits for it. Output (stdout and stderr together) is
// collected, and also handed over piece by piece as it arrives when `onOutput`
// is given. No shell is involved on Windows, and no console window appears.
Run run(const std::vector<std::string>& args, const std::function<void(const std::string&)>& onOutput = {}) {
    Run r;
    if (args.empty()) { r.spawnFailed = true; return r; }
#if defined(_WIN32)
    std::string cmd;
    for (size_t i = 0; i < args.size(); ++i) { if (i) cmd.push_back(' '); cmd += win_quote(args[i]); }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { r.spawnFailed = true; return r; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul; si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring wcmd = widen(cmd);
    const BOOL started = CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) { CloseHandle(rd); r.spawnFailed = true; return r; }
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
        r.out.append(buf, got);
        if (onOutput) onOutput(std::string(buf, got));
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    r.exitCode = static_cast<int>(code);
#else
    std::string cmd;
    for (size_t i = 0; i < args.size(); ++i) { if (i) cmd.push_back(' '); cmd += sh_quote(args[i]); }
    cmd += " 2>&1 </dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) { r.spawnFailed = true; return r; }
    char buf[4096];
    // Read what is there without waiting for a full buffer, so a sign-in code is seen at once.
    while (true) {
        const size_t n = std::fread(buf, 1, 1, p);
        if (n == 0) break;
        r.out.append(buf, n);
        if (onOutput) onOutput(std::string(buf, n));
    }
    const int st = pclose(p);
    r.exitCode = (st == -1) ? -1 : ((st & 0x7f) == 0 ? (st >> 8) & 0xff : -1);
#endif
    return r;
}

std::filesystem::path on_path(const std::string& name) {
#if defined(_WIN32)
    const Run r = run({"where.exe", name});
#else
    const Run r = run({"which", name});
#endif
    if (!r.ok()) return {};
    const std::string first = trimmed(r.out.substr(0, r.out.find_first_of("\r\n")));
    std::error_code ec;
    return (!first.empty() && std::filesystem::exists(first, ec)) ? std::filesystem::path(first) : std::filesystem::path{};
}

std::filesystem::path find_file(const std::filesystem::path& dir, const std::string& name) {
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec) && it->path().filename() == name) return it->path();
    return {};
}

size_t write_to_file(char* data, size_t size, size_t n, void* user) {
    static_cast<std::ofstream*>(user)->write(data, static_cast<std::streamsize>(size * n));
    return size * n;
}

bool download(const std::string& url, const std::filesystem::path& to) {
    std::ofstream f(to, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    CURL* h = curl_easy_init();
    if (!h) return false;
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "Inkternity");
    curl_easy_setopt(h, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_to_file);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &f);
    const CURLcode rc = curl_easy_perform(h);
    curl_easy_cleanup(h);
    f.close();
    if (rc != CURLE_OK) { std::error_code ec; std::filesystem::remove(to, ec); }
    return rc == CURLE_OK;
}

struct Tools {
    std::filesystem::path gh, git;
    bool ghMissing = false, gitMissing = false;
};

const char* gh_exe() {
#if defined(_WIN32)
    return "gh.exe";
#else
    return "gh";
#endif
}

std::string gh_asset() {
    const std::string v = GH_VERSION;
#if defined(_WIN32)
    return "gh_" + v + "_windows_amd64.zip";
#elif defined(__APPLE__)
  #if defined(__aarch64__) || defined(__arm64__)
    return "gh_" + v + "_macOS_arm64.zip";
  #else
    return "gh_" + v + "_macOS_amd64.zip";
  #endif
#else
    return "gh_" + v + "_linux_amd64.tar.gz";
#endif
}

// Where the tools are: the system's if installed, else an earlier download.
Tools locate_tools(const std::filesystem::path& toolsDir) {
    Tools t;
    t.gh = on_path("gh");
    if (t.gh.empty()) t.gh = find_file(toolsDir / (std::string("gh-") + GH_VERSION), gh_exe());
    t.git = on_path("git");
#if defined(_WIN32)
    if (t.git.empty()) {
        const std::filesystem::path g = toolsDir / (std::string("mingit-") + MINGIT_VERSION) / "cmd" / "git.exe";
        std::error_code ec;
        if (std::filesystem::exists(g, ec)) t.git = g;
    }
#endif
    t.ghMissing = t.gh.empty();
    t.gitMissing = t.git.empty();
    return t;
}

bool fetch_and_unpack(const std::string& url, const std::filesystem::path& archive, const std::filesystem::path& into) {
    std::error_code ec;
    std::filesystem::create_directories(into, ec);
    if (!download(url, archive)) return false;
    // bsdtar (Windows 10+, macOS) reads zip as well as tar.gz; GNU tar on Linux gets a tar.gz.
#if defined(_WIN32)
    // Named in full: another tar earlier on the PATH (Git's, MSYS's) cannot read zip.
    const char* root = std::getenv("SystemRoot");
    const std::string tar = std::string(root ? root : "C:\\Windows") + "\\System32\\tar.exe";
    const Run r = run({tar, "-xf", archive.string(), "-C", into.string()});
#else
    const Run r = run({"tar", "-xf", archive.string(), "-C", into.string()});
#endif
    std::filesystem::remove(archive, ec);
    return r.ok();
}

bool install_tools(const std::filesystem::path& toolsDir, Tools& t, const Callbacks& cb, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(toolsDir, ec);
    if (t.ghMissing) {
        say(cb, "Downloading GitHub's publishing tool...");
        const std::filesystem::path dir = toolsDir / (std::string("gh-") + GH_VERSION);
        const std::string url = std::string("https://github.com/cli/cli/releases/download/v") + GH_VERSION + "/" + gh_asset();
        if (!fetch_and_unpack(url, toolsDir / gh_asset(), dir)) { error = "Could not download GitHub's publishing tool. Check the internet connection."; return false; }
        t.gh = find_file(dir, gh_exe());
        if (t.gh.empty()) { error = "The downloaded GitHub tool could not be unpacked."; return false; }
#if !defined(_WIN32)
        std::filesystem::permissions(t.gh, std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
                                     std::filesystem::perm_options::add, ec);
#endif
        t.ghMissing = false;
    }
    if (t.gitMissing) {
#if defined(_WIN32)
        say(cb, "Downloading git...");
        const std::filesystem::path dir = toolsDir / (std::string("mingit-") + MINGIT_VERSION);
        const std::string file = std::string("MinGit-") + MINGIT_VERSION + "-64-bit.zip";
        const std::string url = std::string("https://github.com/git-for-windows/git/releases/download/v") + MINGIT_VERSION + ".windows.1/" + file;
        if (!fetch_and_unpack(url, toolsDir / file, dir)) { error = "Could not download git. Check the internet connection."; return false; }
        t.git = dir / "cmd" / "git.exe";
        if (!std::filesystem::exists(t.git, ec)) { error = "The downloaded git could not be unpacked."; return false; }
        t.gitMissing = false;
#elif defined(__APPLE__)
        error = "git is not installed. Open Terminal, run \"xcode-select --install\", then publish again.";
        return false;
#else
        error = "git is not installed. Install it with your system's package manager (for example \"sudo apt install git\"), then publish again.";
        return false;
#endif
    }
    return true;
}

bool signed_in(const Tools& t) {
    return run({t.gh.string(), "auth", "status", "--hostname", "github.com"}).ok();
}

std::string base64(const std::string& in) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const unsigned b0 = static_cast<unsigned char>(in[i]);
        const unsigned b1 = i + 1 < in.size() ? static_cast<unsigned char>(in[i + 1]) : 0;
        const unsigned b2 = i + 2 < in.size() ? static_cast<unsigned char>(in[i + 2]) : 0;
        out.push_back(T[b0 >> 2]);
        out.push_back(T[((b0 & 3) << 4) | (b1 >> 4)]);
        out.push_back(i + 1 < in.size() ? T[((b1 & 15) << 2) | (b2 >> 6)] : '=');
        out.push_back(i + 2 < in.size() ? T[b2 & 63] : '=');
    }
    return out;
}

// gh api <path> with a jq filter; "" when the call fails (404 included).
std::string gh_get(const Tools& t, const std::string& path, const std::string& jq) {
    const Run r = run({t.gh.string(), "api", path, "--jq", jq});
    return r.ok() ? trimmed(r.out) : std::string{};
}

}  // namespace

ProgramResult run_program(const std::vector<std::string>& args, const std::function<void(const std::string&)>& onOutput) {
    return run(args, onOutput);
}

std::string repo_name_from_title(const std::string& title) {
    std::string out;
    for (char c : title) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_') out.push_back(c);
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (!out.empty() && out.back() != '-') out.push_back('-');
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '.')) out.pop_back();
    while (!out.empty() && (out.front() == '-' || out.front() == '.')) out.erase(out.begin());
    if (out.size() > 80) out.resize(80);
    return out.empty() ? std::string("inkternity-canvas") : out;
}

Result check(const std::filesystem::path& configPath, const std::string& repoName, const Callbacks& cb) {
    Result res;
    const Tools t = locate_tools(configPath / "web-publish" / "tools");
    say(cb, std::string("GitHub tool: ") + (t.ghMissing ? "not installed (would be downloaded)" : t.gh.string()));
    say(cb, std::string("git: ") + (t.gitMissing ? "not installed (would be downloaded on Windows)" : t.git.string()));
    if (t.ghMissing) { res.ok = true; say(cb, "Cannot look further until the GitHub tool is there."); return res; }
    if (!signed_in(t)) { res.ok = true; say(cb, "Not signed in to GitHub (publishing would ask to sign in)."); return res; }
    res.account = gh_get(t, "user", ".login");
    say(cb, "Signed in as " + res.account);
    res.repo = res.account + "/" + repoName;
    const std::string topics = gh_get(t, "repos/" + res.repo, ".topics | join(\",\")");
    const bool exists = !gh_get(t, "repos/" + res.repo, ".name").empty();
    if (!exists) say(cb, "Repository " + res.repo + " does not exist yet (publishing would create it, public).");
    else if (("," + topics + ",").find(std::string(",") + SITE_TOPIC + ",") != std::string::npos)
        say(cb, "Repository " + res.repo + " exists and was made by an earlier publish (publishing would replace its content).");
    else say(cb, "Repository " + res.repo + " exists but was NOT made by Inkternity: publishing would refuse to touch it.");
    res.url = "https://" + res.account + ".github.io/" + repoName + "/";
    res.ok = true;
    return res;
}

Result publish(const std::filesystem::path& configPath, const std::filesystem::path& siteFolder,
               const std::string& repoName, const std::string& title, const Callbacks& cb, const FeedListing& feed) {
    Result res;
    auto fail = [&](const std::string& why) { res.ok = false; res.error = why; say(cb, "Failed: " + why); return res; };
    std::error_code ec;
    if (!std::filesystem::exists(siteFolder / "index.html", ec) || !std::filesystem::exists(siteFolder / "scene.json", ec))
        return fail("That folder is not a web export.");
    if (repoName.empty() || repoName != repo_name_from_title(repoName)) return fail("The site name can only use lower-case letters, digits, '-', '_' and '.'.");

    // 1. Tools.
    const std::filesystem::path base = configPath / "web-publish";
    Tools t = locate_tools(base / "tools");
    if (t.ghMissing || t.gitMissing) { std::string err; if (!install_tools(base / "tools", t, cb, err)) return fail(err); }
    ScopedEnv noPrompt("GH_PROMPT_DISABLED", "1"), noUpdate("GH_NO_UPDATE_NOTIFIER", "1"), noGitPrompt("GIT_TERMINAL_PROMPT", "0");

    // 2. Sign in (the artist approves in the browser with a one-time code).
    if (!signed_in(t)) {
        say(cb, "Waiting for you to sign in to GitHub in the browser...");
        std::string seen;
        bool shown = false;
        const Run r = run({t.gh.string(), "auth", "login", "--hostname", "github.com", "--git-protocol", "https", "--web"},
            [&](const std::string& chunk) {
                seen += chunk;
                std::smatch m;
                static const std::regex code("([A-Z0-9]{4}-[A-Z0-9]{4})");
                if (!shown && std::regex_search(seen, m, code)) {
                    shown = true;
                    if (cb.signInCode) cb.signInCode(m[1].str(), "https://github.com/login/device");
                }
            });
        if (!r.ok() || !signed_in(t)) return fail("Signing in to GitHub did not finish.");
    }
    res.account = gh_get(t, "user", ".login");
    const std::string userId = gh_get(t, "user", ".id");
    if (res.account.empty()) return fail("Could not read the GitHub account.");
    res.repo = res.account + "/" + repoName;
    res.url = "https://" + res.account + ".github.io/" + repoName + "/";

    // 3. Repository: ours from an earlier publish, or a new public one.
    if (!gh_get(t, "repos/" + res.repo, ".name").empty()) {
        const std::string topics = "," + gh_get(t, "repos/" + res.repo, ".topics | join(\",\")") + ",";
        if (topics.find(std::string(",") + SITE_TOPIC + ",") == std::string::npos)
            return fail("You already have a repository called \"" + repoName + "\" that Inkternity did not make. Choose another site name.");
    } else {
        say(cb, "Creating " + res.repo + "...");
        const Run c = run({t.gh.string(), "repo", "create", res.repo, "--public", "--description", title + " - made with Inkternity", "--homepage", res.url});
        if (!c.ok()) return fail("GitHub would not create the repository: " + trimmed(c.out));
        const Run tp = run({t.gh.string(), "repo", "edit", res.repo, "--add-topic", SITE_TOPIC});
        if (!tp.ok()) return fail("Could not mark the new repository: " + trimmed(tp.out));
    }

    // Feed listing (feed.heavymeta.art; contract in docs/design/FEED-AGENT-BRIEF.md).
    // feed.json rides in the upload; the topic that makes the feed look at the
    // repository is set after the upload, so the feed never sees one without the other.
    {
        std::filesystem::remove(siteFolder / "feed.json", ec);
        if (feed.list) {
            char stamp[32] = {0};
            const std::time_t now = std::time(nullptr);
            std::tm utc{};
#ifdef _WIN32
            gmtime_s(&utc, &now);
#else
            gmtime_r(&now, &utc);
#endif
            std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", &utc);
            nlohmann::json j{{"generator", "inkternity"}, {"version", 1}, {"repo", res.repo}, {"title", title},
                             {"cover", "cover.jpg"}, {"mature", feed.mature}, {"published", stamp}};
            if (!feed.description.empty()) j["description"] = feed.description;
            std::ofstream f(siteFolder / "feed.json", std::ios::binary | std::ios::trunc);
            if (f) f << j.dump(2);
            if (!f) return fail("Could not write the feed listing file.");
        } else {
            std::filesystem::remove(siteFolder / "cover.jpg", ec);
        }
    }

    // 4. Upload: the folder becomes the whole content of branch main, as one
    //    commit with no history (so the repository does not grow with every
    //    publish). The local git folder remembers what was sent, so only new
    //    files travel next time.
    const std::string token = trimmed(run({t.gh.string(), "auth", "token", "--hostname", "github.com"}).out);
    if (token.empty()) return fail("Could not get the GitHub sign-in for the upload.");
    const std::filesystem::path gitDir = base / "repos" / (res.account + "__" + repoName + ".git");
    std::filesystem::create_directories(gitDir.parent_path(), ec);
    const std::vector<std::string> git{t.git.string(), "-C", siteFolder.string(), "--git-dir=" + gitDir.string(), "--work-tree=.",
                                       "-c", "core.autocrlf=false", "-c", "core.safecrlf=false", "-c", "core.longpaths=true",
                                       "-c", "user.name=" + res.account,
                                       "-c", "user.email=" + userId + "+" + res.account + "@users.noreply.github.com"};
    auto gitRun = [&](std::vector<std::string> more, const std::function<void(const std::string&)>& onOut = {}) {
        std::vector<std::string> a = git;
        a.insert(a.end(), more.begin(), more.end());
        return run(a, onOut);
    };
    if (!std::filesystem::exists(gitDir / "HEAD", ec)) {
        const Run i = run({t.git.string(), "init", "--bare", "--initial-branch=main", gitDir.string()});
        if (!i.ok()) return fail("Could not prepare the upload: " + trimmed(i.out));
    }
    say(cb, "Preparing the files...");
    Run r = gitRun({"add", "-A", "."});
    if (!r.ok()) return fail("Could not prepare the files: " + trimmed(r.out));
    const std::string tree = trimmed(gitRun({"write-tree"}).out);
    if (tree.size() < 40) return fail("Could not prepare the files.");
    const std::string commit = trimmed(gitRun({"commit-tree", tree, "-m", "Publish " + title}).out);
    if (commit.size() < 40) return fail("Could not prepare the upload.");
    say(cb, "Uploading...");
    {
        // The sign-in reaches git through this one process's environment only.
        ScopedEnv c0("GIT_CONFIG_COUNT", "1"),
                  c1("GIT_CONFIG_KEY_0", "http.https://github.com/.extraheader"),
                  c2("GIT_CONFIG_VALUE_0", "Authorization: Basic " + base64("x-access-token:" + token));
        std::string tail;
        r = gitRun({"push", "--force", "--progress", "https://github.com/" + res.repo + ".git", commit + ":refs/heads/main"},
            [&](const std::string& chunk) {
                tail += chunk;
                if (tail.size() > 400) tail.erase(0, tail.size() - 400);
                static const std::regex pct("Writing objects:\\s+(\\d+)%");
                std::smatch m;
                std::string::const_iterator from = tail.cbegin();
                float best = -1.f;
                while (std::regex_search(from, tail.cend(), m, pct)) { best = std::stof(m[1].str()) / 100.f; from = m.suffix().first; }
                if (best >= 0.f && cb.progress) cb.progress(best);
            });
    }
    if (!r.ok()) {
        std::string why = trimmed(r.out);
        if (why.size() > 300) why.erase(0, why.size() - 300);
        return fail("The upload did not go through: " + why);
    }
    gitRun({"update-ref", "refs/heads/main", commit});      // keeps the sent files known for next time

    // Feed topic, beside SITE_TOPIC (gh adds and removes single topics; it does not replace the list).
    if (feed.list) {
        const Run tp = run({t.gh.string(), "repo", "edit", res.repo, "--add-topic", FEED_TOPIC});
        if (tp.ok()) res.listedInFeed = true;
        else say(cb, "The canvas is uploaded, but it could not be listed in the feed: " + trimmed(tp.out));
    } else {
        run({t.gh.string(), "repo", "edit", res.repo, "--remove-topic", FEED_TOPIC});   // no-op when it is not there
    }

    // 5. GitHub Pages: serve branch main as it is.
    if (gh_get(t, "repos/" + res.repo + "/pages", ".html_url").empty()) {
        say(cb, "Turning on the website...");
        const Run p = run({t.gh.string(), "api", "-X", "POST", "repos/" + res.repo + "/pages",
                           "-f", "source[branch]=main", "-f", "source[path]=/"});
        if (!p.ok()) return fail("The files are uploaded, but GitHub would not turn on the website: " + trimmed(p.out));
    }
    say(cb, "Waiting for GitHub to build the site...");
    for (int i = 0; i < 60; ++i) {      // up to about five minutes
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const std::string st = gh_get(t, "repos/" + res.repo + "/pages/builds/latest", "[.status, .commit] | join(\" \")");
        if (st == "built " + commit) { res.siteLive = true; break; }
        if (st.rfind("errored", 0) == 0) return fail("The files are uploaded, but GitHub reported an error building the site.");
    }
    res.ok = true;
    say(cb, res.siteLive ? "Published: " + res.url : "Uploaded. GitHub is still building the site; it will appear at " + res.url);
    return res;
}

}  // namespace WebPublish
