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
#include "UiShared.h"

using Kit::S;

namespace {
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

    // Text centred above a point, with a soft shadow. The size in design pixels.
    void TextShadowed(ImDrawList* p_List, ImVec2 p_At, ImU32 p_Colour, const std::string& p_Text, float p_Size = 18.f, Kit::Weight p_Weight = Kit::Weight::Medium,
        float p_Spacing = 0.f) {
        const ImVec2 s_Pos(p_At.x - Kit::TextWidth(p_Weight, p_Size, p_Text, p_Spacing) * 0.5f, p_At.y - Kit::S(p_Size));
        const int s_A = static_cast<int>((p_Colour >> IM_COL32_A_SHIFT) & 0xFF);
        const float s_Off = std::max(1.f, Kit::S(1.4f));
        Kit::Draw(p_List, p_Weight, p_Size, ImVec2(s_Pos.x + s_Off, s_Pos.y + s_Off), IM_COL32(0, 0, 0, s_A * 3 / 4), p_Text, p_Spacing);
        Kit::Draw(p_List, p_Weight, p_Size, s_Pos, p_Colour, p_Text, p_Spacing);
    }

    // A slim chevron on the screen's edge pointing the way to something off screen, breathing gently,
    // with a small label inside it. Kept off the top, where the game lists the objectives.
    void EdgeArrow(ImDrawList* p_List, ImVec2 p_Towards, ImU32 p_Colour, const std::string& p_Text) {
        const ImGuiViewport* s_View = ImGui::GetMainViewport();
        const ImVec2 s_Centre(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.5f);
        ImVec2 s_Dir(p_Towards.x - s_Centre.x, p_Towards.y - s_Centre.y);
        const float s_Len = std::sqrt(s_Dir.x * s_Dir.x + s_Dir.y * s_Dir.y);
        s_Dir = s_Len < 1.f ? ImVec2(0.f, 1.f) : ImVec2(s_Dir.x / s_Len, s_Dir.y / s_Len);
        const float s_HalfW = s_View->Size.x * 0.5f - Kit::S(56.f);
        const float s_HalfH = s_View->Size.y * 0.5f - Kit::S(s_Dir.y < 0.f ? 130.f : 56.f);
        const float s_T = std::min(s_HalfW / std::max(std::fabs(s_Dir.x), 1e-3f), s_HalfH / std::max(std::fabs(s_Dir.y), 1e-3f));
        const float s_Size = Kit::S(12.f) * (1.f + 0.12f * std::sin(static_cast<float>(ImGui::GetTime()) * 2.4f));
        const ImVec2 s_At(s_Centre.x + s_Dir.x * s_T, s_Centre.y + s_Dir.y * s_T);
        const ImVec2 s_Side(-s_Dir.y, s_Dir.x);
        const ImVec2 s_Points[] = {
            ImVec2(s_At.x - s_Dir.x * s_Size * 0.2f + s_Side.x * s_Size, s_At.y - s_Dir.y * s_Size * 0.2f + s_Side.y * s_Size),
            ImVec2(s_At.x + s_Dir.x * s_Size, s_At.y + s_Dir.y * s_Size),
            ImVec2(s_At.x - s_Dir.x * s_Size * 0.2f - s_Side.x * s_Size, s_At.y - s_Dir.y * s_Size * 0.2f - s_Side.y * s_Size),
        };
        const ImU32 s_Shadow = IM_COL32(0, 0, 0, ((p_Colour >> IM_COL32_A_SHIFT) & 0xFF) / 2);
        p_List->AddPolyline(s_Points, 3, s_Shadow, 0, Kit::S(5.f));
        p_List->AddPolyline(s_Points, 3, p_Colour, 0, Kit::S(2.8f));

        // The label inside, wholly on screen.
        const float s_W = Kit::TextWidth(Kit::Weight::Medium, 16.f, p_Text), s_Margin = Kit::S(24.f);
        const float s_X = std::clamp(s_At.x - s_Dir.x * (Kit::S(26.f) + s_W * 0.5f), s_View->Pos.x + s_Margin + s_W * 0.5f,
            std::max(s_View->Pos.x + s_Margin + s_W * 0.5f, s_View->Pos.x + s_View->Size.x - s_Margin - s_W * 0.5f));
        TextShadowed(p_List, ImVec2(s_X, s_At.y - s_Dir.y * Kit::S(32.f) + Kit::S(8.f)), p_Colour, p_Text, 16.f);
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
}

std::string HitmanCoop::Hide(const std::string& p_Secret) const {
    return m_Streamer && !p_Secret.empty() ? std::string("(hidden)") : p_Secret;
}

// ---- Over the game ------------------------------------------------------------------------------

void HitmanCoop::DrawOverlay(const SdkWorld::Overlay& p_Overlay, const coop::SessionStatus& p_Status) {
    if (!p_Overlay.inMission || p_Overlay.hidden || !p_Status.synced)
        return;

    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    Kit::Begin(m_OverlayScale);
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
                const int s_Alpha = p_Overlay.partnerDistance < 2.5f && !p_Overlay.pulse ? 110 : 240;
                const ImU32 s_Colour = PartnerColour(p_Status, s_Alpha);
                const float s_T = static_cast<float>(Now());

                // A chevron over their head that breathes, above it how far they are, and their name.
                const float s_W = S(8.f + 5.f * s_Pulse);
                const ImVec2 s_Tip(s_At.x, s_At.y - S(9.f) + S(2.f) * std::sin(s_T * 2.2f));
                const ImVec2 s_Points[] = { ImVec2(s_Tip.x - s_W, s_Tip.y - s_W * 0.8f), s_Tip, ImVec2(s_Tip.x + s_W, s_Tip.y - s_W * 0.8f) };
                s_List->AddPolyline(s_Points, 3, IM_COL32(0, 0, 0, s_Alpha / 2), 0, S(5.f));
                s_List->AddPolyline(s_Points, 3, s_Colour, 0, S(2.6f));

                std::string s_Info = Dist(p_Overlay.partnerDistance);

                if (p_Overlay.partnerHeight > 2.5f)
                    s_Info += "  " ICON_MD_ARROW_UPWARD " " + Dist(p_Overlay.partnerHeight);
                else if (p_Overlay.partnerHeight < -2.5f)
                    s_Info += "  " ICON_MD_ARROW_DOWNWARD " " + Dist(-p_Overlay.partnerHeight);

                if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Trespassing))
                    s_Info += "  Trespassing";

                if (p_Status.peerStateKnown && (p_Status.peerState.flags & coop::PlayerFlag_Away))
                    s_Info += "  Away";

                if (!p_Overlay.partnerDisguise.empty() && p_Overlay.partnerDisguise != "their suit" && p_Overlay.partnerDistance > 2.5f)
                    s_Info += "  " + p_Overlay.partnerDisguise;

                float s_Above = s_Tip.y - s_W * 0.8f - S(6.f);
                TextShadowed(s_List, ImVec2(s_At.x, s_Above), IM_COL32(235, 235, 235, s_Alpha * 9 / 10), s_Info, 15.f, Kit::Weight::Regular);
                s_Above -= S(18.f);
                TextShadowed(s_List, ImVec2(s_At.x, s_Above), s_Colour, Kit::Upper(p_Status.peerName), 18.f, Kit::Weight::Bold, 1.f);
                s_Above -= S(28.f);

                // Their signal, large, rising and fading.
                if (p_Overlay.signal >= 0 && p_Overlay.signal < Signal_Count) {
                    const int s_SignalAlpha = static_cast<int>(255.f * std::clamp(4.f - p_Overlay.signalAge, 0.f, 1.f));
                    const ImU32 s_SignalColour = p_Overlay.signal == Signal_Help ? WithAlpha(s_Palette.danger, s_SignalAlpha) :
                        PartnerColour(p_Status, s_SignalAlpha);
                    const float s_Y = s_Above - S(p_Overlay.signalAge * 7.f);
                    TextShadowed(s_List, ImVec2(s_At.x, s_Y), s_SignalColour, c_SignalWords[p_Overlay.signal], 26.f, Kit::Weight::Black);
                    Kit::DrawIcon(s_List, c_SignalIcons[p_Overlay.signal], 40.f, ImVec2(s_At.x, s_Y - S(54.f)), s_SignalColour);
                }

                if (p_Overlay.pulse)
                    s_List->AddCircle(s_At, S(22.f + 38.f * s_Pulse), PartnerColour(p_Status, static_cast<int>(200 * (1.f - s_Pulse))), 40, S(3.f));
            }
            else
                EdgeArrow(s_List, s_At, PartnerColour(p_Status, 240), s_Text);
        }
    }

    // The partner's Freelancer targets, in their colour: always when near, all of them in Instinct, as
    // the game shows ours. Taking one out counts for them.
    for (const auto& s_Person : p_Overlay.partnerPeople) {
        ImVec2 s_At;
        bool s_OnScreen = false;

        if ((!p_Overlay.instinct && s_Person.distance > 30.f) || !PlaceOnScreen(s_Person.head, p_Overlay.camera, s_At, s_OnScreen) || !s_OnScreen)
            continue;

        const ImU32 s_Colour = Kit::Col(Kit::c_Partner, s_Person.suspect ? 0.75f : 1.f);
        const ImVec2 s_Mid(s_At.x, s_At.y - S(12.f));

        if (s_Person.suspect)
            TextShadowed(s_List, ImVec2(s_Mid.x, s_Mid.y + S(11.f)), s_Colour, "?", 24.f, Kit::Weight::Black);
        else {
            s_List->AddCircle(s_Mid, S(9.f), IM_COL32(0, 0, 0, 150), 32, S(5.f));
            s_List->AddCircle(s_Mid, S(9.f), s_Colour, 32, S(2.5f));
            s_List->AddCircleFilled(s_Mid, S(3.f), s_Colour, 16);
        }

        TextShadowed(s_List, ImVec2(s_At.x, s_Mid.y - S(15.f)), s_Colour,
            p_Status.peerName + (s_Person.suspect ? "'s suspect  " : "'s target  ") + Dist(s_Person.distance), 15.f);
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
            EdgeArrow(s_List, s_At, s_Colour, s_Text);
            continue;
        }

        const float s_Beat = s_Mark.danger ? 5.f * std::fabs(std::sin(s_Mark.age * 6.f)) : 0.f;
        const float s_Size = S(10.f + s_Beat + (s_Mark.age < 1.f ? 10.f * (1.f - s_Mark.age) : 0.f)), s_Rim = s_Size + S(4.f);
        s_List->AddQuadFilled(ImVec2(s_At.x, s_At.y - s_Rim), ImVec2(s_At.x + s_Rim, s_At.y), ImVec2(s_At.x, s_At.y + s_Rim),
            ImVec2(s_At.x - s_Rim, s_At.y), IM_COL32(0, 0, 0, s_Alpha / 2));
        s_List->AddQuadFilled(ImVec2(s_At.x, s_At.y - s_Size), ImVec2(s_At.x + s_Size, s_At.y), ImVec2(s_At.x, s_At.y + s_Size),
            ImVec2(s_At.x - s_Size, s_At.y), s_Colour);

        if (s_Mark.target)
            s_List->AddCircle(s_At, s_Size + S(9.f), s_Colour, 32, S(2.5f));

        TextShadowed(s_List, ImVec2(s_At.x, s_At.y - s_Size - S(8.f)), s_Colour, s_Text, 17.f);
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

    Kit::Begin(m_HudScale);
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const float s_Radius = std::round(S(76.f) * m_RadarSize), s_Edge = S(32.f);
    const bool s_Left = m_HudCorner == 1 || m_HudCorner == 3;
    const bool s_Bottom = m_HudCorner >= 2;
    const ImVec2 s_Centre(std::round(s_Left ? s_View->Pos.x + s_Edge + s_Radius : s_View->Pos.x + s_View->Size.x - s_Edge - s_Radius),
        std::round(s_Bottom ? p_Top - S(16.f) - s_Radius : p_Top + S(16.f) + s_Radius));
    static constexpr float c_Ranges[] = { 25.f, 50.f, 100.f };
    const float s_Range = c_Ranges[std::clamp(m_RadarRange, 0, 2)];
    const Palette s_Palette = Colours(m_ColourBlind);
    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    // A quiet disc: dark glass, a hairline rim, a faint ring at half the range, and a red tick ahead.
    s_List->AddCircleFilled(s_Centre, s_Radius, Kit::Col(ImVec4(0.02f, 0.02f, 0.03f, std::clamp(m_HudOpacity + 0.1f, 0.f, 0.9f) * 0.75f)), 72);
    s_List->AddCircle(s_Centre, s_Radius, Kit::Col(Kit::White(0.28f)), 72, std::max(1.f, S(1.5f)));
    s_List->AddCircle(s_Centre, s_Radius * 0.5f, Kit::Col(Kit::White(0.10f)), 56, std::max(1.f, S(1.f)));
    s_List->AddRectFilled(ImVec2(s_Centre.x - S(1.5f), s_Centre.y - s_Radius - S(1.f)), ImVec2(s_Centre.x + S(1.5f), s_Centre.y - s_Radius + S(9.f)), Kit::Col(Kit::c_Red));
    // Our 47: a small arrowhead pointing the way we look.
    const float s_Me = S(6.f);
    s_List->AddTriangleFilled(ImVec2(s_Centre.x, s_Centre.y - s_Me * 1.3f), ImVec2(s_Centre.x - s_Me, s_Centre.y + s_Me),
        ImVec2(s_Centre.x + s_Me, s_Centre.y + s_Me), Kit::Col(Kit::c_Paper, 0.9f));
    {
        char s_RangeText[24];
        std::snprintf(s_RangeText, sizeof(s_RangeText), m_Feet ? "%.0f ft" : "%.0f m", m_Feet ? s_Range * 3.28084f : s_Range);
        Kit::DrawMid(s_List, Kit::Weight::Medium, 13.f, s_Centre.x - Kit::TextWidth(Kit::Weight::Medium, 13.f, s_RangeText) * 0.5f, s_Centre.y + s_Radius - S(14.f),
            Kit::Col(Kit::White(0.45f)), s_RangeText);
    }

    const auto Plot = [&](const coop::Vec3& p_At, ImU32 p_Colour, float p_Size, int p_Shape) {
        const coop::Vec3 s_D { p_At.x - p_Overlay.local.x, p_At.y - p_Overlay.local.y, 0.f };
        float s_X = coop::Dot(s_D, s_Right) / s_Range, s_Y = coop::Dot(s_D, s_Fwd) / s_Range;
        const float s_Len = std::sqrt(s_X * s_X + s_Y * s_Y);

        // Out of range: held on the rim, smaller.
        if (s_Len > 0.90f) {
            s_X *= 0.90f / s_Len;
            s_Y *= 0.90f / s_Len;
            p_Size *= 0.75f;
        }

        const ImVec2 s_P(s_Centre.x + s_X * s_Radius, s_Centre.y - s_Y * s_Radius);

        if (p_Shape == 1)
            s_List->AddQuadFilled(ImVec2(s_P.x, s_P.y - p_Size), ImVec2(s_P.x + p_Size, s_P.y), ImVec2(s_P.x, s_P.y + p_Size),
                ImVec2(s_P.x - p_Size, s_P.y), p_Colour);
        else if (p_Shape == 2)
            s_List->AddCircle(s_P, p_Size, p_Colour, 24, S(2.5f));
        else
            s_List->AddCircleFilled(s_P, p_Size, p_Colour, 24);

        return s_P;
    };

    for (const auto& s_Target : p_Overlay.targets)
        Plot(s_Target, Kit::Col(ImVec4(0.95f, 0.15f, 0.18f, 0.9f)), S(6.f), 2);

    for (const auto& s_Person : p_Overlay.partnerPeople)
        Plot(s_Person.feet, Kit::Col(Kit::c_Partner, s_Person.suspect ? 0.6f : 1.f), S(s_Person.suspect ? 4.f : 6.f), 2);

    const uint32_t s_Ours = m_ColourSetting;

    for (const auto& s_Mark : p_Overlay.marks)
        Plot(s_Mark.ground, s_Mark.danger ? s_Palette.danger : s_Mark.ours ? FromRgb(s_Ours ? s_Ours : 0x6EC8FF, 230) : PartnerColour(p_Status, 230), S(5.5f), 1);

    if (p_Overlay.partnerShown) {
        const ImVec2 s_P = Plot(p_Overlay.partnerFeet, PartnerColour(p_Status, 255), S(6.f), 0);
        s_List->AddCircle(s_P, S(10.f), PartnerColour(p_Status, 110), 28, std::max(1.f, S(1.5f)));

        // Above or below us: a tick that says which.
        if (const float s_Up = p_Overlay.partnerHeight > 2.5f ? -1.f : p_Overlay.partnerHeight < -2.5f ? 1.f : 0.f; s_Up != 0.f)
            s_List->AddTriangleFilled(ImVec2(s_P.x, s_P.y + s_Up * S(20.f)), ImVec2(s_P.x - S(5.f), s_P.y + s_Up * S(13.f)),
                ImVec2(s_P.x + S(5.f), s_P.y + s_Up * S(13.f)), Kit::Col(Kit::c_Paper, 0.9f));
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

    Kit::Begin(m_HudScale);
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const float s_Half = S(300.f), s_H = S(30.f), s_Cx = std::round(s_View->Pos.x + s_View->Size.x * 0.5f), s_Top = std::round(s_View->Pos.y + S(22.f));
    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    const ImU32 s_Glass = Kit::Col(ImVec4(0.02f, 0.02f, 0.03f, m_HudOpacity * 0.8f)), s_Clear = Kit::Col(ImVec4(0.02f, 0.02f, 0.03f, 0.f));
    s_List->AddRectFilledMultiColor(ImVec2(s_Cx - s_Half, s_Top), ImVec2(s_Cx, s_Top + s_H), s_Clear, s_Glass, s_Glass, s_Clear);
    s_List->AddRectFilledMultiColor(ImVec2(s_Cx, s_Top), ImVec2(s_Cx + s_Half, s_Top + s_H), s_Glass, s_Clear, s_Clear, s_Glass);

    // A tick every 15 degrees of the view, and straight ahead in red.
    for (int i = -5; i <= 5; ++i) {
        const float s_X = s_Cx + s_Half * static_cast<float>(i) / 6.f, s_Tall = i % 3 == 0 ? 12.f : 7.f;
        s_List->AddRectFilled(ImVec2(s_X - S(0.8f), s_Top + s_H - S(s_Tall)), ImVec2(s_X + S(0.8f), s_Top + s_H), Kit::Col(Kit::White(0.35f * (1.f - std::abs(i) / 7.f))));
    }

    s_List->AddRectFilled(ImVec2(s_Cx - S(1.5f), s_Top), ImVec2(s_Cx + S(1.5f), s_Top + S(9.f)), Kit::Col(Kit::c_Red));

    // Bearing, -90 to 90 degrees across the strip; behind us held at its ends.
    const auto Place = [&](const coop::Vec3& p_At, ImU32 p_Colour, const char* p_Label) {
        const coop::Vec3 s_D { p_At.x - p_Overlay.local.x, p_At.y - p_Overlay.local.y, 0.f };
        const float s_Angle = std::atan2(coop::Dot(s_D, s_Right), coop::Dot(s_D, s_Fwd));
        const float s_T = std::clamp(s_Angle / 3.14159265f * 2.f, -1.f, 1.f);
        const ImVec2 s_P(s_Cx + s_T * (s_Half - S(12.f)), s_Top + s_H * 0.5f);
        s_List->AddCircleFilled(s_P, S(6.f), p_Colour, 24);

        if (p_Label)
            TextShadowed(s_List, ImVec2(s_P.x, s_Top + s_H + S(22.f)), p_Colour, p_Label, 15.f);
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

    Kit::Begin(1.f);
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const bool s_Go = s_Left <= 0.0;
    const std::string s_Text = s_Go ? "GO" : std::to_string(static_cast<int>(std::ceil(s_Left)));
    const float s_Phase = static_cast<float>(s_Go ? -s_Left : std::ceil(s_Left) - s_Left); // 0 as each number appears
    const float s_Alpha = std::clamp(s_Go ? 1.2f - s_Phase : 1.f, 0.f, 1.f);
    const float s_Pop = (1.f - std::min(1.f, s_Phase / 0.18f));
    const ImVec2 s_Mid(s_View->Pos.x + s_View->Size.x * 0.5f, s_View->Pos.y + s_View->Size.y * 0.34f);
    ImDrawList* s_List = ImGui::GetForegroundDrawList();

    // A ring that runs out with each second, and the number popping into it.
    if (!s_Go) {
        s_List->AddCircle(s_Mid, S(92.f), Kit::Col(Kit::White(0.20f)), 96, S(5.f));
        s_List->PathArcTo(s_Mid, S(92.f), -1.5708f, -1.5708f + 6.28319f * (1.f - s_Phase), 72);
        s_List->PathStroke(Kit::Col(Kit::c_Red), 0, S(5.f));
    }

    const float s_Size = (s_Go ? 150.f : 112.f) * (1.f + 0.35f * s_Pop);
    const float s_X = s_Mid.x - Kit::TextWidth(Kit::Weight::Black, s_Size, s_Text) * 0.5f;
    Kit::DrawMid(s_List, Kit::Weight::Black, s_Size, s_X + S(3.f), s_Mid.y + S(3.f), IM_COL32(0, 0, 0, static_cast<int>(150.f * s_Alpha)), s_Text);
    Kit::DrawMid(s_List, Kit::Weight::Black, s_Size, s_X, s_Mid.y, Kit::Col(s_Go ? Kit::c_Red : Kit::c_Paper, s_Alpha), s_Text);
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
    float s_LineSize = 25.f * s_Scale;
    s_LineSize *= std::min(1.f, s_W * 0.9f / std::max(1.f, SpacedWidth(s_Bold, s_LineSize, m_PauseLine, s_LineSize * 0.16f)));
    SpacedText(s_List, s_Bold, s_LineSize, s_Cx, s_Y, IM_COL32(235, 235, 235, s_TextAlpha), m_PauseLine, s_LineSize * 0.16f, s_Shadow);
    s_Y += s_LineSize * 1.9f;

    // The time, quietly.
    const float s_FootSize = 17.f * s_Scale;
    SpacedText(s_List, s_Regular, s_FootSize, s_Cx, s_Y, IM_COL32(200, 200, 200, static_cast<int>(200.f * s_Fx)), m_PauseFoot, s_FootSize * 0.04f,
        s_Shadow);
}

namespace {
    // A notice over the game at the top of the screen: opaque enough to read over anything.
    bool BeginNotice(const char* p_Id, float p_Width) {
        const ImGuiViewport* s_View = ImGui::GetMainViewport();
        const float s_W = std::min(S(p_Width), s_View->Size.x - S(40.f));
        ImGui::SetNextWindowPos(ImVec2(std::round(s_View->Pos.x + (s_View->Size.x - s_W) * 0.5f), std::round(s_View->Pos.y + S(70.f))), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(std::round(s_W), 0.f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(s_W, s_View->Size.y * 0.8f));
        ImGui::SetNextWindowBgAlpha(0.90f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(32.f), S(28.f)));
        const bool s_Open = ImGui::Begin(p_Id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleVar();

        if (s_Open) {
            const ImVec2 s_At = ImGui::GetWindowPos();
            ImGui::GetWindowDrawList()->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + S(4.f)), Kit::Col(Kit::c_Red));
        }

        return s_Open;
    }
}

