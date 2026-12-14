#pragma once
// docs/design/EVENTS.md — named canvas events that connect waypoints, taps and
// animated elements. Plain data: everything refers to an event by its stable
// numeric id (never its name, never a network object id), so renaming an event
// or saving and loading the canvas cannot break a link.

#include <cereal/types/string.hpp>
#include <cereal/types/vector.hpp>
#include <Helpers/NetworkingObjects/NetObjID.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

struct CanvasEvent {
    uint32_t id = 0;
    std::string name;
    std::string description;
    // A sound the event plays whenever it fires (0.40.0; saved by
    // CanvasEvents::save_sounds, not by serialize, so older files stay readable).
    // audioId: the mp3's ResourceData, or {} for none. Without audioLoops the sound
    // plays once over whatever is playing; with it, it becomes the background
    // sound. stopAudio silences the background sound (before any sound starts).
    NetworkingObjects::NetObjID audioId{};
    bool audioLoops = false;
    bool stopAudio = false;
    bool has_audio() const { return !(audioId == NetworkingObjects::NetObjID{}); }
    template <class Archive> void serialize(Archive& a) { a(id, name, description); }
};

// "Fire event E after D seconds." Held by whatever fires: a waypoint (on arrival,
// on leaving), an element (when tapped, when its animation ends).
struct EventFireRow {
    uint32_t eventId = 0;   // 0 = not chosen yet
    float delay = 0.0f;
    uint32_t uiIndex = 0;   // menus only (the picker's selection); not saved
    template <class Archive> void serialize(Archive& a) { a(eventId, delay); }
};

// "When event E arrives, play clip C." Held by a rig.
struct RigListenRow {
    uint32_t eventId = 0;
    std::string clip;       // "" = the rig's idle clip
    bool loop = false;      // false: play once
    bool holdLast = false;  // after playing once: hold the last frame (true) or go back to idle (false)
    uint32_t uiIndex = 0, uiClip = 0;   // menus only; not saved
    template <class Archive> void serialize(Archive& a) { a(eventId, clip, loop, holdLast); }
};

// A built-in event a rig's listen row can name: "this rig was tapped". It never
// goes through the dispatcher and is not in the canvas's list.
constexpr uint32_t EVENT_ID_TAPPED = 0xFFFFFFFFu;

// "When clip C finishes a play-once run, fire these." clip "" = any clip.
struct RigClipEnd {
    std::string clip;
    std::vector<EventFireRow> rows;
    template <class Archive> void serialize(Archive& a) { a(clip, rows); }
};

// The canvas's list of events.
class CanvasEvents {
public:
    static constexpr float DELAY_MAX = 30.0f;

    std::vector<CanvasEvent> list;
    uint32_t nextId = 1;

    uint32_t add(const std::string& name) {
        list.push_back(CanvasEvent{nextId, name, {}});
        return nextId++;
    }
    CanvasEvent* find(uint32_t id) {
        auto it = std::find_if(list.begin(), list.end(), [id](const CanvasEvent& e) { return e.id == id; });
        return it == list.end() ? nullptr : &*it;
    }
    const CanvasEvent* find(uint32_t id) const { return const_cast<CanvasEvents*>(this)->find(id); }
    std::string name_of(uint32_t id) const {
        const CanvasEvent* e = find(id);
        return e ? (e->name.empty() ? "(unnamed)" : e->name) : std::string("(none)");
    }
    void remove(uint32_t id) { std::erase_if(list, [id](const CanvasEvent& e) { return e.id == id; }); }
    // A name not yet in the list: "event", "event 2", ...
    std::string fresh_name() const {
        for (int n = 1;; ++n) {
            const std::string candidate = n == 1 ? std::string("event") : "event " + std::to_string(n);
            if (std::none_of(list.begin(), list.end(), [&](const CanvasEvent& e) { return e.name == candidate; })) return candidate;
        }
    }
    void clear() { list.clear(); nextId = 1; }

    template <class Archive> void serialize(Archive& a) { a(list, nextId); }

    // The sounds, as a block of their own after the list (0.40.0).
    template <class Archive> void save_sounds(Archive& a) const {
        uint32_t n = 0;
        for (const auto& e : list) if (e.has_audio() || e.stopAudio) ++n;
        a(n);
        for (const auto& e : list) if (e.has_audio() || e.stopAudio) a(e.id, e.audioId, e.audioLoops, e.stopAudio);
    }
    template <class Archive> void load_sounds(Archive& a) {
        uint32_t n = 0;
        a(n);
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t id = 0; NetworkingObjects::NetObjID audioId{}; bool loops = false, stop = false;
            a(id, audioId, loops, stop);
            if (CanvasEvent* e = find(id)) { e->audioId = audioId; e->audioLoops = loops; e->stopAudio = stop; }
        }
    }
};
