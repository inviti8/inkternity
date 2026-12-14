# EVENTS.md — named canvas events that connect waypoints, taps and animated elements

**Status:** ACCEPTED (2026-12-14). All open questions settled with zynx; build in progress.
**Owner:** Inkternity client.
**Related:** [WEB_EXPORT.md](WEB_EXPORT.md) (the web player must run the same events),
[ANIMATED_IMPORTS.md](ANIMATED_IMPORTS.md) (rigs), [PHASE10.md](PHASE10.md) (flip-books),
[PHASE5.1.md](PHASE5.1.md) (particles), [AUDIO.md](AUDIO.md), [TRANSITIONS.md](TRANSITIONS.md).

## 1. Problem

Animated elements have only two triggers today, each wired separately into flip-books,
particles and rigs: play when the element comes into view (AUTO), or play once when tapped
(ON_TOUCH). A rig stores a single clip. That is not enough once a character has several
animations meant for different moments: zynx's pig rig has two, and nothing in the app can
say "play this one when the reader arrives here, and that one when they tap it".

## 2. Idea

A canvas holds a list of named **events**. Some things **fire** events; other things
**listen** and act. The artist wires them together in menus. There is no scripting.

Example: waypoint 7 fires `pig_startled` on arrival. The pig rig listens: on `pig_startled`,
play clip `jump` once, then return to `idle`. A particle effect listens to the same event
and bursts.

## 3. The event list

Each event has:

- a **name** the artist types (for example `pig_startled`),
- an optional **description**, so the list stays understandable later,
- a hidden **stable ID**.

Everything refers to the ID, never the name, so renaming an event cannot break a link.
(The waypoint-marker breakage repaired on 2026-12-13 was a link that did not survive a
save; this avoids repeating it.) IDs are plain numbers stored in the file, not network
object IDs, because those are reassigned on load.

## 4. What fires events

| Source | When |
|---|---|
| Waypoint | On arrival (after the camera move ends), and on leaving |
| Element tap | A reader taps a rig, flip-book group, particle effect or image |
| Animation end | A rig clip, a flip-book or a particle effect finishes a non-looping play |
| Canvas | Once, when reader mode starts |

Each source holds a short list of **fire rows**: *event* + *delay in seconds* (default 0).
A delay lets one arrival stagger several things without extra events.

Decisions (zynx, 2026-12-13):

- **Repeats.** Arriving at a waypoint fires its events every time, including when the reader
  comes back to it. There is no "first visit only" option in the first version.
- **Pending delays are dropped** when the reader leaves the waypoint that scheduled them, so
  a late event cannot fire into a scene the reader has already left. (Proposed; follows from
  the rule above.)

## 5. What listens, and what it does

Each listener holds a short list of **listen rows**: *when event X* → *action*.

| Listener | Actions |
|---|---|
| Rig | Play clip *C* once, or looped. After a one-shot: return to the idle clip, or hold the last frame. Stop |
| Particle effect | Start, stop |
| Flip-book group | Play (from the first frame), stop and reset |
| Audio | Play clip, stop |
| Reader | Go to waypoint *W* (§6) |

- **Cut over.** If a rig is mid-clip when another event arrives, the new clip replaces it
  immediately. No queueing, no blending in the first version (zynx, 2026-12-13).
- **Chains are allowed.** An animation ending can fire an event that starts another. A cap on
  the number of events dispatched from one original cause stops a loop from running away,
  in the same way `ReaderMode::MAX_TRANSITION_CHAIN` (32) caps transition chains.
- **No conditions or variables** in the first version ("only if the reader has been to X").

## 6. Navigation as an action

"Go to waypoint" lets an event move the reader, which turns a tap on an element into a
branch choice. To keep it simple it reuses what exists:

- The target is picked from the existing waypoint list. No new graph objects.
- It calls the same move reader mode already uses for a choice button, so transition speed,
  easing, history and the back button behave identically.