// What's new in the version the mod just updated itself to: for a while on its first start.
void HitmanCoop::DrawWhatsNew() {
    std::string s_Notes;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Notes = m_WhatsNew;
    }

    if (s_Notes.empty() || m_HideOverlay || (m_ShowWindow && m_OverlayOpen))
        return;

    if (m_WhatsNewAt < 0.0)
        m_WhatsNewAt = Now();

    if (Now() - m_WhatsNewAt > 45.0)
        return;

    Kit::Begin(m_HudScale);
    Kit::PushTheme();

    if (BeginNotice("##HitmanCoopWhatsNew", 760.f)) {
        Kit::Label("Updated", Kit::c_Red);
        Kit::Text(Kit::Weight::Black, 34.f, Kit::c_Paper, "HITMAN Co-op %s", c_ModVersion);
        Kit::Gap(8.f);
        Kit::Text(Kit::Weight::Regular, 18.f, Kit::c_Soft, "%s", s_Notes.c_str());
        Kit::Gap(8.f);
        Kit::Caption("You can read this again in the CO-OP menu, under About.");
    }

    ImGui::End();
    Kit::PopTheme();
}

// The mission's end: both players side by side, for half a minute.
void HitmanCoop::DrawSummary() {
    Summary s_Summary;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Summary = m_Summary;
    }

    if (Now() - s_Summary.at > 30.0 || m_HideOverlay || (m_ShowWindow && m_OverlayOpen))
        return;

    Kit::Begin(m_HudScale);
    Kit::PushTheme();

    if (BeginNotice("##HitmanCoopSummary", 700.f)) {
        const Palette s_Palette = Colours(m_ColourBlind);
        Kit::Label("Mission complete", Kit::c_Red);
        Kit::Text(Kit::Weight::Black, 34.f, Kit::c_Paper, "%s", Clock(s_Summary.seconds).c_str());
        Kit::Gap(8.f);
        DrawStats(s_Summary.ours.stats, s_Summary.theirsKnown ? &s_Summary.theirs.stats : nullptr, s_Summary.partner);
        Kit::Gap(8.f);

        if (!s_Summary.rated)
            ; // no such rating there
        else if (s_Summary.silentAssassin.empty())
            Kit::IconText(ICON_MD_STAR, s_Palette.good, "Silent Assassin as a team, as far as co-op can tell", Kit::c_Paper);
        else
            Kit::IconText(ICON_MD_STAR_BORDER, Kit::c_Gold, ("No Silent Assassin: " + s_Summary.silentAssassin).c_str(), Kit::c_Paper);
    }

    ImGui::End();
    Kit::PopTheme();
}

