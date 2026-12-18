// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// Everything HITMAN Co-op draws: the overlay over the game (name tag, marks, radar, compass, HUD,
// notifications, countdown, mission summary) and the CO-OP window. Render thread; what it shows of
// the game thread's state is copied under m_StatusMutex.
#include "HitmanCoop.h"
#include "BlackBox.h"
#include "CrashTrace.h"
#include "CrashGuards.h"
#include "GameTweaks.h"
#include "PoseHook.h"
#include "WorldScript.h"
#include "CoopText.h"
#include "CrashGuards.h"
#include "GamePause.h"
#include "Log.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

#include "IconsMaterialDesign.h"
#include "OnlineWatch.h"
#include "SteamLink.h"
#include "UiKit.h"

namespace {
    const ImVec4 c_Red(0.86f, 0.08f, 0.14f, 1.f);
    const ImVec4 c_Gold(1.f, 0.78f, 0.25f, 1.f);
    const ImVec4 c_Chat(0.45f, 0.8f, 1.f, 1.f);
    const ImVec4 c_White(1.f, 1.f, 1.f, 1.f);

    // Good and bad news: green and red, or blue and orange for colour-blind players.
    struct Palette {
        ImVec4 good, bad;
        ImU32 danger;
    };

    Palette Colours(bool p_ColourBlind) {
        if (p_ColourBlind)
            return { ImVec4(0.35f, 0.65f, 1.f, 1.f), ImVec4(1.f, 0.55f, 0.1f, 1.f), IM_COL32(255, 140, 20, 255) };

        return { ImVec4(0.35f, 0.85f, 0.45f, 1.f), c_Red, IM_COL32(255, 70, 60, 255) };
    }

    ImU32 WithAlpha(ImU32 p_Colour, int p_Alpha) { return (p_Colour & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::clamp(p_Alpha, 0, 255)) << IM_COL32_A_SHIFT); }

    ImU32 FromRgb(uint32_t p_Rgb, int p_Alpha) { return IM_COL32((p_Rgb >> 16) & 0xFF, (p_Rgb >> 8) & 0xFF, p_Rgb & 0xFF, std::clamp(p_Alpha, 0, 255)); }

    // Where a world point is on screen. Off screen (or behind the camera, found by the point
    // mirrored through the camera, which projects the opposite way) it still gives the direction.
    bool PlaceOnScreen(const coop::Vec3& p_At, const coop::Vec3& p_Camera, ImVec2& p_Out, bool& p_OnScreen) {
        const ImGuiViewport* s_View = ImGui::GetMainViewport();
        const ImVec2 s_Centre(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.5f);
        SVector2 s_Screen;

        if (SDK()->WorldToScreen(SVector3(p_At.x, p_At.y, p_At.z), s_Screen)) {
            p_Out = ImVec2(s_View->Pos.x + s_Screen.x, s_View->Pos.y + s_Screen.y);
            p_OnScreen = p_Out.x > s_View->Pos.x + 24.f && p_Out.x < s_View->Pos.x + s_View->Size.x - 24.f &&
                p_Out.y > s_View->Pos.y + 24.f && p_Out.y < s_View->Pos.y + s_View->Size.y - 24.f;
            return true;
        }

        const coop::Vec3 s_Mirror = p_Camera + (p_Camera - p_At);

        if (!SDK()->WorldToScreen(SVector3(s_Mirror.x, s_Mirror.y, s_Mirror.z), s_Screen))
            return false;

        p_Out = ImVec2(s_Centre.x - (s_View->Pos.x + s_Screen.x - s_Centre.x), s_Centre.y - (s_View->Pos.y + s_Screen.y - s_Centre.y));
        p_OnScreen = false;
        return true;
    }

    // Lines of at most p_Width, broken between words (a word longer than a line is broken between
    // letters). ImGui's own wrapping split words in the notification cards.
    std::vector<std::string> WrapWords(ImFont* p_Font, float p_Size, const std::string& p_Text, float p_Width) {
        std::vector<std::string> s_Lines;
        std::string s_Line;
        size_t i = 0;
        const auto Width = [&](const std::string& t) { return p_Font->CalcTextSizeA(p_Size, FLT_MAX, 0.f, t.c_str()).x; };

        while (i < p_Text.size()) {
            const size_t s_End = std::min(p_Text.find(' ', i), p_Text.size());
            std::string s_Word = p_Text.substr(i, s_End - i);
            i = s_End + 1;
            const std::string s_Try = s_Line.empty() ? s_Word : s_Line + " " + s_Word;

            if (Width(s_Try) <= p_Width) {
                s_Line = s_Try;
                continue;
            }

            if (!s_Line.empty())
                s_Lines.push_back(s_Line);

            // A word wider than a whole line: as much of it as fits, then the rest.
            while (Width(s_Word) > p_Width && s_Word.size() > 1) {
                size_t n = s_Word.size() - 1;
                while (n > 1 && Width(s_Word.substr(0, n)) > p_Width)
                    --n;
                s_Lines.push_back(s_Word.substr(0, n));
                s_Word = s_Word.substr(n);
            }

            s_Line = s_Word;
        }

        if (!s_Line.empty())
            s_Lines.push_back(s_Line);

        return s_Lines;
    }

    // The partner's silhouette while our Instinct is held: every limb of their stand-in in soft
    // purple light, over everything (through walls, as a target shows in Instinct), sized by how
    // far it is and never thinner than a couple of pixels, so it shows from across the map too.
    void DrawSilhouette(ImDrawList* p_List, const SdkWorld::Overlay& p_Overlay, float p_Alpha) {
        const auto& s_Bones = p_Overlay.partnerBones;
        const auto& s_Parents = p_Overlay.partnerParents;
        const ImVec2 s_Origin = ImGui::GetMainViewport()->Pos;
        std::vector<ImVec2> s_Screen(s_Bones.size());
        std::vector<char> s_Ok(s_Bones.size(), 0);

        for (size_t i = 0; i < s_Bones.size(); ++i) {
            SVector2 s_P;
            if (SDK()->WorldToScreen(SVector3(s_Bones[i].x, s_Bones[i].y, s_Bones[i].z), s_P)) {
                s_Screen[i] = ImVec2(s_Origin.x + s_P.x, s_Origin.y + s_P.y);
                s_Ok[i] = 1;
            }
        }

        // Pixels per metre at the partner's distance: half a metre straight up from their pelvis.
        const coop::Vec3 s_Mid = s_Bones[std::min<size_t>(1, s_Bones.size() - 1)];
        const coop::Vec3 s_Up { s_Mid.x, s_Mid.y, s_Mid.z + 0.5f };
        SVector2 s_A, s_B;
        float s_Ppm = 40.f;

        if (SDK()->WorldToScreen(SVector3(s_Mid.x, s_Mid.y, s_Mid.z), s_A) && SDK()->WorldToScreen(SVector3(s_Up.x, s_Up.y, s_Up.z), s_B))
            s_Ppm = std::sqrt((s_B.x - s_A.x) * (s_B.x - s_A.x) + (s_B.y - s_A.y) * (s_B.y - s_A.y)) * 2.f;

        // Only the body: the rig's helper bones (an aim point 1.4 m off, say) and the line from the
        // ground origin up to the pelvis aren't drawn.
        const coop::Vec3 s_Feet = p_Overlay.partnerFeet;
        std::vector<char> s_Body(s_Bones.size(), 0);

        for (size_t i = 0; i < s_Bones.size(); ++i) {
            const float s_Dx = s_Bones[i].x - s_Mid.x, s_Dy = s_Bones[i].y - s_Mid.y, s_Dz = s_Bones[i].z - s_Feet.z;
            s_Body[i] = s_Dx * s_Dx + s_Dy * s_Dy < 0.9f * 0.9f && s_Dz > -0.2f && s_Dz < 2.1f;
        }

        const float s_Core = std::clamp(0.036f * s_Ppm, 1.5f, 12.f);
        struct Pass {
            float radius;
            ImVec4 colour;
        };
        const Pass s_Passes[] = {
            { std::max(s_Core * 2.2f, 4.f), ImVec4(0.60f, 0.30f, 1.f, 0.12f) },
            { std::max(s_Core * 1.45f, 2.5f), ImVec4(0.68f, 0.42f, 1.f, 0.30f) },
            { s_Core, ImVec4(0.84f, 0.68f, 1.f, 0.85f) },
        };

        for (const Pass& s_Pass : s_Passes) {
            const ImU32 s_Col = Kit::Col(s_Pass.colour, p_Alpha);

            for (size_t i = 0; i < s_Bones.size() && i < s_Parents.size(); ++i) {
                const int32_t s_P = s_Parents[i];

                if (s_P <= 0 || !s_Ok[i] || !s_Ok[s_P] || !s_Body[i] || !s_Body[s_P])
                    continue;

                const float s_Len = coop::Distance(s_Bones[i], s_Bones[s_P]);

                if (s_Len < 0.03f || s_Len > 0.65f)
                    continue;

                p_List->AddLine(s_Screen[s_P], s_Screen[i], s_Col, s_Pass.radius * 2.f);
                p_List->AddCircleFilled(s_Screen[i], s_Pass.radius, s_Col, 12);
            }

        }
    }

    // A figure from the partner's head to their feet in the silhouette's light, for when their
    // skeleton can't be read: a head, and a body tapering to the feet.
    void DrawFigure(ImDrawList* p_List, const SdkWorld::Overlay& p_Overlay, float p_Alpha) {
        const ImVec2 s_Origin = ImGui::GetMainViewport()->Pos;
        const coop::Vec3 s_Neck { p_Overlay.partnerHead.x, p_Overlay.partnerHead.y, p_Overlay.partnerHead.z - 0.18f };
        const coop::Vec3 s_Hips { p_Overlay.partnerFeet.x, p_Overlay.partnerFeet.y, p_Overlay.partnerFeet.z + 0.95f };
        SVector2 s_H, s_N, s_P, s_F;

        if (!SDK()->WorldToScreen(SVector3(p_Overlay.partnerHead.x, p_Overlay.partnerHead.y, p_Overlay.partnerHead.z), s_H) ||
            !SDK()->WorldToScreen(SVector3(s_Neck.x, s_Neck.y, s_Neck.z), s_N) || !SDK()->WorldToScreen(SVector3(s_Hips.x, s_Hips.y, s_Hips.z), s_P) ||
            !SDK()->WorldToScreen(SVector3(p_Overlay.partnerFeet.x, p_Overlay.partnerFeet.y, p_Overlay.partnerFeet.z), s_F))
            return;

        const float s_Ppm = std::max(1.f, std::fabs(s_F.y - s_H.y) / std::max(0.5f, p_Overlay.partnerHead.z - p_Overlay.partnerFeet.z));
        const ImVec2 h(s_Origin.x + s_H.x, s_Origin.y + s_H.y), n(s_Origin.x + s_N.x, s_Origin.y + s_N.y), pl(s_Origin.x + s_P.x, s_Origin.y + s_P.y),
            f(s_Origin.x + s_F.x, s_Origin.y + s_F.y);
        const float s_Core = std::clamp(0.07f * s_Ppm, 1.5f, 16.f);
        const ImVec4 s_Cols[] = { ImVec4(0.60f, 0.30f, 1.f, 0.12f), ImVec4(0.68f, 0.42f, 1.f, 0.30f), ImVec4(0.84f, 0.68f, 1.f, 0.85f) };
        const float s_Grow[] = { 2.2f, 1.45f, 1.f };

        for (int i = 0; i < 3; ++i) {
            const ImU32 c = Kit::Col(s_Cols[i], p_Alpha);
            const float r = s_Core * s_Grow[i];
            p_List->AddLine(n, pl, c, r * 2.6f);
            p_List->AddLine(pl, f, c, r * 1.8f);
            p_List->AddCircleFilled(h, std::max(r * 1.5f, 0.11f * s_Ppm * s_Grow[i]), c, 24);
        }
    }

    // Text centred above a point, with a shadow, at a size (1: the UI's).
    void TextShadowed(ImDrawList* p_List, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Scale = 1.f) {
        ImFont* s_Font = ImGui::GetFont();
        const float s_Size = ImGui::GetFontSize() * p_Scale;
        const ImVec2 s_Extent = s_Font->CalcTextSizeA(s_Size, FLT_MAX, 0.f, p_Text.c_str());
        const ImVec2 s_Pos(p_At.x - s_Extent.x * 0.5f, p_At.y - s_Extent.y);
        p_List->AddText(s_Font, s_Size, ImVec2(s_Pos.x + 1.f, s_Pos.y + 1.f), IM_COL32(0, 0, 0, (p_Colour >> IM_COL32_A_SHIFT) & 0xFF), p_Text.c_str());
        p_List->AddText(s_Font, s_Size, s_Pos, p_Colour, p_Text.c_str());
    }

    // An arrow on the screen's edge, pointing the way to something off screen. Kept off the top 120
    // px, where the game lists the objectives (and the HUD starts).
    void EdgeArrow(ImDrawList* p_List, ImVec2 p_Towards, ImU32 p_Colour, const std::string& p_Text, float p_Scale) {
        // A slim chevron on the screen's edge pointing the way, breathing gently, with a small
        // label inside it. Kept off the top 120 px, where the game lists the objectives.
        const ImGuiViewport* s_View = ImGui::GetMainViewport();
        const ImVec2 s_Centre(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.5f);
        ImVec2 s_Dir(p_Towards.x - s_Centre.x, p_Towards.y - s_Centre.y);
        const float s_Len = std::sqrt(s_Dir.x * s_Dir.x + s_Dir.y * s_Dir.y);
        s_Dir = s_Len < 1.f ? ImVec2(0.f, 1.f) : ImVec2(s_Dir.x / s_Len, s_Dir.y / s_Len);
        const float s_HalfW = s_View->Size.x * 0.5f - 46.f;
        const float s_HalfH = s_Dir.y < 0.f ? s_View->Size.y * 0.5f - 120.f : s_View->Size.y * 0.5f - 46.f;
        const float s_T = std::min(s_HalfW / std::max(std::fabs(s_Dir.x), 1e-3f), s_HalfH / std::max(std::fabs(s_Dir.y), 1e-3f));
        const float s_Breath = 1.f + 0.12f * std::sin(static_cast<float>(ImGui::GetTime()) * 2.4f);
        const ImVec2 s_At(s_Centre.x + s_Dir.x * s_T, s_Centre.y + s_Dir.y * s_T);
        const ImVec2 s_Side(-s_Dir.y, s_Dir.x);
        const float s_Size = 9.f * p_Scale * s_Breath;
        const ImVec2 s_Tip(s_At.x + s_Dir.x * s_Size, s_At.y + s_Dir.y * s_Size);
        const ImVec2 s_A(s_At.x - s_Dir.x * s_Size * 0.2f + s_Side.x * s_Size, s_At.y - s_Dir.y * s_Size * 0.2f + s_Side.y * s_Size);
        const ImVec2 s_B(s_At.x - s_Dir.x * s_Size * 0.2f - s_Side.x * s_Size, s_At.y - s_Dir.y * s_Size * 0.2f - s_Side.y * s_Size);
        const ImU32 s_Shadow = IM_COL32(0, 0, 0, ((p_Colour >> IM_COL32_A_SHIFT) & 0xFF) / 2);
        p_List->AddLine(ImVec2(s_A.x + 1.f, s_A.y + 1.f), ImVec2(s_Tip.x + 1.f, s_Tip.y + 1.f), s_Shadow, 2.f * p_Scale);
        p_List->AddLine(ImVec2(s_Tip.x + 1.f, s_Tip.y + 1.f), ImVec2(s_B.x + 1.f, s_B.y + 1.f), s_Shadow, 2.f * p_Scale);
        p_List->AddLine(s_A, s_Tip, p_Colour, 2.f * p_Scale);
        p_List->AddLine(s_Tip, s_B, p_Colour, 2.f * p_Scale);
        p_List->AddCircleFilled(ImVec2(s_At.x - s_Dir.x * s_Size * 0.9f, s_At.y - s_Dir.y * s_Size * 0.9f), 1.7f * p_Scale, p_Colour, 12);
        TextShadowed(p_List, ImVec2(s_At.x - s_Dir.x * 24.f * p_Scale, s_At.y - s_Dir.y * 24.f * p_Scale + 6.f), p_Colour, p_Text, p_Scale * 0.7f);
    }

    // The partner's colour: theirs (or gold) while calm, orange when NPCs are wary of them, red when it's serious.
    ImU32 PartnerColour(const coop::SessionStatus& p_Status, int p_Alpha) {
        const int s_Threat = p_Status.peerStateKnown ? p_Status.peerState.threat : 0;

        if (s_Threat >= coop::Threat_Hunted)
            return IM_COL32(255, 80, 70, p_Alpha);

        if (s_Threat >= coop::Threat_AlertedLow)
            return IM_COL32(255, 150, 50, p_Alpha);

        const uint32_t s_Picked = p_Status.peerStateKnown ? p_Status.peerState.colour : 0;
        return s_Picked ? FromRgb(s_Picked, p_Alpha) : IM_COL32(181, 123, 255, p_Alpha); // purple, as their Instinct glow
    }

    // The game menu named by a player's status (EGameUIMenu + 1), or "".
    const char* MenuName(int p_Menu) {
        return p_Menu > 0 && p_Menu <= static_cast<int>(std::size(c_MenuNames)) ? c_MenuNames[p_Menu - 1] : "";
    }

    // Signal icons, over the partner's head.
    constexpr const char* c_SignalIcons[Signal_Count] = { ICON_MD_THUMB_UP, ICON_MD_PAN_TOOL, ICON_MD_SOS, ICON_MD_VISIBILITY };

    // A big button the width of its column.
    bool WideButton(const char* p_Label, float p_Height = 0.f) {
        return ImGui::Button(p_Label, ImVec2(ImGui::GetContentRegionAvail().x, p_Height));
    }

    void HelpMarker(const char* p_Text) {
        ImGui::SameLine();
        ImGui::TextDisabled(ICON_MD_HELP_OUTLINE);

        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", p_Text);
    }

    // A section of a page: the kit's heading (small spaced capitals and a hairline), as on Play.
    void SectionTitle(const char* p_Text) { Kit::Heading(p_Text); }
}

