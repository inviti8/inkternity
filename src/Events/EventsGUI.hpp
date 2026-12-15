#pragma once
// docs/design/EVENTS.md §8 — the menus that wire events together.
#include <filesystem>
#include "CanvasEvents.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class World;
class SkeletalCanvasComponent;
class ParticleCanvasComponent;
namespace GUIStuff { class GUIManager; }

namespace EventsGUI {

// An editable list of "fire event E after D seconds" rows. `rows` must outlive
// the frame (a member of the waypoint or component, never a local).
void fire_rows(GUIStuff::GUIManager& gui, World& world, const char* id, std::string_view title,
               std::vector<EventFireRow>* rows, const std::function<void()>& onChange, bool withDelay = true);

// One event choice ("(none)" or an event). `uiIndex` is the picker's own storage
// and must outlive the frame; `onPick` gets the chosen event id (0 = none).
void event_picker(GUIStuff::GUIManager& gui, World& world, const char* id, std::string_view label,
                  uint32_t* uiIndex, uint32_t current, const std::function<void(uint32_t)>& onPick);

// A collapsible group for event settings, closed until opened. `key` names its
// open state (kept for the session); `count` is shown in the header when not 0.
void section(GUIStuff::GUIManager& gui, const char* id, const std::string& key, const std::string& title, size_t count,
             const std::function<void()>& body);

// A particle effect's events: what starts it and what stops it.
void particle_events(GUIStuff::GUIManager& gui, World& world, ParticleCanvasComponent& fx, const std::function<void()>& onChange);

// A rig's events, one collapsible section per animation: what makes it play (a tap
// on the rig, or an event), and what it fires when it finishes a play-once run; then
// what a tap on the rig fires for other things to hear.
void rig_events(GUIStuff::GUIManager& gui, World& world, SkeletalCanvasComponent& rig, const std::function<void()>& onChange);

// The Events panel's content: the list, with rename, description, usage, test, delete.
// `pickSound` opens a file picker for an mp3 and hands the chosen path back.
using PickSound = std::function<void(std::function<void(const std::filesystem::path&)>)>;
void events_panel(GUIStuff::GUIManager& gui, World& world, const PickSound& pickSound);

// How many fire rows and listen rows across the canvas use this event.
struct Usage { int firedBy = 0; int heardBy = 0; };
Usage usage_of(World& world, uint32_t eventId);

}  // namespace EventsGUI
