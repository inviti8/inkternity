#pragma once
// docs/design/WEB_EXPORT.md 3.9 — the web export as the app's UI runs it.
//
// The export itself runs in a second copy of the program
// (`inkternity --web-export-spike <saved canvas> <folder>`), so it reads the
// saved file, cannot disturb the open canvas, and the window stays responsive.
// Zipping and publishing then happen on this job's own thread. One job at a time.

#include <cstdint>
#include <filesystem>
#include <string>

namespace WebExportJob {

enum class Kind { Folder, Zip, Publish };

struct Request {
    Kind kind = Kind::Folder;
    std::filesystem::path canvasFile;   // the saved .inkternity file
    std::filesystem::path destination;  // Folder: the site folder. Zip: the .zip file. Publish: unused.
    std::string title;                  // page title / home-screen name
    std::string siteName;               // Publish: repository name
    std::filesystem::path iconFile;     // picture for the home-screen icon; empty: the Inkternity icon
    std::filesystem::path coverFile;    // cover picture, copied into the site as cover.jpg; empty: none
    bool landscape = false;             // phones held upright show the site turned to landscape
    bool listInFeed = false;            // Publish: list at feed.heavymeta.art
    std::string feedDescription;        // Publish, listed: optional description
    bool feedMature = false;            // Publish, listed: contains nudity
    std::filesystem::path configPath;
    std::string selfExe;                // this program's executable
};

struct Snapshot {
    bool running = false;
    bool finished = false;
    bool ok = false;
    Kind kind = Kind::Folder;
    std::string status;       // what is happening now
    std::string detail;       // size of the site, warnings
    std::string error;
    std::string signInCode;   // set while GitHub waits for the artist to approve
    std::string url;          // Publish: the site's address
    bool siteLive = false;
    bool listedInFeed = false;  // Publish: the canvas was listed in the feed
    std::filesystem::path output;  // Folder / Zip: what was written
    float progress = -1.f;    // upload progress 0..1, or -1
    uint64_t revision = 0;    // goes up whenever anything above changes
};

// False if a job is already running.
bool start(const Request& request);
Snapshot snapshot();
// Forgets a finished job's result.
void clear();

}  // namespace WebExportJob