std::string HitmanCoop::Hide(const std::string& p_Secret) const {
    return m_Streamer && !p_Secret.empty() ? std::string("(hidden)") : p_Secret;
}

// ---- Over the game ------------------------------------------------------------------------------

void HitmanCoop::DrawOverlay(const SdkWorld::Overlay& p_Overlay, const coop::SessionStatus& p_Status) {
    if (!p_Overlay.inMission || p_Overlay.hidden || !p_Status.synced)
        return;

    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    const float s_Scale = m_OverlayScale;
    const Palette s_Palette = Colours(m_ColourBlind);
    const auto Dist = [&](float p_Metres) {
        char s_Text[24];
        std::snprintf(s_Text, sizeof(s_Text), m_Feet ? "%.0f ft" : "%.0f m", m_Feet ? p_Metres * 3.28084f : p_Metres);
        return std::string(s_Text);
    };

    // Their silhouette while our Instinct is on, fading in over a quarter second and breathing:
    // their whole skeleton, or (until it is known) a figure from their head to their feet.
    // Not drawn when the game's own Instinct glow shows them (it outlines their real body).
    if (p_Overlay.instinct && p_Overlay.partnerShown && m_ShowSilhouette && !p_Overlay.gameGlow) {
        if (m_InstinctSince < 0.0)
            m_InstinctSince = Now();

        const float s_In = static_cast<float>(std::clamp((Now() - m_InstinctSince) / 0.25, 0.0, 1.0));
        const float s_Alpha = s_In * (0.9f + 0.1f * std::sin(static_cast<float>(Now()) * 3.f));

        if (p_Overlay.partnerBones.size() > 2)
            DrawSilhouette(s_List, p_Overlay, s_Alpha);
        else
            DrawFigure(s_List, p_Overlay, s_Alpha);
    }
    else
        m_InstinctSince = -1.0;

    // The partner: their name over their head, or an arrow to them when they are off screen. Shown
    // even with name tags off while one of us looks for the other.
    if ((m_ShowNameTag || p_Overlay.pulse) && p_Overlay.partnerShown) {
        ImVec2 s_At;
        bool s_OnScreen = false;

        if (PlaceOnScreen(p_Overlay.partnerHead, p_Overlay.camera, s_At, s_OnScreen)) {
            std::string s_Text = p_Status.peerName + "  " + Dist(p_Overlay.partnerDistance);

            // A floor or more apart: which way.
            if (p_Overlay.partnerHeight > 2.5f)
                s_Text += "  " + Dist(p_Overlay.partnerHeight) + " up";
            else if (p_Overlay.partnerHeight < -2.5f)
                s_Text += "  " + Dist(-p_Overlay.partnerHeight) + " down";

            if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Trespassing))
                s_Text += "  (trespassing)";

            if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Away))
                s_Text += "  (away)";

            const float s_Pulse = p_Overlay.pulse ? 0.5f + 0.5f * std::sin(static_cast<float>(Now()) * 8.f) : 0.f;

            if (s_OnScreen) {
                // Faint up close, where the partner is plain to see.
                const int s_Alpha = p_Overlay.partnerDistance < 2.5f && !p_Overlay.pulse ? 110 : 235;
                const ImU32 s_Colour = PartnerColour(p_Status, s_Alpha);
                const float s_A = static_cast<float>(s_Alpha) / 255.f;
                const float s_Size = (3.5f + 5.f * s_Pulse) * s_Scale;

                // A slim chevron over their head that breathes, a dot with a soft ring that opens
                // out every few seconds, and above it their name in fine spaced capitals with how
                // far they are (and a floor up or down) under it.
                const float s_T = static_cast<float>(Now());
                const float s_Bob = std::sin(s_T * 2.2f) * 1.6f * s_Scale;
                const float s_W = (5.5f + 4.f * s_Pulse) * s_Scale;
                const ImVec2 s_Tip(s_At.x, s_At.y - 8.f * s_Scale + s_Bob);
                const ImU32 s_Shadow = IM_COL32(0, 0, 0, s_Alpha / 2);

                for (int s_Pass = 0; s_Pass < 2; ++s_Pass) {
                    const float o = s_Pass == 0 ? 1.f : 0.f;
                    const ImU32 c = s_Pass == 0 ? s_Shadow : s_Colour;
                    s_List->AddLine(ImVec2(s_Tip.x - s_W + o, s_Tip.y - s_W * 0.85f + o), ImVec2(s_Tip.x + o, s_Tip.y + o), c, 1.8f * s_Scale);
                    s_List->AddLine(ImVec2(s_Tip.x + o, s_Tip.y + o), ImVec2(s_Tip.x + s_W + o, s_Tip.y - s_W * 0.85f + o), c, 1.8f * s_Scale);
                }

                const ImVec2 s_Dot(s_Tip.x, s_Tip.y - s_W * 1.7f);
                const float s_Ring = std::fmod(s_T, 2.6f) / 2.6f;
                s_List->AddCircleFilled(s_Dot, 1.7f * s_Scale, s_Colour, 12);
                s_List->AddCircle(s_Dot, (2.f + 10.f * s_Ring) * s_Scale, PartnerColour(p_Status, static_cast<int>(static_cast<float>(s_Alpha) * 0.55f * (1.f - s_Ring))), 24, 1.f);

                const float s_Base = ImGui::GetStyle().FontSizeBase * s_Scale;
                const std::string s_Name = Kit::Upper(p_Status.peerName);
                std::string s_Info = Dist(p_Overlay.partnerDistance);

                if (p_Overlay.partnerHeight > 2.5f)
                    s_Info += "  " ICON_MD_ARROW_UPWARD " " + Dist(p_Overlay.partnerHeight);
                else if (p_Overlay.partnerHeight < -2.5f)
                    s_Info += "  " ICON_MD_ARROW_DOWNWARD " " + Dist(-p_Overlay.partnerHeight);

                if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Trespassing))
                    s_Info += "  TRESPASSING";

                if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Away))
                    s_Info += "  AWAY";

                ImFont* s_NameFont = Kit::Font(Kit::Weight::Medium);
                ImFont* s_InfoFont = Kit::Font(Kit::Weight::Light);
                const float s_NameSize = s_Base * 0.7f;
                const float s_InfoSize = s_Base * 0.6f;
                const float s_Spacing = 2.f * s_Scale;
                const float s_NameW = Kit::SpacedWidth(s_NameFont, s_NameSize, s_Name, s_Spacing);
                const float s_InfoW = s_InfoFont->CalcTextSizeA(s_InfoSize, FLT_MAX, 0.f, s_Info.c_str()).x;
                const float s_InfoY = s_Dot.y - 9.f * s_Scale - s_InfoSize;
                const float s_NameY = s_InfoY - 2.f * s_Scale - s_NameSize;
                Kit::SpacedText(s_List, s_NameFont, s_NameSize, ImVec2(s_At.x - s_NameW * 0.5f + 1.f, s_NameY + 1.f), s_Shadow, s_Name, s_Spacing);
                Kit::SpacedText(s_List, s_NameFont, s_NameSize, ImVec2(s_At.x - s_NameW * 0.5f, s_NameY), s_Colour, s_Name, s_Spacing);
                s_List->AddText(s_InfoFont, s_InfoSize, ImVec2(s_At.x - s_InfoW * 0.5f + 1.f, s_InfoY + 1.f), s_Shadow, s_Info.c_str());
                s_List->AddText(s_InfoFont, s_InfoSize, ImVec2(s_At.x - s_InfoW * 0.5f, s_InfoY), Kit::Col(Kit::c_Paper, s_A * 0.8f), s_Info.c_str());
                float s_Above = s_NameY - 3.f * s_Scale;

                if (!p_Overlay.partnerDisguise.empty() && p_Overlay.partnerDisguise != "their suit" && p_Overlay.partnerDistance > 2.5f) {
                    TextShadowed(s_List, ImVec2(s_At.x, s_Above), IM_COL32(220, 220, 220, s_Alpha * 2 / 3), "as " + p_Overlay.partnerDisguise, s_Scale * 0.72f);
                    s_Above -= ImGui::GetFontSize() * s_Scale * 0.8f;
                }

                // Their signal, a big icon that rises and fades.
                if (p_Overlay.signal >= 0 && p_Overlay.signal < Signal_Count) {
                    const int s_SignalAlpha = static_cast<int>(255.f * std::clamp(4.f - p_Overlay.signalAge, 0.f, 1.f));
                    const ImU32 s_SignalColour = p_Overlay.signal == Signal_Help ? WithAlpha(s_Palette.danger, s_SignalAlpha) :
                        PartnerColour(p_Status, s_SignalAlpha);
                    TextShadowed(s_List, ImVec2(s_At.x, s_Above - 6.f - p_Overlay.signalAge * 6.f), s_SignalColour,
                        std::string(c_SignalIcons[p_Overlay.signal]) + " " + c_SignalWords[p_Overlay.signal], s_Scale * 1.6f);
                }

                if (p_Overlay.pulse)
                    s_List->AddCircle(s_At, (18.f + 30.f * s_Pulse) * s_Scale, PartnerColour(p_Status, static_cast<int>(200 * (1.f - s_Pulse))), 32, 3.f);
            }
            else
                EdgeArrow(s_List, s_At, PartnerColour(p_Status, 235), s_Text, s_Scale);
        }
    }

    if (!m_ShowMarks)
        return;

    const uint32_t s_Ours = m_ColourSetting;

    for (const auto& s_Mark : p_Overlay.marks) {
        ImVec2 s_At;
        bool s_OnScreen = false;

        if (!PlaceOnScreen(s_Mark.pos, p_Overlay.camera, s_At, s_OnScreen))
            continue;

        // Fades over its last 3 s; pulses as it appears (a danger mark keeps pulsing).
        const float s_Left = p_Overlay.markSeconds - s_Mark.age;
        const int s_Alpha = static_cast<int>(255.f * std::clamp(s_Left / 3.f, 0.f, 1.f));
        const ImU32 s_Colour = s_Mark.danger ? WithAlpha(s_Palette.danger, s_Alpha) : s_Mark.ours ? FromRgb(s_Ours ? s_Ours : 0x6EC8FF, s_Alpha) :
            PartnerColour(p_Status, s_Alpha);
        const std::string s_Text = std::string(s_Mark.danger ? "DANGER: " : s_Mark.target ? "TARGET: " : "") + s_Mark.label + "  " + Dist(s_Mark.distance);

        if (!s_OnScreen) {
            EdgeArrow(s_List, s_At, s_Colour, s_Text, s_Scale);
            continue;
        }

        const float s_Beat = s_Mark.danger ? 4.f * std::fabs(std::sin(s_Mark.age * 6.f)) : 0.f;
        const float s_Size = (9.f + s_Beat + (s_Mark.age < 1.f ? 8.f * (1.f - s_Mark.age) : 0.f)) * s_Scale;
        s_List->AddQuadFilled(ImVec2(s_At.x, s_At.y - s_Size), ImVec2(s_At.x + s_Size, s_At.y), ImVec2(s_At.x, s_At.y + s_Size),
            ImVec2(s_At.x - s_Size, s_At.y), s_Colour);
        s_List->AddQuad(ImVec2(s_At.x, s_At.y - s_Size - 3.f), ImVec2(s_At.x + s_Size + 3.f, s_At.y), ImVec2(s_At.x, s_At.y + s_Size + 3.f),
            ImVec2(s_At.x - s_Size - 3.f, s_At.y), IM_COL32(0, 0, 0, s_Alpha / 2), 2.f);

        if (s_Mark.target)
            s_List->AddCircle(s_At, s_Size + 7.f, s_Colour, 24, 2.f);

        TextShadowed(s_List, ImVec2(s_At.x, s_At.y - s_Size - 4.f), s_Colour, s_Text, s_Scale);
    }
}

// A small radar by the HUD: the partner, marks (and targets, if asked) around our 47, turned with the camera.
void HitmanCoop::DrawRadar(const SdkWorld::Overlay& p_Overlay, const coop::SessionStatus& p_Status, float p_Top) {
    if (!m_ShowRadar || !p_Overlay.inMission || p_Overlay.hidden || !p_Status.synced)
        return;

    // Flat directions: forward (up on the radar) and the screen's right.
    coop::Vec3 s_Fwd { p_Overlay.cameraForward.x, p_Overlay.cameraForward.y, 0.f };
    coop::Vec3 s_Right { p_Overlay.cameraRight.x, p_Overlay.cameraRight.y, 0.f };
    const float s_FwdLen = coop::Length(s_Fwd), s_RightLen = coop::Length(s_Right);

    if (s_FwdLen < 1e-3f || s_RightLen < 1e-4f)
        return;

    s_Fwd = s_Fwd * (1.f / s_FwdLen);
    s_Right = s_Right * (1.f / s_RightLen);

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const float s_Radius = 50.f * m_HudScale * m_RadarSize;
    const bool s_Left = m_HudCorner == 1 || m_HudCorner == 3;
    const bool s_Bottom = m_HudCorner >= 2;
    const ImVec2 s_Centre(s_Left ? s_View->Pos.x + 20.f + s_Radius : s_View->Pos.x + s_View->Size.x - 20.f - s_Radius,
        s_Bottom ? p_Top - 12.f - s_Radius : p_Top + 12.f + s_Radius);
    static constexpr float c_Ranges[] = { 25.f, 50.f, 100.f };
    const float s_Range = c_Ranges[std::clamp(m_RadarRange, 0, 2)];
    const Palette s_Palette = Colours(m_ColourBlind);

    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    const int s_Bg = static_cast<int>(255.f * std::clamp(m_HudOpacity + 0.1f, 0.f, 1.f));
    // A quiet disc: dark glass, a hairline rim, a faint half-range ring, and a small red tick ahead.
    s_List->AddCircleFilled(s_Centre, s_Radius, IM_COL32(6, 6, 8, s_Bg * 3 / 5), 64);
    s_List->AddCircle(s_Centre, s_Radius, IM_COL32(255, 255, 255, 55), 64, 1.f);
    s_List->AddCircle(s_Centre, s_Radius * 0.5f, IM_COL32(255, 255, 255, 22), 48, 1.f);
    s_List->AddLine(ImVec2(s_Centre.x, s_Centre.y - s_Radius), ImVec2(s_Centre.x, s_Centre.y - s_Radius + 5.f * m_HudScale), IM_COL32(227, 13, 26, 220), 2.f);
    // Our 47: a small chevron pointing the way we look.
    const float s_Me = 3.5f * m_HudScale;
    s_List->AddTriangleFilled(ImVec2(s_Centre.x, s_Centre.y - s_Me * 1.4f), ImVec2(s_Centre.x - s_Me, s_Centre.y + s_Me),
        ImVec2(s_Centre.x + s_Me, s_Centre.y + s_Me), IM_COL32(255, 255, 255, 210));

    char s_RangeText[24];
    std::snprintf(s_RangeText, sizeof(s_RangeText), m_Feet ? "%.0f ft" : "%.0f m", m_Feet ? s_Range * 3.28084f : s_Range);
    {
        const float s_Fs = ImGui::GetStyle().FontSizeBase * m_HudScale * 0.62f;
        ImFont* s_Font = Kit::Font(Kit::Weight::Medium);
        const float s_W = s_Font->CalcTextSizeA(s_Fs, FLT_MAX, 0.f, s_RangeText).x;
        s_List->AddText(s_Font, s_Fs, ImVec2(s_Centre.x - s_W * 0.5f, s_Centre.y + s_Radius - s_Fs - 4.f), IM_COL32(255, 255, 255, 70), s_RangeText);
    }

    const auto Plot = [&](const coop::Vec3& p_At, ImU32 p_Colour, float p_Size, int p_Shape) {
        const coop::Vec3 s_D { p_At.x - p_Overlay.local.x, p_At.y - p_Overlay.local.y, 0.f };
        float s_X = coop::Dot(s_D, s_Right) / s_Range, s_Y = coop::Dot(s_D, s_Fwd) / s_Range;
        const float s_Len = std::sqrt(s_X * s_X + s_Y * s_Y);

        // Out of range: held on the rim, smaller.
        if (s_Len > 0.92f) {
            s_X *= 0.92f / s_Len;
            s_Y *= 0.92f / s_Len;
            p_Size *= 0.7f;
        }

        const ImVec2 s_P(s_Centre.x + s_X * s_Radius, s_Centre.y - s_Y * s_Radius);

        if (p_Shape == 1)
            s_List->AddQuadFilled(ImVec2(s_P.x, s_P.y - p_Size), ImVec2(s_P.x + p_Size, s_P.y), ImVec2(s_P.x, s_P.y + p_Size),
                ImVec2(s_P.x - p_Size, s_P.y), p_Colour);
        else if (p_Shape == 2)
            s_List->AddCircle(s_P, p_Size, p_Colour, 16, 2.f);
        else
            s_List->AddCircleFilled(s_P, p_Size, p_Colour, 16);

        return s_P;
    };

    for (const auto& s_Target : p_Overlay.targets)
        Plot(s_Target, IM_COL32(230, 30, 40, 200), 3.5f * m_HudScale, 2);

    const uint32_t s_Ours = m_ColourSetting;

    for (const auto& s_Mark : p_Overlay.marks)
        Plot(s_Mark.ground, s_Mark.danger ? s_Palette.danger : s_Mark.ours ? FromRgb(s_Ours ? s_Ours : 0x6EC8FF, 220) : PartnerColour(p_Status, 220), 3.2f * m_HudScale, 1);

    if (p_Overlay.partnerShown) {
        const ImVec2 s_P = Plot(p_Overlay.partnerFeet, PartnerColour(p_Status, 240), 3.5f * m_HudScale, 0);
        s_List->AddCircle(s_P, 6.f * m_HudScale, PartnerColour(p_Status, 90), 20, 1.f);

        // Above or below us: a tick that says which.
        if (p_Overlay.partnerHeight > 2.5f)
            s_List->AddTriangleFilled(ImVec2(s_P.x, s_P.y - 12.f), ImVec2(s_P.x - 4.f, s_P.y - 7.f), ImVec2(s_P.x + 4.f, s_P.y - 7.f),
                IM_COL32(255, 255, 255, 220));
        else if (p_Overlay.partnerHeight < -2.5f)
            s_List->AddTriangleFilled(ImVec2(s_P.x, s_P.y + 12.f), ImVec2(s_P.x - 4.f, s_P.y + 7.f), ImVec2(s_P.x + 4.f, s_P.y + 7.f),
                IM_COL32(255, 255, 255, 220));
    }
}

