// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

// HITMAN Co-op's look, built to sit beside the game's own menus: near-black glass, hard edges, big
// white capitals, one signature red, and a white bar with dark type for what is selected.
//
// Every size is in design pixels: pixels of a 1920x1080 screen. Begin() works out how many real ones
// that is on this screen, for type and layout alike, so a page looks the same at 720p and at 4K. Text
// is always measured: it wraps, or ends in "...", and never leaves its box.
#include <imgui.h>

#include <string>

namespace Kit {
    // ---- Colours -------------------------------------------------------------------------------
    inline const ImVec4 c_Red(0.88f, 0.06f, 0.11f, 1.f);       // the signature red
    inline const ImVec4 c_RedDim(0.52f, 0.04f, 0.07f, 1.f);
    inline const ImVec4 c_Ink(0.04f, 0.04f, 0.045f, 1.f);      // dark type on white
    inline const ImVec4 c_Paper(0.97f, 0.97f, 0.96f, 1.f);     // type, and the selection bar
    inline const ImVec4 c_Soft(0.80f, 0.80f, 0.82f, 1.f);      // body type
    inline const ImVec4 c_Muted(0.60f, 0.61f, 0.64f, 1.f);     // secondary type
    inline const ImVec4 c_Faint(0.42f, 0.43f, 0.46f, 1.f);     // hints
    inline const ImVec4 c_Gold(1.f, 0.79f, 0.34f, 1.f);        // codes, waiting
    inline const ImVec4 c_Partner(0.72f, 0.52f, 1.f, 1.f);     // the partner: purple, as their Instinct glow
    inline const ImVec4 c_Good(0.36f, 0.84f, 0.50f, 1.f);
    inline const ImVec4 c_Warn(1.f, 0.64f, 0.22f, 1.f);

