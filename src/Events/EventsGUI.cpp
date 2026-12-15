#include "EventsGUI.hpp"
#include "../World.hpp"
#include "../MainProgram.hpp"
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/WaypointGraph.hpp"
#include "../CanvasComponents/SkeletalCanvasComponent.hpp"
#include "../CanvasComponents/ParticleCanvasComponent.hpp"
#include "../GUIStuff/GUIManager.hpp"
#include "../GUIStuff/Elements/DropDown.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "../GUIStuff/ElementHelpers/CheckBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/LayoutHelpers.hpp"
#include "../GUIStuff/ElementHelpers/NumberSliderHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include <Helpers/Logger.hpp>
#include <map>

namespace EventsGUI {
using namespace GUIStuff;
using namespace ElementHelpers;

namespace {

// Every rig on the canvas.
template <typename F> void for_each_rig(World& world, F&& f) {
    for (auto* oi : world.drawProg.layerMan.get_flattened_component_list()) {
        if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::SKELETAL) continue;
        f(static_cast<SkeletalCanvasComponent&>(oi->obj->get_comp()));
    }
}
template <typename F> void for_each_waypoint(World& world, F&& f) {
    if (auto& nodes = world.wpGraph.get_nodes())
        for (auto& info : *nodes) f(*info.obj);
}

// The picker's choices: "(none)" then every event, with the ids alongside.
void event_choices(const World& world, std::vector<std::string>& names, std::vector<uint32_t>& ids) {
    names = {"(none)"};
    ids = {0};
    for (const CanvasEvent& e : world.events.list) {
        names.push_back(e.name.empty() ? "(unnamed)" : e.name);
        ids.push_back(e.id);
    }
}
uint32_t index_of(const std::vector<uint32_t>& ids, uint32_t id) {
    for (uint32_t i = 0; i < ids.size(); ++i) if (ids[i] == id) return i;
    return 0;
}

}  // namespace

Usage usage_of(World& world, uint32_t eventId) {
    Usage u;
    auto count = [&](const std::vector<EventFireRow>& rows) { for (auto& r : rows) if (r.eventId == eventId) ++u.firedBy; };
    auto hears = [&](const std::vector<EventFireRow>& rows) { for (auto& r : rows) if (r.eventId == eventId) ++u.heardBy; };
    for_each_waypoint(world, [&](Waypoint& w) { count(w.get_on_arrive()); count(w.get_on_leave()); hears(w.get_go_here_on()); });
    for (auto* oi : world.drawProg.layerMan.get_flattened_component_list()) {
        if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::PARTICLE) continue;
        auto& pc = static_cast<ParticleCanvasComponent&>(oi->obj->get_comp());
        hears(pc.d.startOn); hears(pc.d.stopOn);
    }
    for_each_rig(world, [&](SkeletalCanvasComponent& sc) {
        count(sc.d.fireOnTap);
        for (auto& ce : sc.d.clipEnds) count(ce.rows);
        for (auto& r : sc.d.listenRows) if (r.eventId == eventId) ++u.heardBy;
    });
    return u;
}

void fire_rows(GUIManager& gui, World& world, const char* id, std::string_view title,
               std::vector<EventFireRow>* rows, const std::function<void()>& onChange, bool withDelay) {
    std::vector<std::string> names;
    std::vector<uint32_t> ids;
    event_choices(world, names, ids);
    World* w = &world;
    auto changed = [w, onChange, &gui] { w->set_has_unsaved_local_changes(true); if (onChange) onChange(); gui.set_to_layout(); };

    gui.new_id(id, [&] {
        text_label(gui, title);
        for (size_t i = 0; i < rows->size(); ++i) {
            gui.new_id(i, [&] {
                EventFireRow& row = (*rows)[i];
                row.uiIndex = index_of(ids, row.eventId);
                left_to_right_line_layout(gui, [&] {
                    gui.element<DropDown<uint32_t>>("event", &row.uiIndex, names, DropdownOptions{
                        .onClick = [rows, i, ids, changed] {
                            if (i < rows->size() && (*rows)[i].uiIndex < ids.size()) (*rows)[i].eventId = ids[(*rows)[i].uiIndex];
                            changed();
                        }
                    });
                    text_button(gui, "remove", "Remove", {
                        .onClick = [rows, i, changed] { if (i < rows->size()) rows->erase(rows->begin() + static_cast<std::ptrdiff_t>(i)); changed(); }
                    });
                });
                if (withDelay)
                    slider_scalar_field<float>(gui, "delay", "After (s)", &row.delay, 0.0f, CanvasEvents::DELAY_MAX,
                        { .decimalPrecision = 2, .onEdit = changed });
            });
        }
        left_to_right_line_layout(gui, [&] {
            text_button(gui, "add", "Add", {
                .onClick = [rows, w, changed] {
                    // Starts on the first event; with none yet, makes one.
                    if (w->events.list.empty()) w->events.add(w->events.fresh_name());
                    rows->push_back(EventFireRow{w->events.list.front().id, 0.0f});
                    changed();
                }
            });
            text_button(gui, "add new", "Add with a new event", {
                .onClick = [rows, w, changed] {
                    rows->push_back(EventFireRow{w->events.add(w->events.fresh_name()), 0.0f});
                    changed();
                }
            });
        });
    });
}

