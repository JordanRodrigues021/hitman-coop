// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// The HITMAN Co-op look (see UiKit.h).
#include "UiKit.h"

#include <IModSDK.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace Kit {
namespace {
    float g_Scale = 1.f;
    ImGuiStyle g_Saved;
    bool g_Pushed = false;

    // The part of an ImGui label that is shown (before "##").
    std::string Visible(const char* p_Label) {
        const char* s_Hash = std::strstr(p_Label, "##");
        return s_Hash ? std::string(p_Label, s_Hash) : std::string(p_Label);
    }

    // The byte length of the UTF-8 character at p_At.
    int CharLength(unsigned char p_Lead) {
        return p_Lead < 0x80 ? 1 : (p_Lead >> 5) == 0x6 ? 2 : (p_Lead >> 4) == 0xE ? 3 : (p_Lead >> 3) == 0x1E ? 4 : 1;
    }

    ImVec4 White(float p_Alpha) { return ImVec4(1.f, 1.f, 1.f, p_Alpha); }

    // Text drawn into a reserved box at the cursor (the layout moves past it).
    void SpacedLine(Weight p_Weight, float p_Size, const std::string& p_Text, ImU32 p_Colour, float p_Spacing) {
        ImFont* s_Font = Font(p_Weight);
        const float s_Size = ImGui::GetStyle().FontSizeBase * g_Scale * p_Size;
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        SpacedText(ImGui::GetWindowDrawList(), s_Font, s_Size, s_At, p_Colour, p_Text, p_Spacing);
        ImGui::Dummy(ImVec2(SpacedWidth(s_Font, s_Size, p_Text, p_Spacing), s_Size));
    }
}

ImU32 Col(const ImVec4& p_Colour, float p_Alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(p_Colour.x, p_Colour.y, p_Colour.z, p_Colour.w * std::clamp(p_Alpha, 0.f, 1.f)));
}

void SetScale(float p_Scale) { g_Scale = std::clamp(p_Scale, 0.5f, 3.f); }
float Scale() { return g_Scale; }
float S(float p_Pixels) { return p_Pixels * g_Scale; }

ImFont* Font(Weight p_Weight) {
    switch (p_Weight) {
        case Weight::Light: return SDK()->GetImGuiLightFont();
        case Weight::Medium: return SDK()->GetImGuiMediumFont();
        case Weight::Bold: return SDK()->GetImGuiBoldFont();
        case Weight::Black: return SDK()->GetImGuiBlackFont();
        default: return SDK()->GetImGuiRegularFont();
    }
}

void PushFont(Weight p_Weight, float p_Size) {
    ImGui::PushFont(Font(p_Weight), ImGui::GetStyle().FontSizeBase * g_Scale * p_Size);
}

void PopFont() { ImGui::PopFont(); }

