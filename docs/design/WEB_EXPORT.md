# WEB_EXPORT.md — export a canvas as a stand-alone web reader (PWA)

**Status:** PROPOSED (2026-12-13). Spike done against one real canvas (`aqs_15`); findings in §3.
No shipping code yet. The spike code is throwaway (§10).
**Owner:** Inkternity client.
**Related:** [DISTRIBUTION.md](DISTRIBUTION.md) (lists a PWA reader as out of scope; this doc
picks it up), [TRANSITIONS.md](TRANSITIONS.md), [PHASE10.md](PHASE10.md) (flip-books),
[PARALLAX-SCENES.md](PARALLAX-SCENES.md), [MOTION-PATH.md](MOTION-PATH.md), [AUDIO.md](AUDIO.md).

## 1. Goal

Give the artist a first-class way to publish a finished canvas: one export produces a folder of
static files that anyone can open in a browser and install as an app. The reader gets reader
mode: the artist's waypoint path, plus free pan, zoom and rotate, because free movement is what
makes an infinite canvas its own form.

Requirements agreed with zynx (2026-12-13):

- Free pan and zoom everywhere, not only along waypoints.
- Phones are a first-class target. PWA is the standard; the same folder must stay repackageable
  (app-store wrapper, zip for itch.io-style hosts).
- Plain static hosting. No reliance on server headers, so no threaded WebAssembly. The eventual
  host is Pintheon (`<host>/ipfs/<cid>/`), so all paths are relative. Pintheon testing is
  deferred until the export path is good.
- Per-subscriber protection (DISTRIBUTION.md) is a later option, not part of version one.
- Interactivity may grow beyond branches and taps; the format must not close that off.

## 2. Approach: compiled scene + small player

The desktop app does the hard work at export time and writes web-ready data. A small player
draws it. The app's C++ is not ported to the browser.

Rejected alternatives:

| Option | Why not |
|---|---|
| Emscripten build of the app | The existing web target is the full editor. Rigs, legacy particles and mypaint are compiled out of it. Large download, needs special headers when threaded, weakest on phones. Kept as a fallback only. |
| Hand-written web renderer for every element | A second renderer for strokes, text and compositing that must match the first forever. |
| Pre-rendered views only | Cannot give free zoom. |
| Game engine (Godot etc.) | Still needs every element re-drawn, plus a heavy engine download. |

## 3. Spike findings (`aqs_15`, 86 MB source file)

What the canvas contains (`--canvas-inventory`):

- 541 mypaint raster pieces (19,532 tiles, about 80 MP painted), 45 vector groups (58,613
  strokes, 159k points), 31 loose strokes, 3 images, 3 rectangles, 5 particle effects.
- 31 layers in 9 folders, 3 deep. Every layer uses normal blending; 2 have reduced opacity.
- 1 flip-book (12 fps, auto, with a motion path), 1 parallax group.
- Zoom span about 2^23 between coarsest and finest element; waypoints span about 2^16.
- No text, rigs, armature, masks, non-normal blend modes or branches. Those need a second
  test canvas.

What the export produced (`--web-export-spike`, 92 s headless):

| Part | Size |
|---|---|
| Raster: 1,442 PNG tiles of 512 px, 5 detail levels | 49.7 MB (full-detail level 33.7 MB) |
| Vector as triangles: 1.6 M triangles | 36.9 MB raw, 12.9 MB gzipped |
| The same vectors as source points | 1.8 MB |
| Images, skins, scene description | 3.1 MB |

What the player showed (plain WebGL2, no dependencies):

- Waypoints and transitions felt right to zynx on desktop and at phone window shapes.
- Double-precision coordinates relative to the first waypoint were enough for this canvas.
- Blur on arrival was a load-order problem, fixed by loading on-screen tiles first and fetching
  the next stop ahead of time. The cost is slightly less smooth transitions on an older
  machine (texture uploads happen during the camera move). zynx: acceptable.
- At the deepest waypoints the player draws 450–500 tiles and over a million triangles per
  frame, because the 541 raster pieces overlap and each brings its own tiles.

## 4. Decisions

1. **Rasters: merge per layer at export.** Bake each layer's raster pieces into one tile pyramid
   per layer (pieces at very different scales stay separate). This is the main lever on tile
   count, memory, overdraw and download size. Tiles are sparse: empty ones are not written.
2. **Vectors: ship points, tessellate in the player.** Triangles cost about 20x the points. The
   player needs a port of `BrushTess::smooth_points` + `create_triangles` (about 250 lines,
   deterministic). A test must compare its output with the app's on real strokes.
