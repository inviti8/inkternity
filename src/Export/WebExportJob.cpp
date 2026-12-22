#include "WebExportJob.hpp"
#include "WebExportSpike.hpp"
#include "WebPublish.hpp"

#include <SDL3/SDL_misc.h>
#include <mutex>
#include <thread>

namespace WebExportJob {
namespace {

std::mutex g_mutex;
Snapshot g_state;

template <typename F> void change(F&& f) {
    std::lock_guard<std::mutex> lock(g_mutex);
    f(g_state);
    ++g_state.revision;
}

// Runs the exporter in a second copy of the program. Returns "" on success, else what went wrong.
std::string export_site(const Request& rq, const std::filesystem::path& folder) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::string pending, lastLine, detail;
    auto take_line = [&](std::string line) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        for (const char* tag : {"[HostOnly] "}) while (line.rfind(tag, 0) == 0) line.erase(0, std::string(tag).size());
        if (line.empty()) return;
        lastLine = line;
        if (line.rfind("site: ", 0) == 0 || line.rfind("note: ", 0) == 0) {
            detail += (detail.empty() ? "" : "\n") + line.substr(6);
            change([&](Snapshot& s) { s.detail = detail; });
        }
    };
    std::vector<std::string> args{rq.selfExe, "--web-export-spike", rq.canvasFile.string(), folder.string(), "title=" + rq.title};
    if (rq.landscape) args.push_back("landscape");
    if (!rq.iconFile.empty()) args.push_back("icon=" + rq.iconFile.string());
    const WebPublish::ProgramResult r = WebPublish::run_program(
        args,
        [&](const std::string& chunk) {
            pending += chunk;
            for (size_t nl; (nl = pending.find('\n')) != std::string::npos; pending.erase(0, nl + 1)) take_line(pending.substr(0, nl));
        });
    take_line(pending);
    if (r.spawnFailed) return "Could not start the exporter.";
    if (!r.ok()) return "The export failed" + (lastLine.empty() ? std::string(".") : ": " + lastLine);
    if (!std::filesystem::exists(folder / "index.html", ec)) return "The export did not produce a site.";
    return {};
}

void work(Request rq) {
    auto finish = [](bool ok, const std::string& error) {
        change([&](Snapshot& s) { s.running = false; s.finished = true; s.ok = ok; s.error = error; s.signInCode.clear(); s.progress = -1.f; });
    };
    try {
        const std::string name = WebPublish::repo_name_from_title(rq.siteName.empty() ? rq.title : rq.siteName);
        // Zip and Publish build the site in the program's own folder; Folder builds it where asked.
        const std::filesystem::path folder = rq.kind == Kind::Folder ? rq.destination
                                                                    : rq.configPath / "web-publish" / "sites" / name;
        change([](Snapshot& s) { s.status = "Building the site. This takes a minute or two..."; });
        if (const std::string err = export_site(rq, folder); !err.empty()) { finish(false, err); return; }
        {
            // The cover is rendered by the app before the job starts (the exporter
            // has no canvas on screen). A site without one is still a good site.
            std::error_code ec;
            std::filesystem::remove(folder / "cover.jpg", ec);
            if (!rq.coverFile.empty())
                std::filesystem::copy_file(rq.coverFile, folder / "cover.jpg", std::filesystem::copy_options::overwrite_existing, ec);
        }

        if (rq.kind == Kind::Folder) {
            change([&](Snapshot& s) { s.output = folder; });
            finish(true, {});
        } else if (rq.kind == Kind::Zip) {
            change([](Snapshot& s) { s.status = "Packing the zip..."; });
            std::string last;
            if (!WebExportSpike::zip_folder(folder, rq.destination, [&](const std::string& m) { last = m; })) { finish(false, "Could not write the zip: " + last); return; }
            change([&](Snapshot& s) { s.output = rq.destination; });
            finish(true, {});
        } else {
            WebPublish::Callbacks cb;
            cb.status = [](const std::string& m) { change([&](Snapshot& s) { s.status = m; s.signInCode.clear(); }); };
            cb.signInCode = [](const std::string& code, const std::string& url) {
                change([&](Snapshot& s) { s.signInCode = code; s.status = "Approve the sign-in in your browser with this code:"; });
                SDL_OpenURL(url.c_str());
            };
            cb.progress = [](float p) { change([&](Snapshot& s) { s.progress = p; }); };
            WebPublish::FeedListing feed;
            feed.list = rq.listInFeed;
            feed.description = rq.feedDescription;
            feed.mature = rq.feedMature;
            const WebPublish::Result res = WebPublish::publish(rq.configPath, folder, name, rq.title, cb, feed);
            change([&](Snapshot& s) { s.url = res.url; s.siteLive = res.siteLive; s.listedInFeed = res.listedInFeed; });
            finish(res.ok, res.error);
        }
    } catch (const std::exception& e) {
        finish(false, e.what());
    }
}

}  // namespace

bool start(const Request& request) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_state.running) return false;
        const uint64_t rev = g_state.revision + 1;
        g_state = Snapshot{};
        g_state.running = true;
        g_state.kind = request.kind;
        g_state.status = "Starting...";
        g_state.revision = rev;
    }
    std::thread(work, request).detach();
    return true;
}

Snapshot snapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_state;
}

void clear() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_state.running) return;
    const uint64_t rev = g_state.revision + 1;
    g_state = Snapshot{};
    g_state.revision = rev;
}

}  // namespace WebExportJob