void PushTheme() {
    // Set on the style itself and put back after (PushStyleVar checks each value's type against a
    // table that this ImGui build's header doesn't match for every entry: one push was refused and
    // the pops then ran past the end).
    ImGuiStyle& s_Style = ImGui::GetStyle();
    g_Saved = s_Style;
    g_Pushed = true;
    s_Style.WindowRounding = s_Style.ChildRounding = s_Style.FrameRounding = s_Style.PopupRounding = 0.f;
    s_Style.ScrollbarRounding = s_Style.GrabRounding = s_Style.TabRounding = 0.f;
    s_Style.WindowBorderSize = s_Style.ChildBorderSize = s_Style.FrameBorderSize = 0.f;
    s_Style.PopupBorderSize = 1.f;
    s_Style.FramePadding = ImVec2(S(10.f), S(7.f));
    s_Style.ItemSpacing = ImVec2(S(10.f), S(8.f));
    s_Style.ItemInnerSpacing = ImVec2(S(8.f), S(6.f));
    s_Style.CellPadding = ImVec2(S(8.f), S(5.f));
    s_Style.ScrollbarSize = S(8.f);
    s_Style.GrabMinSize = S(10.f);

    ImVec4* c = s_Style.Colors;
    c[ImGuiCol_Text] = c_Paper;
    c[ImGuiCol_TextDisabled] = c_Muted;
    c[ImGuiCol_WindowBg] = ImVec4(0.03f, 0.03f, 0.035f, 0.97f);
    c[ImGuiCol_ChildBg] = ImVec4(0.f, 0.f, 0.f, 0.f);
    c[ImGuiCol_PopupBg] = ImVec4(0.06f, 0.06f, 0.07f, 0.98f);
    c[ImGuiCol_Border] = White(0.12f);
    c[ImGuiCol_FrameBg] = White(0.06f);
    c[ImGuiCol_FrameBgHovered] = White(0.10f);
    c[ImGuiCol_FrameBgActive] = White(0.14f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = c_Ink;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.f, 0.f, 0.f, 0.f);
    c[ImGuiCol_ScrollbarGrab] = White(0.16f);
    c[ImGuiCol_ScrollbarGrabHovered] = White(0.30f);
    c[ImGuiCol_ScrollbarGrabActive] = White(0.45f);
    c[ImGuiCol_CheckMark] = c_Red;
    c[ImGuiCol_SliderGrab] = c_Red;
    c[ImGuiCol_SliderGrabActive] = c_Paper;
    c[ImGuiCol_Button] = White(0.07f);
    c[ImGuiCol_ButtonHovered] = c_Red;
    c[ImGuiCol_ButtonActive] = c_RedDim;
    c[ImGuiCol_Header] = White(0.06f);
    c[ImGuiCol_HeaderHovered] = White(0.10f);
    c[ImGuiCol_HeaderActive] = White(0.14f);
    c[ImGuiCol_Separator] = White(0.10f);
    c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = c_Red;
    c[ImGuiCol_ResizeGrip] = White(0.08f);
    c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = c_Red;
    c[ImGuiCol_Tab] = White(0.04f);
    c[ImGuiCol_TabHovered] = c_Red;
    c[ImGuiCol_TabSelected] = White(0.12f);
    c[ImGuiCol_TabSelectedOverline] = c_Red;
    c[ImGuiCol_TableHeaderBg] = White(0.05f);
    c[ImGuiCol_TableBorderStrong] = White(0.10f);
    c[ImGuiCol_TableBorderLight] = White(0.06f);
    c[ImGuiCol_TableRowBgAlt] = White(0.02f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(c_Red.x, c_Red.y, c_Red.z, 0.35f);
    c[ImGuiCol_PlotLines] = c[ImGuiCol_PlotHistogram] = c_Red;
    c[ImGuiCol_NavCursor] = c_Paper;
}

void PopTheme() {
    if (g_Pushed)
        ImGui::GetStyle() = g_Saved;

    g_Pushed = false;
}

std::string Upper(const std::string& p_Text) {
    std::string s_Out = p_Text;

    for (char& c : s_Out)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');

    return s_Out;
}

float SpacedWidth(ImFont* p_Font, float p_Size, const std::string& p_Text, float p_Spacing) {
    float s_Width = 0.f;
    int s_Count = 0;

    for (size_t i = 0; i < p_Text.size();) {
        const int s_Len = CharLength(static_cast<unsigned char>(p_Text[i]));
        s_Width += p_Font->CalcTextSizeA(p_Size, FLT_MAX, 0.f, p_Text.c_str() + i, p_Text.c_str() + std::min(p_Text.size(), i + s_Len)).x;
        i += s_Len;
        ++s_Count;
    }

    return s_Width + p_Spacing * std::max(0, s_Count - 1);
}

void SpacedText(ImDrawList* p_List, ImFont* p_Font, float p_Size, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Spacing) {
    float s_X = p_At.x;

    for (size_t i = 0; i < p_Text.size();) {
        const int s_Len = CharLength(static_cast<unsigned char>(p_Text[i]));
        const char* s_Begin = p_Text.c_str() + i;
        const char* s_End = p_Text.c_str() + std::min(p_Text.size(), i + s_Len);
        p_List->AddText(p_Font, p_Size, ImVec2(s_X, p_At.y), p_Colour, s_Begin, s_End);
        s_X += p_Font->CalcTextSizeA(p_Size, FLT_MAX, 0.f, s_Begin, s_End).x + p_Spacing;
        i += s_Len;
    }
}

void Title(const char* p_Text, const char* p_Subtitle) {
    SpacedLine(Weight::Black, 1.6f, Upper(p_Text), Col(c_Paper), S(3.f));
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(s_At.x, s_At.y + S(2.f)), ImVec2(s_At.x + S(38.f), s_At.y + S(5.f)), Col(c_Red));
    ImGui::Dummy(ImVec2(S(38.f), S(8.f)));

    if (p_Subtitle && *p_Subtitle) {
        PushFont(Weight::Light, 1.05f);
        ImGui::PushStyleColor(ImGuiCol_Text, c_Muted);
        ImGui::TextWrapped("%s", p_Subtitle);
        ImGui::PopStyleColor();
        PopFont();
    }

    Gap(6.f);
}

