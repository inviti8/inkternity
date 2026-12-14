# WEB_EXPORT.md — export a canvas as a stand-alone web reader (PWA)

**Status:** PROPOSED (2026-12-13, revised same day after review). Spike done against one real canvas (`aqs_15`); findings in §3.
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
3. **Renderer: plain WebGL2.** Decisions 7 and 8 remove blend modes, isolated groups and
   mask clips from what the player has to draw (blend modes are ignored in the first
   version), so the Skia web build (CanvasKit) is not needed. The scene format stays renderer-neutral in case that changes.
4. **Coordinates: hierarchical, not one global double.** The app uses arbitrary-precision
   numbers and has no zoom limit. Doubles relative to one origin run out around 2^35–2^40 of
   total span. The format should give each element a position relative to a nearby anchor so
   the player's maths stays local.
5. **Phones: letterbox to the authored frame while following waypoints.** Everything outside
   the artist's saved window is blacked out; free movement drops the mask. Prototyped in the
   spike. A separate portrait framing per waypoint is a possible later authoring feature.
6. **Player settings.** Expose quality options (tile detail bias, look-ahead on or off, memory
   cap) so slower devices can trade sharpness for smoothness.
7. **Advanced static groups are collapsed at export; blend modes are ignored in the first
   version** (zynx, 2026-12-13). A folder that is not animated is flattened at export, so the
   player never composites a nested group. Blend modes other than normal are drawn as normal
   everywhere, with a warning at export; supporting them is a later step. Animated groups
   (flip-book, parallax, Anim-FX, anything holding a rig or particles) are never collapsed;
   inside them the player draws with normal blending only. Consequences to accept:
   - Vector strokes inside a collapsed group become raster at the baked resolution and no
     longer stay sharp at unlimited zoom. Plain groups are not collapsed, so their vectors
     stay vector.
   - Open: whether collapsing rasterises the vectors in the group, or merges only its raster
     pieces and keeps vectors as vectors where their stacking order allows it.
   - The export should tell the artist what it collapsed and what it ignored.
8. **Masks follow the same rule.** A mask on static content is applied during the collapse.
   A mask inside an animated group is ignored, with a warning at export.
9. **Rigs and particles are priorities for the first version** (zynx, 2026-12-13), ahead of
   text, shapes and packaging. Proposed route for both, to be proven by a spike (§8): compile
   the two runtimes the app already vendors (`deps/dragonbones` core and
   `deps/timelinefx_legacy`, each about 11k lines of plain C++ with no platform dependencies)
   into one small single-threaded WebAssembly module that only simulates. Each frame it hands
   the player vertex and sprite lists, and the player draws them. That keeps web playback
   identical to the desktop by construction and avoids both a JavaScript port of TimelineFX
   and a dependency on the DragonBones JavaScript runtime.

## 5. Element by element

| Element | Export as | Notes |
|---|---|---|
| Vector stroke, vector group | Points + widths + colour | Translucent strokes must not double-darken where they overlap themselves |
| Rectangle, ellipse, polygon | Path outline from Skia at export | Mask shapes clip their whole layer; export as clip data, not artwork |
| Text | Glyph outlines at export | Removes the font dependency; colour emoji need a raster fallback |
| Image | Original PNG/JPEG, tiled when large; SVG as paths | Crop is a rectangle in image space |
| Mypaint raster | Merged tile pyramid per layer (decision 1) | 16-bit source becomes 8-bit, as on screen today |
| 3D armature | Its baked 1024 px image | Already static |
| DragonBones rig | The stored DragonBones files, simulated by the vendored core in WebAssembly (decision 9) | Fallback: the DragonBones JavaScript runtime, state unverified |
| Particles | The stored `.eff` library, simulated by the vendored TimelineFX in WebAssembly (decision 9) | Additive sprites over artwork; up to 5000 particles per effect |
| Advanced static group, masked static content | One tile pyramid (decisions 7, 8) | Vectors inside become raster |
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

- **Runtime spike (rigs + particles).** Does the vendored C++ build to WebAssembly without
  threads, how big is the module, and does a phone keep frame rate with the test canvas's
  rigs and five particle effects? Needs the Emscripten SDK locally (a small build; Skia is not
  involved). Fallbacks if it fails: the DragonBones JavaScript runtime for rigs; baked sprite
  loops for particles.
- **Collapse resolution.** What resolution a collapsed group is baked at when it spans a wide
  zoom range (finest piece, capped, or banded by scale).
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

Revised 2026-12-13 after zynx's review: rigs and particles moved up; blend modes and masks
replaced by the collapse rule.

1. **S1 — runtime spike.** Rigs and particles through a WebAssembly build of the vendored
   runtimes, on the test canvas with zynx's two new rigged characters. Decides decision 9.
2. **M1 — format + rasters + collapse.** Scene format with hierarchical coordinates; per-layer
   merged tile pyramids; collapse of advanced static groups and static masks, with an export
   report; measure size and tile count against the spike numbers.
3. **M2 — rigs and particles.** Productionise whatever S1 proves, including auto and tap
   triggers and Anim-FX motion paths.
4. **M3 — vectors.** Points in the export, tessellation in the player, comparison test.
5. **M4 — reader behaviour.** Overlay with skins and branches, audio, flip-book motion path,
   letterbox, settings.
6. **M5 — remaining elements.** Shapes, text, armature image.
7. **M6 — packaging.** Manifest, offline cache, icons, export UI in the app, Pintheon test.
8. **Later.** Per-subscriber protection, portrait framings.

## 10. Spike code (throwaway)

- `inkternity --canvas-inventory <canvas> <report.txt>` — what a canvas uses.
- `inkternity --web-export-spike <canvas> <out-dir>` — `src/Export/WebExportSpike.cpp`.
- `tools/web-reader-spike/` — `index.html` + `player.js`; copy into the export folder and
  serve it with any static file server.
