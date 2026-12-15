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

### 3.1 Runtime spike S1 (`aqs_16`: one rig, five particle effects)

Done 2026-12-13. The vendored DragonBones and legacy TimelineFX code, plus the desktop app's
own two draw adapters (`src/Skeletal/SkiaDragonBones.cpp`,
`src/CanvasComponents/Particles/LegacyFx*.cpp`), compile unmodified to one single-threaded
WebAssembly module. The adapters are built against a small stand-in for the Skia types they
use (`tools/web-runtime-spike/shim/skia_shim.h`), whose canvas records textured triangles
instead of painting. The player uploads those to WebGL.

- **Result.** The pig rig (27 bones, 3 deforming meshes, 60 fps clips) and the `butterfly1`
  effects play in the browser player. zynx compared against Inkternity: in line with the
  desktop, and by impression smoother than desktop reader mode (not measured).
- **Size.** Module 484 KB (177 KB gzipped) plus a 15 KB loader. The rig's three files and the
  particle library are copied into the export unchanged (5.4 MB for `aqs_16`).
- **Cost.** Simulation under 0.01 ms a frame on the desktop test machine for this canvas.
- **Additive particles.** Particles of one layer are drawn to an off-screen layer and then
  composited, as the app does, so additive sprites add among themselves and not against the
  art below.
- **Vendored fixes needed.** One upstream rapidjson fix in
  `deps/dragonbones/3rdParty/rapidjson/document.h` (an unused assignment operator that newer
  clang rejects); TimelineFX needs `<cstdlib>` force-included.
- **Not covered.** Anim-FX groups that move an effect along a motion path (effects play in
  place); tap-to-play is wired but the test canvas has no "on touch" element; additive
  blending is unverified if `butterfly1` does not use it; phones untested.

### 3.2 M1 progress (`aqs_16`, 2026-12-13)

In the spike exporter (`src/Export/WebExportSpike.cpp`); zynx confirmed the merged and the
masked results against the desktop app.

- **Per-layer raster merge.** Painted pieces adjacent in a layer's stacking order share one
  tile pyramid, in the finest piece's space. A merge ends at any other element, at a pixel-size
  difference over 2x, at a different rotation, or at a memory budget. 553 pieces became 64 tile
  sets; tile files 1,420 to 843; size about the same (50.0 MB against 47.4 MB); 3 pieces
  resampled; export 86 s. Textures held at the heaviest waypoint fell from 823 to 279. 32
  merges ended on rotation: handling rotation would merge more, at the cost of resampling.
- **Coarser levels are halved from the level below**, not redrawn from the pieces. Redrawing
  made the export 4x slower (6 min 10 s).
- **Masks.** Baked into painted pieces during the merge, using the app's rule. On a static
  masked layer, runs of other static elements (strokes, shapes, text, images) are drawn to
  raster through the app's own draw code with the mask applied. Ignored in animated groups.
- **Collapse resolution, first rule.** A baked run uses the finest painted piece or image in
  it; when it holds strokes, shapes or text it is also never coarser than twice the closest
  waypoint view that shows it. Over 16,384 px a side it is refused and exported unmasked with
  a note. Whole-layer baking at one resolution was tried and dropped: real layers span several
  zoom levels (the sky layer asked for 85,936 x 27,391 px).
- **Not yet tested:** baking strokes or shapes (no small masked vector layer in the test
  canvas), inverted masks, several masks on a layer, masks in animated groups.
- **Scene format with anchors:** see 3.4.

### 3.3 Pulled forward from later milestones (2026-12-13)

- **Filled shapes (M5).** Rectangles, polygons and ellipses with a fill are exported as
  flat-colour triangles. Needed early: the `aqs_16` sky backdrop is two filled rectangles,
  and without them the dark canvas colour showed through the painted sky. Not done: shape
  outlines, non-convex polygons (both counted in the export summary), text.