void event_picker(GUIManager& gui, World& world, const char* id, std::string_view label,
                  uint32_t* uiIndex, uint32_t current, const std::function<void(uint32_t)>& onPick) {
    std::vector<std::string> names;
    std::vector<uint32_t> ids;
    event_choices(world, names, ids);
    *uiIndex = index_of(ids, current);
    World* w = &world;
    gui.new_id(id, [&] {
        left_to_right_line_layout(gui, [&] {
            text_label(gui, label);
            gui.element<DropDown<uint32_t>>("event", uiIndex, names, DropdownOptions{
                .onClick = [uiIndex, ids, onPick, w, &gui] {
                    if (*uiIndex < ids.size() && onPick) onPick(ids[*uiIndex]);
                    w->set_has_unsaved_local_changes(true);
                    gui.set_to_layout();
                }
            });
        });
    });
}

namespace {
std::map<std::string, bool> g_groupOpen;   // menu state only
}
void section(GUIManager& gui, const char* id, const std::string& key, const std::string& title, size_t count,
             const std::function<void()>& body) {
    bool* open = &g_groupOpen.try_emplace(key, false).first->second;
    text_button_with_icon(gui, id, *open ? "data/icons/droparrow.svg" : "data/icons/droparrowclose.svg",
        count ? title + " (" + std::to_string(count) + ")" : title, {
        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
        .wide = true,
        .centered = false,
        .onClick = [open, &gui] { *open = !*open; gui.set_to_layout(); }
    });
    if (*open) body();
}

void particle_events(GUIManager& gui, World& world, ParticleCanvasComponent& fx, const std::function<void()>& onChange) {
    gui.new_id("particle events", [&] {
        section(gui, "events group", "particle", "Events", fx.d.startOn.size() + fx.d.stopOn.size(), [&] {
            fire_rows(gui, world, "start", "Start the effect when:", &fx.d.startOn, onChange, false);
            fire_rows(gui, world, "stop", "Stop the effect when:", &fx.d.stopOn, onChange, false);
        });
    });
}

namespace {
// Which sections of the rig menu are open (menu state only, per section title).
std::map<std::string, bool> g_sectionOpen;

void collapsing(GUIManager& gui, const char* id, const std::string& key, const std::string& title, bool openByDefault, const std::function<void()>& body) {
    auto [it, fresh] = g_sectionOpen.try_emplace(key, openByDefault);
    bool* open = &it->second;
    text_button_with_icon(gui, id, *open ? "data/icons/droparrow.svg" : "data/icons/droparrowclose.svg", title, {
        .drawType = SelectableButton::DrawType::TRANSPARENT_ALL,
        .wide = true,
        .centered = false,
        .onClick = [open, &gui] { *open = !*open; gui.set_to_layout(); }
    });
    if (*open) body();
}
}  // namespace

