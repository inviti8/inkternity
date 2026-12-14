#pragma once
// SPIKE (web export scoping). Throwaway: dumps a loaded canvas as a folder of
// web-ready data (scene.json + raster tile pyramids + vector meshes) so a small
// browser player can be measured against a real canvas. Not a shipping format.
#include <filesystem>
#include <functional>
#include <string>

class World;

namespace WebExportSpike {
// Returns false on failure. `log` receives progress + the size summary.
bool export_world(World& world, const std::filesystem::path& outDir,
                  const std::function<void(const std::string&)>& log, bool mergeRasters = true,
                  const std::string& forceBakeLayer = {});
// What the site is called (page title, home-screen name). Default "Inkternity canvas".
void set_site_title(const std::string& title);
// The artist's default for phones held upright: turn the site to landscape.
// (The reader can change it in the player's settings.)
void set_site_landscape(bool on);
// A picture (PNG; JPEG where this build reads it) to use as the site's home-screen
// icon in place of the Inkternity one. Cropped to a centred square and resized.
void set_site_icon(const std::filesystem::path& image);
// Packs a finished export folder into one .zip (for hosts that take an upload).
bool zip_folder(const std::filesystem::path& folder, const std::filesystem::path& zipFile,
                const std::function<void(const std::string&)>& log);
// Test aid: write vector strokes as ready-made triangles (the old way) instead of
// as points for the player to tessellate. Used to compare the two.
void set_vectors_as_triangles(bool on);
// Test aid: checks the shape triangulation against Skia on a few awkward shapes.
void run_shape_self_test(const std::function<void(const std::string&)>& log);
}