// A compass strip at the top of the screen: which way the partner and the marks are.
void HitmanCoop::DrawCompass(const SdkWorld::Overlay& p_Overlay, const coop::SessionStatus& p_Status) {
    if (!m_ShowCompass || !p_Overlay.inMission || p_Overlay.hidden || !p_Status.synced)
        return;

    coop::Vec3 s_Fwd { p_Overlay.cameraForward.x, p_Overlay.cameraForward.y, 0.f };
    coop::Vec3 s_Right { p_Overlay.cameraRight.x, p_Overlay.cameraRight.y, 0.f };

    if (coop::Length(s_Fwd) < 1e-3f || coop::Length(s_Right) < 1e-4f)
        return;

    s_Fwd = s_Fwd * (1.f / coop::Length(s_Fwd));
    s_Right = s_Right * (1.f / coop::Length(s_Right));

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const float s_Width = 420.f * m_HudScale, s_Height = 22.f * m_HudScale;
    const ImVec2 s_Min(s_View->Pos.x + (s_View->Size.x - s_Width) * 0.5f, s_View->Pos.y + 14.f);
    const ImVec2 s_Max(s_Min.x + s_Width, s_Min.y + s_Height);
    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    s_List->AddRectFilled(s_Min, s_Max, IM_COL32(10, 10, 10, static_cast<int>(255.f * m_HudOpacity)), 4.f);
    s_List->AddLine(ImVec2((s_Min.x + s_Max.x) * 0.5f, s_Min.y), ImVec2((s_Min.x + s_Max.x) * 0.5f, s_Max.y), IM_COL32(255, 255, 255, 120), 1.f);

    // Bearing, -90 to 90 degrees across the strip; behind us held at its ends.
    const auto Place = [&](const coop::Vec3& p_At, ImU32 p_Colour, const char* p_Label) {
        const coop::Vec3 s_D { p_At.x - p_Overlay.local.x, p_At.y - p_Overlay.local.y, 0.f };
        const float s_Angle = std::atan2(coop::Dot(s_D, s_Right), coop::Dot(s_D, s_Fwd));
        const float s_T = std::clamp(s_Angle / 3.14159265f * 2.f, -1.f, 1.f);
        const ImVec2 s_P((s_Min.x + s_Max.x) * 0.5f + s_T * (s_Width * 0.5f - 10.f), (s_Min.y + s_Max.y) * 0.5f);
        s_List->AddCircleFilled(s_P, 5.f * m_HudScale, p_Colour, 16);

        if (p_Label)
            TextShadowed(s_List, ImVec2(s_P.x, s_Max.y + ImGui::GetFontSize() + 2.f), p_Colour, p_Label);
    };

    for (const auto& s_Mark : p_Overlay.marks)
        Place(s_Mark.ground, s_Mark.danger ? Colours(m_ColourBlind).danger : s_Mark.ours ? FromRgb(m_ColourSetting ? m_ColourSetting.load() : 0x6EC8FF, 230) :
            PartnerColour(p_Status, 230), nullptr);

    if (p_Overlay.partnerShown)
        Place(p_Overlay.partnerFeet, PartnerColour(p_Status, 255), p_Status.peerName.c_str());
}

// The 3-2-1 countdown, big in the middle of the screen, then GO.
void HitmanCoop::DrawCountdown() {
    double s_End;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_End = m_OverlayCountdownEnd;
    }

    const double s_Left = s_End - Now();

    if (s_End < 0.0 || s_Left < -1.2 || s_Left > 10.0)
        return;

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const bool s_Go = s_Left <= 0.0;
    const std::string s_Text = s_Go ? "GO!" : std::to_string(static_cast<int>(std::ceil(s_Left)));
    const float s_Phase = static_cast<float>(s_Go ? -s_Left : std::ceil(s_Left) - s_Left); // 0 as each number appears
    const int s_Alpha = static_cast<int>(255.f * std::clamp(s_Go ? 1.2f - s_Phase : 1.f, 0.f, 1.f));
    TextShadowed(ImGui::GetForegroundDrawList(), ImVec2(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.38f),
        s_Go ? IM_COL32(120, 255, 140, s_Alpha) : IM_COL32(255, 210, 80, s_Alpha), s_Text, 5.f - 1.5f * s_Phase);
}

// ---- The pause screen ---------------------------------------------------------------------------
// While the partner's menu holds our game (or the mission waits for them to load in): the screen
// dimmed inside a red border, and a title card the way HITMAN titles its own screens (heavy
// capitals spaced out, a red rule, a quieter line under it). It fades in and out, so the stop
// isn't a bare freeze.
namespace {
    // One UTF-8 character from p_At: its end.
    size_t NextChar(const std::string& p_Text, size_t p_At) {
        size_t s_End = p_At + 1;

        while (s_End < p_Text.size() && (static_cast<unsigned char>(p_Text[s_End]) & 0xC0) == 0x80)
            ++s_End;

        return s_End;
    }

    float SpacedWidth(ImFont* p_Font, float p_Size, const std::string& p_Text, float p_Spacing) {
        float s_Width = 0.f;
        int s_Chars = 0;

        for (size_t i = 0; i < p_Text.size();) {
            const size_t j = NextChar(p_Text, i);
            s_Width += p_Font->CalcTextSizeA(p_Size, FLT_MAX, 0.f, p_Text.data() + i, p_Text.data() + j).x;
            ++s_Chars;
            i = j;
        }

        return s_Chars > 1 ? s_Width + p_Spacing * static_cast<float>(s_Chars - 1) : s_Width;
    }

    // Letters p_Spacing apart, centred on p_CentreX, a soft shadow under them.
    void SpacedText(ImDrawList* p_List, ImFont* p_Font, float p_Size, float p_CentreX, float p_Y, ImU32 p_Colour, const std::string& p_Text,
        float p_Spacing, int p_ShadowAlpha) {
        float s_X = p_CentreX - SpacedWidth(p_Font, p_Size, p_Text, p_Spacing) * 0.5f;
        const float s_Drop = std::max(1.f, p_Size * 0.04f);

        for (size_t i = 0; i < p_Text.size();) {
            const size_t j = NextChar(p_Text, i);
            const char* s_A = p_Text.data() + i;
            const char* s_B = p_Text.data() + j;

            if (p_ShadowAlpha > 0)
                p_List->AddText(p_Font, p_Size, ImVec2(s_X + s_Drop, p_Y + s_Drop), IM_COL32(0, 0, 0, p_ShadowAlpha), s_A, s_B);

            p_List->AddText(p_Font, p_Size, ImVec2(s_X, p_Y), p_Colour, s_A, s_B);
            s_X += p_Font->CalcTextSizeA(p_Size, FLT_MAX, 0.f, s_A, s_B).x + p_Spacing;
            i = j;
        }
    }

    std::string Upper(std::string p_Text) {
        for (char& c : p_Text)
            if (c >= 'a' && c <= 'z')
                c = static_cast<char>(c - 'a' + 'A');

        return p_Text;
    }

    float EaseOut(float t) {
        t = std::clamp(t, 0.f, 1.f);
        return 1.f - (1.f - t) * (1.f - t) * (1.f - t);
    }

    // HITMAN's red.
    constexpr int c_PauseR = 210, c_PauseG = 8, c_PauseB = 28;
    ImU32 PauseRed(float p_Alpha) { return IM_COL32(c_PauseR, c_PauseG, c_PauseB, static_cast<int>(std::clamp(p_Alpha, 0.f, 1.f) * 255.f)); }
}

void HitmanCoop::DrawPauseScreen(const coop::SessionStatus& p_Status) {
    bool s_Held, s_Waiting, s_OwnMenu;
    double s_For, s_Left, s_WaitLeft;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Held = m_OverlayPartnerHold;
        s_Waiting = m_OverlayWaiting;
        s_OwnMenu = m_OverlayOwnMenu;
        s_For = m_OverlayPauseFor;
        s_Left = m_OverlayPauseLeft;
        s_WaitLeft = m_OverlayWaitLeft;
    }

    const double s_Now = Now();
    const bool s_Preview = s_Now < m_PausePreviewUntil;

    if (s_Preview) {
        s_Held = true;
        s_Waiting = false;
        s_OwnMenu = false;
        s_For = s_Now - (m_PausePreviewUntil - 6.0);
        s_Left = 120.0 - s_For;
    }

    // Our own pause menu is on screen over it: the game's own then.
    const bool s_Want = (s_Held || s_Waiting) && !s_OwnMenu && (s_Preview || p_Status.state == coop::SessionState::Connected);
    const float s_Dt = std::clamp(ImGui::GetIO().DeltaTime, 0.f, 0.1f);

    // What it says, kept while it fades out.
    if (s_Want) {
        const int s_Menu = p_Status.peerStateKnown ? p_Status.peerState.menu : 0;
        const std::string s_Name = Upper(s_Preview || p_Status.peerName.empty() ? std::string("your partner") : p_Status.peerName);
        m_PauseWaiting = !s_Held && s_Waiting;

        if (m_PauseWaiting) {
            m_PauseTitle = "MISSION ON HOLD";
            m_PauseLine = "WAITING FOR " + s_Name + " TO LOAD IN";
            m_PauseFoot = "Starting without them in " + Clock(std::max(0.0, s_WaitLeft));
        }
        else {
            m_PauseTitle = "GAME PAUSED";
            m_PauseLine = s_Name + " IS IN " + Upper(s_Menu > 0 ? MenuName(s_Menu) : "the pause menu");
            m_PauseFoot = "Paused " + Clock(std::max(0.0, s_For)) + "   |   Your game resumes when they close it" +
                (s_Left < 60.0 ? ", or in " + Clock(std::max(0.0, s_Left)) : std::string());
        }
    }

    // In over a third of a second, out over a quarter.
    m_PauseFx = std::clamp(m_PauseFx + (s_Want ? s_Dt / 0.35f : -s_Dt / 0.25f), 0.f, 1.f);

    if (m_PauseFx <= 0.f)
        return;

    const float s_Fx = EaseOut(m_PauseFx);
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const ImVec2 s_Min = s_View->Pos;
    const ImVec2 s_Max(s_View->Pos.x + s_View->Size.x, s_View->Pos.y + s_View->Size.y);
    const float s_W = s_View->Size.x, s_H = s_View->Size.y;
    const float s_Scale = std::max(0.5f, s_H / 1080.f);
    ImDrawList* s_List = ImGui::GetBackgroundDrawList();

    // The game dimmed, a little more towards the middle band where the card sits.
    s_List->AddRectFilled(s_Min, s_Max, IM_COL32(0, 0, 0, static_cast<int>(95.f * s_Fx)));
    const float s_BandTop = s_Min.y + s_H * 0.30f, s_BandBottom = s_Min.y + s_H * 0.64f, s_BandMid = (s_BandTop + s_BandBottom) * 0.5f;
    const ImU32 s_Clear = IM_COL32(0, 0, 0, 0), s_Band = IM_COL32(0, 0, 0, static_cast<int>(120.f * s_Fx));
    s_List->AddRectFilledMultiColor(ImVec2(s_Min.x, s_BandTop), ImVec2(s_Max.x, s_BandMid), s_Clear, s_Clear, s_Band, s_Band);
    s_List->AddRectFilledMultiColor(ImVec2(s_Min.x, s_BandMid), ImVec2(s_Max.x, s_BandBottom), s_Band, s_Band, s_Clear, s_Clear);

    // The red border: a glow from each edge inwards, breathing slowly, and a hairline on the edge.
    const float s_Breath = 0.88f + 0.12f * std::sin(static_cast<float>(s_Now) * 2.2f);
    const float s_Edge = 0.55f * s_Fx * s_Breath;
    const float s_Depth = std::min(s_W, s_H) * 0.14f;
    const ImU32 s_Red = PauseRed(s_Edge), s_Fade = PauseRed(0.f);
    s_List->AddRectFilledMultiColor(s_Min, ImVec2(s_Max.x, s_Min.y + s_Depth), s_Red, s_Red, s_Fade, s_Fade);
    s_List->AddRectFilledMultiColor(ImVec2(s_Min.x, s_Max.y - s_Depth), s_Max, s_Fade, s_Fade, s_Red, s_Red);
    s_List->AddRectFilledMultiColor(s_Min, ImVec2(s_Min.x + s_Depth, s_Max.y), s_Red, s_Fade, s_Fade, s_Red);
    s_List->AddRectFilledMultiColor(ImVec2(s_Max.x - s_Depth, s_Min.y), s_Max, s_Fade, s_Red, s_Red, s_Fade);
    // (a tighter, stronger glow right at the edge)
    const float s_Tight = s_Depth * 0.18f;
    const ImU32 s_Hot = PauseRed(0.55f * s_Fx);
    s_List->AddRectFilledMultiColor(s_Min, ImVec2(s_Max.x, s_Min.y + s_Tight), s_Hot, s_Hot, s_Fade, s_Fade);
    s_List->AddRectFilledMultiColor(ImVec2(s_Min.x, s_Max.y - s_Tight), s_Max, s_Fade, s_Fade, s_Hot, s_Hot);
    s_List->AddRectFilledMultiColor(s_Min, ImVec2(s_Min.x + s_Tight, s_Max.y), s_Hot, s_Fade, s_Fade, s_Hot);
    s_List->AddRectFilledMultiColor(ImVec2(s_Max.x - s_Tight, s_Min.y), s_Max, s_Fade, s_Hot, s_Hot, s_Fade);
    s_List->AddRect(ImVec2(s_Min.x + 1.f, s_Min.y + 1.f), ImVec2(s_Max.x - 1.f, s_Max.y - 1.f), PauseRed(0.9f * s_Fx), 0.f, 0, 3.f * s_Scale);

    // The card, rising a little into place as it appears.
    ImFont* s_Black = SDK()->GetImGuiBlackFont();
    ImFont* s_Bold = SDK()->GetImGuiBoldFont();
    ImFont* s_Regular = SDK()->GetImGuiRegularFont();

    if (!s_Black || !s_Bold || !s_Regular)
        s_Black = s_Bold = s_Regular = ImGui::GetFont();

    const float s_Cx = s_Min.x + s_W * 0.5f;
    float s_Y = s_Min.y + s_H * 0.36f + (1.f - s_Fx) * 18.f * s_Scale;
    const int s_TextAlpha = static_cast<int>(255.f * s_Fx);
    const int s_Shadow = static_cast<int>(150.f * s_Fx);

    // "CO-OP" over it, small and red, with the pause mark (or the hourglass's sand) beside it.
    const float s_TagSize = 19.f * s_Scale;
    const std::string s_Tag = "HITMAN  CO-OP";
    const float s_TagSpacing = s_TagSize * 0.32f;
    const float s_TagWidth = SpacedWidth(s_Bold, s_TagSize, s_Tag, s_TagSpacing);
    SpacedText(s_List, s_Bold, s_TagSize, s_Cx, s_Y, PauseRed(s_Fx), s_Tag, s_TagSpacing, s_Shadow);
    {
        const float s_BarH = s_TagSize * 0.9f, s_BarW = s_TagSize * 0.22f;
        const float s_X = s_Cx - s_TagWidth * 0.5f - s_TagSize * 1.1f;

        if (m_PauseWaiting) {
            const float s_Spin = static_cast<float>(std::fmod(s_Now, 1.2) / 1.2);
            s_List->AddCircle(ImVec2(s_X + s_BarW, s_Y + s_TagSize * 0.52f), s_BarH * 0.45f, PauseRed(0.35f * s_Fx), 24, 2.f * s_Scale);
            s_List->PathArcTo(ImVec2(s_X + s_BarW, s_Y + s_TagSize * 0.52f), s_BarH * 0.45f, s_Spin * 6.2832f, s_Spin * 6.2832f + 1.6f, 12);
            s_List->PathStroke(PauseRed(s_Fx), 0, 2.f * s_Scale);
        }
        else {
            s_List->AddRectFilled(ImVec2(s_X, s_Y + s_TagSize * 0.08f), ImVec2(s_X + s_BarW, s_Y + s_TagSize * 0.08f + s_BarH), PauseRed(s_Fx));
            s_List->AddRectFilled(ImVec2(s_X + s_BarW * 1.9f, s_Y + s_TagSize * 0.08f), ImVec2(s_X + s_BarW * 2.9f, s_Y + s_TagSize * 0.08f + s_BarH),
                PauseRed(s_Fx));
        }
    }

    s_Y += s_TagSize * 1.7f;

    // The title: heavy capitals, their spacing closing in as it appears.
    const float s_TitleSize = 78.f * s_Scale;
    const float s_TitleSpacing = s_TitleSize * (0.06f + 0.10f * (1.f - s_Fx));
    const float s_TitleWidth = SpacedWidth(s_Black, s_TitleSize, m_PauseTitle, s_TitleSpacing);
    SpacedText(s_List, s_Black, s_TitleSize, s_Cx, s_Y, IM_COL32(255, 255, 255, s_TextAlpha), m_PauseTitle, s_TitleSpacing, s_Shadow);
    s_Y += s_TitleSize * 1.12f;

    // The red rule under it, drawn out from the middle, fading at its ends.
    {
        const float s_Half = std::max(s_TitleWidth * 0.5f, 220.f * s_Scale) * s_Fx;
        const float s_Th = 3.f * s_Scale;
        const ImU32 s_Solid = PauseRed(s_Fx);
        s_List->AddRectFilledMultiColor(ImVec2(s_Cx - s_Half, s_Y), ImVec2(s_Cx, s_Y + s_Th), s_Fade, s_Solid, s_Solid, s_Fade);
        s_List->AddRectFilledMultiColor(ImVec2(s_Cx, s_Y), ImVec2(s_Cx + s_Half, s_Y + s_Th), s_Solid, s_Fade, s_Fade, s_Solid);
    }

    s_Y += 22.f * s_Scale;

    // Who, and where they are.
    const float s_LineSize = 25.f * s_Scale;
    SpacedText(s_List, s_Bold, s_LineSize, s_Cx, s_Y, IM_COL32(235, 235, 235, s_TextAlpha), m_PauseLine, s_LineSize * 0.16f, s_Shadow);
    s_Y += s_LineSize * 1.9f;

    // The time, quietly.
    const float s_FootSize = 17.f * s_Scale;
    SpacedText(s_List, s_Regular, s_FootSize, s_Cx, s_Y, IM_COL32(200, 200, 200, static_cast<int>(200.f * s_Fx)), m_PauseFoot, s_FootSize * 0.04f,
        s_Shadow);
}