void rig_events(GUIManager& gui, World& world, SkeletalCanvasComponent& sk, const std::function<void()>& onChange) {
    const std::vector<std::string> clips = sk.clip_names();
    if (clips.empty()) {
        text_label_light(gui, "Bring the rig into view to list its animations.");
        return;
    }
    const std::string idle = sk.active_clip();
    auto* listen = &sk.d.listenRows;

    // What can start a clip: a tap on this rig, or any of the canvas's events.
    std::vector<std::string> names{"(none)", "This rig is tapped"};
    std::vector<uint32_t> ids{0, EVENT_ID_TAPPED};
    for (const CanvasEvent& e : world.events.list) { names.push_back(e.name.empty() ? "(unnamed)" : e.name); ids.push_back(e.id); }

    World* w = &world;
    auto changed = [w, onChange, &gui] { w->set_has_unsaved_local_changes(true); if (onChange) onChange(); gui.set_to_layout(); };

    // One "when it finishes" list per clip. Made before any pointer into the
    // vector is handed to the menus below.
    for (const std::string& clip : clips)
        if (std::none_of(sk.d.clipEnds.begin(), sk.d.clipEnds.end(), [&](const RigClipEnd& ce) { return ce.clip == clip; }))
            sk.d.clipEnds.push_back(RigClipEnd{clip, {}});

    gui.new_id("rig events", [&] {
        for (size_t ci = 0; ci < clips.size(); ++ci) {
            const std::string clip = clips[ci];
            const bool isIdle = clip == idle;
            // Rows that play this clip ("" in a row means the idle clip).
            std::vector<size_t> mine;
            for (size_t i = 0; i < listen->size(); ++i)
                if ((*listen)[i].clip == clip || ((*listen)[i].clip.empty() && isIdle)) mine.push_back(i);
            RigClipEnd* ends = nullptr;
            for (RigClipEnd& ce : sk.d.clipEnds) if (ce.clip == clip) ends = &ce;
            const size_t used = mine.size() + (ends ? ends->rows.size() : 0);

            gui.new_id(ci, [&] {
                collapsing(gui, "clip section", "clip:" + clip,
                           "Animation: " + clip + (isIdle ? " (idle)" : "") + (used ? "  [" + std::to_string(used) + "]" : ""),
                           used > 0, [&] {
                    text_label(gui, "Play it when:");
                    for (size_t k = 0; k < mine.size(); ++k) {
                        const size_t i = mine[k];
                        gui.new_id(k, [&] {
                            RigListenRow& row = (*listen)[i];
                            row.uiIndex = index_of(ids, row.eventId);
                            left_to_right_line_layout(gui, [&] {
                                gui.element<DropDown<uint32_t>>("event", &row.uiIndex, names, DropdownOptions{
                                    .onClick = [listen, i, ids, changed] {
                                        if (i < listen->size() && (*listen)[i].uiIndex < ids.size()) (*listen)[i].eventId = ids[(*listen)[i].uiIndex];
                                        changed();
                                    }
                                });
                                text_button(gui, "remove", "Remove", {
                                    .onClick = [listen, i, changed] { if (i < listen->size()) listen->erase(listen->begin() + static_cast<std::ptrdiff_t>(i)); changed(); }
                                });
                            });
                            checkbox_boolean_field(gui, "loop", "Loop", &row.loop, changed);
                            if (!row.loop)
                                checkbox_boolean_field(gui, "hold", "Then hold the last frame (else back to idle)", &row.holdLast, changed);
                        });
                    }
                    left_to_right_line_layout(gui, [&] {
                        text_button(gui, "add tap", "Add: tapped", {
                            .onClick = [listen, clip, changed] { RigListenRow r; r.eventId = EVENT_ID_TAPPED; r.clip = clip; listen->push_back(r); changed(); }
                        });
                        text_button(gui, "add event", "Add: event", {
                            .onClick = [listen, clip, w, changed] {
                                if (w->events.list.empty()) w->events.add(w->events.fresh_name());
                                RigListenRow r; r.eventId = w->events.list.front().id; r.clip = clip;
                                listen->push_back(r); changed();
                            }
                        });
                        text_button(gui, "add new", "Add: new event", {
                            .onClick = [listen, clip, w, changed] {
                                RigListenRow r; r.eventId = w->events.add(w->events.fresh_name()); r.clip = clip;
                                listen->push_back(r); changed();
                            }
                        });
                    });
                    if (ends) fire_rows(gui, world, "ends", "When it finishes playing once, fire:", &ends->rows, onChange);
                });
            });
        }
        collapsing(gui, "tap section", "rig tap", "Rig tapped" + (sk.d.fireOnTap.empty() ? std::string() : "  [" + std::to_string(sk.d.fireOnTap.size()) + "]"),
                   !sk.d.fireOnTap.empty(), [&] {
            fire_rows(gui, world, "rig tap rows", "When the rig is tapped, fire:", &sk.d.fireOnTap, onChange);
        });
    });
}

