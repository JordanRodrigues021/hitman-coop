// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <string>

#include <Glacier/ZEntity.h>

// Every entity the mod makes in the game's world. The engine destroys a mission's own entities as it
// clears it, but not these: the partner's stand-in and the rest go on being updated (Restart Mission
// finds them in the mission it rebuilds, the menu still runs them). Their templates come from packages
// the game unloads when another map is loaded, and it stops itself if one is still in use: play one map
// with a partner, go to the menu, start another, and the game was gone, without a crash report.
//
// So they are deleted at the moment the engine destroys its own, inside ClearScene: everything has been
// stopped, and the physics and AI services are still there. A moment earlier the AI's queues still name
// the stand-in, a moment later its physics are half freed; both close the game.
namespace OwnEntities {

// Finds that moment in the game's code. Without it nothing is deleted (as until 0.16.0).
bool Install();
void Uninstall();
bool Installed();

// One just made (an empty one is ignored).
void Add(const ZEntityRef& p_Entity);
// Deletes one of them now, and empties p_Entity.
void Delete(ZEntityRef& p_Entity);
// What the last clearing did, once (for the log); empty if there was none since.
std::string TakeReport();

// Tests: leave them behind, as until 0.16.0.
void LeaveBehind(bool p_Leave);

} // namespace OwnEntities
