// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// The HITMAN Co-op look (see UiKit.h).
#include "UiKit.h"

#include <IModSDK.h>
#include <IconsMaterialDesign.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Kit {
namespace {
    float g_Scale = 1.f;     // real pixels per design pixel
    float g_FontRatio = 1.f; // what ImGui multiplies a pushed font size with (the mod loader's own scaling)
    ImGuiStyle g_Saved;
    bool g_Pushed = false;

    std::string Visible(const char* p_Label) {
        const char* s_Hash = std::strstr(p_Label, "##");
        return s_Hash ? std::string(p_Label, s_Hash) : std::string(p_Label);
    }

    int CharLength(unsigned char p_Lead) {
        return p_Lead < 0x80 ? 1 : (p_Lead >> 5) == 0x6 ? 2 : (p_Lead >> 4) == 0xE ? 3 : (p_Lead >> 3) == 0x1E ? 4 : 1;
    }

    unsigned Decode(const char* p) {
        const auto* c = reinterpret_cast<const unsigned char*>(p);
        const int n = CharLength(c[0]);
        unsigned v = n == 1 ? c[0] : n == 2 ? c[0] & 0x1F : n == 3 ? c[0] & 0x0F : c[0] & 0x07;

        for (int i = 1; i < n && c[i]; ++i)
            v = (v << 6) | (c[i] & 0x3F);

        return v;
    }

    float Real(float p_Size) { return std::max(1.f, std::round(p_Size * g_Scale)); }

    // Where a line's top goes so that its capitals are centred on p_Y (Roboto's capitals reach from
    // 18% to 79% of the line).
    float TopFor(float p_RealSize, float p_Y) { return std::round(p_Y - p_RealSize * 0.487f); }

    // The common part of everything clickable: the hit box, the cursor, and how lit it is.
    struct Hit {
        bool clicked;
        float lit;
        bool held;
        ImVec2 min, max;
    };