void HitmanCoop::DrawHud(const coop::SessionStatus& p_Status, bool p_InMission, const SdkWorld::Overlay& p_Overlay, bool p_Reconnecting) {
    Kit::Begin(m_HudScale);
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const bool s_Left = m_HudCorner == 1 || m_HudCorner == 3;
    const bool s_Bottom = m_HudCorner >= 2;
    // Below the corner (where arrows to marks off the top of the screen go), or above the bottom one.
    m_HudBottom = s_Bottom ? s_View->Pos.y + s_View->Size.y - S(190.f) : s_View->Pos.y + S(110.f);

    if (!m_ShowHud || m_HideOverlay || (p_Status.role == coop::SessionRole::None && !p_Reconnecting))
        return;

    coop::MsgPlayerState s_Ours;
    bool s_Waiting;
    double s_WaitLeft, s_Together, s_Still;
    coop::FreelancerPlan s_Plan;
    int s_Ready;

    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Ours = m_OverlayOurs;
        s_Waiting = m_OverlayWaiting;
        s_WaitLeft = m_OverlayWaitLeft;
        s_Together = m_OverlayTogether;
        s_Ready = m_OverlayReady;
        s_Still = m_OverlayPartnerStill;
        s_Plan = m_OverlayTheirPlan;
    }

    const Palette s_Palette = Colours(m_ColourBlind);
    const bool s_Connected = p_Status.state == coop::SessionState::Connected;

    // What the partner is up to, a line each.
    struct Line {
        const char* icon;
        ImVec4 colour;
        std::string text;
    };
    std::vector<Line> s_Lines;

    if (s_Connected) {
        const std::string& s_Name = p_Status.peerName;
        const auto& s_Theirs = p_Status.peerState;
        const int s_Menu = p_Status.peerStateKnown ? s_Theirs.menu : 0;

        if (s_Waiting)
            s_Lines.push_back({ ICON_MD_HOURGLASS_EMPTY, Kit::c_Gold, "Waiting for them to load in, " + Clock(s_WaitLeft) });

        if (s_Ready == 2) {
            const std::string s_Key = Hotkeys::Shown(Hotkeys::Get(Hotkeys::Action::ReadyCheck));
            s_Lines.push_back({ ICON_MD_HOW_TO_REG, Kit::c_Gold, "They ask: ready?" + (s_Key.empty() ? std::string() : " Press " + s_Key) });
        }
        else if (s_Ready == 1)
            s_Lines.push_back({ ICON_MD_HOW_TO_REG, Kit::c_Muted, "Waiting for them to be ready" });

        if (p_Status.peerSilence > 2.5 && !p_Status.peerBusy)
            s_Lines.push_back({ ICON_MD_WARNING, s_Palette.bad, "No word from them for " + std::to_string(static_cast<int>(p_Status.peerSilence)) + " s" });
        else if (p_Status.peerBusy)
            s_Lines.push_back({ ICON_MD_HOURGLASS_EMPTY, Kit::c_Gold, "Their game is " + std::string(coop::LoadStageName(p_Status.peerBusyStage)) });
        else if (p_Status.peerPaused || s_Menu > 0)
            s_Lines.push_back({ ICON_MD_PAUSE, Kit::c_Gold, "In " + std::string(s_Menu > 0 ? MenuName(s_Menu) : "the pause menu") });
        else if (p_Status.peerStateKnown && (s_Theirs.flags & coop::PlayerFlag_Away))
            s_Lines.push_back({ ICON_MD_DESKTOP_WINDOWS, Kit::c_Gold, "Tabbed out of the game" });
        else if (p_Status.synced && s_Still > 120.0)
            s_Lines.push_back({ ICON_MD_ACCESSIBILITY, Kit::c_Muted, "Hasn't moved for " + Clock(s_Still) });
        else if (!p_Status.synced)
            s_Lines.push_back({ ICON_MD_INFO, Kit::c_Muted, p_InMission ? "Not in the same mission yet" : "In the menus" });

        if (p_Status.synced && p_Status.peerStateKnown) {
            const bool s_Trespassing = (s_Theirs.flags & coop::PlayerFlag_Trespassing) != 0;
            const int s_Threat = std::min<int>(s_Theirs.threat, coop::Threat_Count - 1);

            if (s_Threat > 0 || s_Trespassing) {
                std::string s_Text = s_Threat > 0 ? std::string(c_ThreatNames[s_Threat]) + (s_Trespassing ? ", trespassing" : "") : "trespassing";
                s_Text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s_Text[0])));
                s_Lines.push_back({ ICON_MD_VISIBILITY, s_Threat >= coop::Threat_Hunted ? s_Palette.bad : Kit::c_Gold, s_Text });
            }

            if (!p_Overlay.partnerDisguise.empty() && p_Overlay.partnerDisguise != "their suit")
                s_Lines.push_back({ ICON_MD_CHECKROOM, Kit::c_Soft, p_Overlay.partnerDisguise });

            // The team's Silent Assassin, as both games' events have it so far.
            if (m_Rated) {
                const std::string s_Broken = coop::GameEvents::SilentAssassinBroken(s_Ours, s_Theirs);
                s_Lines.push_back(s_Broken.empty() ? Line { ICON_MD_STAR, s_Palette.good, "Silent Assassin on track" } :
                    Line { ICON_MD_STAR_BORDER, Kit::c_Muted, "Silent Assassin lost: " + s_Broken });
            }
        }

        if (p_Status.congested)
            s_Lines.push_back({ ICON_MD_WARNING, s_Palette.bad, "The connection is struggling" });
    }

    // Freelancer: how many of their targets are left; in the safehouse, where they are headed.
    if (s_Connected && coop::IsFreelancer(s_Plan.site)) {
        if (s_Plan.site == coop::FreelancerSite::Safehouse)
            s_Lines.push_back({ ICON_MD_CASINO, Kit::c_Soft, s_Plan.destination.empty() ? "In their safehouse" : "Travelling to " + s_Plan.destination });
        else if (!s_Plan.targets.empty())
            s_Lines.push_back({ ICON_MD_CASINO, Kit::c_Soft, std::to_string(s_Plan.targets.size()) + (s_Plan.targets.size() == 1 ? " target left" : " targets left") });
        else if (!s_Plan.suspects.empty())
            s_Lines.push_back({ ICON_MD_CASINO, Kit::c_Soft, std::to_string(s_Plan.suspects.size()) + " suspects" });
    }

    // Measured first, then drawn: always the same width, so it doesn't jump about as it changes.
    const float s_W = std::round(S(350.f)), s_Pad = S(16.f), s_HeadH = S(52.f), s_TextX = S(40.f), s_TextW = s_W - s_Pad * 2.f - S(24.f);
    float s_H = s_HeadH + (s_Lines.empty() ? 0.f : S(10.f));

    for (const Line& l : s_Lines)
        s_H += Kit::DrawWrapped(nullptr, Kit::Weight::Regular, 16.f, ImVec2(0, 0), s_TextW, 0, l.text) + S(5.f);

    s_H = std::round(s_H + (s_Lines.empty() ? 0.f : S(5.f)));
    const ImVec2 s_Min(std::round(s_Left ? s_View->Pos.x + S(32.f) : s_View->Pos.x + s_View->Size.x - S(32.f) - s_W), std::round(s_Bottom ? m_HudBottom - s_H : m_HudBottom));
    const ImVec2 s_Max(s_Min.x + s_W, s_Min.y + s_H);
    ImDrawList* s_List = ImGui::GetBackgroundDrawList();
    s_List->AddRectFilled(s_Min, s_Max, Kit::Col(ImVec4(0.02f, 0.02f, 0.03f, m_HudOpacity * 0.85f)));
    s_List->AddRectFilled(s_Min, ImVec2(s_Max.x, s_Min.y + std::max(2.f, S(3.f))), Kit::Col(Kit::c_Red));
    const float s_Mid = s_Min.y + s_HeadH * 0.5f + S(1.f);
    float s_Right = s_Max.x - s_Pad;

    if (s_Connected) {
        const int s_Bars = p_Status.stats.pingMs <= 0.0 ? 0 : p_Status.stats.pingMs < 80.0 && p_Status.stats.lossPercent < 2.0 ? 3 :
            p_Status.stats.pingMs < 160.0 && p_Status.stats.lossPercent < 8.0 ? 2 : 1;
        const ImVec4 s_Link = s_Bars == 3 ? s_Palette.good : s_Bars == 2 ? Kit::c_Gold : s_Palette.bad;
        char s_Text[32];
        std::snprintf(s_Text, sizeof(s_Text), p_Status.stats.lossPercent >= 2.0 ? "%.0f ms, %.0f%% lost" : "%.0f ms", p_Status.stats.pingMs, p_Status.stats.lossPercent);

        if (p_Status.stats.pingMs > 0.0) {
            s_Right -= Kit::TextWidth(Kit::Weight::Medium, 15.f, s_Text);
            Kit::DrawMid(s_List, Kit::Weight::Medium, 15.f, s_Right, s_Mid, Kit::Col(s_Bars == 3 ? Kit::c_Muted : s_Link), s_Text);
            s_Right -= S(7.f);
        }

        s_Right -= S(20.f);
        Kit::DrawSignal(s_List, ImVec2(s_Right, s_Mid - S(8.f)), S(15.f), s_Bars, s_Link);
        s_Right -= S(12.f);

        if (const size_t s_Unread = m_World.PartnerChatCount() - std::min(m_ChatSeen, m_World.PartnerChatCount()); s_Unread > 0) {
            Kit::DrawIcon(s_List, ICON_MD_CHAT, 18.f, ImVec2(s_Right - S(9.f), s_Mid), Kit::Col(c_Chat));
            s_Right -= S(28.f);
        }

        // Together: how far they are; else how long you have been connected.
        const std::string s_Where = p_Status.synced && p_Overlay.partnerShown ? m_World.Distance(p_Overlay.partnerDistance) : s_Together >= 0.0 ? Clock(s_Together) : "";
        Kit::DrawIcon(s_List, ICON_MD_PERSON, 21.f, ImVec2(s_Min.x + s_Pad + S(9.f), s_Mid), PartnerColour(p_Status, 255));
        const float s_NameX = s_Min.x + s_TextX + S(4.f), s_WhereW = s_Where.empty() ? 0.f : Kit::TextWidth(Kit::Weight::Regular, 15.f, s_Where) + S(10.f);
        const std::string s_Name = Kit::Fit(Kit::Weight::Bold, 19.f, p_Status.peerName, s_Right - s_NameX - s_WhereW);
        Kit::DrawMid(s_List, Kit::Weight::Bold, 19.f, s_NameX, s_Mid, Kit::Col(Kit::c_Paper), s_Name);

        if (!s_Where.empty())
            Kit::DrawMid(s_List, Kit::Weight::Regular, 15.f, s_NameX + Kit::TextWidth(Kit::Weight::Bold, 19.f, s_Name) + S(10.f), s_Mid, Kit::Col(Kit::c_Muted), s_Where);
    }
    else {
        const char* s_Text = p_Reconnecting ? "Reconnecting..." : p_Status.state == coop::SessionState::Listening ? "Waiting for your partner" :
            p_Status.state == coop::SessionState::Connecting ? "Connecting..." : "Not connected";
        Kit::DrawIcon(s_List, p_Reconnecting ? ICON_MD_REFRESH : ICON_MD_PEOPLE, 21.f, ImVec2(s_Min.x + s_Pad + S(9.f), s_Mid), Kit::Col(Kit::c_Gold));
        Kit::DrawMid(s_List, Kit::Weight::Medium, 18.f, s_Min.x + s_TextX + S(4.f), s_Mid, Kit::Col(Kit::c_Paper), s_Text);
    }

    if (!s_Lines.empty()) {
        s_List->AddRectFilled(ImVec2(s_Min.x + s_Pad, s_Min.y + s_HeadH), ImVec2(s_Max.x - s_Pad, s_Min.y + s_HeadH + std::max(1.f, S(1.f))), Kit::Col(Kit::White(0.12f)));
        float s_Y = s_Min.y + s_HeadH + S(10.f);

        for (const Line& l : s_Lines) {
            Kit::DrawIcon(s_List, l.icon, 17.f, ImVec2(s_Min.x + s_Pad + S(9.f), s_Y + S(8.f)), Kit::Col(l.colour));
            const bool s_Quiet = l.colour.x == Kit::c_Muted.x && l.colour.y == Kit::c_Muted.y;
            s_Y += Kit::DrawWrapped(s_List, Kit::Weight::Regular, 16.f, ImVec2(s_Min.x + s_TextX + S(4.f), s_Y), s_TextW, Kit::Col(s_Quiet ? Kit::c_Muted : Kit::c_Soft), l.text) + S(5.f);
        }
    }

    m_HudBottom = s_Bottom ? s_Min.y : s_Max.y;
}

