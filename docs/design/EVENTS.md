# EVENTS.md — named canvas events that connect waypoints, taps and animated elements

**Status:** PROPOSED (2026-12-13). Design agreed in discussion with zynx; nothing built.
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
  as a distinct kind of link so the artist can still see the flow. (Open: whether to require
  an edge instead, which would keep the graph the single source of truth.)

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

## 13. Open questions

- Should "go to waypoint" require an existing edge (§6)?
- Should a tap that fires an event also still run the element's ON_TOUCH play, or does
  adding a "when tapped" row replace it?
- Does leaving a waypoint stop one-shot animations that its arrival started, or let them
  finish?
- Is one delay per fire row enough, or is a repeat interval wanted (fire every N seconds
  while at a waypoint)?