// The mission's end: both players side by side, for half a minute.
// What's new in the version the mod just updated itself to: for a while on its first start.
void HitmanCoop::DrawWhatsNew() {
    std::string s_Notes;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Notes = m_WhatsNew;
    }

    if (s_Notes.empty() || m_HideOverlay)
        return;

    if (m_WhatsNewAt < 0.0)
        m_WhatsNewAt = Now();

    if (Now() - m_WhatsNewAt > 45.0)
        return;

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + 60.f), ImGuiCond_Always, ImVec2(0.5f, 0.f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(std::min(640.f * m_HudScale, s_View->Size.x - 40.f), s_View->Size.y * 0.6f));
    ImGui::SetNextWindowBgAlpha(0.85f);

    if (ImGui::Begin("##HitmanCoopWhatsNew", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * m_HudScale);
        ImGui::TextColored(c_Red, ICON_MD_SYSTEM_UPDATE " HITMAN CO-OP UPDATED TO %s", c_ModVersion);
        ImGui::PushTextWrapPos(std::min(620.f * m_HudScale, s_View->Size.x - 60.f));
        ImGui::TextUnformatted(s_Notes.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("Also in CO-OP > About.");
        ImGui::PopFont();
    }

    ImGui::End();
}

void HitmanCoop::DrawSummary() {
    Summary s_Summary;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Summary = m_Summary;
    }

    if (Now() - s_Summary.at > 30.0 || m_HideOverlay)
        return;

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + 60.f), ImGuiCond_Always, ImVec2(0.5f, 0.f));
    ImGui::SetNextWindowBgAlpha(0.8f);

    if (ImGui::Begin("##HitmanCoopSummary", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * m_HudScale);
        ImGui::TextColored(c_Red, ICON_MD_FLAG " MISSION COMPLETE");
        ImGui::SameLine();
        ImGui::TextDisabled("in %s", Clock(s_Summary.seconds).c_str());

        if (ImGui::BeginTable("##HitmanCoopSummaryTable", s_Summary.theirsKnown ? 3 : 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("");
            ImGui::TableSetupColumn("You");

            if (s_Summary.theirsKnown)
                ImGui::TableSetupColumn(s_Summary.partner.c_str());

            ImGui::TableHeadersRow();

            const auto Row = [&](const char* p_Name, uint16_t coop::PlayerStats::*p_Field) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p_Name);
                ImGui::TableNextColumn();
                ImGui::Text("%u", s_Summary.ours.stats.*p_Field);

                if (s_Summary.theirsKnown) {
                    ImGui::TableNextColumn();
                    ImGui::Text("%u", s_Summary.theirs.stats.*p_Field);
                }
            };

            Row("Targets", &coop::PlayerStats::targets);
            Row("Other kills", &coop::PlayerStats::nonTargetKills);
            Row("Knocked out", &coop::PlayerStats::knockouts);
            Row("Spotted", &coop::PlayerStats::spotted);
            Row("Bodies found", &coop::PlayerStats::bodiesFound);
            Row("Challenges", &coop::PlayerStats::challenges);
            ImGui::EndTable();
        }

        const Palette s_Palette = Colours(m_ColourBlind);

        if (s_Summary.silentAssassin.empty())
            ImGui::TextColored(s_Palette.good, ICON_MD_STAR " Team Silent Assassin, as far as co-op can tell");
        else
            ImGui::TextColored(c_Gold, ICON_MD_STAR_BORDER " No Silent Assassin: %s", s_Summary.silentAssassin.c_str());

        ImGui::PopFont();
    }

    ImGui::End();
}

void HitmanCoop::DrawHud(const coop::SessionStatus& p_Status, bool p_InMission, const SdkWorld::Overlay& p_Overlay, bool p_Reconnecting) {
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const bool s_Left = m_HudCorner == 1 || m_HudCorner == 3;
    const bool s_Bottom = m_HudCorner >= 2;
    // Below the corner (where arrows to marks off the top of the screen go), or above the bottom one.
    m_HudBottom = s_Bottom ? s_View->Pos.y + s_View->Size.y - 140.f : s_View->Pos.y + 96.f;

    if (!m_ShowHud || m_HideOverlay || (p_Status.role == coop::SessionRole::None && !p_Reconnecting))
        return;

    coop::MsgPlayerState s_Ours;
    bool s_Waiting;
    double s_WaitLeft, s_Together, s_Still;
    int s_Ready;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Ours = m_OverlayOurs;
        s_Waiting = m_OverlayWaiting;
        s_WaitLeft = m_OverlayWaitLeft;
        s_Together = m_OverlayTogether;
        s_Ready = m_OverlayReady;
        s_Still = m_OverlayPartnerStill;
    }

    const Palette s_Palette = Colours(m_ColourBlind);
    ImGui::SetNextWindowPos(ImVec2(s_Left ? s_View->Pos.x + 20.f : s_View->Pos.x + s_View->Size.x - 20.f, m_HudBottom), ImGuiCond_Always,
        ImVec2(s_Left ? 0.f : 1.f, s_Bottom ? 1.f : 0.f));
    ImGui::SetNextWindowBgAlpha(m_HudOpacity * 0.85f);
    Kit::PushTheme(); // hard edges and the kit's colours, as the CO-OP window

    if (ImGui::Begin("##HitmanCoopHud", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushFont(Kit::Font(Kit::Weight::Medium), ImGui::GetStyle().FontSizeBase * m_HudScale * 0.86f);
        {
            // A red tick and the mark in spaced capitals, like the game's own HUD labels.
            const ImVec2 s_At = ImGui::GetCursorScreenPos();
            const float s_H = ImGui::GetTextLineHeight();
            ImDrawList* s_List = ImGui::GetWindowDrawList();
            s_List->AddRectFilled(ImVec2(s_At.x, s_At.y + 2.f), ImVec2(s_At.x + 3.f * m_HudScale, s_At.y + s_H - 2.f), Kit::Col(Kit::c_Red));
            ImFont* s_Bold = Kit::Font(Kit::Weight::Bold);
            const float s_Fs = ImGui::GetFontSize() * 0.82f;
            Kit::SpacedText(s_List, s_Bold, s_Fs, ImVec2(s_At.x + 9.f * m_HudScale, s_At.y + (s_H - s_Fs) * 0.5f), Kit::Col(Kit::c_Paper), "CO-OP", 2.f * m_HudScale);
            ImGui::Dummy(ImVec2(9.f * m_HudScale + Kit::SpacedWidth(s_Bold, s_Fs, "CO-OP", 2.f * m_HudScale), s_H));
        }
        ImGui::SameLine(0.f, 10.f * m_HudScale);

        const bool s_Connected = p_Status.state == coop::SessionState::Connected;

        if (s_Connected) {
            const double s_Ping = p_Status.stats.pingMs;
            const double s_Loss = p_Status.stats.lossPercent;
            // Connection quality: ping and loss together.
            const int s_Bars = s_Ping <= 0.0 ? 0 : s_Ping < 80.0 && s_Loss < 2.0 ? 3 : s_Ping < 160.0 && s_Loss < 8.0 ? 2 : 1;
            const ImVec4 s_PingColour = s_Bars == 3 ? s_Palette.good : s_Bars == 2 ? c_Gold : s_Palette.bad;
            ImGui::TextColored(Kit::c_Partner, "%s", Kit::Upper(p_Status.peerName).c_str());
            ImGui::SameLine();

            if (s_Ping <= 0.0)
                ImGui::TextDisabled(ICON_MD_SIGNAL_CELLULAR_ALT " ...");
            else if (s_Loss >= 2.0)
                ImGui::TextColored(s_PingColour, ICON_MD_SIGNAL_CELLULAR_ALT " %.0f ms, %.0f%% lost", s_Ping, s_Loss);
            else
                ImGui::TextColored(s_PingColour, ICON_MD_SIGNAL_CELLULAR_ALT " %.0f ms", s_Ping);

            if (p_Status.synced && p_Overlay.partnerShown) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", m_World.Distance(p_Overlay.partnerDistance).c_str());
            }

            if (s_Together >= 0.0) {
                ImGui::SameLine();
                ImGui::TextDisabled(ICON_MD_TIMER " %s", Clock(s_Together).c_str());
            }

            if (const size_t s_Unread = m_World.PartnerChatCount() - std::min(m_ChatSeen, m_World.PartnerChatCount()); s_Unread > 0) {
                ImGui::SameLine();
                ImGui::TextColored(c_Chat, ICON_MD_CHAT " %zu", s_Unread);
            }
        }
        else if (p_Reconnecting)
            ImGui::TextColored(c_Gold, ICON_MD_REFRESH " Reconnecting...");
        else if (p_Status.state == coop::SessionState::Listening)
            ImGui::TextDisabled("waiting for a friend");
        else
            ImGui::TextDisabled("%s", coop::SessionStateName(p_Status.state));

        // What the partner is up to.
        if (s_Connected) {
            const auto& s_Theirs = p_Status.peerState;
            const int s_Menu = p_Status.peerStateKnown ? s_Theirs.menu : 0;

            if (s_Waiting)
                ImGui::TextColored(c_Gold, ICON_MD_HOURGLASS_EMPTY " Waiting for %s to load in (%s)...", p_Status.peerName.c_str(),
                    Clock(s_WaitLeft).c_str());

            if (s_Ready == 2)
                ImGui::TextColored(c_Gold, ICON_MD_HOW_TO_REG " %s asks: ready? (%s)", p_Status.peerName.c_str(),
                    Hotkeys::Name(Hotkeys::Get(Hotkeys::Action::ReadyCheck)).c_str());
            else if (s_Ready == 1)
                ImGui::TextDisabled(ICON_MD_HOW_TO_REG " Waiting for %s to be ready...", p_Status.peerName.c_str());

            if (p_Status.peerSilence > 2.5 && !p_Status.peerBusy)
                ImGui::TextColored(s_Palette.bad, ICON_MD_WARNING " No word from %s for %.0f s...", p_Status.peerName.c_str(), p_Status.peerSilence);
            else if (p_Status.peerBusy)
                ImGui::TextColored(c_Gold, ICON_MD_HOURGLASS_EMPTY " %s is %s...", p_Status.peerName.c_str(), coop::LoadStageName(p_Status.peerBusyStage));
            else if (p_Status.peerPaused || s_Menu > 0)
                ImGui::TextColored(c_Gold, ICON_MD_PAUSE " %s is in %s%s", p_Status.peerName.c_str(), s_Menu > 0 ? MenuName(s_Menu) : "the pause menu",
                    p_Status.peerPaused && !m_PauseTogether ? " (yours keeps running)" : "");
            else if (p_Status.peerStateKnown && (s_Theirs.flags & coop::PlayerFlag_Away))
                ImGui::TextColored(c_Gold, ICON_MD_DESKTOP_WINDOWS " %s tabbed out of the game", p_Status.peerName.c_str());
            else if (p_Status.synced && s_Still > 120.0)
                ImGui::TextDisabled(ICON_MD_ACCESSIBILITY " %s hasn't moved for %s", p_Status.peerName.c_str(), Clock(s_Still).c_str());
            else if (!p_Status.synced && p_InMission)
                ImGui::TextDisabled("Not in the same mission yet");
            else if (!p_Status.synced)
                ImGui::TextDisabled("In the menus");

            if (p_Status.synced && p_Status.peerStateKnown) {
                const bool s_Trespassing = (s_Theirs.flags & coop::PlayerFlag_Trespassing) != 0;
                const int s_Threat = std::min<int>(s_Theirs.threat, coop::Threat_Count - 1);

                if (s_Threat > 0 || s_Trespassing)
                    ImGui::TextColored(s_Threat >= coop::Threat_Hunted ? s_Palette.bad : c_Gold, ICON_MD_VISIBILITY " %s: %s%s", p_Status.peerName.c_str(),
                        c_ThreatNames[s_Threat], s_Trespassing ? ", trespassing" : "");

                if (!p_Overlay.partnerDisguise.empty() && p_Overlay.partnerDisguise != "their suit")
                    ImGui::TextDisabled("%s is disguised: %s", p_Status.peerName.c_str(), p_Overlay.partnerDisguise.c_str());

                // The team's Silent Assassin, as both games' events have it so far.
                const std::string s_Broken = coop::GameEvents::SilentAssassinBroken(s_Ours, s_Theirs);

                if (s_Broken.empty())
                    ImGui::TextColored(s_Palette.good, ICON_MD_STAR " Silent Assassin: on track");
                else
                    ImGui::TextDisabled(ICON_MD_STAR_BORDER " Silent Assassin lost: %s", s_Broken.c_str());
            }

            if (p_Status.congested)
                ImGui::TextColored(s_Palette.bad, ICON_MD_WARNING " Connection struggling");
        }

        ImGui::PopFont();
        m_HudBottom = s_Bottom ? ImGui::GetWindowPos().y : ImGui::GetWindowPos().y + ImGui::GetWindowSize().y;
    }

    ImGui::End();
    Kit::PopTheme();
}

void HitmanCoop::DrawToasts() {
    if (!m_ShowToasts || m_HideOverlay)
        return;

    const auto s_Toasts = m_World.CopyToasts();
    const double s_Now = Now();
    const double s_Seconds = m_ToastSeconds;
    bool s_Any = false;

    // Longer messages stay longer (a second for every 40 letters, up to 6 more).
    const auto Life = [&](const SdkWorld::Toast& t) { return s_Seconds + std::min(6.0, static_cast<double>(t.text.size()) / 40.0); };
    std::vector<size_t> s_Alive;

    for (size_t i = 0; i < s_Toasts.size(); ++i)
        if (s_Now - s_Toasts[i].time < Life(s_Toasts[i]))
            s_Alive.push_back(i);

    // At most four at once, the newest: a burst (a few kills, a restart) doesn't fill the screen.
    if (s_Alive.size() > 4)
        s_Alive.erase(s_Alive.begin(), s_Alive.end() - 4);

    s_Any = !s_Alive.empty();

    if (!s_Any)
        return;

    // Cards under the game's objectives list (top left), or top right when the HUD is there: a
    // dark band with a coloured edge, a small label over the message, sliding in and fading out
    // the way the game's own notices do.
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const bool s_Right = m_HudCorner == 1;
    const float s_Scale = m_HudScale;
    const float s_Base = ImGui::GetStyle().FontSizeBase * s_Scale;
    const float s_Width = std::min(s_View->Size.x * 0.26f, 330.f * s_Scale);
    const float s_Pad = 9.f * s_Scale;
    const Palette s_Palette = Colours(m_ColourBlind);
    ImDrawList* s_List = ImGui::GetForegroundDrawList();
    ImFont* s_LabelFont = Kit::Font(Kit::Weight::Bold);
    ImFont* s_TextFont = Kit::Font(Kit::Weight::Medium);
    float s_Y = s_View->Pos.y + 160.f;

    for (const size_t s_Index : s_Alive) {
        const auto& s_Toast = s_Toasts[s_Index];
        const double s_Age = s_Now - s_Toast.time;
        const double s_Left = Life(s_Toast) - s_Age;

        const ImVec4 s_Accent = s_Toast.kind == SdkWorld::ToastKind::Warning ? s_Palette.bad : s_Toast.kind == SdkWorld::ToastKind::Partner ? Kit::c_Partner :
            s_Toast.kind == SdkWorld::ToastKind::Chat ? c_Chat : Kit::c_Red;
        const char* s_Label = s_Toast.kind == SdkWorld::ToastKind::Warning ? ICON_MD_WARNING "  HEADS UP" : s_Toast.kind == SdkWorld::ToastKind::Partner ?
            ICON_MD_PERSON "  PARTNER" : s_Toast.kind == SdkWorld::ToastKind::Chat ? ICON_MD_CHAT "  CHAT" : ICON_MD_PEOPLE "  CO-OP";
        std::string s_Text = s_Toast.text;

        if (s_Toast.count > 1)
            s_Text += "  x" + std::to_string(s_Toast.count);

        // In over 0.2 s, out over the last second.
        const float s_In = static_cast<float>(std::clamp(s_Age / 0.2, 0.0, 1.0));
        const float s_Alpha = static_cast<float>(std::clamp(s_Left, 0.0, 1.0)) * s_In;
        const float s_Slide = (1.f - s_In) * (1.f - s_In) * 40.f * s_Scale * (s_Right ? 1.f : -1.f);
        const float s_LabelSize = s_Base * 0.58f;
        const float s_TextSize = s_Base * 0.78f;
        const float s_WrapW = s_Width - s_Pad * 2.f - 4.f * s_Scale;
        const std::vector<std::string> s_Lines = WrapWords(s_TextFont, s_TextSize, s_Text, s_WrapW);
        const float s_LineH = s_TextSize * 1.25f;
        const float s_H = s_Pad * 2.f + s_LabelSize + 5.f * s_Scale + s_LineH * static_cast<float>(s_Lines.size());
        const float s_X = (s_Right ? s_View->Pos.x + s_View->Size.x - 20.f - s_Width : s_View->Pos.x + 20.f) + s_Slide;
        const ImVec2 s_Min(s_X, s_Y);
        const ImVec2 s_Max(s_X + s_Width, s_Y + s_H);
        s_List->AddRectFilled(s_Min, s_Max, Kit::Col(ImVec4(0.02f, 0.02f, 0.025f, 0.72f), s_Alpha));
        s_List->AddRectFilled(s_Min, ImVec2(s_Min.x + 2.f * s_Scale, s_Max.y), Kit::Col(s_Accent, s_Alpha));
        Kit::SpacedText(s_List, s_LabelFont, s_LabelSize, ImVec2(s_Min.x + s_Pad + 4.f * s_Scale, s_Min.y + s_Pad), Kit::Col(s_Accent, s_Alpha), s_Label,
            1.4f * s_Scale);
        for (size_t l = 0; l < s_Lines.size(); ++l)
            s_List->AddText(s_TextFont, s_TextSize, ImVec2(s_Min.x + s_Pad + 4.f * s_Scale, s_Min.y + s_Pad + s_LabelSize + 5.f * s_Scale + s_LineH * static_cast<float>(l)),
                Kit::Col(Kit::c_Paper, s_Alpha), s_Lines[l].c_str());
        s_Y += s_H + 4.f * s_Scale;

        if (s_Y > s_View->Pos.y + s_View->Size.y * 0.75f)
            break;
    }
}

