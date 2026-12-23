// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <string>

#include "coop/Math.h"

class ZRagdollHandler;

// Puts a body (a ragdoll) somewhere else exactly. A ragdoll is a set of PhysX rigid bodies, and the
// character's own matrix only follows them, so writing that matrix moves nothing. This moves the rigid
// bodies themselves, all by the same amount, through the engine's own IPhysicsObject::SetTransform
// (which locks the physics scene and calls PhysX's setGlobalPose). It can't be caught on a railing or a
// door frame the way a body pushed there with impulses was.
//
// Where the rigid bodies are is read out of the engine function that pushes them
// (ZRagdollHandler::ApplyImpulseOnRagdoll). Install checks that function's code uses exactly the
// offsets used here; on a game build where it doesn't, this stays off and says why.
namespace RagdollMover {
// Checks the engine's code. Once, at start-up, before anything else here is used.
void Install();
bool Available();
// "on", or what didn't match.
const std::string& State();

// How many rigid bodies the ragdoll has now: 0 if it isn't simulated (or isn't readable).
int BodyCount(ZRagdollHandler* p_Ragdoll);

// Moves all of it by p_Delta metres. False if there was nothing to move.
bool Shift(ZRagdollHandler* p_Ragdoll, const coop::Vec3& p_Delta);
}
