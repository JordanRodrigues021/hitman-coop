// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <string>

// Test channel only: writes the game's reflected types whose names contain any of the given
// words (space separated, case-insensitive) to a file, with each class's properties and input
// pin ids. Used to find engine classes the mod can use, such as NPC movement behaviours.
namespace TypeDump {
void Write(const std::string& p_Filter, const std::string& p_Path);
}
