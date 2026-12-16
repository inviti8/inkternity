<div align="center">
	<img alt="Inkternity Logo" src="logo.svg" width=150/>
	<h3>Comics on an infinite, infinitely zoomable canvas</h3>
	<p>
		<a href="docs/MANUAL.md">📕 Usage Manual</a> -
		<a href="docs/BUILDING.md">⚒️ Build Manual</a> -
		<a href="docs/design/PHASE1.md">🗺️ Phase 1 Design</a>
	</p>
	<p>
		<a href="LICENSE"><img alt="BUSL-1.1 License" src="https://img.shields.io/badge/license-BUSL--1.1-blue"/></a>
	</p>
</div>

## Inkternity

Inkternity is an infinite-canvas app for **producing and reading comics**. The canvas has no zoom-in or zoom-out limit, so a comic can range from a wide map of an entire story down to per-panel ink detail without crossing a tile boundary or losing context.

On top of that canvas Inkternity adds a directed *waypoint graph* that captures reading order: each waypoint is a named camera + framing snapshot, and edges between waypoints define the path a reader follows. Branching panels give multiple outgoing edges, which the reader navigates through skinnable per-waypoint nav buttons.

### A fork of InfiniPaint

Inkternity is a fork of [ErrorAtLine0/infinipaint](https://github.com/ErrorAtLine0/infinipaint) — the infinite-canvas drawing app it inherits everything else from. The canvas, the rendering pipeline, layers, collaboration, the file format, the existing tool set: all of it is InfiniPaint's work. Inkternity layers a comic-production workflow on top.

Inkternity and upstream InfiniPaint diverged in 2026: upstream is now GPL-3.0, Inkternity is BUSL-1.1 (with a 2029 transition to AGPL-3.0). See the License section below + `NOTICE` for the lineage and the MIT-era code Inkternity carries from before the divergence.

Files saved by Inkternity use the `.inkternity` extension; existing `.infpnt` files from InfiniPaint load read-only-on-disk, and the next save migrates them to `.inkternity` (the original `.infpnt` is left in place — no destructive auto-rename).

## What Inkternity adds on top of InfiniPaint

- **Waypoints** — droppable canvas markers that capture camera state, panel framing, and a position in a directed reading graph
- **Tree-view editor** — collapsible side panel for connecting waypoints into a reading order with optional branches; bidirectional sync with the canvas
- **Reader mode** — chrome-free presentation that follows the waypoint graph; arrow-key navigation; per-branch choice UI; per-waypoint speed multipliers and easing
- **Transitions** — waypoints can be flagged as transition points so the reader auto-advances through them, building cinematic camera moves between story beats
- **Frame animation** — author flipbook-style animations inline with the comic: a Next Frame button snap-pans the camera one viewport along a chosen axis (auto-wiring the chain edge on the next dropped waypoint), and a Copy Frame button rasterises the previous frame's active-layer pixels and pastes them at the live view as a regular image (transformable, erasable, hideable). Playback runs through the existing transition + stop-time machinery
- **Per-waypoint audio cues** — attach an mp3 to a waypoint (drag the file onto the canvas while the waypoint is selected) and reader mode plays it on arrival, looping if asked. Audio continues across waypoint transitions until the reader lands on a new audio-bearing waypoint (hard-cuts to the new clip) or a "stop audio" anchor waypoint (silence). Cumulative 30 MB cap per canvas, dedup-aware. Author mode is unconditionally silent
- **Events** — named events connect the story's moving parts in reader mode: waypoints fire them on arrival or leaving, rigs fire them when tapped or when an animation ends, and rigs, particle effects, flip-books, sounds and even navigation ("bring the reader here") react. A tap on a character can play an animation, a sound, or act as a branch choice
- **Export to GitHub (web export)** — publish the canvas as a small stand-alone web site (installable, works offline) that plays the whole waypoint sequence in a phone or desktop browser. It goes straight to GitHub Pages in your own account; the same site can also be saved as a folder or a zip
- **Waypoint skins** — capture a rectangle of the canvas (`ButtonSelectTool`) as a waypoint's skin, used as the artwork for nav buttons in reader mode and as node visuals in the tree view
- **Pixel (raster) brushes** — curated set built on [libmypaint](https://github.com/mypaint/libmypaint) (Sharp / Textured categories: technical pen, fine inker, brush pen, fine/broad markers, wet ink, pencil) with persistent tile data per layer
- **Brush customization + saved presets** — tune any libmypaint parameter (size, opacity, smudge, jitter, dabs, tracking, pressure curves…), capture a square icon from the canvas, and save the tuned brush to a per-user library
- **Stroke vectorize** — drag a rect over recorded libmypaint strokes on the layer you're editing to convert them into editable vector beziers
- **Parallax layers (multiplane camera)** — give any layer a depth and panning produces true multiplane parallax: near layers slide past, far layers crawl. Zoom stays uniform and infinite; depth edits are undoable and never move the layer at the moment you set them. Draw a cloud per layer and pan through a sky with real depth
- **Flip-book layer groups + motion paths** — turn a layer folder into an animation: each child layer is a frame, played one at a time with tunable fps, play style (once / loop / ping-pong) and trigger (auto-on-view / on-touch, mirroring the particle modes), invert direction, and an editing onion skin that ghosts the frames below/above the one you're on. Playback runs in reader mode (with a drawing-mode Preview toggle for timing). A group can also **travel a drawn bezier motion path** as it plays — draw and curve the path like a shape, then per node set the leg's duration in seconds, a scale, easing, and a rotation-along-tangent factor (orient to the curve), all tweened; the path has its own play style so the frames can loop while the body strides the path once. A fourth Folder Mode, **Anim-FX**, sends the particle effects inside a folder travelling that same motion-path type with real secondary motion — the emitter moves while its particles trail behind (embers off a moving torch, a comet, a magic sweep), with multiple effects keeping their painted arrangement. Folder Mode (Normal / Parallax Scene / Flip-Book / Anim-FX) is one dropdown since a folder is at most one; nest to combine
- **Flatten Layer** — bake the entire active layer (ink, vector strokes, shapes, text, images) into one raster object. Collapses hundreds of strokes into a single component when a layer is done — the perf answer for dense crosshatching and for heavy parallax layers. Pixel detail stays crisp (zoom in first to keep vector detail); size cap adjustable in Settings → General. Large flattened projects benefit from the GPU resource cache budget setting (Settings → General)
- **Merge Down** — losslessly move a layer's contents into the layer below (vector stays vector, text stays editable, ink stays erasable) and drop the emptied layer. Refuses with an explanation rather than silently changing how the art composites
- **Stylus-friendly layer rows** — one-tap buttons on every layer/folder row (no precise row-click or double-click needed with a pen): **Select** (also reaches a folder's mode settings), **Up/Down** to reorder in place, and **Duplicate** — a true deep copy carrying all content, blend/alpha, parallax depth, and a folder's mode + motion path + whole subtree
- **Particle effects (TimelineFX)** — import a `.eff` effect library (authored in the external [TimelineFX editor](https://www.rigzsoft.co.uk/) — File ▸ Import FX Library, or drag-drop), pick an effect from the FX Library panel, and paint instances onto the canvas with the particle brush (size + rate sliders, plus a "play on touch" toggle): rain, snow, embers, dust, magic, explosions. Each placement plays in author mode and animates in reader mode, moves/scales/rotates like any object, inherits its layer's parallax depth, and honors the effect's own Continuous/Finite setting — looping effects run while visible; one-shots play when they come into view (across parallax layers and reader-mode waypoint navigation) or on touch. Rendered faithfully through a Skia port of the legacy TimelineFX runtime (per-sprite tint + additive blending, animated sprite-sheets). The library — including its textures — is embedded once in the save and shared by every placement; host-authored in collaborative sessions
- **2D skeletal animated imports (DragonBones)** — import a rigged 2D character (a DragonBones `…_ske.json` with its `…_tex.json`/`…_tex.png` atlas — File ▸ Import ▸ *Import 2D Skeletal Rig*, or drag-drop) as a **live, animated component** on a layer, rendered through an embedded DragonBones runtime + a Skia adapter (bones, nested armatures, mesh deformation / skinning). Playback reuses the particle trigger convention: **Auto** loops the clip, or **Play on touch** rests the rig until a reader-mode tap plays it once; a per-rig **clip picker** chooses which animation runs. The clip/collision box grows with the pose so a jump or reach is never clipped. The rig's three source files are embedded in the save (net-synced, deduped), so the animation travels with the file. Round-trips with an external rigging tool ([SkelForm](https://skelform.org/)): build a character as a **layer group** in Inkternity and **Export PSD** (File ▸ Export ▸ *Export PSD*) — a layered `.psd` with the selection wrapped in a single group (SkelForm imports grouped layers), one layer per Inkternity layer, blend modes mapped and nested folders preserved as nested groups — rig/animate it in SkelForm, then bring it back as a live rig. **Re-skin** hot-swaps a rig's texture atlas (mix-and-match) for texture-only re-art without re-rigging
- **3D reference figures (armature poser)** — drop a posable humanoid mannequin on the canvas from the top toolbar and double-click to open a lightweight 3D editor: orbit/pan/zoom camera tools, lighting, joint posing with on-screen red/green/blue rotate handles plus **drag-to-move IK** (pull a hand or foot and the limb follows; move the hips with the feet planted), pose undo/redo, left/right **mirror**, optional joint limits, and **Pose from Image** (pick a photo of a person and the figure takes that pose — runs on your own machine via a helper downloaded on first use), a height slider plus shape-key sliders (gender, build, head/eye/nose/mouth shape, expressions), per-material colors, and an adjustable FOV with a perspective⇄orthographic lens toggle. Bake captures the posed figure to the canvas as a re-editable image (double-click any time to re-pose). **Load Model** imports your own glTF/`.glb` — a skeleton matching the built-in rig loads fully posable, anything else loads as a flattened static reference mesh; the model is embedded in the save so it travels with the file. Simple flat shading for now (no textures or animation; Draco-compressed files are rejected with a re-export hint). **Reusable per-user presets**: save a **Character** (body look) or a **Scene** (camera+light+lens) and apply it across any file from a thumbnailed tile list. Inkternity's first 3D subsystem, built on a raw-GL pass composited back through Skia
- **AI reangle (style-preserving camera turn)** — pick a character drawing, open the orbit editor, and turn the camera a little *without redrawing*: the linework is captured, a rough 3D proxy is reconstructed on a warmed GPU, and your original pixels are re-projected onto it at the new angle. The drawing is moved, never regenerated — your style is preserved exactly. Runs on a self-hosted AI service (hvym-img-tools), not a third-party cloud
- **AI 3D reference (sketch → orbitable mesh)** — turn a rough sketch into an untextured, orbitable 3D reference to draw over; it lands on its own layer above your drawing, shaded gray from surface normals, and you keep drawing while you orbit it. Same self-hosted service
- **AI warm-time billing (wallet-native)** — the AI tools bill for GPU *warm time* rather than per image, paid peer-to-peer in USDC from your own self-custodied Stellar wallet (the same DevKeys wallet C2PA uses). Toggle **AI inference** in the top bar; a one-time consent card shows the rate (about $0.05/min) and then each warm window is bought automatically via an on-chain x402 pay-per-window handshake as you work. No accounts, no fiat, no server-held balance, no free tier — crypto-rails-gated exactly like verifiable publishing
- **Artist avatar** — capture a 256×256 square from the canvas; a downscaled 64×64 broadcasts to peers and renders above their remote cursor during collaboration
- **Subscription hosting** — alongside ephemeral collab lobbies, a canvas with portal-issued metadata (or dev keys) can be published under a stable share code; subscribers join read-only as live viewers
- **Verifiable publishing (C2PA + Heavymeta on-chain trust)** — opt-in provenance for exported canvases. Enable via Settings → Verifiable publishing; the gateway generates a self-signed Ed25519 X.509 CA, walks the artist through a one-time on-chain registration via the Heavymeta portal + `hvym-cert-registry` Soroban contract, and from then on every PNG/JPG/WEBP export carries a signed C2PA manifest. Re-opening a signed file in Inkternity surfaces a "Provenance signature verifies" toast; tampered files toast red. Rotation + revocation are buttons in the same panel. Crypto-averse by default: the entire surface is hidden behind the toggle, the word "Stellar" stays inside a "Show advanced" disclosure

## Inherited from InfiniPaint

- Infinite canvas, infinite zoom (no zoom limit until memory)
- Online collaborative lobbies — text chat, see-each-other-draw, jump-to-player
- Graphics tablet support with pressure sensitivity
- Layers with blend modes
- Saveable color palettes; right-click quick menu (color swap, canvas rotate)
- Undo / redo
- PNG / JPG / WEBP / SVG export of canvas regions
- Transform (move, scale, rotate) selections (rectangle / lasso select)
- Embed PNG and JPEG images on the canvas
- Hide UI with Tab; remappable keybinds; custom UI themes
- Square grids on the canvas as drawing guides
- Rich-text textboxes (bold, italics, underline, fonts, color, alignment, direction)
- Shape tools: rectangle (with **editable Polygon mode** — draggable corners, Add Point to grow N-gons, and **selective bezier curves** per node with smooth/cusp tangents), ellipse (**shearable/skewable** for circles in perspective), line
- **Shape masks** — flag any shape (rect / polygon / ellipse) as a mask to clip a layer's content to it (or invert to knock holes); ideal for comic panels. Composes (union / donut), shows red-dashed on the active layer only, and bakes into the image on Flatten
- Other tools: eye-dropper, edit cursor
- Copy/paste between canvases and tabs
- Drop arbitrary files onto the canvas

## Installation

Inkternity is under active development. Phase 1 (waypoint graph, reader mode, tree view), Phase 2 (transitions + per-waypoint timing), Phase 3 (brush customization, saved-preset library, artist avatars), Phase 4 (parallax layers + generalized flatten), Phase 5 (TimelineFX particle effects), Phase 5.5 (render-performance pass for large multi-section projects), Phase 6 (editable polygons + shearable ellipses), Phase 7 (shape masks), Phase 8 (selective bezier curves on polygon nodes), Phase 9 (lightweight 3D armature poser + external glTF/`.glb` reference-model loading), and 2D skeletal animated imports (DragonBones rig import + playback, group→PSD export, atlas re-skin) have all landed; release-candidate installers are produced from each tagged build. Build from source via [BUILDING.md](docs/BUILDING.md).

## Contribution

Issue reports (bugs and feature requests) welcome. For pull requests of any meaningful scope, please open an issue first to align — Phase 1 is moving fast and large parts of the code are still being shaped.

## License

Inkternity is distributed under the [Business Source License 1.1](LICENSE) (BUSL-1.1). Non-production use — development, testing, education, academic research, personal non-commercial use — is permitted today; members of the HEAVYMETA cooperative get the production-use grant via their Membership Agreement. The license converts to AGPL-3.0 on the change date (2029-03-09) or on the fourth anniversary of any specific version's first publication, whichever comes first.

Inkternity carries code originally licensed under MIT by Yousef Khadadeh as InfiniPaint upstream; the MIT grant for that code is perpetual and the verbatim notice is preserved at `assets/data/third_party_licenses/InfiniPaint/LICENSE.txt`. Upstream relicensed its master branch to GPL-3.0 on 2026-05-11 — Inkternity's fork point predates that, so we carry no GPL-3.0 obligation, but we also don't pull post-relicense upstream changes (BUSL and GPL-3.0 aren't compatible in a single distribution). See `NOTICE` for the full lineage.

Third-party components retain their respective licenses; see the `About` menu in-app for the full list.