    Hit Press(const char* p_Id, ImVec2 p_Size, bool p_Enabled) {
        ImGui::PushID(p_Id);
        const bool s_Clicked = ImGui::InvisibleButton("##kit", ImVec2(std::max(1.f, p_Size.x), std::max(1.f, p_Size.y)));
        const bool s_Hovered = p_Enabled && ImGui::IsItemHovered();
        const float s_Lit = Ease(ImGui::GetItemID(), s_Hovered || (p_Enabled && ImGui::IsItemFocused() && ImGui::GetIO().NavVisible), 0.10f);
        const Hit s_Hit { s_Clicked && p_Enabled, s_Lit, p_Enabled && ImGui::IsItemActive(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
        ImGui::PopID();

        if (s_Hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

        return s_Hit;
    }

    std::string Format(const char* p_Format, va_list p_Args) {
        va_list s_Again;
        va_copy(s_Again, p_Args);
        const int s_Length = std::vsnprintf(nullptr, 0, p_Format, s_Again);
        va_end(s_Again);
        std::string s_Text(static_cast<size_t>(std::max(0, s_Length)), '\0');
        std::vsnprintf(s_Text.data(), s_Text.size() + 1, p_Format, p_Args);
        return s_Text;
    }

    // A line (or more) of text in the page's flow.
    void Flow(Weight p_Weight, float p_Size, const ImVec4& p_Colour, const std::string& p_Text) {
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const float s_Width = std::max(S(40.f), ImGui::GetContentRegionAvail().x);
        const float s_Alpha = ImGui::GetStyle().Alpha;
        const float s_H = DrawWrapped(ImGui::GetWindowDrawList(), p_Weight, p_Size, s_At, s_Width, Col(p_Colour, s_Alpha), p_Text);
        const float s_W = p_Text.find('\n') == std::string::npos ? std::min(s_Width, TextWidth(p_Weight, p_Size, p_Text)) : s_Width;
        ImGui::Dummy(ImVec2(s_W, s_H));
    }

    struct RowState {
        ImVec2 at;
        float width = 0.f, height = 0.f;
    } g_Row;
}

ImU32 Col(const ImVec4& p_Colour, float p_Alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(p_Colour.x, p_Colour.y, p_Colour.z, p_Colour.w * std::clamp(p_Alpha, 0.f, 1.f)));
}

ImVec4 White(float p_Alpha) { return ImVec4(1.f, 1.f, 1.f, p_Alpha); }

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

void Begin(float p_Scale) {
    const ImVec2 s_View = ImGui::GetMainViewport()->Size;
    // By the height; by the width on a screen narrower than 16:10 (a 4:3 one), so nothing is squeezed.
    g_Scale = std::clamp(std::min(s_View.y / 1080.f, s_View.x / 1680.f) * p_Scale, 0.3f, 8.f);
    // Measured, not assumed: what a pushed size turns into (the mod loader scales every font by height / 1800).
    ImGui::PushFont(Font(Weight::Regular), 100.f);
    g_FontRatio = std::max(0.01f, ImGui::GetFontSize() / 100.f);
    ImGui::PopFont();
}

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

void PushFont(Weight p_Weight, float p_Size) { ImGui::PushFont(Font(p_Weight), Real(p_Size) / g_FontRatio); }
void PopFont() { ImGui::PopFont(); }

void PushTheme() {
    // Set on the style itself and put back after (PushStyleVar checks each value's type against a
    // table that this ImGui build's header doesn't match for every entry: one push was refused and
    // the pops then ran past the end).
    ImGuiStyle& s = ImGui::GetStyle();
    g_Saved = s;
    g_Pushed = true;
    s.WindowRounding = s.ChildRounding = s.FrameRounding = s.PopupRounding = s.ScrollbarRounding = s.GrabRounding = s.TabRounding = 0.f;
    s.WindowBorderSize = s.ChildBorderSize = s.FrameBorderSize = 0.f;
    s.PopupBorderSize = 1.f;
    s.WindowPadding = ImVec2(S(22.f), S(20.f));
    s.FramePadding = ImVec2(S(14.f), S(12.f));
    s.ItemSpacing = ImVec2(S(12.f), S(10.f));
    s.ItemInnerSpacing = ImVec2(S(8.f), S(6.f));
    s.CellPadding = ImVec2(S(8.f), S(6.f));
    s.ScrollbarSize = S(8.f);
    s.GrabMinSize = S(30.f);
    s.WindowMinSize = ImVec2(1.f, 1.f);

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = c_Paper;
    c[ImGuiCol_TextDisabled] = c_Faint;
    c[ImGuiCol_WindowBg] = ImVec4(0.02f, 0.02f, 0.025f, 1.f);
    c[ImGuiCol_ChildBg] = ImVec4(0.f, 0.f, 0.f, 0.f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.07f, 0.08f, 0.99f);
    c[ImGuiCol_Border] = White(0.14f);
    c[ImGuiCol_BorderShadow] = White(0.f);
    c[ImGuiCol_FrameBg] = White(0.07f);
    c[ImGuiCol_FrameBgHovered] = White(0.11f);
    c[ImGuiCol_FrameBgActive] = White(0.13f);
    c[ImGuiCol_ScrollbarBg] = White(0.f);
    c[ImGuiCol_ScrollbarGrab] = White(0.18f);
    c[ImGuiCol_ScrollbarGrabHovered] = White(0.35f);
    c[ImGuiCol_ScrollbarGrabActive] = c_Red;
    c[ImGuiCol_CheckMark] = c_Red;
    c[ImGuiCol_Button] = White(0.08f);
    c[ImGuiCol_ButtonHovered] = c_Red;
    c[ImGuiCol_ButtonActive] = c_RedDim;
    c[ImGuiCol_Header] = White(0.08f);
    c[ImGuiCol_HeaderHovered] = White(0.14f);
    c[ImGuiCol_HeaderActive] = White(0.18f);
    c[ImGuiCol_Separator] = White(0.10f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(c_Red.x, c_Red.y, c_Red.z, 0.45f);
    c[ImGuiCol_PlotLines] = c[ImGuiCol_PlotHistogram] = c_Red;
    c[ImGuiCol_NavCursor] = White(0.f); // what is focused lights up by itself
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

float TextWidth(Weight p_Weight, float p_Size, const std::string& p_Text, float p_Spacing) {
    ImFont* s_Font = Font(p_Weight);
    float s_Width = s_Font->CalcTextSizeA(Real(p_Size), FLT_MAX, 0.f, p_Text.c_str(), p_Text.c_str() + p_Text.size()).x;

    if (p_Spacing != 0.f) {
        int s_Count = 0;

        for (size_t i = 0; i < p_Text.size(); i += CharLength(static_cast<unsigned char>(p_Text[i])))
            ++s_Count;

        s_Width += S(p_Spacing) * static_cast<float>(std::max(0, s_Count - 1));
    }

    return s_Width;
}

std::string Fit(Weight p_Weight, float p_Size, const std::string& p_Text, float p_Width) {
    if (TextWidth(p_Weight, p_Size, p_Text) <= p_Width)
        return p_Text;

    const float s_Room = p_Width - TextWidth(p_Weight, p_Size, "...");
    size_t s_End = 0;

    for (size_t i = 0; i < p_Text.size();) {
        i += CharLength(static_cast<unsigned char>(p_Text[i]));

        if (i > p_Text.size() || TextWidth(p_Weight, p_Size, p_Text.substr(0, i)) > s_Room)
            break;

        s_End = i;
    }

    while (s_End > 0 && p_Text[s_End - 1] == ' ')
        --s_End;

    return p_Text.substr(0, s_End) + "...";
}

void Draw(ImDrawList* p_List, Weight p_Weight, float p_Size, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Spacing) {
    ImFont* s_Font = Font(p_Weight);
    const float s_Size = Real(p_Size);
    p_At = ImVec2(std::round(p_At.x), std::round(p_At.y));

    if (p_Spacing == 0.f) {
        p_List->AddText(s_Font, s_Size, p_At, p_Colour, p_Text.c_str(), p_Text.c_str() + p_Text.size());
        return;
    }

    for (size_t i = 0; i < p_Text.size();) {
        const char* s_Begin = p_Text.c_str() + i;
        i = std::min(p_Text.size(), i + CharLength(static_cast<unsigned char>(p_Text[i])));
        const char* s_End = p_Text.c_str() + i;
        p_List->AddText(s_Font, s_Size, p_At, p_Colour, s_Begin, s_End);
        p_At.x += s_Font->CalcTextSizeA(s_Size, FLT_MAX, 0.f, s_Begin, s_End).x + S(p_Spacing);
    }
}

void DrawMid(ImDrawList* p_List, Weight p_Weight, float p_Size, float p_X, float p_Y, ImU32 p_Colour, const std::string& p_Text, float p_Spacing) {
    Draw(p_List, p_Weight, p_Size, ImVec2(p_X, TopFor(Real(p_Size), p_Y)), p_Colour, p_Text, p_Spacing);
}

void DrawIcon(ImDrawList* p_List, const char* p_Icon, float p_Size, ImVec2 p_Middle, ImU32 p_Colour) {
    if (!p_Icon || !*p_Icon)
        return;

    ImFont* s_Font = Font(Weight::Regular);
    const float s_Size = Real(p_Size);
    const unsigned s_Code = Decode(p_Icon);
    const ImFontGlyph* s_Glyph = s_Font->GetFontBaked(s_Size)->FindGlyph(static_cast<ImWchar>(s_Code));

    if (!s_Glyph)
        return;

    // By the picture's own box: the font's line has room above and below that differs per icon.
    const ImVec2 s_At(std::round(p_Middle.x - (s_Glyph->X0 + s_Glyph->X1) * 0.5f), std::round(p_Middle.y - (s_Glyph->Y0 + s_Glyph->Y1) * 0.5f));
    p_List->AddText(s_Font, s_Size, s_At, p_Colour, p_Icon, p_Icon + CharLength(static_cast<unsigned char>(p_Icon[0])));
}

float DrawWrapped(ImDrawList* p_List, Weight p_Weight, float p_Size, ImVec2 p_At, float p_Width, ImU32 p_Colour, const std::string& p_Text) {
    const float s_Size = Real(p_Size);
    const float s_LineH = std::round(s_Size * 1.18f);
    float s_Y = 0.f;
    size_t s_Line = 0;

    const auto Put = [&](std::string p_Piece) {
        if (p_List)
            Draw(p_List, p_Weight, p_Size, ImVec2(p_At.x, p_At.y + s_Y), p_Colour, p_Piece);

        s_Y += s_LineH;
    };

    while (s_Line <= p_Text.size()) {
        const size_t s_End = std::min(p_Text.find('\n', s_Line), p_Text.size());
        std::string s_Now;
        size_t i = s_Line;

        while (i < s_End) {
            size_t s_Space = p_Text.find(' ', i);
            s_Space = std::min(s_Space, s_End);
            std::string s_Word = p_Text.substr(i, s_Space - i);
            const std::string s_Try = s_Now.empty() ? s_Word : s_Now + " " + s_Word;

            if (TextWidth(p_Weight, p_Size, s_Try) <= p_Width)
                s_Now = s_Try;
            else {
                if (!s_Now.empty())
                    Put(s_Now);

                // A word longer than the line (an address, a name) is broken where it ends.
                while (TextWidth(p_Weight, p_Size, s_Word) > p_Width && s_Word.size() > 1) {
                    size_t s_Cut = 0;

                    for (size_t k = 0; k < s_Word.size();) {
                        k += CharLength(static_cast<unsigned char>(s_Word[k]));

                        if (TextWidth(p_Weight, p_Size, s_Word.substr(0, k)) > p_Width)
                            break;

                        s_Cut = k;
                    }

                    s_Cut = std::max<size_t>(s_Cut, CharLength(static_cast<unsigned char>(s_Word[0])));
                    Put(s_Word.substr(0, s_Cut));
                    s_Word = s_Word.substr(std::min(s_Cut, s_Word.size()));
                }

                s_Now = s_Word;
            }

            i = s_Space + 1;
        }

        Put(s_Now);
        s_Line = s_End + 1;
    }

    return s_Y;
}

void Text(Weight p_Weight, float p_Size, const ImVec4& p_Colour, const char* p_Format, ...) {
    va_list s_Args;
    va_start(s_Args, p_Format);
    Flow(p_Weight, p_Size, p_Colour, Format(p_Format, s_Args));
    va_end(s_Args);
}

void Caption(const char* p_Format, ...) {
    va_list s_Args;
    va_start(s_Args, p_Format);
    Flow(Weight::Regular, c_Small, c_Muted, Format(p_Format, s_Args));
    va_end(s_Args);
}

void Body(const char* p_Format, ...) {
    va_list s_Args;
    va_start(s_Args, p_Format);
    Flow(Weight::Regular, c_BodySize, c_Soft, Format(p_Format, s_Args));
    va_end(s_Args);
}

void Label(const char* p_Text, const ImVec4& p_Colour) {
    const std::string s_Text = Upper(p_Text);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    Draw(ImGui::GetWindowDrawList(), Weight::Bold, c_Label, s_At, Col(p_Colour, ImGui::GetStyle().Alpha), s_Text, 1.2f);
    ImGui::Dummy(ImVec2(std::min(ImGui::GetContentRegionAvail().x, TextWidth(Weight::Bold, c_Label, s_Text, 1.2f)), Real(c_Label)));
}

void Heading(const char* p_Text, const char* p_Line) {
    Flow(Weight::Bold, c_Large, c_Paper, p_Text);

    if (p_Line && *p_Line) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - S(6.f));
        Caption("%s", p_Line);
    }

    Gap(4.f);
}

void IconText(const char* p_Icon, const ImVec4& p_IconColour, const char* p_Text, const ImVec4& p_Colour, float p_Size) {
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Icon = p_Size * 1.15f, s_Indent = S(p_Size * 1.6f);
    const float s_Width = std::max(S(40.f), ImGui::GetContentRegionAvail().x - s_Indent);
    const float s_H = DrawWrapped(ImGui::GetWindowDrawList(), Weight::Regular, p_Size, ImVec2(s_At.x + s_Indent, s_At.y), s_Width, Col(p_Colour), p_Text);
    DrawIcon(ImGui::GetWindowDrawList(), p_Icon, s_Icon, ImVec2(s_At.x + S(p_Size * 0.6f), s_At.y + Real(p_Size) * 0.5f), Col(p_IconColour));
    ImGui::Dummy(ImVec2(s_Indent + std::min(s_Width, TextWidth(Weight::Regular, p_Size, p_Text)), s_H));
}

void BeginPanel(const char* p_Id, float p_Width, float p_Height, const ImVec4* p_Accent) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1.f, 1.f, 1.f, 0.05f));
    ImGui::BeginChild(p_Id, ImVec2(p_Width, p_Height), ImGuiChildFlags_AlwaysUseWindowPadding | (p_Height == 0.f ? ImGuiChildFlags_AutoResizeY : 0));
    ImGui::PopStyleColor();
    const ImVec2 s_Min = ImGui::GetWindowPos();
    const ImVec2 s_Max(s_Min.x + ImGui::GetWindowSize().x, s_Min.y + ImGui::GetWindowSize().y);

    if (p_Accent)
        ImGui::GetWindowDrawList()->AddRectFilled(s_Min, ImVec2(s_Min.x + std::max(2.f, S(4.f)), s_Max.y), Col(*p_Accent));
}