- **Flip-book motion path (M4).** The player ports `MotionPath::sample` / `advance` and the
  draw transform from `DrawingProgramLayerListItem::draw` (rotate and scale about the sampled
  point, start node follows it). Restarts with the flip-book's auto trigger. Checked only by
  screenshots of the one `aqs_16` path (straight, scale 1 to 0, play once); curved paths,
  rotation along the path, loop and ping-pong are untested.
- **Flip-book tap trigger (M4).** A tap inside a tap-triggered flip-book's box restarts it
  (frames and path). The box is the group's bounds; the app tests exact outlines. Checked
  only by switching the `aqs_16` butterfly to tap mode in the browser; no saved canvas with a
  tap-triggered flip-book has been exported yet.
- **Particles on a motion path (M2).** Effects in an Anim-FX group are moved by the group's
  path offset, with the group's on-screen size gate (port of the Anim-FX branch of
  `update_flipbook_playback` and of `drive_anim_fx`; the runtime gains `fx_set_offset`).
  No canvas with such a group was available (zynx: build it, fix bugs if they show up);
  checked only with a group simulated in the browser.

### 3.4 Scene format: anchors (2026-12-13)

How decision 4 is built (zynx agreed to automatic anchors). Scene version 1.

- **The app's world is an exact integer lattice.** `WorldScalar` is a big integer over 2^32,
  with no upper limit. So an anchor can be exact: origin `(x, y) * 2^e` lattice units and a
  unit of `2^e` lattice units, written as `{"e": int, "x": "integer", "y": "integer"}` in
  `scene.anchors`. There is no tree and no rounding between anchors.
- **Every position is `{a, x, y, s, r}`**: anchor index, then offset and scale in that
  anchor's units (elements, waypoint cameras, motion paths, the parallax anchor point, the
  saved view `scene.home`). The exporter reuses the existing anchor closest in scale that
  fits (unit within 2^10, origin within 2^22 units) and otherwise makes a new anchor at the
  element's own position and scale. A merged raster run is written in one anchor; a piece
  that does not fit it starts a new run.
- **The player keeps one working frame**, the frame of one anchor. `rebase(f)` rewrites every
  position in place into anchor `f`'s frame; the difference between two anchors is taken in
  exact integers (BigInt) and only then turned into a double. Anything too far to express
  gets scale 0 and is never drawn.
- **Choosing the frame.** A waypoint move runs in the frame of its finer end. While the
  reader moves freely, the player hops to the best-fitting anchor once the camera is more
  than 2^9 from the current anchor's scale or 2^21 units from its origin.
- **Known limit, not yet handled.** Transforms reach the GPU as 32-bit floats. A coarse
  element seen from very deep (its edge inside the view at 2^24 or more times its own pixel
  size) can sit visibly off. Fix when a canvas needs it: clip such elements to the screen in
  double precision before upload.
- **Not in this step:** stable IDs, the resource table with content-hashed names (both
  wanted by events and by packaging, M6).

### 3.5 Group opacity and blend modes: done in the player, not by collapsing (2026-12-14)

This replaces the collapse half of decision 7. Baking a group to one raster has a hard size
limit (a sky layer of `aqs_16` would have needed 85,936 x 27,391 px) and turns its vectors
into pixels. The player instead does what the app does: a layer or folder with opacity below
1 (and more than one element) or a supported blend mode is drawn into an off-screen target
and laid down in one go. Exact at any zoom, no size limit, works inside animated groups, and
nothing is rasterised. Cost: one full-screen pass per such group that is on screen.

- Blend modes done on the GPU: plus, screen, multiply (multiply is exact over an opaque
  backdrop, which the canvas background always gives at the top level). Other modes still
  draw as normal, with the export note.
- Masks are still baked at export (decision 8).
- Checked on `aqs_16`: its one translucent multi-element layer draws pixel-identical to
  before (its elements do not overlap). No canvas with overlapping translucent elements or
  with blend modes has been exported yet.

