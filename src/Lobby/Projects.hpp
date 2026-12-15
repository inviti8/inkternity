#pragma once
// The lobby's projects: a project is a folder of canvases. The default project
// is <config>/saves; others are subfolders of it ("New project") or any folder
// on disk ("Add folder"). The list, the open project and the recently opened
// canvases from elsewhere live in <config>/projects.json.

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace Lobby {

inline std::string to_utf8(const std::filesystem::path& p) {
    const auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}
inline std::filesystem::path from_utf8(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

struct Project {
    std::string name;
    std::string path;      // folder, utf-8
    bool linked = false;   // true: a folder the artist pointed at; false: made under saves
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Project, name, path, linked)
};

struct Projects {
    static constexpr size_t MAX_RECENT = 24;

    std::vector<Project> projects;
    std::vector<std::string> recent;   // canvas files, newest first, utf-8
    std::string current;               // path of the open project; "" = the default one
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Projects, projects, recent, current)

    static std::filesystem::path file(const std::filesystem::path& configPath) { return configPath / "projects.json"; }

    void load(const std::filesystem::path& configPath) {
        try {
            std::ifstream in(file(configPath), std::ios::binary);
            if (!in) return;
            std::stringstream ss;
            ss << in.rdbuf();
            nlohmann::json::parse(ss.str()).get_to(*this);
        } catch (...) {}
    }
    void save(const std::filesystem::path& configPath) const {
        try {
            nlohmann::json j;
            nlohmann::to_json(j, *this);
            std::ofstream out(file(configPath), std::ios::binary | std::ios::trunc);
            out << j.dump(2);
        } catch (...) {}
    }

    const Project* current_project() const {
        if (current.empty()) return nullptr;
        auto it = std::find_if(projects.begin(), projects.end(), [&](const Project& p) { return p.path == current; });
        return it == projects.end() ? nullptr : &*it;
    }
    bool has_path(const std::string& path) const {
        return std::any_of(projects.begin(), projects.end(), [&](const Project& p) { return p.path == path; });
    }
    void note_recent(const std::filesystem::path& canvas) {
        const std::string s = to_utf8(canvas);
        std::erase(recent, s);
        recent.insert(recent.begin(), s);
        if (recent.size() > MAX_RECENT) recent.resize(MAX_RECENT);
    }
};

// True when `p` is inside `dir` (or is it).
inline bool is_inside(const std::filesystem::path& p, const std::filesystem::path& dir) {
    std::error_code ec;
    const auto a = std::filesystem::weakly_canonical(p, ec).lexically_normal();
    const auto b = std::filesystem::weakly_canonical(dir, ec).lexically_normal();
    auto ai = a.begin();
    for (auto bi = b.begin(); bi != b.end(); ++bi, ++ai)
        if (ai == a.end() || *ai != *bi) return false;
    return true;
}

// Where a canvas's lobby thumbnail lives. Inside Inkternity's own data folder it
// sits beside the canvas, as it always has. For a canvas anywhere else it is kept
// in <config>/thumbs, so nothing extra is written into the artist's own folders.
inline std::filesystem::path thumb_path(const std::filesystem::path& configPath, const std::filesystem::path& canvas) {
    if (is_inside(canvas.parent_path(), configPath))
        return canvas.parent_path() / (canvas.stem().string() + ".jpg");
    std::error_code ec;
    std::string key = to_utf8(std::filesystem::weakly_canonical(canvas, ec).lexically_normal());
#ifdef _WIN32
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (unsigned char c : key) { h ^= c; h *= 1099511628211ull; }
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.jpg", static_cast<unsigned long long>(h));
    const auto dir = configPath / "thumbs";
    std::filesystem::create_directories(dir, ec);
    return dir / name;
}

}  // namespace Lobby