void EndPanel() { ImGui::EndChild(); }

void Gap(float p_Pixels) { ImGui::Dummy(ImVec2(0.f, std::max(0.f, S(p_Pixels) - ImGui::GetStyle().ItemSpacing.y))); }

void Rule() {
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_Width = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddRectFilled(s_At, ImVec2(s_At.x + s_Width, s_At.y + std::max(1.f, S(1.f))), Col(White(0.10f)));
    ImGui::Dummy(ImVec2(s_Width, std::max(1.f, S(1.f))));
}

void Advance(ImVec2 p_At, ImVec2 p_Size, float p_Gap) {
    ImVec2& s_Spacing = ImGui::GetStyle().ItemSpacing;
    const float s_Saved = s_Spacing.y;
    s_Spacing.y = p_Gap <= 0.f ? 0.f : std::max(2.f, std::round(S(p_Gap)));
    ImGui::SetCursorScreenPos(p_At);
    ImGui::Dummy(p_Size);
    s_Spacing.y = s_Saved;
}

float Ease(ImGuiID p_Id, bool p_On, float p_Seconds) {
    float* s_Value = ImGui::GetStateStorage()->GetFloatRef(p_Id ^ 0x5EA5Eu, p_On ? 1.f : 0.f);
    const float s_Step = ImGui::GetIO().DeltaTime / std::max(0.01f, p_Seconds);
    *s_Value = std::clamp(*s_Value + (p_On ? s_Step : -s_Step), 0.f, 1.f);
    const float t = *s_Value;
    return t * t * (3.f - 2.f * t);
}

