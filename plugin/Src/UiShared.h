// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

// What the overlay (HitmanCoopUi.cpp) and the menu (CoopWindow.cpp) share.
#include <imgui.h>
#include <iterator>

#include "CoopText.h"
#include "IconsMaterialDesign.h"

inline const ImVec4 c_Chat(0.45f, 0.8f, 1.f, 1.f);

// Good and bad news: green and red, or blue and orange for colour-blind players.
struct Palette {
    ImVec4 good, bad;
    ImU32 danger;
};

inline Palette Colours(bool p_ColourBlind) {
    if (p_ColourBlind)
        return { ImVec4(0.35f, 0.65f, 1.f, 1.f), ImVec4(1.f, 0.55f, 0.1f, 1.f), IM_COL32(255, 140, 20, 255) };

    return { ImVec4(0.36f, 0.84f, 0.50f, 1.f), ImVec4(0.96f, 0.25f, 0.27f, 1.f), IM_COL32(255, 70, 60, 255) };
}

// The game menu named by a player's status (EGameUIMenu + 1), or "".
inline const char* MenuName(int p_Menu) {
    return p_Menu > 0 && p_Menu <= static_cast<int>(std::size(c_MenuNames)) ? c_MenuNames[p_Menu - 1] : "";
}

// Signal icons, over the partner's head.
inline constexpr const char* c_SignalIcons[Signal_Count] = { ICON_MD_THUMB_UP, ICON_MD_PAN_TOOL, ICON_MD_SOS, ICON_MD_VISIBILITY };