// ---- The CO-OP window ---------------------------------------------------------------------------

void HitmanCoop::OnDrawMenu() {
    if (ImGui::Button(ICON_MD_PEOPLE " CO-OP"))
        m_ShowWindow = !m_ShowWindow;
}

// Where things stand, for the top bar and the side menu: a colour and a few words.
void HitmanCoop::StatusLine(const coop::SessionStatus& p_Status, bool p_InMission, ImVec4& p_Colour, std::string& p_Text) const {
    const Palette s_Palette = Colours(m_ColourBlind);
    p_Colour = Kit::c_Faint;
    p_Text = "Not in a session";

    if (p_Status.state == coop::SessionState::Listening) {
        p_Colour = Kit::c_Gold;
        p_Text = "Hosting: waiting for your partner";
    }
    else if (p_Status.state == coop::SessionState::Connecting) {
        p_Colour = Kit::c_Gold;
        p_Text = "Connecting...";
    }
    else if (p_Status.state == coop::SessionState::Failed) {
        p_Colour = s_Palette.bad;
        p_Text = p_Status.message.empty() ? std::string("Disconnected") : p_Status.message;
    }
    else if (p_Status.state == coop::SessionState::Connected) {
        p_Colour = p_Status.synced ? s_Palette.good : Kit::c_Gold;
        p_Text = std::string(p_Status.role == coop::SessionRole::Host ? "Hosting " : "With ") + p_Status.peerName + " - " +
            (p_Status.synced ? "in the mission together" : p_InMission ? "not in the same mission yet" : "in the menus");
    }
}

// Warnings that belong at the top of every page: a version mismatch, co-op being off.
void HitmanCoop::DrawHeader(const coop::SessionStatus& p_Status, bool p_InMission) {
    (void) p_InMission;

    if (!m_Unsupported.empty()) {
        Kit::BeginCard("##HitmanCoopOff", Kit::c_Red);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.75f, 1.f));

        if (!m_WrongGame.empty())
            ImGui::TextWrapped("%s", m_WrongGame.c_str());
        else
            ImGui::TextWrapped("This game version (%s) isn't compatible with HITMAN Co-op %s: the mod loader couldn't find %s in it. "
                "Co-op stays off so nothing can break. Update the game, then get the HITMAN Co-op build made for it.",
                m_GameVersion.c_str(), c_ModVersion, m_Unsupported.c_str());

        ImGui::PopStyleColor();
        Kit::EndCard();
        Kit::Gap(6.f);
    }

    if (p_Status.state == coop::SessionState::Connected && !p_Status.peerModVersion.empty() && p_Status.peerModVersion != c_ModVersion) {
        Kit::BeginCard("##HitmanCoopVersions", Kit::c_Warn);
        ImGui::TextWrapped(ICON_MD_INFO " %s has HITMAN Co-op %s, you have %s. Both of you need the same version.", p_Status.peerName.c_str(),
            p_Status.peerModVersion.c_str(), c_ModVersion);
        Kit::EndCard();
        Kit::Gap(6.f);
    }

    if (p_Status.state == coop::SessionState::Connected && !p_Status.peerGameVersion.empty() && p_Status.peerGameVersion != m_GameVersion) {
        Kit::BeginCard("##HitmanCoopGames", Kit::c_Warn);
        ImGui::TextWrapped(ICON_MD_INFO " Different game versions (%s here, %s there): update both games so every NPC stays in step.",
            m_GameVersion.c_str(), p_Status.peerGameVersion.c_str());
        Kit::EndCard();
        Kit::Gap(6.f);
    }
}

void HitmanCoop::DrawSteamFriends(bool p_Hosting) {
    if (!SteamLink::Available()) {
        Kit::Caption(ICON_MD_INFO " Steam invites need the Steam version of HITMAN, signed in to Steam (%s).", SteamLink::Describe().c_str());
        return;
    }

    const std::vector<SteamLink::Friend> s_Friends = SteamLink::Friends();

    if (s_Friends.empty()) {
        Kit::Caption("None of your Steam friends are online right now.");
        return;
    }

    const float s_RowH = Kit::S(40.f);
    const int s_Shown = static_cast<int>(std::min<size_t>(s_Friends.size(), 40));
    const float s_ListH = std::min(static_cast<float>(s_Shown) * (s_RowH + Kit::S(2.f)), Kit::S(230.f));
    ImGui::BeginChild("##HitmanCoopFriends", ImVec2(0.f, s_ListH), ImGuiChildFlags_None);

    for (int i = 0; i < s_Shown; ++i) {
        const SteamLink::Friend& s_Friend = s_Friends[i];
        ImGui::PushID(static_cast<int>(s_Friend.id & 0x7FFFFFFF));
        const ImVec2 s_Row = ImGui::GetCursorScreenPos();
        const float s_W = ImGui::GetContentRegionAvail().x;
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        s_List->AddRectFilled(s_Row, ImVec2(s_Row.x + s_W, s_Row.y + s_RowH), Kit::Col(ImVec4(1.f, 1.f, 1.f, i % 2 ? 0.02f : 0.04f)));
        const ImVec4 s_DotCol = s_Friend.hosting ? Kit::c_Red : s_Friend.inHitman ? Kit::c_Good : Kit::c_Faint;
        s_List->AddCircleFilled(ImVec2(s_Row.x + Kit::S(14.f), s_Row.y + s_RowH * 0.5f), Kit::S(4.f), Kit::Col(s_DotCol));
        Kit::PushFont(Kit::Weight::Medium, 1.f);
        s_List->AddText(ImVec2(s_Row.x + Kit::S(28.f), s_Row.y + Kit::S(5.f)), Kit::Col(Kit::c_Paper), s_Friend.name.c_str());
        Kit::PopFont();
        const char* s_What = s_Friend.hosting ? "Hosting co-op: join them" : s_Friend.inHitman ? (s_Friend.played ? "Playing HITMAN  -  played together" : "Playing HITMAN") :
            s_Friend.played ? "Online  -  played together" : "Online";
        Kit::PushFont(Kit::Weight::Regular, 0.8f);
        s_List->AddText(ImVec2(s_Row.x + Kit::S(28.f), s_Row.y + Kit::S(22.f)), Kit::Col(s_Friend.hosting ? Kit::c_Red : Kit::c_Muted), s_What);
        Kit::PopFont();

        const float s_BtnW = Kit::S(96.f);
        ImGui::SetCursorScreenPos(ImVec2(s_Row.x + s_W - s_BtnW - Kit::S(6.f), s_Row.y + Kit::S(5.f)));

        if (s_Friend.hosting && !p_Hosting) {
            if (Kit::Button(ICON_MD_LOGIN " Join", Kit::Style::Primary, s_BtnW, s_RowH - Kit::S(10.f))) {
                SaveSettings();
                PushCommand({ Command::Kind::Join, SteamLink::Address(s_Friend.id), 0, m_NameBuffer, m_RelayBuffer });
            }
        }
        else if (Kit::Button(ICON_MD_SEND " Invite", s_Friend.inHitman ? Kit::Style::Primary : Kit::Style::Secondary, s_BtnW, s_RowH - Kit::S(10.f))) {
            if (p_Hosting)
                SteamLink::Invite(s_Friend.id);
            else {
                // Host first; the invite goes out once hosting (see DrawPlayTab).
                m_PendingInvite = s_Friend.id;
                SaveSettings();
                PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
            }
        }

        ImGui::SetCursorScreenPos(ImVec2(s_Row.x, s_Row.y + s_RowH + Kit::S(2.f)));
        ImGui::Dummy(ImVec2(0.f, 0.f));
        ImGui::PopID();
    }

    ImGui::EndChild();

    if (SteamLink::OverlayEnabled()) {
        if (Kit::Button(ICON_MD_GROUP_ADD " Steam's invite window", Kit::Style::Ghost)) {
            if (p_Hosting)
                SteamLink::OpenInviteWindow();
            else {
                m_PendingOverlayInvite = true;
                SaveSettings();
                PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
            }
        }
    }
}

void HitmanCoop::DrawJoinBox() {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - Kit::S(220.f));

    if (m_FocusJoin) {
        ImGui::SetKeyboardFocusHere();
        m_FocusJoin = false;
    }

    const bool s_Enter = ImGui::InputTextWithHint("##HitmanCoopAddress", "Join code (like K7P2QX) or address", m_AddressBuffer, sizeof(m_AddressBuffer),
        ImGuiInputTextFlags_EnterReturnsTrue | (m_Streamer ? ImGuiInputTextFlags_Password : 0));
    ImGui::SameLine();

    if (Kit::Button(ICON_MD_CONTENT_PASTE "##paste", Kit::Style::Secondary, Kit::S(44.f), ImGui::GetFrameHeight())) {
        // The code from a chat message, without its spaces.
        if (const char* s_Clip = ImGui::GetClipboardText()) {
            std::string s_Clean;

            for (const char* c = s_Clip; *c && s_Clean.size() + 1 < sizeof(m_AddressBuffer); ++c)
                if (static_cast<unsigned char>(*c) > 0x20)
                    s_Clean += *c;

            strncpy_s(m_AddressBuffer, s_Clean.c_str(), _TRUNCATE);
        }
    }

    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Paste");

    ImGui::SameLine();

    if ((Kit::Button(ICON_MD_LOGIN " Join", Kit::Style::Primary, -1.f, ImGui::GetFrameHeight(), m_AddressBuffer[0] != '\0') || s_Enter) &&
        m_AddressBuffer[0] != '\0') {
        RememberJoin(m_AddressBuffer);
        SaveSettings();
        PushCommand({ Command::Kind::Join, m_AddressBuffer, 0, m_NameBuffer, m_RelayBuffer });
    }

    if (!m_RecentJoins.empty()) {
        Kit::PushFont(Kit::Weight::Regular, 0.85f);
        ImGui::TextDisabled("Recent");

        for (size_t i = 0; i < m_RecentJoins.size(); ++i) {
            ImGui::SameLine();
            ImGui::PushID(static_cast<int>(i));
            const std::string s_Label = m_Streamer ? "#" + std::to_string(i + 1) : SteamLink::ParseAddress(m_RecentJoins[i], m_ScratchId) ?
                ICON_MD_PERSON " " + SteamLink::NameOf(m_ScratchId) : m_RecentJoins[i];

            if (ImGui::SmallButton(s_Label.c_str()))
                strncpy_s(m_AddressBuffer, m_RecentJoins[i].c_str(), _TRUNCATE);

            ImGui::PopID();
        }

        Kit::PopFont();
    }
}