void events_panel(GUIManager& gui, World& world, const PickSound& pickSound) {
    World* w = &world;
    auto changed = [w, &gui] { w->set_has_unsaved_local_changes(true); gui.set_to_layout(); };
    gui.new_id("events panel", [&] {
        text_label_centered(gui, "Events");
        if (world.events.list.empty())
            text_label_light(gui, "No events yet. An event is a name that waypoints and taps can fire, and that rigs can react to.");
        for (size_t i = 0; i < world.events.list.size(); ++i) {
            gui.new_id(i, [&] {
                CanvasEvent& e = world.events.list[i];
                const uint32_t eventId = e.id;
                input_text_field(gui, "name", "Name", &e.name, { .onEdit = changed });
                input_text_field(gui, "description", "Note", &e.description, { .onEdit = changed });
                // The event's sound: played every time the event fires.
                if (e.has_audio()) {
                    auto res = world.netObjMan.get_obj_temporary_ref_from_id<ResourceData>(e.audioId);
                    left_to_right_line_layout(gui, [&] {
                        text_label(gui, "Sound: " + ((res && !res->name.empty()) ? res->name : std::string("?")));
                        text_button(gui, "sound clear", "Remove", {
                            .onClick = [w, eventId, changed] {
                                if (CanvasEvent* ev = w->events.find(eventId)) { ev->audioId = {}; ev->audioLoops = false; }
                                changed();
                            }
                        });
                    });
                    checkbox_boolean_field(gui, "sound loop", "Loop, as the background sound", &e.audioLoops, changed);
                }
                else {
                    text_button(gui, "sound attach", "Attach a sound (mp3)…", {
                        .wide = true,
                        .onClick = [w, eventId, changed, pickSound] {
                            if (!pickSound) return;
                            pickSound([w, eventId, changed](const std::filesystem::path& file) {
                                std::error_code ec;
                                const auto size = std::filesystem::file_size(file, ec);
                                if (ec) return;
                                const size_t current = Waypoint::compute_canvas_audio_total_bytes(*w);
                                if (current + static_cast<size_t>(size) > Waypoint::TOTAL_AUDIO_BUDGET_BYTES) {
                                    Logger::get().log("WORLDFATAL", "Sound not attached: the canvas would hold more than 30 MB of audio.");
                                    return;
                                }
                                auto res = w->rMan.add_resource_file(file);
                                CanvasEvent* ev = w->events.find(eventId);
                                if (!res || !ev) return;
                                ev->audioId = res.get_net_id();
                                changed();
                            });
                        }
                    });
                }
                checkbox_boolean_field(gui, "sound stop", "Stops the background sound", &e.stopAudio, changed);
                const Usage u = usage_of(world, eventId);
                left_to_right_line_layout(gui, [&] {
                    text_label_light(gui, "Fired by " + std::to_string(u.firedBy) + ", heard by " + std::to_string(u.heardBy));
                    text_button(gui, "test", "Test", {
                        .onClick = [w, eventId] { w->readerMode.test_fire(eventId); }
                    });
                    // Deleting removes every row that used the event.
                    text_button(gui, "delete", (u.firedBy + u.heardBy) ? "Delete (and its rows)" : "Delete", {
                        .onClick = [w, eventId, changed] {
                            auto strip = [eventId](std::vector<EventFireRow>& rows) { std::erase_if(rows, [eventId](const EventFireRow& r) { return r.eventId == eventId; }); };
                            for_each_waypoint(*w, [&](Waypoint& wp) { strip(wp.mutable_on_arrive()); strip(wp.mutable_on_leave()); strip(wp.mutable_go_here_on()); });
                            for (auto* oi : w->drawProg.layerMan.get_flattened_component_list()) {
                                if (!oi || oi->obj->get_comp().get_type() != CanvasComponentType::PARTICLE) continue;
                                auto& pc = static_cast<ParticleCanvasComponent&>(oi->obj->get_comp());
                                strip(pc.d.startOn); strip(pc.d.stopOn);
                            }
                            for_each_rig(*w, [&](SkeletalCanvasComponent& sc) {
                                strip(sc.d.fireOnTap);
                                for (auto& ce : sc.d.clipEnds) strip(ce.rows);
                                std::erase_if(sc.d.listenRows, [eventId](const RigListenRow& r) { return r.eventId == eventId; });
                            });
                            w->events.remove(eventId);
                            changed();
                        }
                    });
                });
            });
        }
        text_button(gui, "new event", "New event", {
            .wide = true,
            .onClick = [w, changed] { w->events.add(w->events.fresh_name()); changed(); }
        });
    });
}

}  // namespace EventsGUI
