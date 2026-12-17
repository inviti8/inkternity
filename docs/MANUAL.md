## Basic Usage
- Switch to a brush tool (vector or pixel — see below), and draw with the mouse by holding <kbd>LMB</kbd> over the canvas. If you have a tablet connected, just draw on the tablet
- To erase, switch to the eraser tool, and draw over the parts you want to erase. For tablets, you can switch to the eraser tool, or you can just use your pen's eraser while the brush tool is selected
- You can move around the canvas by holding the <kbd>MMB</kbd>/mouse wheel button. For tablets, pen button 1 is assigned to the middle mouse button. You can change this by going to Menu->Settings->Tablet->Middle click pen button
- To zoom in/out, use the scroll wheel, or hold the control key and <kbd>MMB</kbd> (pen button 1 on a tablet) and drag the mouse up/down
- Save your file by going to Menu->Save, or pressing <kbd>Ctrl</kbd> + <kbd>S</kbd>. The shortcut for Save As is <kbd>Ctrl</kbd> + <kbd>Shift</kbd> + <kbd>S</kbd>. Inkternity saves files with the `.inkternity` extension
- Open files by going to Menu->Open, or dragging a file into the window. Legacy `.infpnt` files from upstream InfiniPaint open read-only-on-disk; the next save migrates them to `.inkternity` (the original `.infpnt` is left in place). If the dropped file isn't a canvas file, the app assumes you meant to embed it on the canvas as an image
## Lobby and Projects
- The lobby (the first screen) lists your canvases. **+** (bottom right) makes a new canvas in the project that is open; the **folder button** beside it opens a canvas from anywhere on disk
- A **project** is a folder of canvases. Open the menu (top left) to switch between them. **Files** is the default project
    - **Create project** (type a name first) makes a new project folder inside Inkternity's own saves folder
    - **Add a folder as a project…** lists any folder on disk as a project, without moving or copying what is in it. Thumbnails for those canvases are kept in Inkternity's data folder, so nothing extra is written into your folder
    - **Remove this project from the list** removes only the entry; the folder and its canvases stay on disk
- To move canvases between projects: **⋮ ▸ Edit**, select them, then **Move** and pick the project
- **Trash** holds canvases from every project for 30 days; **Restore** puts a canvas back in the project it came from (or in Files if that folder is gone)
- **Recent** lists canvases you opened from outside any project
## Online Collaboration
- Before hosting/connecting, you should go to Menu->Settings->General->Display Name, and change your name that will appear to others online
- To host the file you're currently on, go to Menu->Host. You'll see two hosting modes:
    - **Collab** — ephemeral lobby code. Anyone you send the code to can join and edit the canvas with you. Default for canvases without portal metadata
    - **Subscription** — a stable share code derived from your app key + the canvas's portal-issued canvas id. Subscribers join **read-only** as live viewers — they see your edits in real time but can't write to the canvas. Available when the canvas has portal-issued subscription metadata, or when dev keys are configured (Menu->Settings->General)
- Copy the lobby address that pops up, and send it to anyone you want to join. Once you press "Host" in this popup, the lobby is open
- To connect to a lobby, go to Menu->Connect, paste the lobby address into the given textbox, and press "Connect"
- If either the host or the client needs to get the lobby address again, it will be available in Menu->Lobby Info after entering the lobby
- IMPORTANT NOTE: There is a chance that, even with both people online, you can't connect to each other. This could be due to router/firewall settings. One relay (TURN) server is hosted for this app, but it relies mostly on whether a direct connection can be established between the host and client (STUN)
- Once connected, a chat bubble pops up on the bottom left. Click that to open the chatbox, type your message, then press "Send". You can also press <kbd>F2</kbd> to open the chatbox, and <kbd>Enter</kbd> to send. <kbd>Esc</kbd> cancels
- A player list icon appears at the top of the screen when connected. Click that to view who's in the lobby. You can jump to any other player's location through this list
- **Viewers (subscribers)** see a "Viewing live: ..." label instead of the canvas name and have no editing toolbar — undo, redo, grid, layer, and brush-customization buttons are hidden because they have no effect on a read-only session
## Shortcuts
- To view all available shortcuts/keybinds, go to Menu->Settings->Keybinds
- Note that, for macOS users, the "META" key is the command key
- Shortcuts can be remapped by pressing the button containing the shortcut text, then pressing the new key combination for the shortcut while the button is highlighted
## Tools
- Vector Brush
    - Pressure sensitive if a tablet is being used
        - You can disable pen pressure sensitivity by unticking the checkbox at Menu->Tablet->Pen pressure affects brush size
        - Change the pen smoothing by going to Menu->Tablet->Smoothing sampling time
    - The size slider on the right changes the size of the brush. All size properties for all tools are relative to the current zoom level
    - Strokes are stored as editable vector objects (selectable, transformable, deletable per stroke)