### 3.6 M3: vector strokes as points (2026-12-14)

- **Export.** A stroke or vector group is written as its points (`mesh/*.pts`: stroke count,
  six floats of placement per stroke, then x, y, width per point) with batches that name
  stroke ranges. `tri-mesh` on the command line writes ready-made triangles as before, for
  comparison.
- **Player.** The triangles are built by the app's own `BrushStrokeTessellation.cpp`, compiled
  unmodified into the runtime module (`tools/web-runtime-spike/tess.cpp`; the module grew
  from 485 to 525 KB). No second implementation to keep in step.
- **`aqs_16`:** 36.9 MB of triangles became 3.1 MB of points; the whole export went from about
  96 MB to 62 MB. Building 1.19 million triangles from 42,039 strokes took about 0.2 s on the
  desktop test machine. Six waypoint views against the triangle export: four identical, one
  differs in 2 pixels, one only in the animated rig.
- **Not done.** Tessellation runs on the main thread when a group first comes into view (one
  hitch per group; untested on a phone; a worker or a per-frame budget would remove it).
  1.4 MB of the 3.1 MB is the per-stroke placement and could be packed tighter. Level of
  detail (fewer triangles when zoomed out) is not used; the app has it.

### 3.7 M4: reader behaviour (2026-12-14)

- **Navigation overlay** (port of `render_reader_branch_overlay`): a back button bottom-left
  while there is history; one button per way forward, in a centred bottom row or at the
  artist's custom position. A button wears the skin, size and position of the next stop it
  leads to (through transition waypoints); without a skin it is a labelled box. Nothing is
  shown at a transition waypoint. Built from page elements over the canvas, not drawn in GL.
- **Sizing rule (new, web only).** The app sizes buttons in its own window pixels. On the web
  they are scaled to the artist's frame, taking the authoring window as 1440 px wide
  (`UI_REF_WIDTH`), with a 44 px minimum for touch; custom positions are relative to the
  frame. The real authoring UI scale is not in the file: to be confirmed against the app.
- **Audio** (AUDIO.md rule): clips are copied to `fx/`; on every arrival the player stops the
  current clip and starts the one that applies (own clip, else inherited through the first
  incoming edge, else silence). Sound waits for the reader's first touch where the browser
  demands it. Untested: no exported canvas has a clip yet.
- **Settings** (decision 6), kept between visits: sound, keep the artist's framing, detail
  (tile level bias), memory (tile cap), load the next view early, show statistics.

### 3.75 M5: shapes and text (2026-12-14)

- **Shapes.** Any rectangle, polygon or ellipse fill is triangulated: Skia rewrites the path
  as contours that do not cross, holes are found by containment, `earcut.hpp` (already in
  `include/`) makes the triangles. An outline is turned into the area it covers by Skia's own
  stroking (`FillPathWithPaint`, round caps, default joins) and triangulated the same way,
  drawn after the fill. Still flat-colour vector meshes, sharp at any zoom.
- **Self-test** (`shape-test` on the command line): star, L shape, curved blob, ellipse and
  a self-crossing bow tie, each as fill and as outline, compared pixel by pixel with Skia
  drawing the same path. Straight-edged cases match exactly; curved ones differ in at most
  102 of 12,000 to 37,000 filled pixels (edge pixels, from cutting curves into segments).
  No real canvas with an outlined or non-convex shape has been exported yet.
- **Text.** A text box is drawn by the app's own text code into a tile pyramid (the
  `bake_layer` path): sharp at the waypoint views that show it, soft when zoomed far past
  them. Untested: no exported canvas has text, and whether fonts load in the headless
  export is unknown. Text as glyph outlines (sharp at any zoom) is the later improvement.

### 3.8 Publishing path: a static site on GitHub Pages (zynx, 2026-12-14)