- It does not need an edge between the two waypoints. The tree view should show these jumps
  as a distinct kind of link so the artist can still see the flow.

If this proves more involved than it looks, it is the first thing to defer; nothing else in
this doc depends on it.

## 7. Rig properties

A rig (`SkeletalCanvasComponent`) gains:

- **Idle clip**: what plays when nothing else is. Replaces today's single `clip` field.
- **Listen rows** as in §5, each naming one of the rig's clips.
- **Fire rows** for "tapped" and "clip ended".

Now that each imported rig sits on its own layer (rc25), these appear when that layer or the
rig is selected. The existing play mode stays and keeps working (§9).

## 8. Interface

- **Events panel.** The list: name, description, and a usage count ("fired by 2, heard by
  3"). Add, rename, edit description, delete. Deleting an event that is in use asks first and
  removes the rows that used it.
- **Waypoint panel.** "On arrival, fire…" and "On leaving, fire…", each a list of event +
  delay.
- **Element properties** (rig, particle effect, flip-book group, image). "When tapped,
  fire…", "When finished, fire…", and the "When [event], do [action]" rows.
- Pickers show event names and descriptions; an event can be created from inside a picker
  so the artist does not have to leave what they are doing.

## 9. Existing canvases

The AUTO and ON_TOUCH play modes stay as they are and keep their meaning. Internally they
are treated as two built-in events ("came into view", "tapped") with one built-in listen
row, so older files need no conversion and behave the same. An element can use a play mode
and event rows together.

## 10. Where it runs

- **Reader mode only**, like flip-book playback and tap triggers today. In the editor,
  events do not fire by themselves; a "test fire" button in the Events panel lets the artist
  try one.
- **Per reader.** Event state is local, as reader mode is. Nothing about fired events is
  sent to collaborators.
- **Web export.** Events, fire rows and listen rows are plain data and go into the exported
  scene. The web player carries a small dispatcher that follows the same rules (delays,
  cut over, chain cap). This is the mechanism behind "interactivity may grow" in
  WEB_EXPORT.md §1.

## 11. Storage

- A canvas-level events block (ID, name, description) plus the next free ID.
- Fire rows on waypoints; fire and listen rows on the components and flip-book folders that
  have them; reader-level listen rows for navigation.
- New save version: INFPNT000038 / 0.37.0. Older files load with no events.
- Synced to collaborators like other canvas data, so co-authors see the same wiring.

## 12. Milestones

1. **M1 — core.** Event list, storage and version bump, dispatcher with delays and chain cap,
   waypoint arrival and leaving as sources, Events panel, test-fire button.
2. **M2 — rigs.** Idle clip, listen rows that play clips, tap and clip-ended sources. Test
   with the pig's two animations.
3. **M3 — other listeners.** Particles, flip-books, audio.
4. **M4 — navigation action.** "Go to waypoint", with the tree-view link.
5. **M5 — web.** Export the event data; dispatcher in the web player.

## 13. Settled questions (zynx, 2026-12-14)

- **"Go to waypoint" does not need an edge.** Any waypoint can be the target; the tree view
  shows the jump as its own kind of link.
- **A "when tapped" row adds to the element's ON_TOUCH play; it does not replace it.** The
  two are independent. An artist who wants only the event turns the play mode off.
- **Leaving a waypoint does not stop one-shot animations its arrival started.** They finish.
  Only pending delayed events are dropped.
- **No repeat interval** in the first version; one delay per fire row.

## 14. Build status (2026-12-14)

Built (file format INFPNT000038 / 0.37.0):

- Event list on the canvas (`src/Events/CanvasEvents.hpp`); File > Events… panel with
  rename, note, usage count, Test and Delete (`src/Events/EventsGUI.*`).
- Dispatcher in `ReaderMode` (delays, dropped on leaving, chain cap 32). Waypoints fire on
  arrival (when the camera arrives, with the audio rule) and on leaving; rows are edited in
  the Waypoint tool.
- Rigs: listen rows (clip, loop, hold-or-idle), "when tapped" and "when a play-once clip
  ends" fire rows, edited in the rig's settings. The existing clip choice is the idle clip.
- Web: the export writes `scene.events`, waypoint `onArrive` / `onLeave`, rig `listen` /
  `fireTap` / `fireEnd`; the player has the same dispatcher.

Not built: particle, flip-book and audio listeners (M3); "go to waypoint" (M4); "canvas
started" source; live sync of event edits to collaborators already connected (they get
events when they join or open the file); the built-in-events view of AUTO / ON_TOUCH (the
play modes simply keep working beside event rows).