3. **Renderer: decide after the second test canvas.** Plain WebGL2 was enough for `aqs_15`
   because it only uses normal blending. Canvases with the other 25 blend modes, nested
   isolated groups and mask clips need either a compositing layer written by hand or CanvasKit
   (Skia's own web build, a few MB, no special headers). The scene format stays
   renderer-neutral either way.
4. **Coordinates: hierarchical, not one global double.** The app uses arbitrary-precision
   numbers and has no zoom limit. Doubles relative to one origin run out around 2^35–2^40 of
   total span. The format should give each element a position relative to a nearby anchor so
   the player's maths stays local.
5. **Phones: letterbox to the authored frame while following waypoints.** Everything outside
   the artist's saved window is blacked out; free movement drops the mask. Prototyped in the
   spike. A separate portrait framing per waypoint is a possible later authoring feature.
6. **Player settings.** Expose quality options (tile detail bias, look-ahead on or off, memory
   cap) so slower devices can trade sharpness for smoothness.

## 5. Element by element

| Element | Export as | Notes |
|---|---|---|
| Vector stroke, vector group | Points + widths + colour | Translucent strokes must not double-darken where they overlap themselves |
| Rectangle, ellipse, polygon | Path outline from Skia at export | Mask shapes clip their whole layer; export as clip data, not artwork |
| Text | Glyph outlines at export | Removes the font dependency; colour emoji need a raster fallback |
| Image | Original PNG/JPEG, tiled when large; SVG as paths | Crop is a rectangle in image space |
| Mypaint raster | Merged tile pyramid per layer (decision 1) | 16-bit source becomes 8-bit, as on screen today |
| 3D armature | Its baked 1024 px image | Already static |
| DragonBones rig | The stored DragonBones files, played by the web runtime | The desktop ignores rig blend modes; the web runtime may not. Runtime state unverified |
| Particles | Open (§8) | Legacy TimelineFX; no known web runtime |
| Waypoint marker, grid, sketch layers | Not exported | Editor-only |

## 6. Reader behaviour the player re-implements

- Camera move between waypoints: both zoom regimes, rotation, easing presets (done in spike).
- Transition chains: auto-advance through transition waypoints with stop time, history that
  skips them (done in spike).
- Flip-books: frame stepping, play styles, auto trigger with size gate (done); motion path
  (not done); tap trigger (not done).
- Parallax: one translation per layer (done).
- Navigation overlay: back button, choice row for branches, skinned and custom-positioned
  buttons (skins exported; overlay not built).
- Audio: per-waypoint clip, loop and stop rules, browser autoplay unlock (not built).
- Tap triggers for rigs, flip-books and particles (not built).

## 7. Things the canvas file does not hold today

The export has to bake these, or the app has to start storing them:

- **Start waypoint.** Reader mode starts from the editor's selected waypoint.
- **Base transition time.** A per-user app setting (default 0.5 s).
- **Waypoint framing on other window shapes.** The app's rule (`DrawCamera::smooth_move_to`)
  looked inverted on reading; the spike used fit-inside and zynx found it right. Confirm
  against the app before calling it faithful.

## 8. Open questions

- **Particles.** Port the TimelineFX legacy runtime to JS, bake loops to sprite sheets, or
  leave out of version one.
- **Vector level of detail.** A million triangles per frame is fine on a desktop GPU; phones
  need decimated meshes or cached tiles for zoomed-out views.
- **Tile format.** PNG is lossless and large. WebP or AVIF could cut raster size substantially;
  not measured.
- **Engine delivery.** Is the player bundled with the desktop app or downloaded at export time?
- **Updates.** A new export gets a new content address. An installed PWA needs a stable
  pointer (IPNS on Pintheon) to find new issues.
- **PWA on a shared `/ipfs/<cid>/` origin.** Install and offline caching untested.
- **iOS.** Install only through Safari's Add to Home Screen, with tighter storage limits.

## 9. Proposed milestones

1. **M1 — format + rasters.** Scene format with hierarchical coordinates; per-layer merged
   tile pyramids; measure size and tile count against the spike numbers.
2. **M2 — vectors.** Points in the export, tessellation in the player, comparison test.
3. **M3 — reader behaviour.** Overlay with skins and branches, audio, motion path, tap
   triggers, letterbox, settings.
4. **M4 — remaining elements.** Shapes, masks, text, rigs, layer opacity as isolated groups,
   blend modes. Needs the second test canvas and the renderer decision.
5. **M5 — packaging.** Manifest, offline cache, icons, export UI in the app, Pintheon test.
6. **Later.** Particles, per-subscriber protection, portrait framings.

## 10. Spike code (throwaway)

- `inkternity --canvas-inventory <canvas> <report.txt>` — what a canvas uses.
- `inkternity --web-export-spike <canvas> <out-dir>` — `src/Export/WebExportSpike.cpp`.
- `tools/web-reader-spike/` — `index.html` + `player.js`; copy into the export folder and
  serve it with any static file server.