void Tooltip(const char* p_Text) {
    if (!p_Text || !*p_Text || !ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_NoSharedDelay))
        return;

    const float s_Width = std::min(S(380.f), TextWidth(Weight::Regular, c_Small, p_Text) + 1.f);
    const float s_H = DrawWrapped(nullptr, Weight::Regular, c_Small, ImVec2(0, 0), s_Width, 0, p_Text);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14.f), S(11.f)));

    if (ImGui::BeginTooltip()) {
        DrawWrapped(ImGui::GetWindowDrawList(), Weight::Regular, c_Small, ImGui::GetCursorScreenPos(), s_Width, Col(c_Soft), p_Text);
        ImGui::Dummy(ImVec2(s_Width, s_H));
        ImGui::EndTooltip();
    }

    ImGui::PopStyleVar();
}

bool Button(const char* p_Icon, const char* p_Label, Style p_Style, float p_Width, bool p_Enabled, float p_Height) {
    constexpr float c_Size = 17.f, c_Spacing = 0.7f;
    std::string s_Text = Upper(Visible(p_Label));
    const float s_IconW = p_Icon ? S(s_Text.empty() ? 20.f : 30.f) : 0.f;
    const float s_Pad = S(p_Style == Style::Ghost ? 10.f : 20.f);
    const float s_Natural = TextWidth(Weight::Bold, c_Size, s_Text, c_Spacing);
    const float s_W = p_Width > 0.f ? p_Width : p_Width < 0.f ? std::max(S(40.f), ImGui::GetContentRegionAvail().x) : s_Natural + s_IconW + s_Pad * 2.f;
    const float s_H = std::round(S(p_Height));
    const Hit h = Press(p_Label, ImVec2(s_W, s_H), p_Enabled);
    const float s_Room = s_W - s_IconW - S(12.f);

    if (s_Natural > s_Room)
        s_Text = Fit(Weight::Bold, c_Size, s_Text, s_Room - S(c_Spacing) * static_cast<float>(s_Text.size()));

    const float s_TextW = TextWidth(Weight::Bold, c_Size, s_Text, c_Spacing);
    const float s_Alpha = p_Enabled ? (h.held ? 0.82f : 1.f) : 0.32f;
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    ImVec4 s_Fill = White(0.09f), s_Ink = c_Paper;

    switch (p_Style) {
        case Style::Primary: s_Fill = Mix(c_Red, c_Paper, h.lit); break;
        case Style::Secondary: s_Fill = Mix(White(0.09f), c_Paper, h.lit); break;
        case Style::Ghost: s_Fill = Mix(White(0.f), White(0.10f), h.lit); break;
        case Style::Danger: s_Fill = Mix(ImVec4(c_Red.x, c_Red.y, c_Red.z, 0.10f), c_Red, h.lit); break;
    }

    s_Ink = p_Style == Style::Primary || p_Style == Style::Secondary ? Mix(c_Paper, c_Ink, h.lit) : p_Style == Style::Ghost ? Mix(c_Muted, c_Paper, h.lit) : c_Paper;
    s_List->AddRectFilled(h.min, h.max, Col(s_Fill, s_Alpha));

    if (p_Style == Style::Danger)
        s_List->AddRect(h.min, h.max, Col(c_Red, s_Alpha * 0.8f), 0.f, 0, std::max(1.f, S(1.f)));

    const float s_MidY = (h.min.y + h.max.y) * 0.5f;
    float s_X = p_Style == Style::Ghost && p_Width == 0.f ? h.min.x + s_Pad : h.min.x + (s_W - s_TextW - s_IconW) * 0.5f;

    if (p_Icon) {
        DrawIcon(s_List, p_Icon, 21.f, ImVec2(s_X + S(10.f), s_MidY), Col(s_Ink, s_Alpha));
        s_X += s_IconW;
    }

    DrawMid(s_List, Weight::Bold, c_Size, s_X, s_MidY, Col(s_Ink, s_Alpha), s_Text, c_Spacing);
    return h.clicked;
}

bool IconButton(const char* p_Icon, const char* p_Id, const char* p_Tip, bool p_Enabled, float p_Size) {
    const Hit h = Press(p_Id, ImVec2(std::round(S(p_Size)), std::round(S(p_Size))), p_Enabled);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Alpha = p_Enabled ? 1.f : 0.32f;
    s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.09f), c_Paper, h.lit), s_Alpha));
    DrawIcon(s_List, p_Icon, p_Size * 0.48f, ImVec2((h.min.x + h.max.x) * 0.5f, (h.min.y + h.max.y) * 0.5f), Col(Mix(c_Paper, c_Ink, h.lit), s_Alpha));
    Tooltip(p_Tip);
    return h.clicked;
}