Checked: a 0.36 canvas loads, saves as 0.37 and loads again; the web dispatcher with
injected rows on the pig rig (delayed arrival event, play once then idle, hold, clip-end
event, leave event, delayed events dropped on leaving). Not checked: the app's menus and
desktop playback, which need a person at the window.

### Rig menu revision (2026-12-14, after zynx's first try)

- The rig's events are grouped **per animation**, each a collapsible section: *Play it
  when* (a tap on the rig, or an event; loop, or once then hold / back to idle) and *When
  it finishes playing once, fire*. A separate *Rig tapped* section fires events for other
  things to hear.
- "This rig is tapped" is a built-in the listen rows can name (`EVENT_ID_TAPPED`), so a tap
  can play a clip without an event in between.
- "Clip ended" fire rows are stored per clip (`RigClipEnd`; clip "" = any). This is file
  format INFPNT000039 / 0.38.0; 0.37.0 files load, with their rows as "any clip".
- The section also shows in the layer properties when the layer holds exactly one rig, in
  its own scrolling box (the layer panel has a fixed height).

### M3 (part) and M4 (2026-12-14) — file format INFPNT000040 / 0.39.0

- **Go to waypoint.** The *waypoint* listens: "Bring the reader here when:" rows in the
  Waypoint tool (`Waypoint::goHereOn`). The dispatcher calls `navigate_to`, so history, back
  and transitions behave as for a choice button; no edge needed. Storing the link on the
  target avoids a waypoint reference that could rot. The tree view does not draw these
  jumps yet.
- **Particle effects.** `startOn` / `stopOn` rows on the component (a start replays the
  effect, as a tap does; stop clears it). Edited when the effect is selected, or in the
  layer properties when the layer holds one effect.
- **Flip-books.** One "play" and one "stop" event id on the folder (`DisplayData`), set in
  the Flip-Book section. Play restarts from the first frame; stop resets to it.
- Web export and player carry all three.

Checked: 0.36 and 0.38 files load and save as 0.39; in the web player with injected data,
effects stop and start, a flip-book is set playing, and an event navigates with history so
back returns. Not checked: the app's menus and desktop behaviour.

Still not built: the tree-view link for event jumps; live sync.

### Sound on an event (2026-12-14) — file format INFPNT000041 / 0.40.0

The sound belongs to the event, set in File > Events: attach an mp3, "Loop, as the
background sound", and "Stops the background sound". Whatever fires the event plays it.

- Not looping: plays once *over* the current sound (`AudioEngine::play_over`, up to 8 at a
  time). Looping: replaces the background sound, until the next arrival applies the
  waypoint audio rule again.
- Stored as `CanvasEvent::audioId` in a block after the event list
  (`CanvasEvents::save_sounds`). Shares the 30 MB canvas audio budget.
- `ResourceManager::save_file` now keeps resources that only a waypoint or an event refers
  to; before, it kept only what layers used.
- Web: `scene.events[].audio / audioLoops / stopAudio`; the player does the same.
- Test aid: `--recover-canvas <in> <out> event-sound=<mp3>` adds an event with that sound.

Checked: a sound added that way survives save and reload and is exported; in the web
player it plays over, becomes the background when looping, and "stop" clears the
background. Not checked: the menu, and how it sounds on the desktop.