void Heading(const char* p_Text) {
    Gap(8.f);
    SpacedLine(Weight::Bold, 0.8f, Upper(p_Text), Col(c_Muted), S(1.6f));
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Width = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(s_At.x, s_At.y + S(1.f)), ImVec2(s_At.x + s_Width, s_At.y + S(1.f)), Col(White(0.12f)));
    ImGui::Dummy(ImVec2(s_Width, S(4.f)));
}

void Caption(const char* p_Format, ...) {
    char s_Buffer[1024];
    va_list s_Args;
    va_start(s_Args, p_Format);
    vsnprintf(s_Buffer, sizeof(s_Buffer), p_Format, s_Args);
    va_end(s_Args);
    ImGui::PushStyleColor(ImGuiCol_Text, c_Muted);
    ImGui::TextWrapped("%s", s_Buffer);
    ImGui::PopStyleColor();
}

void Body(const char* p_Format, ...) {
    char s_Buffer[1024];
    va_list s_Args;
    va_start(s_Args, p_Format);
    vsnprintf(s_Buffer, sizeof(s_Buffer), p_Format, s_Args);
    va_end(s_Args);
    ImGui::TextWrapped("%s", s_Buffer);
}

bool Button(const char* p_Label, Style p_Style, float p_Width, float p_Height, bool p_Enabled) {
    const std::string s_Text = Upper(Visible(p_Label));
    ImFont* s_Font = Font(Weight::Bold);
    const float s_Size = ImGui::GetStyle().FontSizeBase * g_Scale * 0.9f;
    const float s_Spacing = S(1.2f);
    const float s_TextW = SpacedWidth(s_Font, s_Size, s_Text, s_Spacing);
    const float s_H = p_Height > 0.f ? p_Height : S(36.f);
    const float s_W = p_Width > 0.f ? p_Width : p_Width < 0.f ? std::max(S(40.f), ImGui::GetContentRegionAvail().x) : s_TextW + S(32.f);

    ImGui::PushID(p_Label);
    const bool s_Clicked = ImGui::InvisibleButton("##kit", ImVec2(s_W, s_H)) && p_Enabled;
    const bool s_Hovered = p_Enabled && ImGui::IsItemHovered();
    const bool s_Held = p_Enabled && ImGui::IsItemActive();
    ImGui::PopID();

    if (s_Hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    const ImVec2 s_Min = ImGui::GetItemRectMin();
    const ImVec2 s_Max = ImGui::GetItemRectMax();
    const float s_Alpha = p_Enabled ? (s_Held ? 0.85f : 1.f) : 0.35f;
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    ImU32 s_TextCol = Col(c_Paper, s_Alpha);

    switch (p_Style) {
        case Style::Primary:
            s_List->AddRectFilled(s_Min, s_Max, Col(s_Hovered ? c_Paper : c_Red, s_Alpha));
            s_TextCol = Col(s_Hovered ? c_Ink : c_Paper, s_Alpha);
            break;
        case Style::Secondary:
            s_List->AddRectFilled(s_Min, s_Max, Col(s_Hovered ? c_Paper : White(0.06f), s_Alpha));
            if (!s_Hovered)
                s_List->AddRect(s_Min, s_Max, Col(White(0.32f), s_Alpha));
            s_TextCol = Col(s_Hovered ? c_Ink : c_Paper, s_Alpha);
            break;
        case Style::Ghost:
            s_TextCol = Col(s_Hovered ? c_Paper : c_Muted, s_Alpha);
            if (s_Hovered)
                s_List->AddLine(ImVec2(s_Min.x + S(16.f), s_Max.y - S(7.f)), ImVec2(s_Min.x + S(16.f) + s_TextW, s_Max.y - S(7.f)), Col(c_Red));
            break;
        case Style::Danger:
            s_List->AddRectFilled(s_Min, s_Max, Col(s_Hovered ? c_Red : White(0.03f), s_Alpha));
            s_List->AddRect(s_Min, s_Max, Col(c_Red, s_Alpha));
            break;
    }

    const float s_X = p_Style == Style::Ghost ? s_Min.x + S(16.f) : s_Min.x + (s_W - s_TextW) * 0.5f;
    SpacedText(s_List, s_Font, s_Size, ImVec2(s_X, s_Min.y + (s_H - s_Size) * 0.5f), s_TextCol, s_Text, s_Spacing);
    return s_Clicked;
}

bool Tile(const char* p_Id, const char* p_Icon, const char* p_Title, const char* p_Line, ImVec2 p_Size, bool p_Primary, bool p_Enabled) {
    ImGui::PushID(p_Id);
    const bool s_Clicked = ImGui::InvisibleButton("##tile", p_Size) && p_Enabled;
    const bool s_Hovered = p_Enabled && ImGui::IsItemHovered();
    ImGui::PopID();

    if (s_Hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    const ImVec2 s_Min = ImGui::GetItemRectMin();
    const ImVec2 s_Max = ImGui::GetItemRectMax();
    const float s_Alpha = p_Enabled ? 1.f : 0.35f;
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const ImVec4 s_Fill = s_Hovered ? c_Paper : p_Primary ? c_Red : White(0.05f);
    const ImVec4 s_Ink = s_Hovered ? c_Ink : c_Paper;
    s_List->AddRectFilled(s_Min, s_Max, Col(s_Fill, s_Alpha));

    if (!p_Primary && !s_Hovered)
        s_List->AddRectFilled(s_Min, ImVec2(s_Min.x + S(3.f), s_Max.y), Col(c_Red, s_Alpha));

    const float s_Pad = S(16.f);
    const float s_Base = ImGui::GetStyle().FontSizeBase * g_Scale;
    s_List->AddText(Font(Weight::Regular), s_Base * 1.9f, ImVec2(s_Min.x + s_Pad, s_Min.y + s_Pad - S(6.f)), Col(s_Ink, s_Alpha), p_Icon);
    const float s_TitleSize = s_Base * 1.35f;
    const float s_TitleY = s_Max.y - s_Pad - s_TitleSize - (p_Line && *p_Line ? s_Base * 1.25f : 0.f);
    SpacedText(s_List, Font(Weight::Black), s_TitleSize, ImVec2(s_Min.x + s_Pad, s_TitleY), Col(s_Ink, s_Alpha), Upper(p_Title), S(1.8f));

    if (p_Line && *p_Line) {
        const ImVec4 s_LineCol = s_Hovered ? ImVec4(0.2f, 0.2f, 0.22f, 1.f) : p_Primary ? ImVec4(1.f, 0.85f, 0.85f, 1.f) : c_Muted;
        s_List->AddText(Font(Weight::Regular), s_Base * 0.88f, ImVec2(s_Min.x + s_Pad, s_Max.y - s_Pad - s_Base * 0.95f), Col(s_LineCol, s_Alpha), p_Line, nullptr,
            p_Size.x - s_Pad * 2.f);
    }

    return s_Clicked;
}

bool NavItem(const char* p_Icon, const char* p_Label, bool p_Selected, int p_Badge) {
    const float s_W = ImGui::GetContentRegionAvail().x;
    const float s_H = S(42.f);
    ImGui::PushID(p_Label);
    const bool s_Clicked = ImGui::InvisibleButton("##nav", ImVec2(s_W, s_H));
    const bool s_Hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    if (s_Hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    const ImVec2 s_Min = ImGui::GetItemRectMin();
    const ImVec2 s_Max = ImGui::GetItemRectMax();
    ImDrawList* s_List = ImGui::GetWindowDrawList();

    if (p_Selected)
        s_List->AddRectFilled(s_Min, s_Max, Col(c_Paper));
    else if (s_Hovered)
        s_List->AddRectFilled(s_Min, s_Max, Col(White(0.08f)));

    const ImU32 s_Ink = Col(p_Selected ? c_Ink : s_Hovered ? c_Paper : c_Muted);
    const float s_Base = ImGui::GetStyle().FontSizeBase * g_Scale;
    s_List->AddText(Font(Weight::Regular), s_Base * 1.0f, ImVec2(s_Min.x + S(16.f), s_Min.y + (s_H - s_Base) * 0.5f - S(3.f)), s_Ink, p_Icon);
    SpacedText(s_List, Font(Weight::Bold), s_Base * 0.8f, ImVec2(s_Min.x + S(52.f), s_Min.y + (s_H - s_Base * 0.8f) * 0.5f), s_Ink, Upper(p_Label), S(1.8f));

    if (p_Badge > 0) {
        const std::string s_Count = p_Badge > 99 ? "99+" : std::to_string(p_Badge);
        const float s_R = S(9.f);
        const ImVec2 s_C(s_Max.x - S(16.f), (s_Min.y + s_Max.y) * 0.5f);
        s_List->AddCircleFilled(s_C, s_R, Col(c_Red));
        const ImVec2 s_Ext = Font(Weight::Bold)->CalcTextSizeA(s_Base * 0.72f, FLT_MAX, 0.f, s_Count.c_str());
        s_List->AddText(Font(Weight::Bold), s_Base * 0.72f, ImVec2(s_C.x - s_Ext.x * 0.5f, s_C.y - s_Ext.y * 0.5f), Col(c_Paper), s_Count.c_str());
    }

    return s_Clicked;
}

void Pill(const char* p_Text, const ImVec4& p_Colour) {
    const std::string s_Text = Upper(p_Text);
    ImFont* s_Font = Font(Weight::Bold);
    const float s_Size = ImGui::GetStyle().FontSizeBase * g_Scale * 0.72f;
    const float s_W = SpacedWidth(s_Font, s_Size, s_Text, S(1.f)) + S(14.f);
    const float s_H = s_Size + S(8.f);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Y = s_At.y + (ImGui::GetTextLineHeight() - s_H) * 0.5f + S(1.f);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    s_List->AddRectFilled(ImVec2(s_At.x, s_Y), ImVec2(s_At.x + s_W, s_Y + s_H), Col(ImVec4(p_Colour.x, p_Colour.y, p_Colour.z, 0.16f)));
    s_List->AddRectFilled(ImVec2(s_At.x, s_Y), ImVec2(s_At.x + S(2.f), s_Y + s_H), Col(p_Colour));
    SpacedText(s_List, s_Font, s_Size, ImVec2(s_At.x + S(8.f), s_Y + S(4.f)), Col(p_Colour), s_Text, S(1.f));
    ImGui::Dummy(ImVec2(s_W, ImGui::GetTextLineHeight()));
}

void Dot(const ImVec4& p_Colour, float p_Radius) {
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_H = ImGui::GetTextLineHeight();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(s_At.x + S(p_Radius), s_At.y + s_H * 0.5f), S(p_Radius), Col(p_Colour));
    ImGui::Dummy(ImVec2(S(p_Radius * 2.f), s_H));
}

void KeyCap(const char* p_Key) {
    const std::string s_Text = Upper(p_Key);
    ImFont* s_Font = Font(Weight::Medium);
    const float s_Size = ImGui::GetStyle().FontSizeBase * g_Scale * 0.8f;
    const ImVec2 s_Ext = s_Font->CalcTextSizeA(s_Size, FLT_MAX, 0.f, s_Text.c_str());
    const float s_W = std::max(s_Ext.x + S(12.f), S(22.f));
    const float s_H = s_Size + S(8.f);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Y = s_At.y + (ImGui::GetTextLineHeight() - s_H) * 0.5f + S(1.f);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    s_List->AddRectFilled(ImVec2(s_At.x, s_Y), ImVec2(s_At.x + s_W, s_Y + s_H), Col(White(0.08f)));
    s_List->AddRect(ImVec2(s_At.x, s_Y), ImVec2(s_At.x + s_W, s_Y + s_H), Col(White(0.35f)));
    s_List->AddLine(ImVec2(s_At.x + S(1.f), s_Y + s_H), ImVec2(s_At.x + s_W - S(1.f), s_Y + s_H), Col(White(0.55f)), S(2.f));
    s_List->AddText(s_Font, s_Size, ImVec2(s_At.x + (s_W - s_Ext.x) * 0.5f, s_Y + S(4.f)), Col(c_Paper), s_Text.c_str());
    ImGui::Dummy(ImVec2(s_W, ImGui::GetTextLineHeight()));
}

void BeginCard(const char* p_Id, const ImVec4& p_Accent, float p_Height) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, White(0.035f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(16.f), S(12.f)));
    ImGui::BeginChild(p_Id, ImVec2(0.f, p_Height), (p_Height > 0.f ? ImGuiChildFlags_None : ImGuiChildFlags_AutoResizeY) | ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar);
    const ImVec2 s_Pos = ImGui::GetWindowPos();
    const ImVec2 s_Size = ImGui::GetWindowSize();
    ImGui::GetWindowDrawList()->AddRectFilled(s_Pos, ImVec2(s_Pos.x + S(3.f), s_Pos.y + s_Size.y), Col(p_Accent));
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void Gap(float p_Pixels) { ImGui::Dummy(ImVec2(0.f, S(p_Pixels))); }

void Rule() {
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Width = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(s_At, ImVec2(s_At.x + s_Width, s_At.y), Col(White(0.10f)));
    ImGui::Dummy(ImVec2(s_Width, S(6.f)));
}
}