void HitmanCoop::DrawPlayTab(const coop::SessionStatus& p_Status, bool p_InMission, const std::optional<coop::RelayState>& p_Relay) {
    const bool s_Active = p_Status.role != coop::SessionRole::None;
    const Palette s_Palette = Colours(m_ColourBlind);
    const bool s_Hosting = p_Status.role == coop::SessionRole::Host;

    // An invite asked for before hosting: sent now that we host.
    if (s_Hosting && SteamLink::Available()) {
        if (m_PendingInvite) {
            SteamLink::Invite(m_PendingInvite);
            m_PendingInvite = 0;
        }

        if (m_PendingOverlayInvite) {
            SteamLink::OpenInviteWindow();
            m_PendingOverlayInvite = false;
        }
    }

    if (!s_Active) {
        if (p_Status.state == coop::SessionState::Failed && !p_Status.message.empty()) {
            Kit::BeginCard("##HitmanCoopFailed", s_Palette.bad);
            Kit::PushFont(Kit::Weight::Bold, 0.85f);
            ImGui::TextColored(s_Palette.bad, "SESSION ENDED");
            Kit::PopFont();
            ImGui::TextWrapped("%s", p_Status.message.c_str());
            bool s_CanReconnect;
            {
                std::lock_guard s_Lock(m_StatusMutex);
                s_CanReconnect = m_OverlayCanReconnect;
            }

            if (s_CanReconnect && Kit::Button(ICON_MD_REFRESH " Reconnect now", Kit::Style::Primary))
                PushCommand({ Command::Kind::Reconnect });

            Kit::EndCard();
            Kit::Gap(8.f);
        }

        // The two ways in, as big tiles.
        const float s_TileW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        const float s_TileH = Kit::S(132.f);

        if (Kit::Tile("host", ICON_MD_WIFI_TETHERING, "Host", SteamLink::Available() ? "Invite Steam friends, or give a join code" :
            "Give your partner a join code or your address", ImVec2(s_TileW, s_TileH), true, m_Unsupported.empty())) {
            SaveSettings();
            PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
        }

        ImGui::SameLine();

        if (Kit::Tile("join", ICON_MD_LOGIN, "Join", "Take a friend's invite, or type their code", ImVec2(s_TileW, s_TileH), false, m_Unsupported.empty()))
            m_FocusJoin = true;

        Kit::Heading(ICON_MD_PEOPLE "  Steam friends");
        DrawSteamFriends(false);

        Kit::Heading(ICON_MD_KEY "  Join with a code or an address");
        DrawJoinBox();

        Kit::Heading(ICON_MD_PERSON "  You");
        ImGui::SetNextItemWidth(Kit::S(260.f));

        if (ImGui::InputText("Your name", m_NameBuffer, sizeof(m_NameBuffer)))
            SaveSettings();

        std::string s_Tailscale;
        {
            std::lock_guard s_Lock(m_StatusMutex);
            s_Tailscale = m_TailscaleAddress;
        }

        if (!m_LanAddress.empty() || !s_Tailscale.empty()) {
            Kit::PushFont(Kit::Weight::Regular, 0.85f);

            if (!m_LanAddress.empty())
                ImGui::TextDisabled("This PC on your network: %s", Hide(m_LanAddress).c_str());

            if (!s_Tailscale.empty()) {
                ImGui::TextDisabled("Tailscale: %s", Hide(s_Tailscale).c_str());
                ImGui::SameLine();

                if (ImGui::SmallButton(ICON_MD_CONTENT_COPY "##HitmanCoopCopyTailscale")) {
                    ImGui::SetClipboardText(s_Tailscale.c_str());
                    m_TailscaleCopied = true;
                }
            }

            Kit::PopFont();
        }

        Kit::Gap(4.f);
        Kit::Caption("Both of you need HITMAN Co-op %s and the same location. Host or join from the menus or in a mission: the joiner is taken "
            "into the host's mission.", c_ModVersion);
        return;
    }

    // Hosting, nobody in yet: the ways for the partner to come in.
    if (s_Hosting && p_Status.state != coop::SessionState::Connected) {
        Kit::BeginCard("##HitmanCoopWaiting", Kit::c_Gold);
        const int s_Dots = static_cast<int>(ImGui::GetTime() * 2.0) % 4;
        Kit::PushFont(Kit::Weight::Black, 1.25f);
        ImGui::Text("WAITING FOR YOUR PARTNER%.*s", s_Dots, "...");
        Kit::PopFont();
        Kit::Caption("Invite a Steam friend below, or give them the join code. They can join from the menus or a mission at the same location.");

        if (p_Relay) {
            Kit::Gap(6.f);

            if (p_Relay->phase == coop::RelayState::Phase::Ready) {
                if (m_AutoCopyCode && m_CopiedCode != p_Relay->code) {
                    m_CopiedCode = p_Relay->code;
                    ImGui::SetClipboardText(p_Relay->code.c_str());
                    m_CodeCopied = true;
                }

                Kit::PushFont(Kit::Weight::Bold, 0.75f);
                ImGui::TextDisabled("JOIN CODE");
                Kit::PopFont();
                const std::string s_Code = m_Streamer ? "------" : p_Relay->code;
                ImFont* s_Font = Kit::Font(Kit::Weight::Black);
                const float s_Size = ImGui::GetStyle().FontSizeBase * Kit::Scale() * 2.6f;
                const ImVec2 s_At = ImGui::GetCursorScreenPos();
                Kit::SpacedText(ImGui::GetWindowDrawList(), s_Font, s_Size, s_At, Kit::Col(Kit::c_Gold), s_Code, Kit::S(8.f));
                ImGui::Dummy(ImVec2(Kit::SpacedWidth(s_Font, s_Size, s_Code, Kit::S(8.f)), s_Size));
                ImGui::SameLine(0.f, Kit::S(24.f));

                if (Kit::Button(ICON_MD_CONTENT_COPY " Copy", Kit::Style::Secondary, 0.f, s_Size * 0.9f))
                    ImGui::SetClipboardText(p_Relay->code.c_str());

                ImGui::SameLine();

                if (Kit::Button(ICON_MD_SHARE " Copy an invite", Kit::Style::Ghost, 0.f, s_Size * 0.9f)) {
                    const std::string s_Invite = "Join me in HITMAN Co-op " + std::string(c_ModVersion) +
                        ": press ~, click CO-OP and type the join code " + p_Relay->code + ".";
                    ImGui::SetClipboardText(s_Invite.c_str());
                }
            }
            else if (p_Relay->phase == coop::RelayState::Phase::Connecting)
                Kit::Caption("Getting a join code from the co-op server...");
            else
                ImGui::TextColored(s_Palette.bad, "Co-op server: %s", p_Relay->error.c_str());
        }

        Kit::EndCard();
        Kit::Heading(ICON_MD_PEOPLE "  Invite a Steam friend");
        DrawSteamFriends(true);
        Kit::Gap(10.f);

        if (Kit::Button(ICON_MD_CLOSE " Stop hosting", Kit::Style::Secondary))
            PushCommand({ Command::Kind::Leave });

        return;
    }

    if (p_Status.state == coop::SessionState::Connecting) {
        Kit::BeginCard("##HitmanCoopConnecting", Kit::c_Gold);
        const int s_Dots = static_cast<int>(ImGui::GetTime() * 2.0) % 4;
        Kit::PushFont(Kit::Weight::Black, 1.25f);
        ImGui::Text("CONNECTING%.*s", s_Dots, "...");
        Kit::PopFont();
        uint64_t s_Friend = 0;

        if (m_LastJoin && SteamLink::ParseAddress(m_LastJoin->address, s_Friend))
            Kit::Caption("To %s, through Steam.", SteamLink::NameOf(s_Friend).c_str());
        else
            Kit::Caption("To %s.", m_Streamer ? "your partner" : (m_LastJoin ? m_LastJoin->address.c_str() : "your partner"));

        Kit::EndCard();
        Kit::Gap(10.f);

        if (Kit::Button(ICON_MD_CLOSE " Cancel", Kit::Style::Secondary))
            PushCommand({ Command::Kind::Leave });

        return;
    }

    // Together.
    if (p_Status.state == coop::SessionState::Connected) {
        const std::string& s_Address = p_Status.peerAddress;
        const char* s_Via = s_Address.rfind("steam:", 0) == 0 ? "Steam" : s_Address.rfind("relay", 0) == 0 ? "co-op server" : "direct";
        Kit::BeginCard("##HitmanCoopPartner", p_Status.synced ? s_Palette.good : Kit::c_Gold);
        Kit::PushFont(Kit::Weight::Bold, 0.75f);
        ImGui::TextDisabled("YOUR PARTNER");
        Kit::PopFont();
        Kit::PushFont(Kit::Weight::Black, 1.7f);
        ImGui::TextColored(Kit::c_Partner, "%s", Kit::Upper(p_Status.peerName).c_str());
        Kit::PopFont();
        Kit::Pill(p_Status.synced ? "In the mission together" : p_InMission ? "Not in the same mission" : "In the menus",
            p_Status.synced ? s_Palette.good : Kit::c_Gold);
        ImGui::SameLine();
        const ImVec4 s_PingCol = p_Status.stats.pingMs < 90.f ? s_Palette.good : p_Status.stats.pingMs < 180.f ? Kit::c_Gold : s_Palette.bad;
        char s_Ping[48];
        std::snprintf(s_Ping, sizeof(s_Ping), "%.0f ms", p_Status.stats.pingMs);
        Kit::Pill(s_Ping, s_PingCol);
        ImGui::SameLine();
        Kit::Pill(s_Via, Kit::c_Muted);
        Kit::Caption("HITMAN Co-op %s, game %s. Loss %.1f%%, jitter %.0f ms.", p_Status.peerModVersion.empty() ? "?" : p_Status.peerModVersion.c_str(),
            p_Status.peerGameVersion.empty() ? "?" : p_Status.peerGameVersion.c_str(), p_Status.stats.lossPercent, p_Status.stats.jitterMs);

        if (p_Status.role == coop::SessionRole::Client && !p_Status.hostScene.Empty() && !p_Status.synced)
            Kit::Body("%s is in %s. %s", p_Status.peerName.c_str(), coop::LocationDisplayName(p_Status.hostScene.Location()).c_str(),
                m_FollowHost ? "Start any mission there and you'll be taken into theirs." : "Start the same mission to join them.");

        if (p_Status.role == coop::SessionRole::Host && !p_Status.peerScene.Empty() && !p_Status.synced)
            Kit::Body("%s is in %s. Play a location you both own.", p_Status.peerName.c_str(), coop::LocationDisplayName(p_Status.peerScene.Location()).c_str());

        // How in step the two games are, from the last check (every 10 s, see Session::FinishNpcCheck).
        if (p_Status.synced && p_Status.npcCheck.at > 0.0 && p_Status.npcCheck.compared > 0) {
            const auto& c = p_Status.npcCheck;
            const float s_Share = static_cast<float>(c.same + c.fewMetres) / static_cast<float>(c.compared);
            const ImVec4 s_Colour = c.outOfPlace == 0 ? s_Palette.good : s_Share > 0.9f ? Kit::c_Gold : s_Palette.bad;
            ImGui::TextColored(s_Colour, ICON_MD_SYNC " NPCs in step: %.0f%% (%zu of %zu)", s_Share * 100.f, c.same + c.fewMetres, c.compared);

            if (ImGui::IsItemHovered() && !c.worst.empty())
                ImGui::SetTooltip("Furthest apart: %s", c.worst.c_str());
        }

        Kit::EndCard();

        bool s_Waiting;
        int s_Ready;
        {
            std::lock_guard s_Lock(m_StatusMutex);
            s_Waiting = m_OverlayWaiting;
            s_Ready = m_OverlayReady;
        }

        if (s_Waiting) {
            Kit::Gap(6.f);

            if (Kit::Button(ICON_MD_PLAY_ARROW " Start without waiting for them", Kit::Style::Primary))
                m_SkipWait = true;
        }

        // Teamwork, each with its key.
        Kit::Heading(ICON_MD_GROUPS "  Teamwork");
        const auto Key = [](Hotkeys::Action p_Action) { return Hotkeys::Name(Hotkeys::Get(p_Action)); };

        if (ImGui::BeginTable("##HitmanCoopTeam", 3, ImGuiTableFlags_SizingStretchSame)) {
            const auto Cell = [&](const char* p_Icon, const std::string& p_Label, const std::string& p_Key, bool p_Enabled, const char* p_Tip, Command p_Command) {
                ImGui::TableNextColumn();
                const std::string s_Label = std::string(p_Icon) + " " + p_Label + "##" + p_Label;

                if (Kit::Button(s_Label.c_str(), Kit::Style::Secondary, -1.f, Kit::S(38.f), p_Enabled))
                    PushCommand(p_Command);

                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s%s", p_Tip, p_Key.empty() ? "" : ("\nKey: " + p_Key).c_str());
            };
            const bool s_Synced = p_Status.synced;

            Cell(ICON_MD_NEAR_ME, "Regroup", Key(Hotkeys::Action::Regroup), s_Synced, "Puts your 47 right behind your partner's (every 10 s at most).",
                { Command::Kind::Regroup });
            Cell(ICON_MD_MY_LOCATION, "Where are you?", Key(Hotkeys::Action::WhereAreYou), s_Synced, "Both name tags pulse for a few seconds.",
                { Command::Kind::Ping });
            Cell(ICON_MD_CALL_RECEIVED, "Come to me", Key(Hotkeys::Action::ComeHere), s_Synced, "Asks your partner to come to you.", { Command::Kind::ComeHere });
            Cell(ICON_MD_HOW_TO_REG, s_Ready == 2 ? "I'm ready!" : "Ready check", Key(Hotkeys::Action::ReadyCheck), true,
                "Asks your partner if they're ready; or, when they asked, answers yes.", { Command::Kind::ReadyCheck });
            Cell(ICON_MD_TIMER, "3-2-1", Key(Hotkeys::Action::Countdown), true,
                "A countdown on both screens that reaches GO at the same moment: for a double hit.", { Command::Kind::Countdown });
            ImGui::TableNextColumn();

            for (int i = 0; i < Signal_Count; ++i) {
                Command s_Signal { Command::Kind::Signal };
                s_Signal.value = i;
                Cell(c_SignalIcons[i], c_SignalWords[i], Key(static_cast<Hotkeys::Action>(static_cast<int>(Hotkeys::Action::SignalOk) + i)), s_Synced,
                    "Shows over your head on your partner's screen.", s_Signal);
            }

            ImGui::EndTable();
        }

        Kit::Gap(4.f);

        if (ImGui::CollapsingHeader("Connection details")) {
            ImGui::Text("Partner address: %s", Hide(p_Status.peerAddress).c_str());
            ImGui::Text("Scene epoch %u, NPCs tracked %zu, puppets %zu, run by the client %zu", p_Status.epoch, p_Status.npcsTracked,
                p_Status.npcsPuppeted, p_Status.npcsOwnedByClient);
            ImGui::Text("Sent %llu packets (%.1f KB), received %llu (%.1f KB), resends %llu", p_Status.stats.packetsSent,
                p_Status.stats.bytesSent / 1024.0, p_Status.stats.packetsReceived, p_Status.stats.bytesReceived / 1024.0, p_Status.stats.resends);
            ImGui::Text("Sending %.0f kbit/s, playback delay %.0f ms, mod cost %.2f ms a frame%s", p_Status.sendKbps, p_Status.playbackDelayMs,
                static_cast<double>(m_ModCostMs.load()), m_SlowMode ? " (slow frames: less NPC work)" : "");

            if (!m_PingHistory.empty()) {
                std::vector<float> s_Values(m_PingHistory.begin(), m_PingHistory.end());
                ImGui::PlotLines("##HitmanCoopPing", s_Values.data(), static_cast<int>(s_Values.size()), 0, "ping, last minute", 0.f,
                    std::max(100.f, *std::max_element(s_Values.begin(), s_Values.end()) * 1.2f), ImVec2(-FLT_MIN, Kit::S(60.f)));
            }
        }
    }

    Kit::Gap(10.f);

    if (p_Status.role == coop::SessionRole::Host && p_Status.state == coop::SessionState::Connected) {
        if (Kit::Button(ICON_MD_PERSON_REMOVE " Remove partner", Kit::Style::Danger))
            ImGui::OpenPopup("##HitmanCoopKick");

        if (ImGui::BeginPopup("##HitmanCoopKick")) {
            ImGui::Text("Send %s out of your session?", p_Status.peerName.c_str());

            if (Kit::Button("Yes, remove them", Kit::Style::Danger)) {
                PushCommand({ Command::Kind::Kick });
                ImGui::CloseCurrentPopup();
            }

            ImGui::SameLine();

            if (Kit::Button("Cancel", Kit::Style::Secondary))
                ImGui::CloseCurrentPopup();

            ImGui::EndPopup();
        }

        ImGui::SameLine();
    }

    if (Kit::Button(ICON_MD_LOGOUT " Leave session", Kit::Style::Secondary))
        PushCommand({ Command::Kind::Leave });
}

void HitmanCoop::DrawChatTab(const coop::SessionStatus& p_Status) {
    const auto s_Lines = m_World.CopyChat();
    m_ChatSeen = m_World.PartnerChatCount(); // read now
    const double s_Now = Now();
    const float s_InputHeight = ImGui::GetFrameHeightWithSpacing() * 4.2f;
    const bool s_Connected = p_Status.state == coop::SessionState::Connected;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1.f, 1.f, 1.f, 0.03f));

    if (ImGui::BeginChild("##HitmanCoopChatLog", ImVec2(0.f, -s_InputHeight), ImGuiChildFlags_AlwaysUseWindowPadding)) {
        if (s_Lines.empty())
            Kit::Caption("Say hello. Your partner sees your messages on their screen, and quick messages work with keys too (Controls).");

        for (const auto& s_Line : s_Lines) {
            Kit::PushFont(Kit::Weight::Regular, 0.78f);
            ImGui::TextDisabled("%s", Clock(s_Now - s_Line.time).c_str());
            Kit::PopFont();
            ImGui::SameLine();
            Kit::PushFont(Kit::Weight::Bold, 0.9f);
            ImGui::TextColored(s_Line.ours ? c_Chat : Kit::c_Partner, "%s", Kit::Upper(s_Line.ours ? "You" : p_Status.peerName).c_str());
            Kit::PopFont();
            ImGui::SameLine();

            if (s_Line.quick)
                ImGui::TextColored(Kit::c_Gold, "%s", s_Line.text.c_str());
            else
                ImGui::TextWrapped("%s", s_Line.text.c_str());
        }

        // A new line (by when it was written: the log keeps its last lines only, so its length
        // stops changing once full and new messages didn't scroll into view).
        const double s_Last = s_Lines.empty() ? 0.0 : s_Lines.back().time;

        if (s_Last != m_ChatLastShown)
            ImGui::SetScrollHereY(1.f);

        m_ChatLastShown = s_Last;
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    Kit::Gap(4.f);

    ImGui::BeginDisabled(!s_Connected);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - Kit::S(150.f));

    if (ImGui::InputTextWithHint("##HitmanCoopChat", s_Connected ? "Type a message, Enter to send" : "Chat opens when your partner is connected", m_ChatBuffer,
            sizeof(m_ChatBuffer), ImGuiInputTextFlags_EnterReturnsTrue) && m_ChatBuffer[0]) {
        PushCommand({ Command::Kind::Chat, m_ChatBuffer });
        m_ChatBuffer[0] = '\0';
        ImGui::SetKeyboardFocusHere(-1);
    }

    ImGui::SameLine();

    if (Kit::Button(ICON_MD_SEND " Send", Kit::Style::Primary, Kit::S(96.f), ImGui::GetFrameHeight(), s_Connected && m_ChatBuffer[0]) && m_ChatBuffer[0]) {
        PushCommand({ Command::Kind::Chat, m_ChatBuffer });
        m_ChatBuffer[0] = '\0';
    }

    ImGui::EndDisabled();
    ImGui::SameLine();

    if (Kit::Button(ICON_MD_DELETE_SWEEP "##clearchat", Kit::Style::Ghost, Kit::S(40.f), ImGui::GetFrameHeight()))
        m_World.ClearChat();

    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Clear the chat log");

    // Quick messages, as chips wrapped to the page (yours, as written under Settings).
    Kit::Gap(2.f);
    ImGui::BeginDisabled(!s_Connected);
    const float s_Right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;

    for (int i = 0; i < 8; ++i) {
        const std::string s_Text = m_QuickBuffers[i][0] ? m_QuickBuffers[i] : c_DefaultQuickMessages[i];
        ImGui::PushID(i);

        if (ImGui::SmallButton(s_Text.c_str()))
            PushCommand({ Command::Kind::QuickChat, s_Text });

        ImGui::PopID();

        if (i + 1 < 8) {
            const std::string s_Next = m_QuickBuffers[i + 1][0] ? m_QuickBuffers[i + 1] : c_DefaultQuickMessages[i + 1];

            if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(s_Next.c_str()).x + 16.f < s_Right)
                ImGui::SameLine();
        }
    }

    ImGui::EndDisabled();
}

void HitmanCoop::DrawMissionTab(const coop::SessionStatus& p_Status) {
    coop::MsgPlayerState s_Ours;
    Record s_Record;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Ours = m_OverlayOurs;
        s_Record = m_Record;
    }

    const bool s_Theirs = p_Status.peerStateKnown;
    const Palette s_Palette = Colours(m_ColourBlind);
    SectionTitle(ICON_MD_ASSIGNMENT " This mission");

    if (ImGui::BeginTable("##HitmanCoopStats", 3, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("");
        ImGui::TableSetupColumn("You");
        ImGui::TableSetupColumn(s_Theirs ? p_Status.peerName.c_str() : "Partner");
        ImGui::TableHeadersRow();

        const auto Row = [&](const char* p_Name, uint16_t coop::PlayerStats::*p_Field) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(p_Name);
            ImGui::TableNextColumn();
            ImGui::Text("%u", s_Ours.stats.*p_Field);
            ImGui::TableNextColumn();

            if (s_Theirs)
                ImGui::Text("%u", p_Status.peerState.stats.*p_Field);
            else
                ImGui::TextDisabled("-");
        };

        Row("Targets", &coop::PlayerStats::targets);
        Row("Other kills", &coop::PlayerStats::nonTargetKills);
        Row("Knocked out", &coop::PlayerStats::knockouts);
        Row("Spotted", &coop::PlayerStats::spotted);
        Row("Bodies found", &coop::PlayerStats::bodiesFound);
        Row("Caught on camera", &coop::PlayerStats::recorded);
        Row("Challenges", &coop::PlayerStats::challenges);
        ImGui::EndTable();
    }

    const std::string s_Broken = coop::GameEvents::SilentAssassinBroken(s_Ours, s_Theirs ? p_Status.peerState : coop::MsgPlayerState {});

    if (s_Broken.empty())
        ImGui::TextColored(s_Palette.good, ICON_MD_STAR " Team Silent Assassin: on track");
    else
        ImGui::TextColored(c_Gold, ICON_MD_STAR_BORDER " Team Silent Assassin lost: %s", s_Broken.c_str());

    ImGui::TextDisabled("Worked out from both games' events the way the game scores it; the game's own score is final.");

    SectionTitle(ICON_MD_EMOJI_EVENTS " Your co-op record");
    ImGui::Text("%d missions together (%d as a Silent Assassin team), %s played together", s_Record.missions, s_Record.silentAssassins,
        Clock(s_Record.seconds).c_str());
    ImGui::Text("Your part: %d kills (%d targets), %d knock-outs", s_Record.kills, s_Record.targets, s_Record.knockouts);

    SectionTitle(ICON_MD_NOTIFICATIONS " Notifications");
    DrawHistory();
}

