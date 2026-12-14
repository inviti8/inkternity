#pragma once
// docs/design/EVENTS.md §8 — the menus that wire events together.
#include "CanvasEvents.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class World;
namespace GUIStuff { class GUIManager; }

namespace EventsGUI {

// An editable list of "fire event E after D seconds" rows. `rows` must outlive
// the frame (a member of the waypoint or component, never a local).
void fire_rows(GUIStuff::GUIManager& gui, World& world, const char* id, std::string_view title,
               std::vector<EventFireRow>* rows, const std::function<void()>& onChange);

// A rig's "when event E, play clip C" rows. `clips` are the rig's animation names.
void rig_listen_rows(GUIStuff::GUIManager& gui, World& world, std::vector<RigListenRow>* rows,
                     const std::vector<std::string>& clips, const std::function<void()>& onChange);

// The Events panel's content: the list, with rename, description, usage, test, delete.
void events_panel(GUIStuff::GUIManager& gui, World& world);

// How many fire rows and listen rows across the canvas use this event.
struct Usage { int firedBy = 0; int heardBy = 0; };
Usage usage_of(World& world, uint32_t eventId);

}  // namespace EventsGUI