    ImU32 Col(const ImVec4& p_Colour, float p_Alpha = 1.f);
    ImVec4 White(float p_Alpha);
    ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t);

    // ---- Scale and fonts -----------------------------------------------------------------------
    // Before drawing anything: p_Scale is the player's own size setting (1 = as designed).
    void Begin(float p_Scale);
    float S(float p_Pixels); // design pixels on this screen

    enum class Weight { Light, Regular, Medium, Bold, Black };
    ImFont* Font(Weight p_Weight);
    // For ImGui's own text and widgets. p_Size in design pixels, as everywhere.
    void PushFont(Weight p_Weight, float p_Size);
    void PopFont();

    // The sizes of type there are.
    constexpr float c_Display = 50.f, c_Title = 30.f, c_Large = 24.f, c_BodySize = 20.f, c_Small = 17.f, c_Label = 15.f;

    // ---- The window's theme --------------------------------------------------------------------
    void PushTheme();
    void PopTheme();

    // ---- Type ----------------------------------------------------------------------------------
    std::string Upper(const std::string& p_Text); // only ASCII; icons and other letters pass through
    float TextWidth(Weight p_Weight, float p_Size, const std::string& p_Text, float p_Spacing = 0.f);
    // The text, cut short with "..." to fit p_Width real pixels.
    std::string Fit(Weight p_Weight, float p_Size, const std::string& p_Text, float p_Width);
    // Drawn at a place (real pixels, the top left of its line); it doesn't move the cursor.
    void Draw(ImDrawList* p_List, Weight p_Weight, float p_Size, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Spacing = 0.f);
    // The same, its capitals centred on the height p_Y.
    void DrawMid(ImDrawList* p_List, Weight p_Weight, float p_Size, float p_X, float p_Y, ImU32 p_Colour, const std::string& p_Text, float p_Spacing = 0.f);
    // An icon with its middle exactly there.
    void DrawIcon(ImDrawList* p_List, const char* p_Icon, float p_Size, ImVec2 p_Middle, ImU32 p_Colour);
    // Wrapped into p_Width; returns the height it takes (p_List null: only measured).
    float DrawWrapped(ImDrawList* p_List, Weight p_Weight, float p_Size, ImVec2 p_At, float p_Width, ImU32 p_Colour, const std::string& p_Text);

    // The same in the page's flow. Text wraps to the space there is.
    void Text(Weight p_Weight, float p_Size, const ImVec4& p_Colour, const char* p_Format, ...);
    void Caption(const char* p_Format, ...); // small, muted
    void Body(const char* p_Format, ...);
    // A small label in spaced capitals, over what it names.
    void Label(const char* p_Text, const ImVec4& p_Colour = c_Muted);
    // A block's title.
    void Heading(const char* p_Text, const char* p_Line = nullptr);
    void IconText(const char* p_Icon, const ImVec4& p_IconColour, const char* p_Text, const ImVec4& p_Colour = c_Soft, float p_Size = c_BodySize);

    // ---- Blocks --------------------------------------------------------------------------------
    // A glass panel, as high as what is in it (p_Height 0) or p_Height real pixels (then it scrolls).
    void BeginPanel(const char* p_Id, float p_Width = 0.f, float p_Height = 0.f, const ImVec4* p_Accent = nullptr);
    void EndPanel();
    void Gap(float p_Pixels = 12.f);
    void Rule();
    // Ends a block drawn by hand: p_Size real pixels from p_At, the next thing p_Gap design pixels under it.
    void Advance(ImVec2 p_At, ImVec2 p_Size, float p_Gap);

    // ---- Controls ------------------------------------------------------------------------------
    enum class Style {
        Primary,   // red: the one thing to do here
        Secondary, // glass
        Ghost,     // text only
        Danger,    // outlined in red
    };
    // Turns white with dark type under the cursor. Width 0: fits its label; -1: the rest of the line; or
    // real pixels. "##id" works as in ImGui. The icon may be null.
    bool Button(const char* p_Icon, const char* p_Label, Style p_Style = Style::Secondary, float p_Width = 0.f, bool p_Enabled = true, float p_Height = 46.f);
    bool IconButton(const char* p_Icon, const char* p_Id, const char* p_Tip, bool p_Enabled = true, float p_Size = 46.f);
    // A large menu tile, like the game's main menu.
    bool Tile(const char* p_Icon, const char* p_Title, const char* p_Line, ImVec2 p_Size, bool p_Primary = false, bool p_Enabled = true);
    // An action with an icon, its name and its key.
    bool Action(const char* p_Icon, const char* p_Label, const std::string& p_Key, const char* p_Tip, float p_Width, bool p_Enabled = true);
    // A tab of the top bar.
    bool Tab(const char* p_Label, bool p_Selected, int p_Badge = 0);
    // An entry of a list on the side of a page.
    bool SideItem(const char* p_Icon, const char* p_Label, bool p_Selected);
    // A small word in a box; clickable ones light up.
    bool Chip(const char* p_Text, bool p_Enabled = true);
    void Pill(const char* p_Text, const ImVec4& p_Colour);
    void KeyCap(const std::string& p_Key);
    float KeyCapWidth(const std::string& p_Key, float p_Size = c_Label);
    void DrawKeyCap(ImDrawList* p_List, const std::string& p_Key, float p_X, float p_MidY, float p_Size, float p_Alpha = 1.f);
    // A one-line field. Returns true when Enter was pressed (with EnterReturnsTrue) or it changed.
    bool Field(const char* p_Id, const char* p_Hint, char* p_Buffer, size_t p_Size, float p_Width = -1.f, ImGuiInputTextFlags p_Flags = 0);

    // ---- Settings rows: a name and what it does on the left, the control on the right --------------
    bool RowToggle(const char* p_Name, const char* p_What, bool* p_Value, bool p_Enabled = true);
    bool RowChoice(const char* p_Name, const char* p_What, int* p_Value, const char* const* p_Items, int p_Count, bool p_Enabled = true);
    bool RowSlider(const char* p_Name, const char* p_What, float* p_Value, float p_Min, float p_Max, const char* p_Format, float p_Step, bool p_Enabled = true);
    bool RowSliderInt(const char* p_Name, const char* p_What, int* p_Value, int p_Min, int p_Max, const char* p_Format, int p_Step = 1);
    bool RowField(const char* p_Name, const char* p_What, char* p_Buffer, size_t p_Size, ImGuiInputTextFlags p_Flags = 0);
    bool RowButton(const char* p_Name, const char* p_What, const char* p_Icon, const char* p_Label, bool p_Enabled = true);
    // For any other control: puts the cursor where it goes and returns its width. RowEnd after.
    float RowBegin(const char* p_Name, const char* p_What, float p_ControlHeight, bool p_Enabled = true);
    void RowEnd();

    // ---- Pictures ------------------------------------------------------------------------------
    // A player's disc with the first letter of their name.
    void DrawAvatar(ImDrawList* p_List, ImVec2 p_Middle, float p_Radius, const std::string& p_Name, const ImVec4& p_Colour);
    // Three bars, p_Bars of them lit.
    void DrawSignal(ImDrawList* p_List, ImVec2 p_At, float p_Height, int p_Bars, const ImVec4& p_Colour);
    // Moves towards p_On (0 to 1) a little every frame; kept per id.
    float Ease(ImGuiID p_Id, bool p_On, float p_Seconds = 0.12f);
    void Tooltip(const char* p_Text);
}