bool Tile(const char* p_Icon, const char* p_Title, const char* p_Line, ImVec2 p_Size, bool p_Primary, bool p_Enabled) {
    const Hit h = Press(p_Title, p_Size, p_Enabled);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Alpha = p_Enabled ? (h.held ? 0.85f : 1.f) : 0.32f;
    const ImVec4 s_Ink = Mix(c_Paper, c_Ink, h.lit);

    if (p_Primary) {
        // A little light from the top left, as on the game's own red tiles.
        const ImU32 s_A = Col(Mix(ImVec4(0.94f, 0.09f, 0.14f, 1.f), c_Paper, h.lit), s_Alpha), s_B = Col(Mix(ImVec4(0.70f, 0.03f, 0.07f, 1.f), c_Paper, h.lit), s_Alpha);
        const ImU32 s_M = Col(Mix(c_Red, c_Paper, h.lit), s_Alpha);
        s_List->AddRectFilledMultiColor(h.min, h.max, s_A, s_M, s_B, s_M);
    }
    else
        s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.08f), c_Paper, h.lit), s_Alpha));

    const float s_Pad = S(26.f), s_W = p_Size.x - s_Pad * 2.f;
    DrawIcon(s_List, p_Icon, 46.f, ImVec2(h.min.x + s_Pad + S(23.f), h.min.y + s_Pad + S(23.f)), Col(s_Ink, s_Alpha));
    // From the bottom up: the line (as many as it takes), then the title.
    float s_Y = h.max.y - s_Pad;

    if (p_Line && *p_Line) {
        const float s_LineH = DrawWrapped(nullptr, Weight::Regular, c_Small, ImVec2(0, 0), s_W, 0, p_Line);
        s_Y -= s_LineH;
        const ImVec4 s_LineCol = Mix(p_Primary ? ImVec4(1.f, 0.86f, 0.86f, 1.f) : c_Muted, ImVec4(0.25f, 0.25f, 0.27f, 1.f), h.lit);
        DrawWrapped(s_List, Weight::Regular, c_Small, ImVec2(h.min.x + s_Pad, s_Y), s_W, Col(s_LineCol, s_Alpha), p_Line);
        s_Y -= S(4.f);
    }

    const std::string s_Title = Fit(Weight::Black, 38.f, Upper(p_Title), s_W);
    Draw(s_List, Weight::Black, 38.f, ImVec2(h.min.x + s_Pad, s_Y - Real(38.f)), Col(s_Ink, s_Alpha), s_Title);
    return h.clicked;
}

float KeyCapWidth(const std::string& p_Key, float p_Size) { return std::max(TextWidth(Weight::Bold, p_Size, Upper(p_Key)) + S(p_Size * 0.95f), S(p_Size * 1.75f)); }

void DrawKeyCap(ImDrawList* p_List, const std::string& p_Key, float p_X, float p_MidY, float p_Size, float p_Alpha) {
    const float s_W = KeyCapWidth(p_Key, p_Size), s_H = S(p_Size * 1.75f);
    const ImVec2 s_Min(std::round(p_X), std::round(p_MidY - s_H * 0.5f)), s_Max(std::round(p_X + s_W), std::round(p_MidY + s_H * 0.5f));
    p_List->AddRectFilled(s_Min, s_Max, Col(c_Paper, p_Alpha), S(4.f));
    const std::string s_Text = Upper(p_Key);
    DrawMid(p_List, Weight::Bold, p_Size, p_X + (s_W - TextWidth(Weight::Bold, p_Size, s_Text)) * 0.5f, p_MidY, Col(c_Ink, p_Alpha), s_Text);
}

void KeyCap(const std::string& p_Key) {
    const float s_H = S(c_Label * 1.75f);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    DrawKeyCap(ImGui::GetWindowDrawList(), p_Key, s_At.x, s_At.y + s_H * 0.5f, c_Label);
    ImGui::Dummy(ImVec2(KeyCapWidth(p_Key), s_H));
}

bool Action(const char* p_Icon, const char* p_Label, const std::string& p_Key, const char* p_Tip, float p_Width, bool p_Enabled) {
    const Hit h = Press(p_Label, ImVec2(p_Width, std::round(S(58.f))), p_Enabled);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Alpha = p_Enabled ? 1.f : 0.32f, s_Mid = (h.min.y + h.max.y) * 0.5f;
    s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.07f), c_Paper, h.lit), s_Alpha));
    const ImU32 s_Ink = Col(Mix(c_Paper, c_Ink, h.lit), s_Alpha);
    DrawIcon(s_List, p_Icon, 24.f, ImVec2(h.min.x + S(30.f), s_Mid), s_Ink);
    float s_Right = h.max.x - S(14.f);

    // The key, if there is room for it beside the name.
    if (!p_Key.empty() && p_Width - S(56.f) - TextWidth(Weight::Medium, 18.f, p_Label) - S(26.f) > KeyCapWidth(p_Key, 13.f)) {
        s_Right -= KeyCapWidth(p_Key, 13.f);
        const float s_W = KeyCapWidth(p_Key, 13.f), s_H = S(13.f * 1.75f);
        s_List->AddRect(ImVec2(s_Right, s_Mid - s_H * 0.5f), ImVec2(s_Right + s_W, s_Mid + s_H * 0.5f), Col(Mix(White(0.35f), ImVec4(0.f, 0.f, 0.f, 0.4f), h.lit), s_Alpha),
            S(4.f), 0, std::max(1.f, S(1.2f)));
        const std::string s_Key = Upper(p_Key);
        DrawMid(s_List, Weight::Bold, 13.f, s_Right + (s_W - TextWidth(Weight::Bold, 13.f, s_Key)) * 0.5f, s_Mid, Col(Mix(c_Muted, c_Ink, h.lit), s_Alpha), s_Key);
        s_Right -= S(10.f);
    }

    DrawMid(s_List, Weight::Medium, 18.f, h.min.x + S(56.f), s_Mid, s_Ink, Fit(Weight::Medium, 18.f, p_Label, s_Right - h.min.x - S(56.f)));
    Tooltip(p_Tip);
    return h.clicked;
}

