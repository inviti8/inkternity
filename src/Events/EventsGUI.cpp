#include "EventsGUI.hpp"
#include "../World.hpp"
#include "../MainProgram.hpp"
#include "../Waypoints/Waypoint.hpp"
#include "../Waypoints/WaypointGraph.hpp"
#include "../CanvasComponents/SkeletalCanvasComponent.hpp"
#include "../GUIStuff/GUIManager.hpp"
#include "../GUIStuff/Elements/DropDown.hpp"
#include "../GUIStuff/ElementHelpers/ButtonHelpers.hpp"
#include "../GUIStuff/ElementHelpers/CheckBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/LayoutHelpers.hpp"
#include "../GUIStuff/ElementHelpers/NumberSliderHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextBoxHelpers.hpp"
#include "../GUIStuff/ElementHelpers/TextLabelHelpers.hpp"
#include <Helpers/Logger.hpp>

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
    for_each_waypoint(world, [&](Waypoint& w) { count(w.get_on_arrive()); count(w.get_on_leave()); });
    for_each_rig(world, [&](SkeletalCanvasComponent& sc) {
        count(sc.d.fireOnTap); count(sc.d.fireOnEnd);
        for (auto& r : sc.d.listenRows) if (r.eventId == eventId) ++u.heardBy;
    });
    return u;
}

void fire_rows(GUIManager& gui, World& world, const char* id, std::string_view title,
               std::vector<EventFireRow>* rows, const std::function<void()>& onChange) {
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

void rig_listen_rows(GUIManager& gui, World& world, std::vector<RigListenRow>* rows,
                     const std::vector<std::string>& clips, const std::function<void()>& onChange) {
    std::vector<std::string> names;
    std::vector<uint32_t> ids;
    event_choices(world, names, ids);
    // Clip choices: the idle clip, then each of the rig's clips.
    std::vector<std::string> clipNames{"(idle clip)"};
    clipNames.insert(clipNames.end(), clips.begin(), clips.end());
    World* w = &world;
    auto changed = [w, onChange, &gui] { w->set_has_unsaved_local_changes(true); if (onChange) onChange(); gui.set_to_layout(); };

    gui.new_id("rig listen rows", [&] {
        text_label(gui, "When an event arrives, play:");
        for (size_t i = 0; i < rows->size(); ++i) {
            gui.new_id(i, [&] {
                RigListenRow& row = (*rows)[i];
                row.uiIndex = index_of(ids, row.eventId);
                row.uiClip = 0;
                for (uint32_t c = 0; c < clips.size(); ++c) if (clips[c] == row.clip) row.uiClip = c + 1;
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
                // The clip list is only known once the rig has been drawn.
                if (!clips.empty() || row.clip.empty()) {
                    left_to_right_line_layout(gui, [&] {
                        text_label(gui, "Clip");
                        gui.element<DropDown<uint32_t>>("clip", &row.uiClip, clipNames, DropdownOptions{
                            .onClick = [rows, i, clips, changed] {
                                if (i < rows->size()) {
                                    const uint32_t c = (*rows)[i].uiClip;
                                    (*rows)[i].clip = (c >= 1 && c - 1 < clips.size()) ? clips[c - 1] : std::string();
                                }
                                changed();
                            }
                        });
                    });
                } else {
                    text_label_light(gui, "Clip: " + row.clip);
                }
                checkbox_boolean_field(gui, "loop", "Loop", &row.loop, changed);
                if (!row.loop)
                    checkbox_boolean_field(gui, "hold", "Hold the last frame (else back to idle)", &row.holdLast, changed);
            });
        }
        left_to_right_line_layout(gui, [&] {
            text_button(gui, "add", "Add", {
                .onClick = [rows, w, changed] {
                    if (w->events.list.empty()) w->events.add(w->events.fresh_name());
                    RigListenRow r;
                    r.eventId = w->events.list.front().id;
                    rows->push_back(r);
                    changed();
                }
            });
            text_button(gui, "add new", "Add with a new event", {
                .onClick = [rows, w, changed] {
                    RigListenRow r;
                    r.eventId = w->events.add(w->events.fresh_name());
                    rows->push_back(r);
                    changed();
                }
            });
        });
    });
}

void events_panel(GUIManager& gui, World& world) {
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
                            for_each_waypoint(*w, [&](Waypoint& wp) { strip(wp.mutable_on_arrive()); strip(wp.mutable_on_leave()); });
                            for_each_rig(*w, [&](SkeletalCanvasComponent& sc) {
                                strip(sc.d.fireOnTap); strip(sc.d.fireOnEnd);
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