void HitmanCoop::DrawHistory() {
    const auto s_History = m_World.CopyHistory();
    const double s_Now = Now();
    const Palette s_Palette = Colours(m_ColourBlind);

    if (ImGui::BeginChild("##HitmanCoopHistory", ImVec2(0.f, 0.f), ImGuiChildFlags_Borders)) {
        if (s_History.empty())
            ImGui::TextDisabled("Nothing yet.");

        for (auto s_It = s_History.rbegin(); s_It != s_History.rend(); ++s_It) {
            ImGui::TextDisabled("%s ago", Clock(s_Now - s_It->time).c_str());
            ImGui::SameLine();
            const ImVec4 s_Colour = s_It->kind == SdkWorld::ToastKind::Warning ? s_Palette.bad : s_It->kind == SdkWorld::ToastKind::Partner ? c_Gold :
                s_It->kind == SdkWorld::ToastKind::Chat ? c_Chat : c_White;
            ImGui::PushStyleColor(ImGuiCol_Text, s_Colour);
            ImGui::TextWrapped(s_It->count > 1 ? "%s  x%d" : "%s", s_It->text.c_str(), s_It->count);
            ImGui::PopStyleColor();
        }
    }

    ImGui::EndChild();
}

void HitmanCoop::DrawSettingsTab() {
    bool s_Changed = false;
    const float s_Field = 200.f * m_WindowScale;

    if (ImGui::CollapsingHeader(ICON_MD_GROUPS " Playing together", ImGuiTreeNodeFlags_DefaultOpen)) {
        s_Changed |= ImGui::Checkbox("Follow the host's mission when I start one at the same location", &m_FollowHost);
        s_Changed |= ImGui::Checkbox("Pause together (my partner's pause menu pauses my game)", &m_PauseTogether);
        ImGui::BeginDisabled(!m_PauseTogether);
        s_Changed |= ImGui::Checkbox("...but not when they only look at their map, notebook or phone", &m_MapNoPause);
        ImGui::SameLine();

        if (ImGui::SmallButton(ICON_MD_VISIBILITY " Preview the pause screen"))
            m_PausePreviewUntil = Now() + 6.0;
        ImGui::EndDisabled();
        s_Changed |= ImGui::Checkbox("Start together (hold my mission until my partner has loaded in, up to 90 s)", &m_WaitForPartner);
        s_Changed |= ImGui::Checkbox("Reconnect by myself when the connection drops", &m_AutoReconnect);
        s_Changed |= ImGui::Checkbox("Sounds for my partner's messages, marks and warnings", &m_Sounds);
    }

    if (ImGui::CollapsingHeader(ICON_MD_DASHBOARD " HUD and overlay")) {
        s_Changed |= ImGui::Checkbox("Show the co-op HUD", &m_ShowHud);
        static constexpr const char* c_Corners[] = { "Top right", "Top left", "Bottom right", "Bottom left" };
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::Combo("HUD position", &m_HudCorner, c_Corners, 4);
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderFloat("HUD size", &m_HudScale, 0.75f, 1.75f, "%.2fx");
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderFloat("HUD background", &m_HudOpacity, 0.f, 1.f, "%.2f");
        s_Changed |= ImGui::Checkbox("Show my partner's name over their head", &m_ShowNameTag);
        s_Changed |= ImGui::Checkbox("Show my partner in Instinct (purple, like the game shows its targets)", &m_ShowSilhouette);
        s_Changed |= ImGui::Checkbox("Instinct is set to toggle in my game options (not hold)", &m_World.m_InstinctToggle);
        s_Changed |= ImGui::Checkbox("Show marks", &m_ShowMarks);
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderFloat("Name tag and mark size", &m_OverlayScale, 0.75f, 2.f, "%.2fx");
        s_Changed |= ImGui::Checkbox("Show the radar", &m_ShowRadar);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.f * m_WindowScale);
        static constexpr const char* c_Ranges[] = { "25 m", "50 m", "100 m" };
        s_Changed |= ImGui::Combo("##HitmanCoopRadarRange", &m_RadarRange, c_Ranges, 3);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.f * m_WindowScale);
        s_Changed |= ImGui::SliderFloat("##HitmanCoopRadarSize", &m_RadarSize, 0.6f, 2.f, "size %.1fx");
        s_Changed |= ImGui::Checkbox("Show the compass strip (top of the screen)", &m_ShowCompass);
        s_Changed |= ImGui::Checkbox("Target assist: show the mission's targets on the radar", &m_TargetAssist);
        HelpMarker("An easier game: red rings on the radar where the targets are. Off by default.");
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::ColorEdit3("My colour", m_Colour, ImGuiColorEditFlags_NoInputs);
        HelpMarker("Your partner sees your name tag, marks and radar dot in this colour.");
        s_Changed |= ImGui::Checkbox("Colour-blind friendly colours (blue and orange)", &m_ColourBlind);
        s_Changed |= ImGui::Checkbox("Distances in feet", &m_Feet);
    }

    if (ImGui::CollapsingHeader(ICON_MD_PLACE " Marks")) {
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderInt("Marks I can have at once", &m_MaxMarks, 1, 3);
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderInt("Marks last (seconds)", &m_MarkSeconds, 10, 120);
        ImGui::TextDisabled("Mark with the mark key (Hotkeys tab). Twice quickly: danger. Again later: take it back.");
    }

    if (ImGui::CollapsingHeader(ICON_MD_NOTIFICATIONS " Notifications")) {
        s_Changed |= ImGui::Checkbox("Show notifications", &m_ShowToasts);
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderFloat("On screen for (seconds)", &m_ToastSeconds, 3.f, 20.f, "%.0f");
        s_Changed |= ImGui::Checkbox("My partner's kills and knock-outs", &m_ToastKillFeed);
        s_Changed |= ImGui::Checkbox("My partner's challenges", &m_ToastChallenges);
        s_Changed |= ImGui::Checkbox("My partner's alerts (spotted, hunted, ...)", &m_ToastAlerts);
        s_Changed |= ImGui::Checkbox("Chat messages", &m_ToastChat);
    }

    if (ImGui::CollapsingHeader(ICON_MD_CHAT " Quick messages")) {
        for (int i = 0; i < 8; ++i) {
            ImGui::PushID(i);
            ImGui::SetNextItemWidth(-FLT_MIN);
            s_Changed |= ImGui::InputTextWithHint("##HitmanCoopQuick", c_DefaultQuickMessages[i], m_QuickBuffers[i], sizeof(m_QuickBuffers[i]));
            ImGui::PopID();
        }

        if (ImGui::Button("Back to the standard messages")) {
            for (int i = 0; i < 8; ++i)
                strncpy_s(m_QuickBuffers[i], c_DefaultQuickMessages[i], _TRUNCATE);

            s_Changed = true;
        }
    }

    if (ImGui::CollapsingHeader(ICON_MD_LAN " Connection")) {
        ImGui::SetNextItemWidth(s_Field * 1.5f);
        s_Changed |= ImGui::InputText("Co-op server", m_RelayBuffer, sizeof(m_RelayBuffer), m_Streamer ? ImGuiInputTextFlags_Password : 0);
        HelpMarker("The relay server that hands out join codes (host[:port]). Empty: direct IP connections only.");
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::InputInt("Direct UDP port", &m_Port);
        m_Port = std::clamp(m_Port, 1024, 65535);
        static constexpr const char* c_Quality[] = { "Low (slow connections)", "Normal", "High (fast connections, LAN)" };
        ImGui::SetNextItemWidth(s_Field * 1.5f);
        s_Changed |= ImGui::Combo("NPC sync detail", &m_SyncQuality, c_Quality, 3);
        HelpMarker("How often NPCs, and how many NPCs' animations, go to your partner.");
        s_Changed |= ImGui::Checkbox("Streamer mode (hide join codes and IP addresses)", &m_Streamer);
        s_Changed |= ImGui::Checkbox("Copy my join code to the clipboard when it arrives", &m_AutoCopyCode);
    }

    if (ImGui::CollapsingHeader(ICON_MD_TUNE " This window and NPCs")) {
        ImGui::SetNextItemWidth(s_Field);
        s_Changed |= ImGui::SliderFloat("Window text size", &m_WindowScale, 0.8f, 1.6f, "%.2fx");
    }

    if (ImGui::CollapsingHeader(ICON_MD_DESCRIPTION " Log (for bug reports)")) {
        static constexpr const char* c_Levels[] = { "Errors only", "Warnings", "Normal", "Verbose (for bug hunting)", "Everything (very large)" };
        ImGui::SetNextItemWidth(s_Field * 1.5f);

        if (ImGui::Combo("Log detail", &m_LogLevel, c_Levels, 5)) {
            CoopLog::SetLevel(static_cast<coop::LogLevel>(m_LogLevel));
            CoopLog::Fmt(coop::LogLevel::Info, "log", "log level now %s", coop::LogLevelName(static_cast<coop::LogLevel>(m_LogLevel)));
            s_Changed = true;
        }

        HelpMarker("Normal: what happened, plus a health line every 10 s while you play together. Verbose adds why (who runs which "
            "NPC, every NPC handed over). Everything adds each NPC on its own: only for chasing one bug.");

        if (ImGui::Checkbox("Show IP addresses in the log", &m_LogAddresses)) {
            CoopLog::SetShowAddresses(m_LogAddresses);
            s_Changed = true;
        }

        HelpMarker("Off: addresses are written as 203.0.x.x, so the log is safe to post publicly.");
        ImGui::TextDisabled("mods\\HitmanCoop.log (the previous session's: HitmanCoop-previous.log)");
    }

    if (s_Changed) {
        ApplySettings();
        SaveSettings();
    }
}

void HitmanCoop::DrawHotkeysTab() {
    bool s_Changed = ImGui::Checkbox("Hotkeys on", &m_Hotkeys);
    ImGui::SameLine();
    ImGui::TextDisabled("(number pad keys need Num Lock on)");

    // Waiting for a key for one of them.
    if (m_Capturing >= 0) {
        Hotkeys::Bind s_Bind;
        bool s_Cancelled = false;

        if (Hotkeys::Capture(s_Bind, s_Cancelled)) {
            if (!s_Cancelled)
                Hotkeys::Set(static_cast<Hotkeys::Action>(m_Capturing), s_Bind);

            m_Capturing = -1;
            s_Changed = true;
        }
    }

    // The same key for two actions: both are shown in red.
    std::array<bool, Hotkeys::c_Count> s_Clash {};

    for (int i = 0; i < Hotkeys::c_Count; ++i)
        for (int j = i + 1; j < Hotkeys::c_Count; ++j)
            if (const auto s_A = Hotkeys::Get(static_cast<Hotkeys::Action>(i)); s_A.vk != 0 && s_A == Hotkeys::Get(static_cast<Hotkeys::Action>(j)))
                s_Clash[i] = s_Clash[j] = true;

    if (ImGui::BeginTable("##HitmanCoopKeys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY,
            ImVec2(0.f, -ImGui::GetFrameHeightWithSpacing() * 2.f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        // Columns as wide as their words, at any text size; the action's name takes the rest.
        const ImGuiStyle& s_Style = ImGui::GetStyle();
        const float s_KeyWidth = ImGui::CalcTextSize("Press a key... (Esc: cancel)").x + s_Style.CellPadding.x * 2.f;
        const float s_ButtonsWidth = ImGui::CalcTextSize("ChangeClearDefault").x + s_Style.FramePadding.x * 6.f + s_Style.ItemSpacing.x * 2.f +
            s_Style.CellPadding.x * 2.f + 4.f;
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, s_KeyWidth);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, s_ButtonsWidth);
        ImGui::TableHeadersRow();
        const char* s_Group = "";

        for (int i = 0; i < Hotkeys::c_Count; ++i) {
            const auto s_Action = static_cast<Hotkeys::Action>(i);
            const auto& s_Info = Hotkeys::Describe(s_Action);

            if (std::strcmp(s_Group, s_Info.group) != 0) {
                s_Group = s_Info.group;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(c_Gold, "%s", s_Group);
            }

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();

            // A quick message's row shows its words.
            if (s_Action >= Hotkeys::Action::Quick1 && s_Action <= Hotkeys::Action::Quick8) {
                const int s_Index = i - static_cast<int>(Hotkeys::Action::Quick1);
                ImGui::Text("\"%s\"", m_QuickBuffers[s_Index][0] ? m_QuickBuffers[s_Index] : c_DefaultQuickMessages[s_Index]);
            }
            else
                ImGui::TextUnformatted(s_Info.name);

            ImGui::TableNextColumn();
            const std::string s_Name = Hotkeys::Name(Hotkeys::Get(s_Action));

            if (m_Capturing == i)
                ImGui::TextColored(c_Gold, "Press a key... (Esc: cancel)");
            else if (s_Name.empty())
                ImGui::TextDisabled("none");
            else if (s_Clash[i])
                ImGui::TextColored(c_Red, "%s (twice!)", s_Name.c_str());
            else
                ImGui::TextUnformatted(s_Name.c_str());

            ImGui::TableNextColumn();
            ImGui::PushID(i);

            if (ImGui::SmallButton(m_Capturing == i ? "Waiting" : "Change")) {
                m_Capturing = i;
                Hotkeys::BeginCapture();
            }

            ImGui::SameLine();

            if (ImGui::SmallButton("Clear")) {
                Hotkeys::Set(s_Action, {});
                s_Changed = true;
            }

            ImGui::SameLine();

            if (ImGui::SmallButton("Default")) {
                Hotkeys::Bind s_Bind;
                Hotkeys::Parse(s_Info.fallback, s_Bind);
                Hotkeys::Set(s_Action, s_Bind);
                s_Changed = true;
            }

            ImGui::PopID();
        }

        ImGui::EndTable();
    }

    if (ImGui::Button(ICON_MD_RESTART_ALT " Reset all to defaults")) {
        Hotkeys::ResetAll();
        m_Capturing = -1;
        s_Changed = true;
    }

    ImGui::SameLine();
    ImGui::TextDisabled("Hold Ctrl, Shift or Alt while pressing to bind a combination.");

    if (s_Changed) {
        ApplySettings();
        SaveSettings();
    }
}

void HitmanCoop::DrawAboutTab(const coop::SessionStatus& p_Status) {
    ImGui::PushFont(SDK()->GetImGuiBlackFont(), ImGui::GetStyle().FontSizeBase * m_WindowScale * 1.3f);
    ImGui::TextColored(c_Red, "HITMAN CO-OP %s", c_ModVersion);
    ImGui::PopFont();
    ImGui::TextColored(c_Gold, ICON_MD_STAR " Created by %s", c_Author);
    ImGui::TextDisabled("Protocol %u, game %s, build for game %s.x", coop::kProtocolVersion, m_GameVersion.c_str(), c_GameTarget);
    ImGui::Spacing();
    ImGui::TextWrapped("A fan-made two-player co-op mod for HITMAN World of Assassination. It isn't made, endorsed or supported by "
                       "IO Interactive. Use it at your own risk.");

    SectionTitle(ICON_MD_HELP " How to play");
    ImGui::TextWrapped("1. Both players start a mission at the same location (one you both own).");
    ImGui::TextWrapped("2. One player presses ~, opens CO-OP and clicks HOST. They get a join code.");
    ImGui::TextWrapped("3. The other types the code under \"Join a friend\" and clicks JOIN. They're taken into the host's mission.");
    ImGui::TextWrapped("4. Mark with the middle mouse button, chat in the Chat tab, use the number pad for quick messages. See Hotkeys.");

    SectionTitle(ICON_MD_SYSTEM_UPDATE " Updates");

    if (ImGui::Checkbox("Update automatically", &m_AutoUpdate))
        SaveSettings();

    HelpMarker("When the game starts, HITMAN Co-op checks its GitHub page for a new version and downloads it by itself. "
        "It starts the next time you start the game. Nothing else is sent anywhere.");
    {
        const Updater::Status s_Update = m_Updater.Get();
        const char* s_Text = s_Update.state == Updater::State::Checking ? "Checking for a new version..." :
            s_Update.state == Updater::State::UpToDate ? "You have the latest version." :
            s_Update.state == Updater::State::Staged ? "A new version is downloaded: it starts the next time you start the game." :
            s_Update.state == Updater::State::Failed ? "Couldn't check for a new version this time." :
            m_AutoUpdate ? "Checks when the game starts." : "Off: get new versions from the GitHub page.";
        ImGui::TextDisabled("%s%s%s", s_Text, s_Update.state == Updater::State::Staged ? " Version " : "",
            s_Update.state == Updater::State::Staged ? s_Update.version.c_str() : "");
    }

    {
        std::string s_Notes;

        {
            std::lock_guard s_Lock(m_StatusMutex);
            s_Notes = m_WhatsNew;
        }

        if (!s_Notes.empty()) {
            ImGui::Text("What's new in %s:", c_ModVersion);
            ImGui::TextWrapped("%s", s_Notes.c_str());
        }
    }

    SectionTitle(ICON_MD_BUILD " Support");

    if (ImGui::Button(ICON_MD_BUG_REPORT " Copy diagnostics"))
        ImGui::SetClipboardText(Diagnostics(p_Status).c_str());

    HelpMarker("Versions, connection details and recent notifications, to paste into a bug report. No IP addresses.");
    ImGui::SameLine();

    if (ImGui::Button(ICON_MD_ARCHIVE " Save bug report"))
        SaveBugReport(Diagnostics(p_Status));

    HelpMarker("Puts the logs of this and the last session, any crash report, your settings and the diagnostics into one zip "
        "(Retail\\mods\\HitmanCoop-reports) and shows it. Send that zip with your bug report, from both players' PCs.");

    if (const std::string s_Report = BugReportResult(); !s_Report.empty())
        ImGui::TextWrapped("%s", s_Report.c_str());
    ImGui::TextDisabled("Game patches: %s", CrashGuards::Report().c_str());
}