Pintheon will not be ready in the short term. The first publishing path is a plain static
site: the export is a folder of files that any static host serves, and a published CI
workflow should make putting it on GitHub Pages simple for an artist. To design in M6. Known
constraints to design around: GitHub rejects files over 100 MB and Pages sites are limited
to about 1 GB with a soft monthly bandwidth limit; a Pages site from a free account's
repository is public, so this path cannot protect content per subscriber.

### 3.9 M6: packaging and publishing (2026-12-14)

Decided with zynx: artists publish from their **own** GitHub account (creating one is an
accepted requirement); the app drives `gh` and `git`, downloading them when missing (see below);
the first path is public-only; a plain folder / zip export ships alongside. Hosting under
the inviti8 organisation was rejected: it needs an upload service of ours, puts other
people's content and its takedowns on the organisation, and shares one traffic allowance.

**Packaging (built).** Every export is a complete static site:

- the player (`index.html`, `player.js`, `ink-runtime.js/.wasm`, icons), shipped with the app
  in `assets/data/web-player/` and copied in; the page title is the canvas name;
- `manifest.webmanifest` (installable, full screen);
- `sw.js`, written with the export's build id: caches the page and whatever the reader has
  seen; a new export gets a new cache. "Save for offline" in the player's settings fetches
  everything listed in `files.json`;
- `files.json`: every file with its size (the resource table, without content hashes yet);
- `.nojekyll`, so GitHub Pages serves the folder untouched;
- `zip` on the command line packs the folder into `<folder>.zip`.

Exporting again into an earlier export clears its content folders first. The export warns
when a file passes 100 MB or the site passes 1 GB.

**Publish to GitHub (built, command line only; `src/Export/WebPublish.*`).**

Revised 2026-12-14: the app does not talk to GitHub's API itself. That needed an OAuth App
registered by inviti8, and uploading file by file ran into GitHub's request throttle.
Instead it runs two outside tools, the way C2PA runs the `stellar` CLI:

- `gh` (GitHub's command-line tool) signs in, creates the repository, turns on Pages;
- `git` uploads: one push, no per-file limit, only changed files travel.

Each is used from the system when installed. Otherwise it is downloaded into
`<config>/web-publish/tools/`: `gh` from its GitHub release on every platform (14 MB), and
on Windows the portable MinGit (48 MB download, 113 MB unpacked). macOS and Linux are
expected to have git; if not, the artist is told the one step to install it.

`inkternity --web-publish <site-folder> [check] [name=<repo>] [title=<text>]`

1. *Tools.* Found or downloaded.
2. *Sign in.* If `gh` is not signed in, `gh auth login --web` runs; the app shows the
   one-time code and opens `github.com/login/device`. `gh` keeps the sign-in in the
   system's credential store, so later publishes do not ask again.
3. *Repository.* `<account>/<name>`, public, created if missing and marked with the topic
   `inkternity-site`. An existing repository without that topic is never written to.
4. *Upload.* The folder becomes the whole content of branch `main` as a single commit with
   no history, force-pushed, so the repository does not grow with every publish. The git
   data lives in `<config>/web-publish/repos/`, not in the export folder. The sign-in
   reaches git through the environment of the one push process; nothing is written to the
   artist's git settings by this code.
5. *Pages.* Switched on through `gh api` (serve `main` from the root, no workflow); the app
   waits up to five minutes for the build and reports `https://<account>.github.io/<name>/`.

`check` only looks (tools, sign-in, repository) and changes nothing.

Checked so far: `check` against real tools; the git steps against a local repository
(924 files, 59 MB, 7 s to prepare); both downloads unpack to the expected layout on
Windows. Not yet run: a real publish, the sign-in step, the downloaded-tools path inside
the app, macOS and Linux.

**In the app (built).** File > Export > Export for Web opens a dialog: title, "Landscape on
phones", home-screen icon, then Save as zip, Save as folder, or Publish to GitHub with a
site name. The choices are remembered per canvas in `<config>/web-publish/canvases.json`,
so publishing again goes to the same site.

- The export runs in a second copy of the program on the *saved* file
  (`src/Export/WebExportJob.*`), so the open canvas is untouched and the window stays
  responsive. The dialog shows status, the sign-in code and upload progress.
  `inkternity --web-export <canvas> <folder | file.zip | github>` runs the same job.
- Zip and Publish build the site in `<config>/web-publish/sites/<name>/`.
- Icon: a picture the artist chooses, else their profile picture (256 px, enlarged), else
  the Inkternity icon. Cropped to a centred square, written at 192 and 512 px.
- Landscape: the artist's default (`scene.orientation`, manifest `orientation`). The player
  has an "Always landscape" setting; on an upright screen it turns the whole stage a
  quarter with CSS and remaps touch input, since browsers only lock orientation in full
  screen. A guided view is fitted again whenever the window changes shape.
- The player offers "Add to home screen" (the browser's install prompt; Share-menu
  instructions on iPhone) and says that "Save for offline" keeps the site inside the
  browser, not among the phone's files.

Open points:

- **Cancel.** A running export or publish cannot be stopped from the dialog.
- **Updates and readers.** A new publish replaces the site; readers with the old version
  cached get the new one on their next visit while online.
- **Sign out / switch account.** Not offered yet (`gh auth logout` does it).
- **Size.** GitHub refuses files over 100 MB and asks that Pages sites stay under 1 GB;
  the export warns about both.
- **Gallery.** An opt-in list of published sites on an inviti8 page: not started.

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
7. *(Superseded in part by 3.5: groups are composited in the player, not collapsed.)*
   **Advanced static groups are collapsed at export; blend modes are ignored in the first
   version** (zynx, 2026-12-13). A folder that is not animated is flattened at export, so the
   player never composites a nested group. Blend modes other than normal are drawn as normal
   everywhere, with a warning at export; supporting them is a later step. Animated groups
   (flip-book, parallax, Anim-FX, anything holding a rig or particles) are never collapsed;
   inside them the player draws with normal blending only. Consequences to accept:
   - Vector strokes inside a collapsed group become raster at the baked resolution and no
     longer stay sharp at unlimited zoom. Plain groups are not collapsed, so their vectors
     stay vector.
   - Collapsing rasterises the vectors in the group (zynx, 2026-12-13). Raster is also the
     cheaper thing to draw, so there is no performance reason to keep them.
   - Exception: a group whose vectors span a wide zoom range cannot be baked at one
     resolution without either an enormous image or blur when zoomed in. The export warns,
     leaves that group un-collapsed and ignores its blend mode or mask. (The threshold is
     part of "Collapse resolution", §8.)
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
   **Confirmed by spike S1 (2026-12-13), see §3.1.** This is the route.

## 5. Element by element

| Element | Export as | Notes |
|---|---|---|
| Vector stroke, vector group | Points + widths + colour | Translucent strokes must not double-darken where they overlap themselves |
| Rectangle, ellipse, polygon | Path outline from Skia at export | Mask shapes clip their whole layer; export as clip data, not artwork |
| Text | Glyph outlines at export | Removes the font dependency; colour emoji need a raster fallback |
| Image | Original PNG/JPEG, tiled when large; SVG as paths | Crop is a rectangle in image space |
| Mypaint raster | Merged tile pyramid per layer (decision 1) | 16-bit source becomes 8-bit, as on screen today |
| 3D armature | Not exported | A drawing reference, not content (zynx, 2026-12-13) |
| DragonBones rig | The stored DragonBones files, simulated by the vendored core in WebAssembly (decision 9) | Fallback: the DragonBones JavaScript runtime, state unverified |
| Particles | The stored `.eff` library, simulated by the vendored TimelineFX in WebAssembly (decision 9) | Additive sprites over artwork; up to 5000 particles per effect |
| Advanced static group, masked static content | One tile pyramid (decisions 7, 8) | Vectors inside become raster |
| Waypoint marker, grid, sketch layers | Not exported | Editor-only |

## 6. Reader behaviour the player re-implements

- Camera move between waypoints: both zoom regimes, rotation, easing presets (done in spike).
- Transition chains: auto-advance through transition waypoints with stop time, history that
  skips them (done in spike).
- Flip-books: frame stepping, play styles, auto trigger with size gate (done); motion path
  (done, see 3.3); tap trigger (done, see 3.3).
- Parallax: one translation per layer (done).
- Navigation overlay: back button, choice row for branches, skinned and custom-positioned
  buttons (done, see 3.7).
- Audio: per-waypoint clip, loop and stop rules, browser autoplay unlock (built, untested).
- Tap triggers for rigs, flip-books and particles (built; only flip-books tried).

## 7. Things the canvas file does not hold today

The export has to bake these, or the app has to start storing them:

- **Start waypoint.** Reader mode starts from the editor's selected waypoint.
- **Base transition time.** A per-user app setting (default 0.5 s).
- **Waypoint framing on other window shapes.** The app's rule (`DrawCamera::smooth_move_to`)
  looked inverted on reading; the spike used fit-inside and zynx found it right. Confirm
  against the app before calling it faithful.

## 8. Open questions

- **Rigs and particles on phones.** S1 answered the desktop question (§3.1). Phone frame rate
  with the test canvas is still unmeasured.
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

1. **S1 — runtime spike. DONE** (§3.1). Rigs and particles through a WebAssembly build of the
   vendored runtimes, on the test canvas with the first of zynx's rigged characters.
2. **M1 — format + rasters + collapse.** Scene format with hierarchical coordinates; per-layer
   merged tile pyramids; collapse of advanced static groups and static masks, with an export
   report; measure size and tile count against the spike numbers.
3. **M2 — rigs and particles.** Productionise whatever S1 proves, including auto and tap
   triggers and Anim-FX motion paths.
4. **M3 — vectors.** Points in the export, tessellation in the player, comparison test.
5. **M4 — reader behaviour.** Overlay with skins and branches, audio, flip-book motion path,
   letterbox, settings.
6. **M5 — remaining elements.** Shapes, text. (3D armatures are reference elements and are
   left out of the export.)
7. **M6 — packaging.** Manifest, offline cache, icons, export UI in the app, Pintheon test.
8. **Later.** Per-subscriber protection, portrait framings.

## 10. Spike code (throwaway)

- `inkternity --canvas-inventory <canvas> <report.txt>` — what a canvas uses.
- `inkternity --web-export-spike <canvas> <out-dir>` — `src/Export/WebExportSpike.cpp`.
- `assets/data/web-player/` (was `tools/web-reader-spike/`) — `index.html` + `player.js`; copy into the export folder and
  serve it with any static file server.
- `tools/web-runtime-spike/` — the WebAssembly module (`runtime.cpp`, the Skia stand-in, and
  `build.sh`, which needs the Emscripten SDK). Copy `ink-runtime.js` and `ink-runtime.wasm`
  from `build/web-runtime-spike/` into the export folder beside the player.

### Stale files after a republish (fixed 2026-12-15)

Reported as "high-resolution images do not load in Edge". Cause: the offline cache answered
cache-first for everything, tiles are named by position (`c0_L0_0_0.png`, same name, other
content after the canvas changes), and the cache's install step could be fed by the
browser's own short-lived copy. A browser that had seen an earlier export mixed its page
and scene with the new export's files, for more than one visit.

Now: the export stamps its build id into `index.html`; the player asks for every file as
`<file>?v=<build>`; the service worker fetches the page network-first (`no-cache`) and
fills its shell with `cache: 'reload'`. A tile that fails to load is retried twice.

Checked with a kept Edge profile against a local server: the released player showed the
old scene for two visits after a republish; the fixed one showed the new scene on the
first visit. A browser still holding the old player needs one more visit, or its site data
cleared.