bool Tab(const char* p_Label, bool p_Selected, int p_Badge) {
    const std::string s_Text = Upper(p_Label);
    const float s_TextW = TextWidth(Weight::Bold, 21.f, s_Text, 0.6f);
    const float s_BadgeW = p_Badge > 0 ? S(32.f) : 0.f;
    const Hit h = Press(p_Label, ImVec2(s_TextW + s_BadgeW, std::round(S(58.f))), true);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Mid = (h.min.y + h.max.y) * 0.5f;
    DrawMid(s_List, Weight::Bold, 21.f, h.min.x, s_Mid, Col(p_Selected ? c_Paper : Mix(c_Muted, c_Paper, h.lit)), s_Text, 0.6f);
    const float s_On = p_Selected ? 1.f : h.lit * 0.5f;

    if (s_On > 0.f)
        s_List->AddRectFilled(ImVec2(h.min.x, h.max.y - std::max(2.f, S(4.f))), ImVec2(h.min.x + s_TextW, h.max.y), Col(p_Selected ? c_Red : White(0.5f), s_On));

    if (p_Badge > 0) {
        const std::string s_Count = p_Badge > 99 ? "99+" : std::to_string(p_Badge);
        const ImVec2 s_C(h.min.x + s_TextW + S(18.f), s_Mid - S(1.f));
        s_List->AddCircleFilled(s_C, S(11.f), Col(c_Red));
        DrawMid(s_List, Weight::Bold, 14.f, s_C.x - TextWidth(Weight::Bold, 14.f, s_Count) * 0.5f, s_C.y, Col(c_Paper), s_Count);
    }

    return h.clicked;
}

bool SideItem(const char* p_Icon, const char* p_Label, bool p_Selected) {
    const float s_W = ImGui::GetContentRegionAvail().x;
    const Hit h = Press(p_Label, ImVec2(s_W, std::round(S(54.f))), true);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Mid = (h.min.y + h.max.y) * 0.5f;
    s_List->AddRectFilled(h.min, h.max, Col(p_Selected ? c_Paper : Mix(White(0.f), White(0.10f), h.lit)));
    const ImU32 s_Ink = Col(p_Selected ? c_Ink : Mix(c_Muted, c_Paper, h.lit));
    DrawIcon(s_List, p_Icon, 23.f, ImVec2(h.min.x + S(30.f), s_Mid), s_Ink);
    DrawMid(s_List, Weight::Medium, 19.f, h.min.x + S(60.f), s_Mid, s_Ink, Fit(Weight::Medium, 19.f, p_Label, s_W - S(70.f)));
    return h.clicked;
}

bool Chip(const char* p_Text, bool p_Enabled) {
    const float s_Max = ImGui::GetContentRegionMax().x - ImGui::GetStyle().WindowPadding.x;
    const std::string s_Text = Fit(Weight::Medium, c_Small, Visible(p_Text), std::max(S(60.f), s_Max - S(28.f)));
    const Hit h = Press(p_Text, ImVec2(TextWidth(Weight::Medium, c_Small, s_Text) + S(28.f), std::round(S(40.f))), p_Enabled);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Alpha = p_Enabled ? 1.f : 0.32f;
    s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.09f), c_Paper, h.lit), s_Alpha));
    DrawMid(s_List, Weight::Medium, c_Small, h.min.x + S(14.f), (h.min.y + h.max.y) * 0.5f, Col(Mix(c_Soft, c_Ink, h.lit), s_Alpha), s_Text);
    return h.clicked;
}

void Pill(const char* p_Text, const ImVec4& p_Colour) {
    const std::string s_Text = Upper(p_Text);
    const float s_W = TextWidth(Weight::Bold, 14.f, s_Text, 0.6f) + S(20.f), s_H = std::round(S(28.f));
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    s_List->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + s_H), Col(ImVec4(p_Colour.x, p_Colour.y, p_Colour.z, 0.17f)));
    DrawMid(s_List, Weight::Bold, 14.f, s_At.x + S(10.f), s_At.y + s_H * 0.5f, Col(p_Colour), s_Text, 0.6f);
    ImGui::Dummy(ImVec2(s_W, s_H));
}

bool Field(const char* p_Id, const char* p_Hint, char* p_Buffer, size_t p_Size, float p_Width, ImGuiInputTextFlags p_Flags) {
    PushFont(Weight::Regular, c_BodySize);
    // As high as a button (46), so that they line up.
    const float s_PadY = std::max(0.f, (std::round(S(46.f)) - ImGui::GetFontSize()) * 0.5f);
    const ImVec2 s_Saved = ImGui::GetStyle().FramePadding;
    ImGui::GetStyle().FramePadding = ImVec2(S(16.f), s_PadY);
    ImGui::SetNextItemWidth(p_Width);
    const bool s_Result = ImGui::InputTextWithHint(p_Id, p_Hint, p_Buffer, p_Size, p_Flags);
    ImGui::GetStyle().FramePadding = s_Saved;
    const float s_On = Ease(ImGui::GetItemID(), ImGui::IsItemActive());
    const ImVec2 s_Min = ImGui::GetItemRectMin(), s_Max = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(s_Min.x, s_Max.y - std::max(1.f, S(2.f))), s_Max, Col(Mix(White(0.22f), c_Red, s_On)));
    PopFont();
    return s_Result;
}