// How well the two games are kept the same, in numbers, for a bug report's screenshot.
void HitmanCoop::DrawDebug(const coop::SessionStatus& p_Status) {
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    std::vector<std::string> s_Lines;
    const auto Line = [&](const char* p_Format, auto... p_Args) {
        char s_Text[200];
        std::snprintf(s_Text, sizeof(s_Text), p_Format, p_Args...);
        s_Lines.push_back(s_Text);
    };
    const auto& s_Net = p_Status.stats;
    const auto& s_Check = p_Status.npcCheck;
    Line("%s, protocol %u, %s, %s", c_ModVersion, coop::kProtocolVersion,
        p_Status.role == coop::SessionRole::Host ? "host" : p_Status.role == coop::SessionRole::Client ? "client" : "no session",
        p_Status.synced ? "in sync" : "not in sync");
    Line("ping %.0f ms, jitter %.0f ms, loss %.1f%%, resends %llu", s_Net.pingMs, s_Net.jitterMs, s_Net.lossPercent,
        static_cast<unsigned long long>(s_Net.resends));
    Line("up %.0f, down %.0f kbit/s%s, playback %.0f ms", p_Status.sendKbps, p_Status.receiveKbps, p_Status.congested ? " (struggling)" : "",
        p_Status.playbackDelayMs);
    Line("mod %.2f ms a frame%s", static_cast<double>(m_ModCostMs.load()), m_SlowMode ? " (slow frames)" : "");
    Line("NPCs %zu, puppets %zu, run by client %zu, items %zu", p_Status.npcsTracked, p_Status.npcsPuppeted, p_Status.npcsOwnedByClient,
        p_Status.itemsTracked);

    if (s_Check.at > 0.0)
        Line("check: %zu of %zu in place, %zu over 5 m, %zu up/down differ", s_Check.same, s_Check.compared, s_Check.outOfPlace, s_Check.lifeDiffers);

    if (p_Status.lastRepairAgo >= 0.0)
        Line("last desync %.0f s ago: %s (%llu put right, %zu pending)", p_Status.lastRepairAgo, p_Status.lastRepair.c_str(),
            static_cast<unsigned long long>(p_Status.livesRepaired + p_Status.itemsRepaired), p_Status.livesPending);
    else
        Line("no desync seen, %zu pending", p_Status.livesPending);

    Kit::Begin(1.f);
    ImDrawList* s_List = ImGui::GetForegroundDrawList();
    float s_Wide = 0.f;

    for (const auto& s_Line : s_Lines)
        s_Wide = std::max(s_Wide, Kit::TextWidth(Kit::Weight::Regular, 16.f, s_Line));

    const float s_High = S(22.f);
    const ImVec2 s_At { s_View->Pos.x + S(32.f), std::round(s_View->Pos.y + s_View->Size.y * 0.5f - s_High * static_cast<float>(s_Lines.size()) * 0.5f) };
    s_List->AddRectFilled({ s_At.x - S(14.f), s_At.y - S(12.f) }, { s_At.x + s_Wide + S(14.f), s_At.y + s_High * static_cast<float>(s_Lines.size()) + S(8.f) },
        IM_COL32(8, 8, 10, 215));

    for (size_t i = 0; i < s_Lines.size(); ++i)
        Kit::Draw(s_List, Kit::Weight::Regular, 16.f, { s_At.x, s_At.y + s_High * static_cast<float>(i) }, Kit::Col(Kit::c_Paper), s_Lines[i]);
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

    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    const Palette s_Palette = Colours(m_ColourBlind);
    const auto Accent = [&](SdkWorld::ToastKind p_Kind) {
        return p_Kind == SdkWorld::ToastKind::Warning ? s_Palette.bad : p_Kind == SdkWorld::ToastKind::Partner ? Kit::c_Partner :
            p_Kind == SdkWorld::ToastKind::Chat ? c_Chat : Kit::c_Red;
    };
    const auto Icon = [](SdkWorld::ToastKind p_Kind) {
        return p_Kind == SdkWorld::ToastKind::Warning ? ICON_MD_WARNING : p_Kind == SdkWorld::ToastKind::Partner ? ICON_MD_PERSON :
            p_Kind == SdkWorld::ToastKind::Chat ? ICON_MD_CHAT : ICON_MD_PEOPLE;
    };

    // The menu is open: the newest one only, in the middle of its foot.
    if (m_ShowWindow && m_OverlayOpen) {
        const auto& s_Toast = s_Toasts[s_Alive.back()];
        Kit::Begin(m_WindowScale);
        const float s_Alpha = static_cast<float>(std::clamp(Life(s_Toast) - (s_Now - s_Toast.time), 0.0, 1.0));
        const std::string s_Text = Kit::Fit(Kit::Weight::Medium, 17.f, s_Toast.text, S(760.f));
        const float s_W = Kit::TextWidth(Kit::Weight::Medium, 17.f, s_Text) + S(66.f), s_H = S(44.f);
        const ImVec2 s_Min(std::round(s_View->Pos.x + (s_View->Size.x - s_W) * 0.5f), std::round(s_View->Pos.y + s_View->Size.y - S(38.f) - s_H * 0.5f));
        ImDrawList* s_List = ImGui::GetForegroundDrawList();
        s_List->AddRectFilled(s_Min, ImVec2(s_Min.x + s_W, s_Min.y + s_H), Kit::Col(ImVec4(0.12f, 0.12f, 0.13f, 0.98f), s_Alpha));
        s_List->AddRectFilled(s_Min, ImVec2(s_Min.x + S(4.f), s_Min.y + s_H), Kit::Col(Accent(s_Toast.kind), s_Alpha));
        Kit::DrawIcon(s_List, Icon(s_Toast.kind), 20.f, ImVec2(s_Min.x + S(28.f), s_Min.y + s_H * 0.5f), Kit::Col(Accent(s_Toast.kind), s_Alpha));
        Kit::DrawMid(s_List, Kit::Weight::Medium, 17.f, s_Min.x + S(48.f), s_Min.y + s_H * 0.5f, Kit::Col(Kit::c_Paper, s_Alpha), s_Text);
        return;
    }

    // Cards under the game's objectives list (top left), or top right when the HUD is there: an icon in
    // the colour of who it is about, and the message, sliding in and fading out as the game's own do.
    Kit::Begin(m_HudScale);
    const bool s_Right = m_HudCorner == 1;
    const float s_Width = std::round(std::min(s_View->Size.x * 0.3f, S(410.f))), s_Edge = S(32.f);
    ImDrawList* s_List = ImGui::GetForegroundDrawList();
    float s_Y = std::round(s_View->Pos.y + S(190.f));

    for (const size_t s_Index : s_Alive) {
        const auto& s_Toast = s_Toasts[s_Index];
        const double s_Age = s_Now - s_Toast.time;
        // In over 0.2 s, out over the last second.
        const float s_In = static_cast<float>(std::clamp(s_Age / 0.2, 0.0, 1.0));
        const float s_Alpha = static_cast<float>(std::clamp(Life(s_Toast) - s_Age, 0.0, 1.0)) * s_In;
        const float s_Slide = (1.f - s_In) * (1.f - s_In) * S(46.f) * (s_Right ? 1.f : -1.f);
        const std::string s_Text = s_Toast.text + (s_Toast.count > 1 ? "  x" + std::to_string(s_Toast.count) : "");
        const float s_WrapW = s_Width - S(54.f) - S(16.f);
        const float s_TextH = Kit::DrawWrapped(nullptr, Kit::Weight::Medium, 17.f, ImVec2(0, 0), s_WrapW, 0, s_Text);
        const float s_H = std::round(std::max(S(50.f), s_TextH + S(26.f)));
        const ImVec2 s_Min(std::round((s_Right ? s_View->Pos.x + s_View->Size.x - s_Edge - s_Width : s_View->Pos.x + s_Edge) + s_Slide), s_Y);
        const ImVec2 s_Max(s_Min.x + s_Width, s_Y + s_H);
        const ImVec4 s_Colour = Accent(s_Toast.kind);
        s_List->AddRectFilled(s_Min, s_Max, Kit::Col(ImVec4(0.02f, 0.02f, 0.03f, 0.80f), s_Alpha));
        s_List->AddRectFilled(s_Min, ImVec2(s_Min.x + std::max(2.f, S(4.f)), s_Max.y), Kit::Col(s_Colour, s_Alpha));
        Kit::DrawIcon(s_List, Icon(s_Toast.kind), 21.f, ImVec2(s_Min.x + S(30.f), s_Y + s_H * 0.5f), Kit::Col(s_Colour, s_Alpha));
        Kit::DrawWrapped(s_List, Kit::Weight::Medium, 17.f, ImVec2(s_Min.x + S(54.f), s_Y + (s_H - s_TextH) * 0.5f), s_WrapW, Kit::Col(Kit::c_Paper, s_Alpha), s_Text);
        s_Y += s_H + S(6.f);

        if (s_Y > s_View->Pos.y + s_View->Size.y * 0.75f)
            break;
    }
}

// ---- The CO-OP window ---------------------------------------------------------------------------

void HitmanCoop::OnDrawMenu() {
    if (ImGui::Button(ICON_MD_PEOPLE " CO-OP"))
        m_ShowWindow = !m_ShowWindow;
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

    // Not under the open CO-OP menu, which has all of it: it shone through.
    if (!(p_HasFocus && m_ShowWindow)) {
        DrawOverlay(s_Overlay, s_Status);
        DrawCompass(s_Overlay, s_Status);
        DrawHud(s_Status, s_InMission, s_Overlay, s_Reconnecting);
        DrawRadar(s_Overlay, s_Status, m_HudBottom);
    }

    DrawPauseScreen(s_Status);
    DrawCountdown();
    DrawSummary();
    DrawWhatsNew();
    DrawToasts();

    if (m_ShowDebug)
        DrawDebug(s_Status);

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