// Everything a bug report needs, for the clipboard (no addresses: it may be posted publicly).
std::string HitmanCoop::Diagnostics(const coop::SessionStatus& p_Status) {
    std::ostringstream s_Out;
    s_Out << "HITMAN Co-op " << c_ModVersion << " (protocol " << coop::kProtocolVersion << "), game " << m_GameVersion << ", build for game " << c_GameTarget << ".x\n";
    s_Out << "Game patches: " << CrashGuards::Report() << "\n";
    s_Out << "Pause control: " << (GamePause::Available() ? "found" : "not found") << "\n";
    s_Out << "Online: " << OnlineWatch::Describe() << "\n";
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Out << "Tailscale: " << (m_TailscaleAddress.empty() ? "not connected" : "connected") << "\n";
    }
    s_Out << "Session: " << coop::SessionStateName(p_Status.state) << (p_Status.role == coop::SessionRole::Host ? " (host)" :
        p_Status.role == coop::SessionRole::Client ? " (client)" : "") << ", synced " << (p_Status.synced ? "yes" : "no") << "\n";
    s_Out << "Partner: mod " << p_Status.peerModVersion << ", game " << p_Status.peerGameVersion << "\n";

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Out << "Partner's 47: " << (m_StandInText.empty() ? "-" : m_StandInText) << "\n";
        s_Out << "Items: " << (m_ItemText.empty() ? "-" : m_ItemText) << "\n";
    }

    char s_Line[256];
    std::snprintf(s_Line, sizeof(s_Line), "Link: ping %.0f ms, jitter %.0f ms, loss %.1f%%, sending %.0f kbit/s, playback delay %.0f ms, resends %llu%s\n",
        p_Status.stats.rttMs, p_Status.stats.jitterMs, p_Status.stats.lossPercent, p_Status.sendKbps, p_Status.playbackDelayMs,
        static_cast<unsigned long long>(p_Status.stats.resends), p_Status.congested ? ", congested" : "");
    s_Out << s_Line;
    std::snprintf(s_Line, sizeof(s_Line), "NPCs: %zu tracked, %zu puppets, %zu run by the client; mod cost %.2f ms a frame%s\n", p_Status.npcsTracked,
        p_Status.npcsPuppeted, p_Status.npcsOwnedByClient, static_cast<double>(m_ModCostMs.load()), m_SlowMode ? " (slow frames: less NPC work)" : "");
    s_Out << s_Line;

    if (p_Status.npcCheck.at > 0.0) {
        const auto& c = p_Status.npcCheck;
        std::snprintf(s_Line, sizeof(s_Line), "Sync check: %zu NPCs in both games, %zu same place, %zu 1-5 m, %zu over 5 m, %zu only theirs, %zu only ours, %zu alive/down differ\n",
            c.compared, c.same, c.fewMetres, c.outOfPlace, c.onlyTheirs, c.onlyOurs, c.lifeDiffers);
        s_Out << s_Line;

        if (!c.worst.empty())
            s_Out << "  worst: " << c.worst << "\n";
    }

    {
        // The newer machinery, each in a line: what it found in this mission and what it did.
        const PoseHook::PinStats s_Pins = PoseHook::TakePinStats();
        char s_Line[320];
        std::snprintf(s_Line, sizeof(s_Line), "Pose pins: %s, %u NPCs pinned, world matrix %s, %u poses put right since the last look (up to %.0f deg), %u unusable\n",
            PoseHook::PinsOn() ? "on" : "off", s_Pins.pinned, s_Pins.layout == 1 ? "4x4" : s_Pins.layout == 2 ? "4x3" : "not seen yet", s_Pins.corrected,
            s_Pins.maxAngle, s_Pins.unusable);
        s_Out << s_Line;
        s_Out << "Script sync: " << WorldScript::Describe() << "\n";
        s_Out << "NPC ids: " << m_World.DescribeNpcIds() << "\n";
        s_Out << "Game files: " << GameTweaks::State() << "\n";
        std::snprintf(s_Line, sizeof(s_Line), "Flight recorder: %zu entries over %.0f s; crash reports name %zu of the mod's functions, %d faults caught, restart guard 4 stepped in %u times\n",
            BlackBox::Count(), BlackBox::Span(), CrashTrace::SymbolCount(), CrashTrace::CaughtFaults(), CrashGuards::EmptySlots());
        s_Out << s_Line;
    }

    s_Out << "Log level: " << coop::LogLevelName(CoopLog::Level()) << "\n";
    s_Out << "Recent notifications:\n";

    const auto s_History = m_World.CopyHistory();

    for (size_t i = s_History.size() > 20 ? s_History.size() - 20 : 0; i < s_History.size(); ++i)
        s_Out << "  " << s_History[i].text << "\n";

    return s_Out.str();
}

void HitmanCoop::DrawWindow(const coop::SessionStatus& p_Status, bool p_InMission, const std::optional<coop::RelayState>& p_Relay) {
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    Kit::SetScale(m_WindowScale);
    const float s_Scale = m_WindowScale;

    // A good size the first time, never bigger than the screen, and always on it.
    ImGui::SetNextWindowSize(ImVec2(std::min(1000.f * s_Scale, s_View->Size.x - 40.f), std::min(680.f * s_Scale, s_View->Size.y - 80.f)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.5f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(720.f, s_View->Size.x - 20.f), std::min(460.f, s_View->Size.y - 20.f)),
        ImVec2(s_View->Size.x - 20.f, s_View->Size.y - 20.f));
    Kit::PushTheme();
    Kit::PushFont(Kit::Weight::Regular, 1.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    const bool s_Open = ImGui::Begin("HITMAN Co-op###HitmanCoopWindow", &m_ShowWindow, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    if (s_Open) {
        // Back on screen if it was moved (or saved) off it.
        const ImVec2 s_Pos = ImGui::GetWindowPos();
        const ImVec2 s_Size = ImGui::GetWindowSize();
        const ImVec2 s_Clamped(std::clamp(s_Pos.x, s_View->Pos.x, std::max(s_View->Pos.x, s_View->Pos.x + s_View->Size.x - s_Size.x)),
            std::clamp(s_Pos.y, s_View->Pos.y, std::max(s_View->Pos.y, s_View->Pos.y + s_View->Size.y - s_Size.y)));

        if (s_Clamped.x != s_Pos.x || s_Clamped.y != s_Pos.y)
            ImGui::SetWindowPos(s_Clamped);

        ImDrawList* s_List = ImGui::GetWindowDrawList();
        const float s_TopH = Kit::S(66.f);
        const float s_NavW = Kit::S(214.f);

        // ---- The top bar: the mark, the name, where things stand, close.
        s_List->AddRectFilled(s_Pos, ImVec2(s_Pos.x + s_Size.x, s_Pos.y + s_TopH), Kit::Col(ImVec4(0.f, 0.f, 0.f, 0.55f)));
        s_List->AddRectFilled(s_Pos, ImVec2(s_Pos.x + Kit::S(6.f), s_Pos.y + s_TopH), Kit::Col(Kit::c_Red));
        s_List->AddLine(ImVec2(s_Pos.x, s_Pos.y + s_TopH), ImVec2(s_Pos.x + s_Size.x, s_Pos.y + s_TopH), Kit::Col(ImVec4(1.f, 1.f, 1.f, 0.08f)));
        {
            const float s_Base = ImGui::GetStyle().FontSizeBase * Kit::Scale();
            // The mark, and under it (placed by the mark's real height, so they never touch) who made it.
            const float s_MarkSize = s_Base * 1.45f;
            const float s_MarkY = s_Pos.y + (s_TopH - s_MarkSize - s_Base * 0.62f - Kit::S(5.f)) * 0.5f;
            Kit::SpacedText(s_List, Kit::Font(Kit::Weight::Black), s_MarkSize, ImVec2(s_Pos.x + Kit::S(24.f), s_MarkY), Kit::Col(Kit::c_Paper),
                "CO-OP", Kit::S(5.f));
            const std::string s_Under = "HITMAN CO-OP " + std::string(c_ModVersion) + "   BY " + Kit::Upper(c_Author);
            Kit::SpacedText(s_List, Kit::Font(Kit::Weight::Medium), s_Base * 0.62f, ImVec2(s_Pos.x + Kit::S(25.f), s_MarkY + s_MarkSize + Kit::S(5.f)),
                Kit::Col(Kit::c_Muted), s_Under, Kit::S(1.6f));

            ImVec4 s_Colour;
            std::string s_Text;
            StatusLine(p_Status, p_InMission, s_Colour, s_Text);

            if (p_Status.state == coop::SessionState::Connected) {
                char s_Ping[32];
                std::snprintf(s_Ping, sizeof(s_Ping), "   %.0f ms", p_Status.stats.pingMs);
                s_Text += s_Ping;
            }

            ImFont* s_Font = Kit::Font(Kit::Weight::Medium);
            const float s_Fs = s_Base * 0.8f;
            const float s_TextW = std::min(s_Font->CalcTextSizeA(s_Fs, FLT_MAX, 0.f, s_Text.c_str()).x, s_Size.x * 0.42f);
            const float s_Right = s_Pos.x + s_Size.x - Kit::S(80.f);
            const float s_Y = s_Pos.y + (s_TopH - s_Fs) * 0.5f;
            s_List->AddCircleFilled(ImVec2(s_Right - s_TextW - Kit::S(14.f), s_Y + s_Fs * 0.5f), Kit::S(4.5f), Kit::Col(s_Colour));
            const ImVec4 s_Clip(s_Right - s_TextW, s_Y, s_Right, s_Y + s_Fs * 1.4f);
            s_List->AddText(s_Font, s_Fs, ImVec2(s_Right - s_TextW, s_Y), Kit::Col(Kit::c_Paper), s_Text.c_str(), nullptr, 0.f, &s_Clip);

            ImGui::SetCursorScreenPos(ImVec2(s_Pos.x + s_Size.x - Kit::S(52.f), s_Pos.y + Kit::S(15.f)));

            if (Kit::Button(ICON_MD_CLOSE "##HitmanCoopClose", Kit::Style::Ghost, Kit::S(40.f), Kit::S(36.f)))
                m_ShowWindow = false;
        }

        // ---- The side menu.
        ImGui::SetCursorScreenPos(ImVec2(s_Pos.x, s_Pos.y + s_TopH + 1.f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.32f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Kit::S(10.f), Kit::S(14.f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, Kit::S(3.f)));
        ImGui::BeginChild("##HitmanCoopNav", ImVec2(s_NavW, 0.f), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        {
            const size_t s_Unread = m_World.PartnerChatCount() - std::min(m_ChatSeen, m_World.PartnerChatCount());
            struct Entry {
                const char* icon;
                const char* label;
                int badge;
            };
            const Entry s_Entries[] = {
                { ICON_MD_SPORTS_ESPORTS, "Play", 0 },
                { ICON_MD_CHAT, "Chat", static_cast<int>(s_Unread) },
                { ICON_MD_ASSIGNMENT, "Mission", 0 },
                { ICON_MD_TUNE, "Settings", 0 },
                { ICON_MD_KEYBOARD, "Controls", 0 },
                { ICON_MD_INFO, "About", 0 },
            };

            for (int i = 0; i < static_cast<int>(std::size(s_Entries)); ++i)
                if (Kit::NavItem(s_Entries[i].icon, s_Entries[i].label, m_Page == i, s_Entries[i].badge) && m_Page != i) {
                    m_Page = i;
                    SaveSettings(); // the window reopens on this page
                }

            // At the bottom: who you are, and where things stand.
            const float s_FooterH = Kit::S(58.f);
            const float s_Avail = ImGui::GetContentRegionAvail().y;

            if (s_Avail > s_FooterH) {
                ImGui::Dummy(ImVec2(0.f, s_Avail - s_FooterH));
                Kit::Rule();
                Kit::PushFont(Kit::Weight::Bold, 0.78f);
                ImGui::TextDisabled("%s", Kit::Upper(m_NameBuffer[0] ? m_NameBuffer : "Agent").c_str());
                Kit::PopFont();
                Kit::PushFont(Kit::Weight::Regular, 0.78f);
                ImGui::TextDisabled("%s", SteamLink::Available() ? (ICON_MD_CHECK " Steam: " + SteamLink::SelfName()).c_str() : "Steam: off");
                Kit::PopFont();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        // ---- The page.
        ImGui::SameLine(0.f, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Kit::S(26.f), Kit::S(20.f)));
        ImGui::BeginChild("##HitmanCoopPage", ImVec2(0.f, 0.f), ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();

        static constexpr const char* c_Titles[] = { "Play together", "Chat", "Mission", "Settings", "Controls", "About" };
        const char* s_Subtitle = nullptr;
        std::string s_SubtitleText;

        if (m_Page == 0) {
            s_SubtitleText = p_Status.state == coop::SessionState::Connected ? "You're in a session. Teamwork and connection below." :
                p_Status.role == coop::SessionRole::Host ? "Your session is open." : "Host a session, or join a friend's.";
            s_Subtitle = s_SubtitleText.c_str();
        }

        Kit::Title(c_Titles[std::clamp(m_Page, 0, 5)], s_Subtitle);
        DrawHeader(p_Status, p_InMission);

        switch (m_Page) {
            case 1: DrawChatTab(p_Status); break;
            case 2: DrawMissionTab(p_Status); break;
            case 3: DrawSettingsTab(); break;
            case 4: DrawHotkeysTab(); break;
            case 5: DrawAboutTab(p_Status); break;
            default: DrawPlayTab(p_Status, p_InMission, p_Relay); break;
        }

        ImGui::EndChild();
    }

    ImGui::End();
    Kit::PopFont();
    Kit::PopTheme();
}

void HitmanCoop::OnDrawUI(bool p_HasFocus) {
    if (!m_UiTraced) {
        m_UiTraced = true;
        m_Test.Trace("first UI frame");
    }

    m_ViewWidth = ImGui::GetMainViewport()->Size.x;
    m_ViewHeight = ImGui::GetMainViewport()->Size.y;
    m_WantText = ImGui::GetIO().WantTextInput;
    m_OverlayOpen = p_HasFocus;

    // The game thread's asks: display toggles from hotkeys, and a save of the co-op record.
    if (m_ToggleHudAsked.exchange(false)) {
        m_ShowHud = !m_ShowHud;
        SaveSettings();
    }

    if (m_ToggleRadarAsked.exchange(false)) {
        m_ShowRadar = !m_ShowRadar;
        SaveSettings();
    }

    if (m_SaveRequested.exchange(false))
        SaveSettings();

    // The window's own key: opens it with the mouse free (the mod loader's UI focus), closes it and
    // hands the game its input back. Closing it any other way gives the focus back too.
    if (m_OpenWindowAsked.exchange(false)) {
        const bool s_Showing = m_ShowWindow && p_HasFocus;
        m_ShowWindow = !s_Showing;

        if (m_ShowWindow && !p_HasFocus) {
            SDK()->RequestUIFocus();
            m_WindowTookFocus = true;
        }
    }

    if (m_WindowTookFocus && !m_ShowWindow) {
        SDK()->ReleaseUIFocus();
        m_WindowTookFocus = false;
    }

    // A key being bound stops waiting once the window is closed.
    if (!p_HasFocus || !m_ShowWindow)
        m_Capturing = -1;

    coop::SessionStatus s_Status;
    bool s_InMission;
    std::optional<coop::RelayState> s_Relay;
    SdkWorld::Overlay s_Overlay;
    bool s_Reconnecting;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Status = m_Status;
        s_InMission = m_InMission;
        s_Relay = m_RelayStatus;
        s_Overlay = m_Overlay;
        s_Reconnecting = m_OverlayReconnecting;
    }

    DrawOverlay(s_Overlay, s_Status);
    DrawCompass(s_Overlay, s_Status);
    DrawHud(s_Status, s_InMission, s_Overlay, s_Reconnecting);
    DrawRadar(s_Overlay, s_Status, m_HudBottom);
    DrawPauseScreen(s_Status);
    DrawCountdown();
    DrawSummary();
    DrawWhatsNew();
    DrawToasts();

    // The ping, twice a second, for the graph in Connection details.
    if (const double s_Now = Now(); s_Status.state == coop::SessionState::Connected && s_Now - m_PingSampleAt > 0.5) {
        m_PingSampleAt = s_Now;
        m_PingHistory.push_back(static_cast<float>(s_Status.stats.pingMs));

        if (m_PingHistory.size() > 120)
            m_PingHistory.pop_front();
    }

    if (p_HasFocus && m_ShowWindow)
        DrawWindow(s_Status, s_InMission, s_Relay);
}