// ---- Settings rows ---------------------------------------------------------------------------------
namespace {
    constexpr float c_ControlW = 330.f;

    // A value with a track: dragged, clicked, or stepped with the arrow keys when focused.
    bool Track(const char* p_Id, float* p_Value, float p_Min, float p_Max, float p_Step, const char* p_Shown, float p_Width) {
        const float s_ValueW = S(82.f), s_TrackW = p_Width - s_ValueW, s_H = std::round(S(40.f));
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const Hit h = Press(p_Id, ImVec2(s_TrackW, s_H), true);
        bool s_Changed = false;

        if (h.held && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float t = std::clamp((ImGui::GetIO().MousePos.x - s_At.x - S(9.f)) / std::max(1.f, s_TrackW - S(18.f)), 0.f, 1.f);
            const float v = std::clamp(p_Min + std::round((t * (p_Max - p_Min)) / p_Step) * p_Step, p_Min, p_Max);
            s_Changed = std::fabs(v - *p_Value) > p_Step * 0.1f;
            *p_Value = s_Changed ? v : *p_Value;
        }

        const float t = std::clamp((*p_Value - p_Min) / (p_Max - p_Min), 0.f, 1.f);
        const float s_Mid = std::round(s_At.y + s_H * 0.5f), s_X0 = s_At.x + S(9.f), s_X1 = s_At.x + s_TrackW - S(9.f), s_X = s_X0 + (s_X1 - s_X0) * t;
        const float s_Half = std::max(1.f, S(2.f));
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        s_List->AddRectFilled(ImVec2(s_X0, s_Mid - s_Half), ImVec2(s_X1, s_Mid + s_Half), Col(White(0.20f)));
        s_List->AddRectFilled(ImVec2(s_X0, s_Mid - s_Half), ImVec2(s_X, s_Mid + s_Half), Col(c_Red));
        s_List->AddCircleFilled(ImVec2(s_X, s_Mid), S(8.f + 2.f * h.lit), Col(c_Paper), 32);
        DrawMid(s_List, Weight::Medium, 18.f, s_At.x + p_Width - TextWidth(Weight::Medium, 18.f, p_Shown), s_Mid, Col(c_Paper), p_Shown);
        return s_Changed;
    }
}

float RowBegin(const char* p_Name, const char* p_What, float p_ControlHeight, bool p_Enabled) {
    const float s_Width = ImGui::GetContentRegionAvail().x;
    const float s_Control = std::min(S(c_ControlW), s_Width * 0.45f);
    const float s_PadX = S(20.f), s_PadY = S(13.f), s_TextW = s_Width - s_Control - s_PadX * 2.f - S(28.f);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_NameH = DrawWrapped(nullptr, Weight::Medium, c_BodySize, ImVec2(0, 0), s_TextW, 0, p_Name);
    const float s_WhatH = p_What && *p_What ? DrawWrapped(nullptr, Weight::Regular, c_Small, ImVec2(0, 0), s_TextW, 0, p_What) + S(3.f) : 0.f;
    const float s_H = std::round(std::max(s_NameH + s_WhatH, S(p_ControlHeight)) + s_PadY * 2.f);
    const ImVec2 s_Max(s_At.x + s_Width, s_At.y + s_H);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const bool s_Hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(s_At, s_Max);
    s_List->AddRectFilled(s_At, s_Max, Col(White(s_Hovered && p_Enabled ? 0.085f : 0.05f)));
    const float s_Alpha = p_Enabled ? 1.f : 0.38f;
    const float s_Y = s_At.y + (s_H - s_NameH - s_WhatH) * 0.5f;
    DrawWrapped(s_List, Weight::Medium, c_BodySize, ImVec2(s_At.x + s_PadX, s_Y), s_TextW, Col(c_Paper, s_Alpha), p_Name);

    if (s_WhatH > 0.f)
        DrawWrapped(s_List, Weight::Regular, c_Small, ImVec2(s_At.x + s_PadX, s_Y + s_NameH + S(3.f)), s_TextW, Col(c_Muted, s_Alpha), p_What);

    g_Row = { s_At, s_Width, s_H };
    ImGui::PushID(p_Name);
    ImGui::BeginDisabled(!p_Enabled);
    ImGui::SetCursorScreenPos(ImVec2(s_Max.x - s_PadX - s_Control, std::round(s_At.y + (s_H - S(p_ControlHeight)) * 0.5f)));
    return s_Control;
}

void RowEnd() {
    ImGui::EndDisabled();
    ImGui::PopID();
    Advance(g_Row.at, ImVec2(g_Row.width, g_Row.height), 3.f);
}

bool RowToggle(const char* p_Name, const char* p_What, bool* p_Value, bool p_Enabled) {
    const float s_Control = RowBegin(p_Name, p_What, 32.f, p_Enabled);
    const ImVec2 s_Cursor = ImGui::GetCursorScreenPos();
    const float s_W = std::round(S(58.f)), s_H = std::round(S(32.f));
    ImGui::SetCursorScreenPos(ImVec2(s_Cursor.x + s_Control - s_W, s_Cursor.y));
    const Hit h = Press("toggle", ImVec2(s_W, s_H), p_Enabled);

    if (h.clicked)
        *p_Value = !*p_Value;

    const float s_On = Ease(ImGui::GetID("state"), *p_Value, 0.14f), s_Alpha = p_Enabled ? 1.f : 0.35f;
    const float s_R = s_H * 0.5f;
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.18f + 0.08f * h.lit), c_Red, s_On), s_Alpha), s_R);
    s_List->AddCircleFilled(ImVec2(h.min.x + s_R + (s_W - s_H) * s_On, h.min.y + s_R), s_R - S(5.f), Col(c_Paper, s_Alpha), 32);
    const char* s_Word = *p_Value ? "On" : "Off";
    DrawMid(s_List, Weight::Medium, c_Small, h.min.x - S(14.f) - TextWidth(Weight::Medium, c_Small, s_Word), h.min.y + s_R, Col(*p_Value ? c_Paper : c_Muted, s_Alpha), s_Word);
    RowEnd();
    return h.clicked;
}

