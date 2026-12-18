// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

// HITMAN Co-op's look: built to sit beside the game's own menus. Near-black panels with hard
// edges, white type in spaced capitals, one signature red, and the game's way of showing what is
// selected (a white bar with dark type). Everything the CO-OP window and the overlay draw goes
// through these, so the whole mod looks like one thing.
#include <imgui.h>

#include <string>

namespace Kit {
    // ---- Colours -------------------------------------------------------------------------------
    inline const ImVec4 c_Red(0.89f, 0.05f, 0.10f, 1.f);       // the signature red
    inline const ImVec4 c_RedDim(0.55f, 0.04f, 0.07f, 1.f);
    inline const ImVec4 c_Ink(0.035f, 0.035f, 0.04f, 1.f);     // panels
    inline const ImVec4 c_Paper(0.96f, 0.96f, 0.95f, 1.f);     // type, and the selection bar
    inline const ImVec4 c_Muted(0.62f, 0.62f, 0.64f, 1.f);     // secondary type
    inline const ImVec4 c_Faint(0.38f, 0.38f, 0.40f, 1.f);     // hints
    inline const ImVec4 c_Gold(1.f, 0.78f, 0.25f, 1.f);        // codes, waiting
    inline const ImVec4 c_Partner(0.71f, 0.48f, 1.f, 1.f);     // the partner: purple, as their Instinct glow
    inline const ImVec4 c_Good(0.35f, 0.85f, 0.45f, 1.f);
    inline const ImVec4 c_Warn(1.f, 0.62f, 0.15f, 1.f);

    ImU32 Col(const ImVec4& p_Colour, float p_Alpha = 1.f);

    // ---- Scale and fonts -----------------------------------------------------------------------
    // The window's scale (Settings), used by every size below.
    void SetScale(float p_Scale);
    float Scale();
    float S(float p_Pixels); // p_Pixels at this scale

    enum class Weight { Light, Regular, Medium, Bold, Black };
    ImFont* Font(Weight p_Weight);
    // Pushes a font at a size relative to the UI's base size (1 = body text).
    void PushFont(Weight p_Weight, float p_Size = 1.f);
    void PopFont();

    // ---- The window's theme --------------------------------------------------------------------
    // Pushed around the CO-OP window (and popped after it): colours, hard edges, spacing.
    void PushTheme();
    void PopTheme();

    // ---- Type ----------------------------------------------------------------------------------
    // Capitals with letter spacing, the way HITMAN titles things. Only ASCII is upper-cased (icons
    // and other letters pass through).
    std::string Upper(const std::string& p_Text);
    float SpacedWidth(ImFont* p_Font, float p_Size, const std::string& p_Text, float p_Spacing);
    void SpacedText(ImDrawList* p_List, ImFont* p_Font, float p_Size, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Spacing);

    // A screen title: big black capitals, and a short red bar under it.
    void Title(const char* p_Text, const char* p_Subtitle = nullptr);
    // A section heading: small bold spaced capitals, muted, a hairline under it.
    void Heading(const char* p_Text);
    // Muted text, wrapped.
    void Caption(const char* p_Format, ...);
    // Body text, wrapped.
    void Body(const char* p_Format, ...);

    // ---- Controls ------------------------------------------------------------------------------
    enum class Style {
        Primary,   // red: the one thing to do here
        Secondary, // outlined
        Ghost,     // text only
        Danger,    // outlined in red
    };
    // A button in the game's style: spaced capitals; under the cursor it turns white with dark
    // type. Width 0: fits its label; -1: the rest of the line. "##id" works as in ImGui.
    bool Button(const char* p_Label, Style p_Style = Style::Secondary, float p_Width = 0.f, float p_Height = 0.f, bool p_Enabled = true);
    // A large menu tile (icon, title, line under it), like the game's main menu.
    bool Tile(const char* p_Id, const char* p_Icon, const char* p_Title, const char* p_Line, ImVec2 p_Size, bool p_Primary = false, bool p_Enabled = true);
    // An entry of the side menu: white bar with dark type when selected. A badge (unread count) if > 0.
    bool NavItem(const char* p_Icon, const char* p_Label, bool p_Selected, int p_Badge = 0);
    // A small capsule with a word in it (status), and a dot.
    void Pill(const char* p_Text, const ImVec4& p_Colour);
    void Dot(const ImVec4& p_Colour, float p_Radius = 4.f);
    // A keyboard key, drawn as a key cap.
    void KeyCap(const char* p_Key);
    // A panel with a coloured edge on the left. EndCard after.
    void BeginCard(const char* p_Id, const ImVec4& p_Accent, float p_Height = 0.f);
    void EndCard();
    // Space between blocks.
    void Gap(float p_Pixels = 10.f);
    // A thin line across.
    void Rule();
}