- Pixel Brush (Ink / Textured)
    - Built on the [libmypaint](https://github.com/mypaint/libmypaint) engine and split across two toolbar buttons: **Ink Brushes** (sharp, line-art-oriented presets) and **Textured Brushes** (pencil, marker, wet ink, etc.). The two buttons share one tool, just with the active preset pre-seeded for that category
    - Pressure sensitive on tablets; strokes are rasterized into per-layer tile data rather than stored as vector objects
    - The brush picker row at the top of the tool panel lists the curated presets in the active category; click to switch
    - See the **Brush Customization** and **Saved Presets** sections below for tuning + saving your own brushes
- Eraser tool
    - On vector layers: erases complete objects when they are touched by the eraser. Can't erase portions of an object
    - On pixel layers: erases tile pixels directly under the cursor
- Line tool
    - Hold <kbd>LMB</kbd> and drag the mouse to place a straight line
    - Hold <kbd>Shift</kbd> while creating the line to snap it to a set of common angles
- Textbox tool
    - Hold <kbd>LMB</kbd> and drag the mouse to place a textbox
    - Hold <kbd>Shift</kbd> while creating the textbox to make the textbox a square
    - Once a textbox is placed, the program will switch to the Edit tool automatically, and you will be able to type text into the box
- Ellipse tool
    - Hold <kbd>LMB</kbd> and drag the mouse to place an ellipse
    - Hold <kbd>Shift</kbd> while creating the ellipse to create a circle
    - You can change the properties of the ellipse between "Fill Only", "Outline Only", and "Fill and Outline". Outlines will use the main/top color on the left toolbar, which is the same as the one used for the brush tool. Fills will use the secondary/bottom color on the left toolbar
    - **Shear / skew**: double-click an ellipse with the Edit tool to edit it. Two handles appear at the ends of its horizontal and vertical radii — drag them to rotate, resize, and **skew** the ellipse (tilt the axes so they're no longer perpendicular). Useful for circles in perspective (wheels, arches, cylinders). To move the whole ellipse, exit edit and drag it with a selection tool
- Rectangle tool
    - Hold <kbd>LMB</kbd> and drag the mouse to place a rectangle
    - Hold <kbd>Shift</kbd> while creating the rectangle to create a square
    - You can change the properties of the rectangle between "Fill Only", "Outline Only", and "Fill and Outline". Outlines will use the main/top color on the left toolbar, which is the same as the one used for the brush tool. Fills will use the secondary/bottom color on the left toolbar
    - **Polygon mode**: toggle **Polygon mode** in the tool options to draw an editable polygon instead of a rectangle. It starts as a 4-corner quad; double-click it with the Edit tool and drag any corner (cyan handle) to make arbitrary quads/triangles — great for blocking in architectural, mechanical, and environmental shapes (corners can go concave). Polygon mode ignores corner radius
    - **Add Point** (polygon): while editing a polygon, select **two adjacent vertices** (click them, or drag a box around them — they turn yellow), then press **Add Point** in the edit panel to insert a new vertex at the midpoint of that edge. Repeat to grow the polygon into any N-gon. Dragging on empty space while editing box-selects vertices (stylus-friendly); a single click on empty space exits editing
    - **Curves** (polygon): select a **single vertex** and press **Make Curve** to turn its edges into bezier curves — green tangent handles (with arms) appear; drag them to shape the curve. **Make Corner** reverts to straight. A curve node is **Smooth** by default (the two tangents mirror for a continuous curve); **Make Cusp** lets the tangents move independently for a sharp transition, **Make Smooth** re-links them. Add Point on a curved edge splits the curve without changing its shape. Mix straight and curved edges freely — masks, flatten, and export all follow the curves
- Rectangle Select Tool
    - Hold <kbd>LMB</kbd> and drag the mouse to select objects within a rectangle
    - Once <kbd>LMB</kbd> is released, the objects will be selected
    - Move selected objects by holding <kbd>LMB</kbd> above the blue selection rectangle and moving the mouse to the desired position
    - Change the objects' size by dragging the cyan circle at the corner of the selection rectangle
    - Rotate the object by dragging the smaller of the two orange circles at the center of the rectangle
    - To change the center of rotation, drag the larger of the two orange circles at the center of the rectangle to the new center of rotation
    - You can copy (<kbd>Ctrl</kbd> + <kbd>C</kbd>), cut (<kbd>Ctrl</kbd> + <kbd>X</kbd>), and paste (<kbd>Ctrl</kbd> + <kbd>V</kbd>) objects that are selected with this tool. The paste will not change the objects' size, but it will move the objects to the position of the cursor when you paste
    - Press <kbd>Esc</kbd> or click anywhere out of the selection to unselect the objects
    - While selecting objects, hold <kbd>Alt</kbd> to unselect objects in the current selection
    - While selecting objects, hold <kbd>Shift</kbd> to add more objects to the current selection
- Lasso Select Tool
    - Hold <kbd>LMB</kbd> and drag the mouse to select objects within an area
    - Once <kbd>LMB</kbd> is released, the objects will be selected
    - The tool is otherwise identical to the Rectangle Select Tool
- Edit/Cursor Tool
    - You can click on any object except a brush stroke to select it when this tool is selected
    - Double click on any object to start editing it. The object's relevant properties will be displayed on the right
    - If an image/file on the canvas is clicked with this tool, you can download the file to your computer
- Color Select Tool (Eyedropper)
    - Click anywhere on the canvas with this tool to copy the color of the cursor's position
    - You can choose to select either the stroke color, or fill color
- Pan tool
    - Hold <kbd>LMB</kbd> to move around the canvas
    - There is a "Hold to Pan" keybind (set to <kbd>Space</kbd> by default) to temporarily switch to this tool
- Zoom tool
    - Hold <kbd>LMB</kbd> and move the mouse up to zoom in, or move it down to zoom out
    - There is a "Hold to Zoom" keybind (set to <kbd>Z</kbd> by default) to temporarily switch to this tool
- Waypoint tool
    - Drops a waypoint at the current camera position. Waypoints capture both the camera's center and the framing rectangle that defines what the reader sees
    - Each waypoint has a name, an optional skin (see the **Button Select** tool below), per-waypoint transition speed multiplier, and per-waypoint easing curve. Edit these in the Edit tool by double-clicking a waypoint
    - A waypoint can be flagged as a **transition point** — the reader auto-advances through transitions rather than stopping at them. Useful for chained camera moves between story beats
    - **Frame step** controls — a 4-axis radio (+X / −X / +Y / −Y) and a **Next frame** button below the transition controls. Clicking Next frame snap-pans the editor camera by exactly one viewport in the chosen direction, clears selection, and stashes the previous waypoint as the chain source so the next dropped waypoint auto-wires an edge from it. See the **Frame Animation** section below for the full workflow
    - **Copy frame from selection** button — renders the previous frame's active-layer pixels and pastes them at the current view as a regular image component. A **Copy layer offset** slider (default 0) controls which layer the paste lands on, relative to the currently-edited layer (−1 = layer below, +1 = layer above; out-of-bounds falls back to the active layer)
- Button Select Tool
    - Drag a rectangle over the canvas to capture that rectangle as the skin for the currently-selected waypoint. The skin is the artwork that renders for the waypoint's nav button in reader mode and as the node visual in the tree view
- Stroke Vectorize Tool
    - Drag a rectangle over the layer you're editing to convert the recorded libmypaint strokes inside it into editable vector beziers. The original pixel strokes are removed; the resulting vectors are placed back on the same layer. Works on any layer, not just Ink
## Brush Customization
- When a Pixel Brush is the active tool, a **brush customization** button (live-brush icon) appears in the top toolbar
- Open the drawer to expose every libmypaint parameter, grouped by category (Basic, Dabs, Speed, Smudge, Jitter, Tracking, Shape, Stroke, Rendering…). Each group is collapsible; only **Basic** is open by default to keep the slider count manageable
- Tweaks apply to the live brush immediately — strokes you draw with the drawer open use the current slider values
- Press **Save as preset...** to capture the live state into a named user preset. The save modal asks for a name + category (Sharp / Textured), and offers a **Capture icon...** button that switches the canvas to a square-aspect capture tool; drag a rectangle and the captured image becomes the preset's 64×64 thumbnail (saved as a sidecar PNG)
## Saved Presets
- A **saved presets** button (brush library icon) lives next to the customization button when a Pixel Brush is active. The drawer browses the curated set + every preset you've saved under your config directory
- Sections are collapsible. **Presets Sharp** and **Presets Textured** (the curated set) are closed by default; your own **Sharp** and **Textured** sections are open so saved brushes are immediately visible
- Typing in the search field filters every section by substring match. Collapsed sections with matching results auto-expand so hits aren't hidden
- Click a tile to activate that preset on the live brush. Click the **X** on a user preset to delete it
- User presets are stored under `<config>/brush_presets/<category>/<slug>.json`; the captured icon ships as a sibling PNG next to each JSON
## Waypoints
- Drop waypoints with the Waypoint tool. Each waypoint stores: name, camera center + framing rectangle, optional skin image, transition flag, speed multiplier (scales the camera-move duration for this waypoint), and easing preset (linear / ease-in / ease-out / ease-in-out etc.)
- Edit a waypoint by selecting it with the Edit tool and adjusting its properties on the right-hand panel
- Connect waypoints into a directed reading graph with **edges** (created via the Tree View — see below). Each edge has an optional label that the reader sees as the button label when there are multiple choices from one node
- A waypoint with 2+ outgoing edges is a **branch point** in reader mode — the reader gets a button for each outgoing choice
- A waypoint with no outgoing edges is a **dead end** in reader mode — the back-button is the only way out
## Frame Animation
- Frame animation is just a chain of normal waypoints positioned one viewport apart in a chosen direction, played back through reader-mode auto-advance. No separate data model, no new file format — every authoring tool you already know (the Edit tool, the tree view, transition flags, stop-time sliders) applies to anim frames the same way it does to any other waypoint
- **Authoring a chain**
    1. Drop the first waypoint with the Waypoint tool, draw frame 1
    2. Pick a **Frame step axis** in the Waypoint tool panel (`+X` is screen-right — the default), then click **Next frame**. The camera snap-pans exactly one viewport over and the previous waypoint becomes the pending chain source
    3. Click **Copy frame from selection** to paste the previous frame's content into the current view as a translucent reference (it's a regular image, you can erase/transform/hide it like any other embedded image)
    4. Draw frame 2 on top of the reference, then drop a new waypoint. The edge from the previous waypoint auto-wires — no need to shift+click an offscreen previous waypoint to build the chain
    5. Repeat: Next frame → Copy frame → draw → drop. Each click of Next frame uses the currently-selected waypoint's axis as the default
- **Copy Frame** sources from the **first incoming edge** to the currently-selected waypoint — i.e. "the previous frame in the chain." If the selected waypoint has multiple incoming edges (rare, only in branched chains), the first wins. If it has no incoming edge yet, Copy frame is a no-op (drop and wire the predecessor first, or pan back and select it manually). Source is the **currently-edited layer only** so onion references don't pull in background art from other layers
- **Copy layer offset** lets you paste the reference onto a different layer than you're editing — set to `-1` to paste below the active layer (the reference sits underneath your new strokes), `0` to paste in-place (default), `+1` to paste above. If the resulting index is out of bounds (e.g. `-1` when you're on the bottom-most layer) the paste falls back to the active layer
- **Playing back as animation** — flag every waypoint in the chain as a **Transition point** with a small **Stop time** (e.g. `0.08s` ≈ 12 fps). Reader mode then auto-advances through the chain. To approximate hard cuts rather than smooth pans, crank the **Transition speed** multiplier up — at the new 100× upper bound, the per-frame pan compresses to a sub-frame slice and reads as a true cut even at the default `jumpTransitionTime`. The chain plays start-to-finish on a single `Forward` keypress from the first frame
- **Revising a frame** — click the frame's node in the tree view (or click its marker on the canvas if visible). The settings panel updates, and Copy Frame from there sources from that frame's predecessor, so you can re-stamp the reference without losing the chain
## Audio Cues
- Per-waypoint audio: attach an mp3 to any waypoint by **dragging the file onto the canvas while that waypoint is selected**. The Waypoint tool's Audio block on the right-hand panel shows the attached file name, a Clear button, a Loop checkbox, and the canvas-wide budget readout
- Reader mode plays the attached clip on arrival. Author mode is silent — audio only fires while reader mode is active
- **Audio resolution** walks the waypoint graph: at each waypoint the reader visits, if it has audio attached, that clip plays from the beginning; if it has a "Stop audio here" flag, audio cuts to silence; otherwise the rule walks back through the first incoming edge until it finds an audio-bearing waypoint (or a stop anchor). That means a chain of waypoints can share a single audio track — only the FIRST one in the chain needs the mp3 attached
- **Hard cuts on swap**: arriving at a new audio-bearing waypoint stops the current clip and starts the new one from the beginning. Arrival on a "Stop audio here" waypoint cuts to silence. Audio continues across waypoints that have nothing audio-related set
- **Audio fires on arrival, not on button-press** — when you press Forward / Back / a branch button, the current clip keeps playing through the smooth-camera pan; the new clip (or silence) kicks in when the camera arrives at the destination. Pressing buttons rapidly rolls the timer forward to the final destination, so you never hear stale clips
- **Back through history replays from the predecessor** — pressing Back doesn't resume audio where it was; it re-applies the audio rule from the back-target. If that waypoint resolves to clip X, X starts from the beginning. Predictable: every waypoint plays its audio the same way every time you arrive there
- **Stop audio here**: an independent flag on every waypoint — set it without attaching any clip and that waypoint becomes a "silence anchor" in the chain. Useful for ending a track at a specific narrative beat. If both an mp3 and Stop audio are set on the same waypoint, the mp3 wins
- **Cumulative cap: 30 MB per canvas.** Sum of all attached mp3s. The Audio block on the panel shows the running total ("Canvas audio: N.N MB / 30 MB"). Attaching a file that would push the canvas over the cap is refused with an error log; the file is not added. Dedup-aware: N waypoints referencing the same mp3 cost 1× its size against the budget. ResourceManager handles serialisation — the mp3 bytes ship with the `.inkternity` file, so a recipient who opens it standalone hears the cues without needing the source mp3
- **Subscription / live collab** sub-side playback is **not in this release**. The mp3 bytes still sync to subscribers via the existing resource path, but `ReaderMode` is per-client; only the artist hears the cues during a live presentation. For audience-with-audio sessions: either record the host's screen externally (OBS captures the audio too) or hand the `.inkternity` file to the audience for local playback
- **Marker glyphs**: a small blue dot in the upper-right of a waypoint marker means "audio attached"; a grey dot means "silence anchor (Stop audio here)." Both vanish in reader mode (editor chrome only)
## Reader Mode
- Toggle reader mode with the book icon in the top toolbar (or on the phone UI, the book icon at the top right)
- When active, the editor chrome hides: tools, color pickers, tool options, tree view, undo/redo/grid/layer buttons. The reader is left with the canvas + the book icon (so they can exit)
- The camera snaps to the currently-selected waypoint (or the first one in the graph if nothing is selected). The history stack records every waypoint you visit so **Back** can pop you out
- Navigation appears as floating buttons pinned to the bottom-center of the canvas: a **Back** arrow (when there's history to pop) plus one tile per outgoing edge. Each outgoing tile renders the target waypoint's skin (or a labeled rounded rect if no skin is set)
- Use the arrow keys for quick keyboard navigation: forward follows the first outgoing edge; back pops history
- Transition points (waypoints flagged as transition) auto-advance: after the camera arrives, an optional **stop time** counts down (per-waypoint), then the camera moves to the first outgoing waypoint silently. A chain protection limit guards against accidental cycles (A → P → A)
## Tree View
- Toggle the tree-view panel with the list icon in the editor toolbar (it's a placeholder icon until a graph icon ships)
- The panel renders the waypoint graph as a collapsible tree. Each node shows the waypoint's name and skin (when set); edges between nodes render as connecting lines
- Click a node to select that waypoint; double-click to jump the camera to it
- Drag from one node to another to create an edge; existing edges have a small delete affordance for unhooking
- The tree view stays in sync with on-canvas changes both ways — adding/deleting/renaming a waypoint from the canvas updates the tree, and vice versa
## Events
- An **event** is a name that connects things in reader mode: something *fires* it, and whatever listens for it reacts. Create and name events in **Menu ▸ Events…**; each row shows how many things fire it and hear it, a **Test** button, and Delete (which also removes every row that used it)
- **What can fire an event**
    - A waypoint, **on arrival** and **on leaving** (Waypoint tool panel). Each row has an optional delay in seconds; a delayed event is dropped if the reader leaves first
    - A skeletal rig, **when it is tapped** and **when one of its animations finishes** a play-once run (select the rig, or open its layer's properties ▸ *Rig and Events*; one collapsible section per animation)
- **What can react to an event**
    - **Skeletal rigs**: play a chosen animation, once or looping; after a single play either hold the last frame or return to idle. A rig can also play an animation directly when tapped
    - **Particle effects**: *Start the effect when* / *Stop the effect when* (select the effect on the canvas, or open its layer's properties when the layer holds one effect)
    - **Flip-book groups**: *Play when* (from the first frame) and *Stop when* (resets to the first frame), in the folder's Flip-Book settings. Choosing either sets the group's Trigger to *Events only*, so it no longer also plays on view or on tap (set the Trigger back by hand to mix them)
    - **Waypoints**: *Bring the reader here when* — the reader is taken to that waypoint as if a choice button had been pressed (history and Back work as usual; no edge is needed). Combined with a rig's tap event this makes a tap on a character a branch choice
- **A sound on an event**: in Menu ▸ Events…, *Attach a sound (mp3)* to an event and it plays whenever the event fires. By default it plays once **over** whatever is already playing (so a tap sound does not cut the music). *Loop, as the background sound* makes it replace the background track until the next waypoint applies its own audio rule. *Stops the background sound* silences the current track. Event sounds count toward the 30 MB audio cap
- Events only run in reader mode (the Test button is the exception). Event edits are saved with the file but are not sent live to collaborators
## Export to GitHub (web export)
- **Menu ▸ Export ▸ Export to GitHub…** turns the saved canvas into a small self-contained web site that plays the waypoint sequence in any modern browser, phone included: camera moves, transitions, branch buttons with skins, audio, flip-books, parallax, particle effects, skeletal rigs and events
- Save the canvas first; the export reads the saved file. Choose a **title**, optionally **Always landscape** (readers can change it in the page's settings) and a **home-screen icon** (your profile picture by default, else the Inkternity icon)
- The main destination is GitHub; the same site can also be kept as files:
    - **GitHub** — publishes to GitHub Pages in *your own* GitHub account. The first time, Inkternity downloads the `gh` and `git` tools if they are not installed and shows a code to enter at github.com to sign in. Each site gets its own public repository (named from the site name) and is served at `https://<account>.github.io/<site-name>/`. Publishing again to the same name replaces the site; a new name makes a new site. Inkternity refuses to overwrite a repository it did not create
    - **Folder** — a complete static site you can host anywhere
    - **Zip** — the same site as one archive
- The published page can be **added to the home screen** and **saved for offline** reading from its settings menu
- Limits: files over 100 MB or sites over 1 GB are reported, since GitHub Pages will not accept them. Blend modes other than normal are not exported
## Artist Avatar
- An **avatar tile** lives at the right end of the top toolbar. Click it to open a popover with **Capture from canvas...** and (when an avatar exists) **Clear**
- Capture switches the canvas to a square-aspect capture tool — drag a rectangle and the captured image becomes your avatar. It's saved locally at 256×256 (master copy) and 64×64 (wire form)
- During collaboration, your 64×64 avatar broadcasts to every peer alongside your cursor metadata. Other artists see your avatar rendered above your remote cursor — useful for distinguishing peers at a glance
- Viewers (subscription read-only mode) don't broadcast their cursor or avatar to the host
## Verifiable Publishing
- Inkternity can attach a tamper-evident, on-chain-anchored provenance signature ("C2PA manifest") to every PNG/JPG/WEBP you export. Anyone re-opening a signed image in Inkternity sees a green "Provenance signature verifies" toast; tampered files get a red toast. The same trust system is used by Adobe, the BBC, the New York Times, and other CAI members
- The whole feature is hidden by default. To turn it on: file-select screen → **Settings** → scroll to **Verifiable publishing** → check **Enable verifiable publishing**
- Once enabled, Inkternity generates a fresh Ed25519 keypair + an X.509 CA cert ("your install's signing identity"). The keypair is identical to your existing Inkternity App Key — there's nothing extra to back up
- Below the toggle:
    - **Funding address** — the Stellar G... that needs ≈ 5 XLM in it before you can register. **Copy address** + **Show QR** for scanning from a Stellar wallet (Lobstr, Solar, Freighter). **Refresh balance** queries Horizon on demand. Inkternity is non-custodial; the cooperative never sees the secret
    - **Step 1 — Bundle.** Copy the `HVYM-CA-REG-v1` text block. Open the Heavymeta portal, paste it into the Provenance card, click Authorize. The portal returns a one-line wire token signed by your member key
    - **Step 2 — Paste token.** Drop the token back into the field, hit Validate. Per-field cross-check verifies the token actually matches this install's keypair before you spend a transaction fee
    - **Step 3 — Funding.** Account needs ≈ 5 XLM. The Submit button stays disabled until both Steps 2 and 3 are green
    - **Step 4 — Register on chain.** Submits to the `hvym-cert-registry` Soroban contract. Takes ~5–10 seconds. The walkthrough self-hides on success and the section now shows **Rotate keys** + **Revoke this install's signing keypair** buttons
- Every PNG/JPG/WEBP you export after registration carries an embedded C2PA manifest. SVG and `.inkternity` files are deferred to a follow-up (the manifest writes to a separate `.c2pa` file alongside, not embedded). You can inspect signed images at https://contentauthenticity.org/inspect or with the `c2patool` CLI
- **Rotate keys** replaces your current signing keypair on chain. Subscribers' historic signed exports stay verifiable until they expire (24-hour leaf certs, 10-year CA default). Same walkthrough as initial registration
- **Revoke this install's signing keypair** marks the keypair as untrusted on chain. Future signed exports won't carry verifiable provenance until you re-register. Files you've already exported continue to verify, but viewers will see them as "Revoked"
- **Network**: Inkternity defaults to Stellar mainnet (where the contract is deployed for production). For pre-release testing against the testnet contract, set the environment variable `STELLAR_NETWORK=testnet` before launching Inkternity, or use a testnet-only build

## Screenshots
- Start taking a screenshot by going to Menu->Take Screenshot
- Hold <kbd>LMB</kbd> and drag the mouse to select an area to take a screenshot of
- You can modify the screenshot area after placing it by dragging the cyan circles on the boundaries of the rectangle
- Click anywhere outside of the circles to cancel the screenshot
- You can change the dimensions of the screenshot, the file format of the screenshot, and later take the screenshot with the menu on the right. The dimensions can be anything, as long as they fit the aspect ratio of the screenshot area (the program will do this automatically), and as long as they aren't bigger than what the file format or your computer's memory allows
- You can export to SVG, JPG, PNG, or WEBP. In the case of SVG, grids can't be displayed, and resolution can't be changed.
- Note: Even though creating extremely large images is possible with this tool, the program you use to display the image later may crash if the image is too large
## Layers
- You can open the layer window by clicking the layer icon in the top toolbar
- To create a layer, give it a name in the given textbox, and press the + button next to the textbox
    - You can add a layer folder by pressing the folder button instead of the + button. Open/close the folder by pressing the arrow icon to the left of the folder, and drag layers into the folder while it's open to place them in the folder
    - There are two layer kinds: **vector** layers (host vector strokes, shapes, textboxes, embedded images) and **pixel** layers (host libmypaint raster strokes as tile data). New canvases ship with a default Sketch (vector) layer; an Ink layer is the conventional target for libmypaint strokes
- To set the layer to edit, double click it (or click the pencil icon to the right of the layer). The layer that is currently being edited has a pencil icon to the left of it, and anything you draw will be placed in that layer
- Select a layer by clicking it once. When it is selected, you can change its properties such as name, alpha, blend mode, and parallax depth — and, when a **folder** is selected, its **Parallax Scene** settings (see *Parallax Scenes* below). This is different from the "set to edit" mode
- Hold shift and click to select multiple layers at once, or hold control and click to toggle the selection state of the layer. You can then hold <kbd>LMB</kbd> and move the mouse to move/sort the layers
- **Row buttons (stylus-friendly)** — every layer/folder row carries a set of one-tap buttons on the right, so you never have to precisely click or double-click the row itself (handy with a pen):
    - **Select** (cursor icon) — selects the row and, for a real layer, makes it the edit target in one tap. Works for **folders** too, so a folder's Parallax Scene / Flip-Book / Anim-FX settings are reachable without a double-click
    - **Up / Down arrows** — move the layer one slot up or down within its folder. (Reordering this way is not added to the undo stack — it's a quick nudge; use drag-sort if you prefer)
    - **Duplicate** (two-squares icon) — makes a full copy of the layer or folder and drops it in right below. It's a true deep copy: all content, alpha/blend, parallax depth, and a folder's mode (Parallax / Flip-Book / Anim-FX) + motion path come along, and a folder copies its whole subtree. Undoable
    - The same Up / Down / Duplicate / visibility (and, for a normal layer, Delete) buttons are also mirrored as a row at the **top of the layer properties panel**, so you can reach them from the larger settings controls when a layer is selected
- **Merge Down** (button in the layer properties panel) moves everything on the selected layer into the layer below it — on top of that layer's existing content — and removes the now-empty layer. The merge is lossless: vector strokes stay vector, text stays editable, pixel strokes stay individually erasable. Fully undoable (three undo steps). To keep the merge visually exact, it refuses (with an explanation) when either layer has non-default alpha/blend or parallax depth, when the layer holds waypoint markers, when the item below is a folder, or for the named Sketch/Color/Ink layers (merge *into* them instead)
- Blend modes are the default ones available with the rendering library this program is using ([Skia](https://skia.org/)). The following explanation of the blend modes is mostly just copy-pasted from the library's documentation at [SkBlendMode](https://api.skia.org/SkBlendMode_8h.html):
    - The documentation is expressed as if the component values are always 0..1 (floats).
    - For brevity, the documentation uses the following abbreviations s : source d : destination sa : source alpha da : destination alpha
    - Results are abbreviated r : if all 4 components are computed in the same manner ra : result alpha component rc : result "color": red, green, blue components
-------------------------------------------------------------------------------------------
| Blend mode name       | Equation                                                        |
|-----------------------|-----------------------------------------------------------------|
|Source Over            |r = s + (1-sa) * d                                               |
|Destination Over       |r = d + (1-da) * s                                               |
|Source In              |r = s * da                                                       |
|Destination In         |r = d * sa                                                       |
|Source Out             |r = s * (1-da)                                                   |
|Destination Out        |r = d * (1-sa)                                                   |
|Source Alpha Top       |r = s * da + d * (1-sa)                                          |
|Destination Alpha Top  |r = d * sa + s * (1-da)                                          |
|XOR                    |r = s * (1-da) + d * (1-sa)                                      |
|Plus                   |r = min(s + d, 1)                                                |
|Modulate               |r = s * d                                                        |
|Screen                 |r = s + d - s * d                                                |
|Overlay                |multiply or screen, depending on destination                     |
|Darken                 |rc = s + d - max(s * da, d * sa), ra = same as Source Over       |
|Lighten                |rc = s + d - min(s * da, d * sa), ra = same as Source Over       |
|Color Dodge            |brighten destination to reflect source                           |
|Color Burn             |darken destination to reflect source                             |
|Hard Light             |multiply or screen, depending on source                          |
|Soft Light             |lighten or darken, depending on source                           |
|Difference             |rc = s + d - 2 * (min(s * da, d * sa)), ra = same as Source Over |
|Exclusion              |rc = s + d - two(s * d), ra = same as Source Over                |
|Multiply               |r = s * (1-da) + d * (1-sa) + s * d                              |
|Hue                    |hue of source with saturation and luminosity of destination      |
|Saturation             |saturation of source with hue and luminosity of destination      |
|Color                  |hue and saturation of source with luminosity of destination      |
|Luminosity             |luminosity of source with hue and saturation of destination      |
-------------------------------------------------------------------------------------------
## Parallax Scenes (Multiplane Camera)
A parallax scene is a **layer folder** plus the **depths** of the layers inside it. The folder anchors the scene to a chosen viewpoint and scale; the layers inside slide past each other as the camera moves. Setup is three steps:

1. **Group your layers in a folder.** Put the layers that make up the scene (e.g. "sky", "hills", "foreground") into one folder.
2. **Frame the scene, then mark the folder as a Parallax Scene.** Move the camera so the scene is composed exactly how it should look at rest, then select the folder and tick **Parallax Scene** in the layer properties panel. This captures the current camera as the scene's **neutral viewpoint** (its anchor position and reference scale). Capturing never moves anything on screen — at the neutral viewpoint every layer sits exactly where you composed it.
3. **Give each layer a Depth.** Select a layer inside the folder and set its **Parallax Depth** (slider under Blend Mode). `0` = the canvas plane; positive = farther away (slides less as you pan); negative (down to −0.9) = nearer than the canvas (slides more, good for foreground overlays). Layers at different depths drift past each other as you pan — the classic multiplane effect.

Folder-panel controls (shown when the folder is a Parallax Scene):
- **Set Anchor and Scale to Current View** — re-capture the neutral viewpoint from wherever the camera is now (use it to re-frame the scene).
- **View vs scene scale: N.NN×** — a live readout of how far the current zoom is from the scene's neutral scale (`1.00` = at neutral; above = zoomed out, below = zoomed in).
- **Go to Neutral View** — smoothly flies the camera back to the scene's neutral viewpoint.

- **Scale-aware.** The parallax effect is referenced to the scale you captured, so it stays sensible no matter how far you zoom: it **diminishes as you zoom out** (so a parallax scene tucked inside a small picture on a wall reads as a flat picture from across the room) and **stops growing once you zoom in past the scene's scale** (no runaway separation). Zoom itself never produces parallax — only camera movement does
- **Works everywhere the art renders** — on-canvas, screenshots, SVG export, and **reader mode / waypoints**. Because the scene is anchored, a waypoint placed at the neutral viewpoint shows the scene at rest, and the parallax settles into place as the camera travels there
- **Editing is locked while a layer actually parallaxes** (non-zero depth inside an active Parallax Scene): drawing would land offset from the cursor, so content tools show a notice instead. Pan, zoom, screenshot, and eyedropper keep working. To edit, set the depth back to `0` (or untick the folder's Parallax Scene), edit, then restore it. A depth on a layer that is **not** inside a Parallax Scene does nothing (the panel tells you so) and stays editable
- Layer rows show a badge — `(parallax scene)` on the folder, `(depth N)` on each depth layer — so it is obvious why content pans differently
- Performance note: while a Parallax Scene is active, the canvas redraws without its usual caching. For heavy layers (lots of ink strokes), run **Flatten Layer** on them first — a flattened layer is a single image and parallax-pans for free
## Flip-Book Groups
A flip-book group turns a **layer folder** into an animation: each child layer is a frame, shown one at a time. Set it up from the folder's properties panel:

1. **Group your frames in a folder**, one layer per frame. The **top** row in the layer panel is frame 1 (top → bottom by default; an **Invert direction** toggle plays bottom → top).
2. **Select the folder and set Folder Mode → Flip-Book.** (Folder Mode is a single dropdown — *Normal / Parallax Scene / Flip-Book* — because a folder can be at most one; to combine effects, nest the groups.) Set the **fps**.
3. Choose a **Play style** — *Play Once*, *Loop*, or *Ping-Pong* — and a **Trigger** — *Auto* (plays when the group scrolls into view), *On Touch* (plays when tapped in reader mode) or *Events only* (plays and stops only when its events fire; choosing a Play or Stop event in its properties switches to this). These mirror the particle-effect play modes.

- **Playback only runs in reader/viewer mode** — a flip-book never animates while you're drawing. To check timing without leaving drawing mode, hit **Preview Animation** (a stop/start toggle on the group).
- **Onion skin** (on by default, per-group toggle): while you edit a flip-book, the frame directly below and above the one you're on are ghosted at half opacity so you can register against them. Only the group you're editing ghosts.
- Layer rows show a `(flip-book)` badge.

### Motion Paths — make the group travel
A flip-book group can also **move along a drawn curve** as it plays (a character walk-cycle that strides across the page, a title that sweeps in). With the flip-book folder selected, press **Add Motion Path**: a green→red line appears and the Motion Path tool activates.

- **Draw the path** like editing a shape: drag the **green** (start) and **red** (end) diamonds; click **Add Node** to insert points (yellow); select a node and **Make Curve** to get bezier tangent handles you can drag for smooth arcs.
- **Per-node controls** (select a node): **Seconds (from prev)** — how long the leg to this node takes (the total is the sum; independent per segment, so adding a node doesn't reshuffle the rest); **Scale** — grow/shrink the group as it passes (tweens between nodes); **Easing** — accelerate/decelerate into the node; **Rotate along path (−1..1)** — how much the group turns to follow the curve (0 = none, 1 = fully orient to the path, −1 = counter-rotate; tween it for flourishes).
- **Path-level** (on the start node): its **own Play Style** (once/loop/ping-pong) — independent of the frame cycle, so the frames can loop while the body travels the path once and stops.
- The path is **editor-only** — visible while its folder is selected, never in the finished reader-mode view. **Undo** reverses every path edit. Press **Done** to leave the tool; **Remove Motion Path** deletes it.

### Anim-FX Groups — particle effects that travel a path
Set **Folder Mode → Anim-FX** to make the **particle effects** inside a folder travel a motion path *with real trailing* (embers streaming off a moving torch, a comet, a magic sweep). Unlike a flip-book (which moves its content rigidly), an Anim-FX group drives each effect's simulation along the path, so particles lag behind the moving emitter the way they should.

1. Place one or more **particle effects** on layers inside a folder (they keep their painted positions relative to each other — the whole arrangement travels together).
2. Select the folder → **Folder Mode → Anim-FX** → **Add Motion Path**, and draw/curve the path (per-node **Seconds**, **Play Style**, and — from the motion path — Scale/Rotation all apply to the travel).
3. **Preview Animation** plays it in drawing mode; otherwise it runs in reader mode.

Notes: a trail only appears for effects authored with **non-relative** particles (most trailing/spray effects are); a purely local effect will slide rigidly. A **long** path spreads the trail over a large area (more redraw) — best for short/medium moves. If an effect's particles get cropped at its edges, raise its **Bounds size** on the particle brush (below) before placing it.
## Flatten Layer
- Menu->Flatten Layer bakes **everything on the layer being edited** into a single pixel-layer component — the whole layer, not just what's on screen. Use it when a layer is "done" and the app is getting sluggish from sheer object count — hundreds of crosshatch strokes become one object. (You don't need to zoom out to fit the layer first; it bakes all of it.)
- All visual object types are included: pixel (ink) strokes, vector strokes, lines, rectangles, ellipses, textboxes, and embedded images. Waypoints are never flattened. Still-downloading images, selected objects, and anything mid-edit are left untouched
- Sharpness: each part of the layer is baked as sharp as the **closest view that shows it** — any waypoint over it, or your current view (so **zoom in before flattening to keep more detail**) — but no sharper than its strokes have detail for. Artwork in places far apart (a stray stroke drawn at another scene's zoom) is baked as separate images, each at its own scale
- Before a flatten that would take more than about 200 MB, a dialog shows the layer's size now and the estimated size after, with **Flatten** / **Cancel**. The result is stored in tiles, so empty areas cost nothing
- Costs to know about: the merged result is a single raster object — the individual strokes can no longer be selected, vectorized, or deleted one-by-one; flattened text is no longer editable; flattened vector content no longer stays sharp under infinite zoom-in. The pixel eraser still works on the result
- A flattened layer is a single large image. Displaying many such layers (or a single very large one) leans on the GPU texture cache — if pans/zoom-out feel choppy on a big project, see **Performance settings** below
- Undo restores the originals (it takes two undo steps: one for the merged object, one for the removed originals)
- If the layer has **mask shapes** (see Masks below), flatten bakes the *clipped* result and consumes the masks — the masking becomes permanent in the resulting image
## Masks
- Any shape — rectangle, **polygon**, or ellipse (including skewed) — can be turned into a **mask** for its layer: double-click the shape with the Edit tool and check **Use as mask**. The rest of that layer's content is then clipped to the shape (drawing outside it is hidden). Great for comic **panels** ("draw inside this box")
- **Invert mask (clip outside)** flips it: the shape's interior becomes a hole (content shows everywhere *except* inside it)
- **Multiple masks compose** on a layer: non-inverted masks union (draw inside any of them); inverted masks subtract (knock holes). A normal mask + an inverted one = a donut. An inverted mask alone = the whole layer minus that hole. Order doesn't matter
- A mask shape isn't drawn as artwork — while its layer is the **active (selected) layer** it shows as a **red dashed outline** so you can see and edit it; on other layers it clips silently (no red clutter). It's still fully selectable/movable/editable
- Masking applies everywhere the art renders — on-canvas, **screenshots, SVG export, parallax, and reader mode** — but the red outline is an editing aid only (never exported or shown in reader mode)
- **Flatten Layer** bakes the masked result into one image and removes the mask (see Flatten Layer above)
## Performance settings
- **GPU resource cache budget** (Menu->Settings->General->*GPU resource cache budget (MB)*, **requires restart**): how much GPU memory Inkternity lets Skia keep textures resident in. Flattened layers are large images; if the budget is too small they get evicted and re-uploaded every frame while you pan or zoom out, which is choppy. The default (**4096 MB**) is tuned for large multi-section projects. **Raise it** (e.g. 8192) if you have lots of VRAM and a very large canvas still stutters; **lower it** (e.g. 1024) on a low-VRAM GPU if you see graphics instability. Takes effect on restart
- **Maximum flatten size** (Menu->Settings->General): caps how large a flattened image can get. Smaller (e.g. 4096) uses far less GPU memory per layer — useful on low-VRAM machines — at the cost of some sharpness when you zoom all the way in
- **Show performance metrics** (Menu->Settings->Debug): a live overlay (FPS, frame-time breakdown, draw counters) for diagnosing slowdowns. Off by default; free when off
- **Motion cache coarsen shift** (Menu->Settings->Debug, default **0 = off**): a last resort for **low-end machines** that can't keep large layers resident in GPU memory. When set above 0, the canvas renders at reduced resolution *while the camera is moving* (a blurry-but-smooth pan), snapping back to full quality the moment it stops. Higher values are smoother but blurrier in motion. Most machines should leave this at 0 — raise the GPU resource cache budget instead, which preserves quality
### Best practice for large projects
- **Keep distinct sections/scenes on their own, spatially-compact layers, and flatten per layer.** A flattened layer becomes one image, so a layer whose artwork is packed into a small area bakes crisp and stays small in memory. A single layer spanning a huge area (e.g. several far-apart scenes on one layer) is the anti-pattern: when flattened it has to **downsample to the size cap** (blurry) and the resulting texture is large. Organizing by layer keeps flattened images both sharp and VRAM-friendly
- Flattening is safe against runaway memory: any one flattened image is capped by **Maximum flatten size**, and the bake aborts with a notice (rather than crashing) if it can't allocate. The thing to watch is having *many* large flattened layers visible at once on a low-VRAM GPU — keep the GPU resource cache budget at or below your card's memory, and prefer compact per-layer sections
## Particle Effects (TimelineFX)
- Author particle effects in the external **[TimelineFX editor](https://www.rigzsoft.co.uk/)** (rain, snow, embers, dust, magic, fire, explosions) and export a **`.eff` library**, then bring it into Inkternity with **File ▸ Import FX Library** (or just **drag the `.eff` onto the canvas**). One library can hold many effects
- Open the **FX Library** panel (top toolbar) and pick the **active effect** (single selection). Then choose the **Particle Brush** (magic-wand icon) and **paint** instances onto the layer you're editing — click to place one, or hold/drag to scatter a trail. The brush has **Size** and **Rate** sliders, a **Bounds size** slider, and a **Play on touch** toggle. **Bounds size** enlarges an effect's clip/selection box: if a wide or fast effect's particles look cropped at the edges, raise it before placing (it costs a little extra redraw area, so leave it at 1 unless an effect needs it)
- Each placement plays in author mode and **animates in reader mode** too, so atmospheric effects breathe while a reader sits on a panel. It honors the effect's own **Continuous/Finite** setting: looping effects (snow, embers) run whenever their layer is visible; one-shots (explosions) play when they come into view — including across **parallax layers** and **reader-mode waypoint navigation** — or wait for a tap if **Play on touch** is set. Move, scale, and rotate placements with the Edit tool like any other object
- The imported library — including its textures — is **embedded once in your `.inkternity` save** and shared by every placement, so the file stays self-contained and the effects travel with it
- Colour is rendered faithfully through a Skia port of the legacy TimelineFX runtime (per-sprite tint + additive blending, animated sprite-sheets), so what you see should match the editor
- In a collaboration session, particle effects are **host-authored**: only the host can import libraries and paint effects, but everyone — including read-only viewers — sees them play
- Notes: effects are **2D** only. The reserved **Sketch** layer is hidden in reader mode, so particles placed there won't play when reading — the brush warns you; use the Color, Ink, or a custom layer instead. Flattening a layer (above) bakes the effect's current frame to a still raster
## 3D Reference Figures
- Drop a posable 3D figure onto the canvas as a drawing reference: click the **armature icon in the top toolbar**. It places a humanoid mannequin (drawn as an image), and **double-clicking it opens the 3D editor** seeded from its current state
- The editor has tabbed controls along the top:
  - **Camera** — **Orbit / Pan / Zoom** drag-tool buttons (like the canvas tools), plus a **Field of View** slider and a **Perspective ⇄ Orthographic** toggle (orthographic removes foreshortening — handy for clean reference)
  - **Light** — direction, intensity, ambient, and a soft sky fill
  - **Pose** — two drag tools, **Rotate** and **Move (IK)**:
    - **Rotate** — click a joint dot, then drag the **red / green / blue axis handles** to rotate it (X/Y/Z)
    - **Move (IK)** — drag a **hand or foot** and the whole arm or leg follows, bending at the elbow or knee; drag an **elbow or knee** to swing which way it points; drag the **hips** dot to move the pelvis while **both feet stay planted** (crouch, lean, shift weight). The orange dots are the handles
    - **Undo / Redo** step through pose changes inside the editor (the usual undo/redo keys work too)
    - **Mirror** — **L > R** / **R > L** copy one side of the figure onto the other; **Flip** swaps the whole pose left-for-right
    - **Joint limits: On / Off** — on keeps joints within a natural range while you rotate them (elbows and knees only bend one way); turn it off for exaggerated poses
    - **Pose from Image…** — pick a **photo of a person** and the figure takes up that pose; Undo puts the old pose back. The first use downloads a small helper program (about 80–110 MB, one time; needs an internet connection); after that it works offline and the photo never leaves your computer. Works best with **one clearly visible person who fills a good part of the picture** — small or distant figures and group shots may not be found, with several people it picks one, and a limb that is hidden in the photo keeps its current pose. It is trained on photographs, so **drawings and cartoons are usually not recognised**
    - **Reset Pose** clears the pose. **Pose presets** save/load named poses (by bone name, so they apply to any compatible figure) with a thumbnail per pose
  - **Body** — a **Height** slider (limbs lengthen naturally) and **shape-key sliders** (gender, build, head/eye/nose/mouth shape, expressions) in collapsible groups
  - **Materials** — per-material colors via the color picker
- The square outline marks exactly what will be captured. **Bake** writes the posed figure back to the canvas as an image and returns you to the drawing; everything (pose, camera, light, lens, customization) is saved, so you can **double-click to re-edit** any time. Move/scale/rotate the baked figure with the Edit tool like any object
- **Load your own model** with the **Load Model** button (just right of the armature button): pick a **glTF / `.glb`** file. A model whose skeleton matches the built-in rig loads **fully posable**; any other model loads as a **static reference mesh** you can frame, light, and bake. The model is **embedded in your `.inkternity` save**, so it travels with the file
- **Reusable presets (Character & Scene tabs).** Save setups once and reuse them across *every* file/project — they're stored per-user, not inside the canvas. The **Scene** tab saves a **camera + light + lens** setup; the **Character** tab (built-in mannequin) saves a **body look** (height + material colors + shape keys). Type a name, hit Save, and the preset appears as a **thumbnail tile** — click a tile to apply it to the current figure/view, or the **×** to delete. Great for keeping a consistent lighting setup or a cast of recurring character builds
- Notes: rendering is **simple flat shading** for now — **no textures or animation**, and **Draco-compressed** files aren't supported (re-export without Draco/mesh compression). You can also **drag a `.glb` onto the canvas** to load it
## Color Palettes
- Click the color button on the left toolbar to open the color picker. The top color button, initially white, is for the brush color and outlines. The bottom color button, initially black, is for fill color (if applicable)
- In the color picker window, you can use, create, and edit color palettes
- To create a palette, press the small + button next to the dropdown, give the palette a name, and press the "Create" button. To remove a color palette, press the small X button next to the dropdown. You cannot remove the default color palette
- To add a color to the palette, press the large + button with the color you want to add picked. To remove a color from the palette, select the color from the palette, and press the large X button
## Quick Menu
- Right click anywhere on the canvas to open the quick menu. Right click again to close the quick menu
- To change the colors shown in the inner circle of the quick menu, select a different palette in the color picker menu
- Drag the small circle in the outer circle of the quick menu to rotate the canvas. If you hover over the outer circle while dragging, the rotation will snap to a set of common angles (0 degrees, 45 degrees, 90 degrees...)