bool RowChoice(const char* p_Name, const char* p_What, int* p_Value, const char* const* p_Items, int p_Count, bool p_Enabled) {
    const float s_Control = RowBegin(p_Name, p_What, 40.f, p_Enabled);
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    const float s_H = std::round(S(40.f)), s_Mid = s_At.y + s_H * 0.5f;
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    const float s_Alpha = p_Enabled ? 1.f : 0.35f;
    const int s_Before = *p_Value;
    s_List->AddRectFilled(ImVec2(s_At.x + s_H, s_At.y), ImVec2(s_At.x + s_Control - s_H, s_At.y + s_H), Col(White(0.05f), s_Alpha));

    for (int i = 0; i < 2; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(i ? s_At.x + s_Control - s_H : s_At.x, s_At.y));
        const Hit h = Press(i ? "next" : "previous", ImVec2(s_H, s_H), p_Enabled);
        s_List->AddRectFilled(h.min, h.max, Col(Mix(White(0.10f), c_Paper, h.lit), s_Alpha));
        DrawIcon(s_List, i ? ICON_MD_CHEVRON_RIGHT : ICON_MD_CHEVRON_LEFT, 24.f, ImVec2((h.min.x + h.max.x) * 0.5f, s_Mid), Col(Mix(c_Paper, c_Ink, h.lit), s_Alpha));

        if (h.clicked)
            *p_Value = (*p_Value + (i ? 1 : p_Count - 1)) % p_Count;
    }

    const std::string s_Text = Fit(Weight::Medium, 18.f, p_Items[std::clamp(*p_Value, 0, p_Count - 1)], s_Control - s_H * 2.f - S(12.f));
    DrawMid(s_List, Weight::Medium, 18.f, s_At.x + (s_Control - TextWidth(Weight::Medium, 18.f, s_Text)) * 0.5f, s_Mid, Col(c_Paper, s_Alpha), s_Text);
    RowEnd();
    return *p_Value != s_Before;
}

bool RowSlider(const char* p_Name, const char* p_What, float* p_Value, float p_Min, float p_Max, const char* p_Format, float p_Step, bool p_Enabled) {
    const float s_Control = RowBegin(p_Name, p_What, 40.f, p_Enabled);
    char s_Text[32];
    std::snprintf(s_Text, sizeof(s_Text), p_Format, *p_Value);
    const bool s_Changed = Track("track", p_Value, p_Min, p_Max, p_Step, s_Text, s_Control);
    RowEnd();
    return s_Changed;
}

bool RowSliderInt(const char* p_Name, const char* p_What, int* p_Value, int p_Min, int p_Max, const char* p_Format, int p_Step) {
    const float s_Control = RowBegin(p_Name, p_What, 40.f);
    char s_Text[32];
    std::snprintf(s_Text, sizeof(s_Text), p_Format, *p_Value);
    float s_Value = static_cast<float>(*p_Value);
    const bool s_Changed = Track("track", &s_Value, static_cast<float>(p_Min), static_cast<float>(p_Max), static_cast<float>(p_Step), s_Text, s_Control);
    *p_Value = static_cast<int>(std::lround(s_Value));
    RowEnd();
    return s_Changed;
}

bool RowField(const char* p_Name, const char* p_What, char* p_Buffer, size_t p_Size, ImGuiInputTextFlags p_Flags) {
    const float s_Control = RowBegin(p_Name, p_What, 46.f);
    const bool s_Changed = Field("##field", "", p_Buffer, p_Size, s_Control, p_Flags);
    RowEnd();
    return s_Changed;
}

bool RowButton(const char* p_Name, const char* p_What, const char* p_Icon, const char* p_Label, bool p_Enabled) {
    const float s_Control = RowBegin(p_Name, p_What, 46.f, p_Enabled);
    const bool s_Clicked = Button(p_Icon, p_Label, Style::Secondary, s_Control, p_Enabled);
    RowEnd();
    return s_Clicked;
}

// ---- Pictures --------------------------------------------------------------------------------------
void DrawAvatar(ImDrawList* p_List, ImVec2 p_Middle, float p_Radius, const std::string& p_Name, const ImVec4& p_Colour) {
    p_List->AddCircleFilled(p_Middle, p_Radius, Col(ImVec4(p_Colour.x, p_Colour.y, p_Colour.z, 0.20f)), 48);
    p_List->AddCircle(p_Middle, p_Radius, Col(p_Colour), 48, std::max(1.5f, S(2.5f)));
    const std::string s_Letter = p_Name.empty() ? "?" : Upper(p_Name.substr(0, CharLength(static_cast<unsigned char>(p_Name[0]))));
    const float s_Size = p_Radius / g_Scale * 1.15f;
    DrawMid(p_List, Weight::Black, s_Size, p_Middle.x - TextWidth(Weight::Black, s_Size, s_Letter) * 0.5f, p_Middle.y, Col(c_Paper), s_Letter);
}

void DrawSignal(ImDrawList* p_List, ImVec2 p_At, float p_Height, int p_Bars, const ImVec4& p_Colour) {
    const float s_W = std::max(2.f, std::round(p_Height * 0.24f)), s_Step = s_W + std::max(1.f, std::round(p_Height * 0.12f));

    for (int i = 0; i < 3; ++i) {
        const float s_H = std::round(p_Height * (0.4f + 0.3f * static_cast<float>(i))), s_X = std::round(p_At.x) + s_Step * static_cast<float>(i);
        const float s_Bottom = std::round(p_At.y + p_Height);
        p_List->AddRectFilled(ImVec2(s_X, s_Bottom - s_H), ImVec2(s_X + s_W, s_Bottom), Col(i < p_Bars ? p_Colour : White(0.22f)));
    }
}
}
