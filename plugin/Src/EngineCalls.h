// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <string>

#include <Glacier/ZEntity.h>
#include <Glacier/ZItem.h>

// The engine functions the mod calls through the SDK: checked at start, because one the SDK can't find
// (after a game update) does nothing when called and says so nowhere. Those we can find ourselves are.
namespace EngineCalls {
    void Install();
    // "all 16 found", or which are missing and which the mod found itself.
    const std::string& State();

    // Takes an item out of the world. False: this game version has no such function we know.
    bool DestroyItem(const TEntityRef<IItemBase>& p_Item);
}
