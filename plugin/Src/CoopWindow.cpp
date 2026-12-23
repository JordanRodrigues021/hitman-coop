// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// The CO-OP menu: a full screen in the game's own manner, with its pages. Render thread; what it shows of
// the game thread's state is copied under m_StatusMutex. Sizes: see UiKit.h.
#include "HitmanCoop.h"
#include "CoopText.h"
#include "CrashGuards.h"
#include "GamePause.h"
#include "Log.h"
#include "SteamLink.h"
#include "UiKit.h"
#include "UiShared.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "IconsMaterialDesign.h"

using Kit::S;
using Kit::Weight;

namespace {
    constexpr const char* c_PageNames[] = { "Play", "Chat", "Mission", "Settings", "Controls", "About" };

    // The columns of a page: what it is about, and beside it what goes with it.
    float AsideWidth() { return std::min(S(520.f), ImGui::GetContentRegionAvail().x * 0.36f); }

    void BeginColumn(const char* p_Id, float p_Width, float p_Height = 0.f) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
        ImGui::BeginChild(p_Id, ImVec2(p_Width, p_Height), ImGuiChildFlags_None);
        ImGui::PopStyleVar();
    }

    // The width of each of p_Count things beside each other.
    float Share(int p_Count) {
        const float s_Gap = ImGui::GetStyle().ItemSpacing.x;
        return std::floor((ImGui::GetContentRegionAvail().x - s_Gap * static_cast<float>(p_Count - 1)) / static_cast<float>(p_Count));
    }

    const char* Dots() {
        static constexpr const char* c_Dots[] = { "", ".", "..", "..." };
        return c_Dots[static_cast<int>(ImGui::GetTime() * 2.0) % 4];
    }

    int Bars(const coop::SessionStatus& p_Status) {
        const double s_Ping = p_Status.stats.pingMs, s_Loss = p_Status.stats.lossPercent;
        return s_Ping <= 0.0 ? 0 : s_Ping < 80.0 && s_Loss < 2.0 ? 3 : s_Ping < 160.0 && s_Loss < 8.0 ? 2 : 1;
    }
}

void HitmanCoop::StatusLine(const coop::SessionStatus& p_Status, bool p_InMission, ImVec4& p_Colour, std::string& p_Text) const {
    const Palette s_Palette = Colours(m_ColourBlind);
    p_Colour = Kit::c_Faint;
    p_Text = "Not in a session";

    if (p_Status.state == coop::SessionState::Listening) {
        p_Colour = Kit::c_Gold;
        p_Text = "Waiting for your partner";
    }
    else if (p_Status.state == coop::SessionState::Connecting) {
        p_Colour = Kit::c_Gold;
        p_Text = "Connecting";
    }
    else if (p_Status.state == coop::SessionState::Failed) {
        p_Colour = s_Palette.bad;
        p_Text = "Disconnected";
    }
    else if (p_Status.state == coop::SessionState::Connected) {
        p_Colour = p_Status.synced ? s_Palette.good : Kit::c_Gold;
        p_Text = p_Status.peerName + (p_Status.synced ? ": together" : p_InMission ? ": in another mission" : ": connected");
    }
}

// What stands in the way of co-op, over any page.
void HitmanCoop::DrawHeader(const coop::SessionStatus& p_Status, bool p_InMission) {
    (void) p_InMission;
    const auto Warn = [](const char* p_Id, const ImVec4& p_Colour, const std::string& p_Text) {
        Kit::BeginPanel(p_Id, 0.f, 0.f, &p_Colour);
        Kit::IconText(ICON_MD_WARNING, p_Colour, p_Text.c_str(), Kit::c_Paper);
        Kit::EndPanel();
        Kit::Gap(18.f);
    };

    if (!m_Unsupported.empty())
        Warn("##CoopOff", Kit::c_Red, !m_WrongGame.empty() ? m_WrongGame : "This game version (" + m_GameVersion + ") doesn't work with HITMAN Co-op " +
            c_ModVersion + ": " + m_Unsupported + " wasn't found in it. Co-op stays off so nothing can break. Update the game and the mod.");

    if (p_Status.state == coop::SessionState::Connected && !p_Status.peerModVersion.empty() && p_Status.peerModVersion != c_ModVersion)
        Warn("##CoopVersions", Kit::c_Warn, p_Status.peerName + " has HITMAN Co-op " + p_Status.peerModVersion + ", you have " + c_ModVersion +
            ". Both of you need the same version.");

    if (p_Status.state == coop::SessionState::Connected && !p_Status.peerGameVersion.empty() && p_Status.peerGameVersion != m_GameVersion)
        Warn("##CoopGames", Kit::c_Warn, "Your games differ: " + m_GameVersion + " here, " + p_Status.peerGameVersion + " there. Update both.");
}

// ---- Play --------------------------------------------------------------------------------------------
void HitmanCoop::DrawSteamFriends(bool p_Hosting) {
    if (!SteamLink::Available()) {
        Kit::Caption("Steam invites need the Steam version of HITMAN, signed in to Steam (%s). A join code works for everyone.", SteamLink::Describe().c_str());
        return;
    }

    const std::vector<SteamLink::Friend> s_Friends = SteamLink::Friends();

    if (s_Friends.empty()) {
        Kit::Caption("None of your friends are online right now. You can still give them a join code.");
        return;
    }

    const float s_RowH = std::round(S(66.f)), s_Step = s_RowH + std::max(2.f, std::round(S(3.f)));
    const float s_ButtonH = SteamLink::OverlayEnabled() ? S(46.f) + ImGui::GetStyle().ItemSpacing.y : 0.f;
    BeginColumn("##CoopFriends", 0.f, std::max(s_Step * 2.f, ImGui::GetContentRegionAvail().y - s_ButtonH));

    for (size_t i = 0; i < std::min<size_t>(s_Friends.size(), 60); ++i) {
        const SteamLink::Friend& s_Friend = s_Friends[i];
        ImGui::PushID(static_cast<int>(s_Friend.id & 0x7FFFFFFF));
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const float s_W = ImGui::GetContentRegionAvail().x - S(6.f), s_Mid = s_At.y + s_RowH * 0.5f;
        const bool s_Join = s_Friend.hosting && !p_Hosting;
        const float s_BtnW = std::round(S(118.f));
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        s_List->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + s_RowH), Kit::Col(Kit::White(s_Friend.hosting ? 0.10f : 0.04f)));
        const ImVec4 s_Colour = s_Friend.hosting ? Kit::c_Red : s_Friend.inHitman ? Kit::c_Good : Kit::c_Faint;
        Kit::DrawAvatar(s_List, ImVec2(s_At.x + S(34.f), s_Mid), S(20.f), s_Friend.name, s_Colour);
        const char* s_What = s_Friend.hosting ? "Hosting co-op now" : s_Friend.inHitman ? "Playing HITMAN" : s_Friend.played ? "Online, played together" : "Online";
        const float s_X = s_At.x + S(68.f), s_Room = s_W - S(68.f) - s_BtnW - S(26.f);
        Kit::DrawMid(s_List, Weight::Medium, 19.f, s_X, s_Mid - S(11.f), Kit::Col(Kit::c_Paper), Kit::Fit(Weight::Medium, 19.f, s_Friend.name, s_Room));
        Kit::DrawMid(s_List, Weight::Regular, 16.f, s_X, s_Mid + S(12.f), Kit::Col(s_Friend.hosting || s_Friend.inHitman ? s_Colour : Kit::c_Muted),
            Kit::Fit(Weight::Regular, 16.f, s_What, s_Room));
        ImGui::SetCursorScreenPos(ImVec2(s_At.x + s_W - s_BtnW - S(12.f), std::round(s_Mid - S(20.f))));

        if (Kit::Button(nullptr, s_Join ? "Join" : "Invite", s_Join ? Kit::Style::Primary : Kit::Style::Secondary, s_BtnW, m_Unsupported.empty(), 40.f)) {
            if (s_Join) {
                SaveSettings();
                PushCommand({ Command::Kind::Join, SteamLink::Address(s_Friend.id), 0, m_NameBuffer, m_RelayBuffer });
            }
            else if (p_Hosting)
                SteamLink::Invite(s_Friend.id);
            else {
                // Host first; the invite goes out once hosting (see DrawPlayTab).
                m_PendingInvite = s_Friend.id;
                SaveSettings();
                PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
            }
        }

        Kit::Advance(s_At, ImVec2(s_W, s_RowH), 3.f);
        ImGui::PopID();
    }

    ImGui::EndChild();

    if (SteamLink::OverlayEnabled() && Kit::Button(ICON_MD_GROUP_ADD, "Steam's invite window", Kit::Style::Secondary, -1.f, m_Unsupported.empty())) {
        if (p_Hosting)
            SteamLink::OpenInviteWindow();
        else {
            m_PendingOverlayInvite = true;
            SaveSettings();
            PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
        }
    }
}

void HitmanCoop::DrawJoinBox() {
    Kit::Heading("Join with a code", "From your partner's screen or message. An address works too.");

    if (m_FocusJoin) {
        ImGui::SetKeyboardFocusHere();
        m_FocusJoin = false;
    }

    const float s_JoinW = std::round(S(150.f)), s_PasteW = std::round(S(46.f)), s_Gap = ImGui::GetStyle().ItemSpacing.x;
    const bool s_Enter = Kit::Field("##CoopAddress", "K7P2QX", m_AddressBuffer, sizeof(m_AddressBuffer),
        ImGui::GetContentRegionAvail().x - s_JoinW - s_PasteW - s_Gap * 2.f, ImGuiInputTextFlags_EnterReturnsTrue | (m_Streamer ? ImGuiInputTextFlags_Password : 0));
    ImGui::SameLine();

    if (Kit::IconButton(ICON_MD_CONTENT_PASTE, "paste", "Paste")) {
        // The code from a chat message, without its spaces.
        if (const char* s_Clip = ImGui::GetClipboardText()) {
            std::string s_Clean;

            for (const char* c = s_Clip; *c && s_Clean.size() + 1 < sizeof(m_AddressBuffer); ++c)
                if (static_cast<unsigned char>(*c) > 0x20)
                    s_Clean += *c;

            strncpy_s(m_AddressBuffer, s_Clean.c_str(), _TRUNCATE);
        }
    }

    ImGui::SameLine();
    const bool s_Can = m_AddressBuffer[0] != '\0' && m_Unsupported.empty();

    if ((Kit::Button(nullptr, "Join##code", Kit::Style::Primary, s_JoinW, s_Can) || s_Enter) && s_Can) {
        RememberJoin(m_AddressBuffer);
        SaveSettings();
        PushCommand({ Command::Kind::Join, m_AddressBuffer, 0, m_NameBuffer, m_RelayBuffer });
    }

    if (m_RecentJoins.empty())
        return;

    Kit::Gap(4.f);
    const float s_Right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;

    for (size_t i = 0; i < m_RecentJoins.size(); ++i) {
        const std::string s_Label = m_Streamer ? "Recent " + std::to_string(i + 1) : SteamLink::ParseAddress(m_RecentJoins[i], m_ScratchId) ?
            SteamLink::NameOf(m_ScratchId) : m_RecentJoins[i];

        if (i > 0 && ImGui::GetItemRectMax().x + s_Gap + Kit::TextWidth(Weight::Medium, Kit::c_Small, s_Label) + S(28.f) < s_Right)
            ImGui::SameLine();

        ImGui::PushID(static_cast<int>(i));

        if (Kit::Chip(s_Label.c_str()))
            strncpy_s(m_AddressBuffer, m_RecentJoins[i].c_str(), _TRUNCATE);

        ImGui::PopID();
    }
}

// The three ways to play and what each asks of the two of you.
void HitmanCoop::DrawModes(const coop::SessionStatus& p_Status) {
    (void) p_Status;
    struct Mode {
        const char* icon;
        const char* name;
        const char* line;
    };
    static constexpr Mode c_Modes[] = {
        { ICON_MD_PUBLIC, "Campaign", "Every mission and contract. Start one: your partner is taken into it when they start any mission at that location." },
        { ICON_MD_CASINO, "Freelancer", "Travel to the same place, each from your own safehouse. You see and can take out each other's targets; progress stays your own." },
        { ICON_MD_MY_LOCATION, "Sniper Assassin", "Both start the same sniper map. You share the guards, the targets and what each of you sees through the scope." },
    };
    const float s_W = Share(3);
    float s_H = 0.f;

    for (const Mode& m : c_Modes)
        s_H = std::max(s_H, Kit::DrawWrapped(nullptr, Weight::Regular, Kit::c_Small, ImVec2(0, 0), s_W - S(44.f), 0, m.line));

    s_H = std::round(s_H + S(86.f));

    for (int i = 0; i < 3; ++i) {
        if (i > 0)
            ImGui::SameLine();

        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        s_List->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + s_H), Kit::Col(Kit::White(0.05f)));
        Kit::DrawIcon(s_List, c_Modes[i].icon, 26.f, ImVec2(s_At.x + S(35.f), s_At.y + S(36.f)), Kit::Col(Kit::c_Red));
        Kit::DrawMid(s_List, Weight::Bold, 21.f, s_At.x + S(60.f), s_At.y + S(36.f), Kit::Col(Kit::c_Paper),
            Kit::Fit(Weight::Bold, 21.f, c_Modes[i].name, s_W - S(76.f)));
        Kit::DrawWrapped(s_List, Weight::Regular, Kit::c_Small, ImVec2(s_At.x + S(22.f), s_At.y + S(64.f)), s_W - S(44.f), Kit::Col(Kit::c_Muted), c_Modes[i].line);
        ImGui::Dummy(ImVec2(s_W, s_H));
    }
}

// One of the two players: who, where they are, and how they are doing.
void HitmanCoop::DrawPlayerCard(const char* p_Id, const std::string& p_Name, const ImVec4& p_Colour, const char* p_Role, const std::string& p_Line,
    const ImVec4& p_LineColour, float p_Width) {
    const float s_H = std::round(S(136.f));
    const ImVec2 s_At = ImGui::GetCursorScreenPos();
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    s_List->AddRectFilled(s_At, ImVec2(s_At.x + p_Width, s_At.y + s_H), Kit::Col(Kit::White(0.06f)));
    s_List->AddRectFilled(s_At, ImVec2(s_At.x + std::max(2.f, S(4.f)), s_At.y + s_H), Kit::Col(p_Colour));
    Kit::DrawAvatar(s_List, ImVec2(s_At.x + S(74.f), s_At.y + s_H * 0.5f), S(38.f), p_Name, p_Colour);
    const float s_X = s_At.x + S(134.f), s_Room = p_Width - S(152.f);
    Kit::DrawMid(s_List, Weight::Bold, 14.f, s_X, s_At.y + S(38.f), Kit::Col(Kit::c_Muted), Kit::Upper(p_Role), 1.f);
    Kit::DrawMid(s_List, Weight::Black, 30.f, s_X, s_At.y + S(66.f), Kit::Col(Kit::c_Paper), Kit::Fit(Weight::Black, 30.f, p_Name, s_Room));
    Kit::DrawMid(s_List, Weight::Regular, Kit::c_Small, s_X, s_At.y + S(98.f), Kit::Col(p_LineColour), Kit::Fit(Weight::Regular, Kit::c_Small, p_Line, s_Room));
    ImGui::PushID(p_Id);
    ImGui::Dummy(ImVec2(p_Width, s_H));
    ImGui::PopID();
}

void HitmanCoop::DrawPlayTab(const coop::SessionStatus& p_Status, bool p_InMission, const std::optional<coop::RelayState>& p_Relay) {
    const Palette s_Palette = Colours(m_ColourBlind);
    const bool s_Hosting = p_Status.role == coop::SessionRole::Host;
    const bool s_Active = p_Status.role != coop::SessionRole::None;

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

    if (s_Active && p_Status.state == coop::SessionState::Connected) {
        DrawTogether(p_Status, p_InMission);
        return;
    }

    const float s_Aside = AsideWidth(), s_Gap = S(28.f);
    BeginColumn("##CoopMain", ImGui::GetContentRegionAvail().x - s_Aside - s_Gap);
    DrawHeader(p_Status, p_InMission);

    if (!s_Active) {
        if (p_Status.state == coop::SessionState::Failed && !p_Status.message.empty()) {
            Kit::BeginPanel("##CoopFailed", 0.f, 0.f, &s_Palette.bad);
            Kit::Label("Session ended", s_Palette.bad);
            Kit::Body("%s", p_Status.message.c_str());
            bool s_CanReconnect;
            {
                std::lock_guard s_Lock(m_StatusMutex);
                s_CanReconnect = m_OverlayCanReconnect;
            }

            if (s_CanReconnect && Kit::Button(ICON_MD_REFRESH, "Reconnect", Kit::Style::Primary))
                PushCommand({ Command::Kind::Reconnect });

            Kit::EndPanel();
            Kit::Gap(18.f);
        }

        // The two ways in.
        const float s_W = Share(2), s_H = std::round(S(230.f));

        if (Kit::Tile(ICON_MD_WIFI_TETHERING, "Host", SteamLink::Available() ? "Open a session, then invite a friend or give them your code" :
            "Open a session and give your partner your code", ImVec2(s_W, s_H), true, m_Unsupported.empty())) {
            SaveSettings();
            PushCommand({ Command::Kind::Host, {}, static_cast<uint16_t>(m_Port), m_NameBuffer, m_RelayBuffer });
        }

        ImGui::SameLine();

        if (Kit::Tile(ICON_MD_LOGIN, "Join", "Type a code, or join a friend who is hosting", ImVec2(s_W, s_H), false, m_Unsupported.empty()))
            m_FocusJoin = true;

        Kit::Gap(18.f);
        Kit::BeginPanel("##CoopJoin");
        DrawJoinBox();
        Kit::EndPanel();
    }
    else if (s_Hosting) {
        // Hosting, nobody in yet: the code, as large as it matters.
        Kit::BeginPanel("##CoopWaiting", 0.f, 0.f, &Kit::c_Gold);
        Kit::Text(Weight::Black, Kit::c_Title, Kit::c_Paper, "Waiting for your partner%s", Dots());
        Kit::Caption("Invite a friend on the right, or give them this code. They can join from the menus or from a mission.");
        Kit::Gap(10.f);

        if (!p_Relay)
            Kit::Caption("Direct connections only (no co-op server is set): your partner needs your address.");
        else if (p_Relay->phase == coop::RelayState::Phase::Ready) {
            if (m_AutoCopyCode && m_CopiedCode != p_Relay->code) {
                m_CopiedCode = p_Relay->code;
                ImGui::SetClipboardText(p_Relay->code.c_str());
                m_CodeCopied = true;
            }

            // Each letter in a box of its own.
            const std::string s_Code = m_Streamer ? std::string(p_Relay->code.size(), '*') : p_Relay->code;
            const int s_Count = std::max(1, static_cast<int>(s_Code.size()));
            const float s_BoxGap = S(10.f), s_BoxW = std::min(S(92.f), std::floor((ImGui::GetContentRegionAvail().x - s_BoxGap * (s_Count - 1)) / s_Count)), s_BoxH = s_BoxW * 1.2f;
            const ImVec2 s_At = ImGui::GetCursorScreenPos();
            ImDrawList* s_List = ImGui::GetWindowDrawList();
            const float s_Type = s_BoxW / S(1.f) * 0.78f;

            for (int i = 0; i < s_Count; ++i) {
                const ImVec2 s_Box(std::round(s_At.x + (s_BoxW + s_BoxGap) * i), s_At.y);
                const std::string s_Letter(1, s_Code[i]);
                s_List->AddRectFilled(s_Box, ImVec2(s_Box.x + s_BoxW, s_Box.y + s_BoxH), Kit::Col(ImVec4(0.f, 0.f, 0.f, 0.45f)));
                s_List->AddRectFilled(ImVec2(s_Box.x, s_Box.y + s_BoxH - std::max(2.f, S(4.f))), ImVec2(s_Box.x + s_BoxW, s_Box.y + s_BoxH), Kit::Col(Kit::c_Gold));
                Kit::DrawMid(s_List, Weight::Black, s_Type, s_Box.x + (s_BoxW - Kit::TextWidth(Weight::Black, s_Type, s_Letter)) * 0.5f, s_Box.y + s_BoxH * 0.47f,
                    Kit::Col(Kit::c_Paper), s_Letter);
            }

            ImGui::Dummy(ImVec2((s_BoxW + s_BoxGap) * s_Count, s_BoxH));
            Kit::Gap(10.f);

            if (Kit::Button(ICON_MD_CONTENT_COPY, "Copy code", Kit::Style::Primary))
                ImGui::SetClipboardText(p_Relay->code.c_str());

            ImGui::SameLine();

            if (Kit::Button(ICON_MD_SHARE, "Copy invite message")) {
                const std::string s_Key = Hotkeys::Shown(Hotkeys::Get(Hotkeys::Action::OpenWindow));
                const std::string s_Invite = "Join me in HITMAN Co-op " + std::string(c_ModVersion) + ": press " + (s_Key.empty() ? "~" : s_Key) +
                    " in the game and type the join code " + p_Relay->code + ".";
                ImGui::SetClipboardText(s_Invite.c_str());
            }

            ImGui::SameLine();
        }
        else if (p_Relay->phase == coop::RelayState::Phase::Connecting)
            Kit::Caption("Getting a join code from the co-op server%s", Dots());
        else
            Kit::IconText(ICON_MD_ERROR_OUTLINE, s_Palette.bad, ("Co-op server: " + p_Relay->error).c_str());

        if (Kit::Button(ICON_MD_CLOSE, "Stop hosting"))
            PushCommand({ Command::Kind::Leave });

        Kit::EndPanel();
    }
    else {
        Kit::BeginPanel("##CoopConnecting", 0.f, 0.f, &Kit::c_Gold);
        Kit::Text(Weight::Black, Kit::c_Title, Kit::c_Paper, "Connecting%s", Dots());
        uint64_t s_Friend = 0;

        if (m_LastJoin && SteamLink::ParseAddress(m_LastJoin->address, s_Friend))
            Kit::Caption("To %s, through Steam.", SteamLink::NameOf(s_Friend).c_str());
        else
            Kit::Caption("To %s.", m_Streamer || !m_LastJoin ? "your partner" : m_LastJoin->address.c_str());

        Kit::Gap(10.f);

        if (Kit::Button(ICON_MD_CLOSE, "Cancel"))
            PushCommand({ Command::Kind::Leave });

        Kit::EndPanel();
    }

    Kit::Gap(18.f);
    DrawModes(p_Status);
    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);

    // Beside it: you, and your friends.
    BeginColumn("##CoopAside", 0.f);
    Kit::BeginPanel("##CoopYou");
    Kit::Label("Your name");

    if (Kit::Field("##CoopName", "Agent 47", m_NameBuffer, sizeof(m_NameBuffer)))
        SaveSettings();

    std::string s_Tailscale;
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Tailscale = m_TailscaleAddress;
    }

    if (!m_LanAddress.empty())
        Kit::Caption("Your address at home: %s", Hide(m_LanAddress).c_str());

    if (!s_Tailscale.empty() && Kit::Button(ICON_MD_CONTENT_COPY, "Copy Tailscale address", Kit::Style::Secondary, -1.f)) {
        ImGui::SetClipboardText(s_Tailscale.c_str());
        m_TailscaleCopied = true;
    }

    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopFriendsPanel", 0.f, std::max(S(200.f), ImGui::GetContentRegionAvail().y));
    Kit::Heading("Steam friends");
    DrawSteamFriends(s_Hosting);
    Kit::EndPanel();
    ImGui::EndChild();
}

// In a session with the partner.
void HitmanCoop::DrawTogether(const coop::SessionStatus& p_Status, bool p_InMission) {
    const Palette s_Palette = Colours(m_ColourBlind);
    coop::MsgPlayerState s_Ours;
    bool s_Waiting;
    int s_Ready;
    std::string s_Disguise;
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Ours = m_OverlayOurs;
        s_Waiting = m_OverlayWaiting;
        s_Ready = m_OverlayReady;
        s_Disguise = m_Overlay.partnerDisguise;
    }

    // How each is doing, in a few words.
    const auto Doing = [&](const coop::MsgPlayerState& p_State, bool p_Theirs, ImVec4& p_Colour) {
        p_Colour = Kit::c_Soft;

        if (p_Theirs && p_Status.peerBusy)
            return "Game is " + std::string(coop::LoadStageName(p_Status.peerBusyStage));

        if (p_Theirs && p_State.menu > 0)
            return "In " + std::string(MenuName(p_State.menu));

        if (!p_Status.synced)
            return std::string(!p_Theirs && p_InMission ? "In a mission" : p_Theirs && !p_Status.peerScene.Empty() ?
                "In " + coop::LocationDisplayName(p_Status.peerScene.Location()) : p_Theirs && !p_Status.hostScene.Empty() ?
                "In " + coop::LocationDisplayName(p_Status.hostScene.Location()) : "In the menus");

        const int s_Threat = std::min<int>(p_State.threat, coop::Threat_Count - 1);

        if (s_Threat > 0) {
            p_Colour = s_Threat >= coop::Threat_Hunted ? s_Palette.bad : Kit::c_Gold;
            std::string s_Word = c_ThreatNames[s_Threat];
            s_Word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s_Word[0])));
            return s_Word;
        }

        if (p_State.flags & coop::PlayerFlag_Trespassing) {
            p_Colour = Kit::c_Gold;
            return std::string("Trespassing");
        }

        if (p_Theirs && !s_Disguise.empty() && s_Disguise != "their suit")
            return "Disguised: " + s_Disguise;

        return std::string("Unnoticed");
    };

    const float s_Aside = AsideWidth(), s_Gap = S(28.f);
    BeginColumn("##CoopMain", ImGui::GetContentRegionAvail().x - s_Aside - s_Gap);
    DrawHeader(p_Status, p_InMission);

    const float s_Half = Share(2);
    ImVec4 s_Colour;
    std::string s_Line = Doing(s_Ours, false, s_Colour);
    DrawPlayerCard("you", m_NameBuffer[0] ? m_NameBuffer : "Agent", ImVec4(m_Colour[0], m_Colour[1], m_Colour[2], 1.f),
        p_Status.role == coop::SessionRole::Host ? "You, hosting" : "You", s_Line, s_Colour, s_Half);
    ImGui::SameLine();
    s_Line = Doing(p_Status.peerState, true, s_Colour);
    DrawPlayerCard("partner", p_Status.peerName, Kit::c_Partner, p_Status.role == coop::SessionRole::Host ? "Your partner" : "Your partner, hosting", s_Line, s_Colour, s_Half);
    Kit::Gap(18.f);

    // What to do next, until you are together (Freelancer says it by itself, below).
    bool s_Freelancer;
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Freelancer = coop::IsFreelancer(m_OverlayPlan.site) || coop::IsFreelancer(m_OverlayTheirPlan.site);
    }

    if (s_Waiting) {
        Kit::BeginPanel("##CoopWaitIn", 0.f, 0.f, &Kit::c_Gold);
        Kit::Body("%s is still loading. Your mission starts when they are in.", p_Status.peerName.c_str());

        if (Kit::Button(ICON_MD_PLAY_ARROW, "Start without them", Kit::Style::Primary))
            m_SkipWait = true;

        Kit::EndPanel();
        Kit::Gap(18.f);
    }
    else if (!p_Status.synced && !s_Freelancer) {
        const bool s_Client = p_Status.role == coop::SessionRole::Client;
        const coop::SceneDesc& s_Scene = s_Client ? p_Status.hostScene : p_Status.peerScene;
        Kit::BeginPanel("##CoopNext", 0.f, 0.f, &Kit::c_Gold);

        if (s_Scene.Empty())
            Kit::Heading("Pick a mission", s_Client ? "Your partner is hosting: wait for them to start one, then start any mission at the same location." :
                "Start any mission. Your partner then starts one at the same location and is taken into yours.");
        else {
            const std::string s_Place = coop::LocationDisplayName(s_Scene.Location());
            Kit::Heading((p_Status.peerName + " is in " + s_Place).c_str(), s_Scene.freelancer ?
                "That is their Freelancer. Travel to the same place from your own safehouse to meet them there." : s_Client ? (m_FollowHost ?
                "Start any mission at that location: you are taken into theirs." : "Start the same mission to join them.") :
                "Start a mission at that location, or wait for them to come back.");
        }

        Kit::EndPanel();
        Kit::Gap(18.f);
    }

    if (DrawFreelancer(p_Status))
        Kit::Gap(18.f);

    // Teamwork, each with its key.
    const auto Key = [](Hotkeys::Action p_Action) { return Hotkeys::Shown(Hotkeys::Get(p_Action)); };
    const bool s_Synced = p_Status.synced;
    Kit::Label("Teamwork");
    const float s_Third = Share(3);

    if (Kit::Action(ICON_MD_NEAR_ME, "Regroup", Key(Hotkeys::Action::Regroup), "Puts your 47 right behind your partner's (every 10 s at most).", s_Third, s_Synced))
        PushCommand({ Command::Kind::Regroup });

    ImGui::SameLine();

    if (Kit::Action(ICON_MD_MY_LOCATION, "Where are you?", Key(Hotkeys::Action::WhereAreYou), "Both name tags pulse for a few seconds.", s_Third, s_Synced))
        PushCommand({ Command::Kind::Ping });

    ImGui::SameLine();

    if (Kit::Action(ICON_MD_CALL_RECEIVED, "Come to me", Key(Hotkeys::Action::ComeHere), "Asks your partner to come to you.", s_Third, s_Synced))
        PushCommand({ Command::Kind::ComeHere });

    const float s_Two = Share(2);

    if (Kit::Action(ICON_MD_HOW_TO_REG, s_Ready == 2 ? "I'm ready!" : s_Ready == 1 ? "Asked: ready?" : "Ready check", Key(Hotkeys::Action::ReadyCheck),
            "Asks your partner if they're ready; or, when they asked, answers yes.", s_Two))
        PushCommand({ Command::Kind::ReadyCheck });

    ImGui::SameLine();

    if (Kit::Action(ICON_MD_TIMER, "3-2-1 countdown", Key(Hotkeys::Action::Countdown), "Reaches GO on both screens at the same moment: for a double hit.", s_Two))
        PushCommand({ Command::Kind::Countdown });

    Kit::Gap(18.f);
    Kit::Label("Signals over your head");
    const float s_Quarter = Share(Signal_Count);

    for (int i = 0; i < Signal_Count; ++i) {
        if (i > 0)
            ImGui::SameLine();

        if (Kit::Action(c_SignalIcons[i], c_SignalWords[i], Key(static_cast<Hotkeys::Action>(static_cast<int>(Hotkeys::Action::SignalOk) + i)),
                "Shows over your head on your partner's screen.", s_Quarter, s_Synced)) {
            Command s_Signal { Command::Kind::Signal };
            s_Signal.value = i;
            PushCommand(s_Signal);
        }
    }

    // What happened, in the space that is left.
    Kit::Gap(18.f);

    if (const float s_LeftH = ImGui::GetContentRegionAvail().y; s_LeftH > S(120.f)) {
        Kit::BeginPanel("##CoopLately", 0.f, s_LeftH);
        Kit::Label("Lately");
        Kit::Gap(4.f);
        DrawHistory();
        Kit::EndPanel();
    }

    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);

    // Beside it: the connection, how alike the two games are, and the way out.
    BeginColumn("##CoopAside", 0.f);
    Kit::BeginPanel("##CoopLink");
    {
        const std::string& s_Address = p_Status.peerAddress;
        const char* s_Via = s_Address.rfind("steam:", 0) == 0 ? "through Steam" : s_Address.rfind("relay", 0) == 0 ? "through the co-op server" : "directly";
        const int s_Bars = Bars(p_Status);
        const ImVec4 s_Link = s_Bars == 3 ? s_Palette.good : s_Bars == 2 ? Kit::c_Gold : s_Palette.bad;
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        const float s_W = ImGui::GetContentRegionAvail().x;
        char s_Ping[32];
        std::snprintf(s_Ping, sizeof(s_Ping), "%.0f ms", p_Status.stats.pingMs);
        Kit::DrawMid(s_List, Weight::Bold, Kit::c_Large, s_At.x, s_At.y + S(14.f), Kit::Col(Kit::c_Paper), "Connection");
        Kit::DrawMid(s_List, Weight::Bold, Kit::c_Large, s_At.x + s_W - Kit::TextWidth(Weight::Bold, Kit::c_Large, s_Ping), s_At.y + S(14.f), Kit::Col(s_Link), s_Ping);
        Kit::DrawSignal(s_List, ImVec2(s_At.x + s_W - Kit::TextWidth(Weight::Bold, Kit::c_Large, s_Ping) - S(36.f), s_At.y + S(3.f)), S(20.f), s_Bars, s_Link);
        ImGui::Dummy(ImVec2(s_W, S(28.f)));
        Kit::Caption("Connected %s. Loss %.1f%%, jitter %.0f ms.", s_Via, p_Status.stats.lossPercent, p_Status.stats.jitterMs);

        // The ping over the last minute.
        if (m_PingHistory.size() > 2) {
            const float s_H = S(64.f), s_Top = std::max(100.f, *std::max_element(m_PingHistory.begin(), m_PingHistory.end()) * 1.15f);
            const ImVec2 s_Min = ImGui::GetCursorScreenPos();
            std::vector<ImVec2> s_Points;

            for (size_t i = 0; i < m_PingHistory.size(); ++i)
                s_Points.push_back(ImVec2(s_Min.x + s_W * static_cast<float>(i) / static_cast<float>(m_PingHistory.size() - 1), s_Min.y + s_H * (1.f - m_PingHistory[i] / s_Top)));

            for (size_t i = 0; i + 1 < s_Points.size(); ++i)
                s_List->AddQuadFilled(s_Points[i], s_Points[i + 1], ImVec2(s_Points[i + 1].x, s_Min.y + s_H), ImVec2(s_Points[i].x, s_Min.y + s_H),
                    Kit::Col(ImVec4(s_Link.x, s_Link.y, s_Link.z, 0.12f)));

            s_List->AddPolyline(s_Points.data(), static_cast<int>(s_Points.size()), Kit::Col(s_Link), 0, std::max(1.5f, S(2.f)));
            ImGui::Dummy(ImVec2(s_W, s_H));
        }

        if (p_Status.congested)
            Kit::IconText(ICON_MD_WARNING, s_Palette.bad, "The connection is struggling: NPCs are sent less often.", Kit::c_Soft, Kit::c_Small);
    }
    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopSame");
    Kit::Heading("Your two games");

    if (p_Status.synced && p_Status.npcCheck.at > 0.0 && p_Status.npcCheck.compared > 0) {
        const auto& c = p_Status.npcCheck;
        const float s_Share = static_cast<float>(c.same + c.fewMetres) / static_cast<float>(c.compared);
        const ImVec4 s_Bar = c.outOfPlace == 0 ? s_Palette.good : s_Share > 0.9f ? Kit::c_Gold : s_Palette.bad;
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const float s_W = ImGui::GetContentRegionAvail().x, s_H = std::max(3.f, S(6.f));
        ImGui::GetWindowDrawList()->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + s_H), Kit::Col(Kit::White(0.14f)));
        ImGui::GetWindowDrawList()->AddRectFilled(s_At, ImVec2(s_At.x + s_W * s_Share, s_At.y + s_H), Kit::Col(s_Bar));
        ImGui::Dummy(ImVec2(s_W, s_H));
        Kit::Body("%zu of %zu characters in the same place", c.same + c.fewMetres, c.compared);
        Kit::Tooltip(c.worst.empty() ? "" : ("Furthest apart: " + c.worst).c_str());
    }
    else
        Kit::Caption("Compared every few seconds once you are in the same mission.");

    Kit::Caption("%s has HITMAN Co-op %s, game %s.", p_Status.peerName.c_str(), p_Status.peerModVersion.empty() ? "?" : p_Status.peerModVersion.c_str(),
        p_Status.peerGameVersion.empty() ? "?" : p_Status.peerGameVersion.c_str());
    Kit::EndPanel();
    Kit::Gap(18.f);

    if (Kit::Button(ICON_MD_LOGOUT, "Leave session", Kit::Style::Secondary, -1.f))
        PushCommand({ Command::Kind::Leave });

    if (p_Status.role == coop::SessionRole::Host) {
        if (!m_KickAsked) {
            if (Kit::Button(ICON_MD_PERSON_REMOVE, "Remove partner", Kit::Style::Ghost, -1.f))
                m_KickAsked = true;
        }
        else {
            Kit::Body("Send %s out of your session?", p_Status.peerName.c_str());
            const float s_W = Share(2);

            if (Kit::Button(nullptr, "Remove", Kit::Style::Danger, s_W)) {
                PushCommand({ Command::Kind::Kick });
                m_KickAsked = false;
            }

            ImGui::SameLine();

            if (Kit::Button(nullptr, "Keep", Kit::Style::Secondary, s_W))
                m_KickAsked = false;
        }
    }

    ImGui::EndChild();
}

// Both campaigns side by side, while either of you is in Freelancer. False (and nothing) otherwise.
bool HitmanCoop::DrawFreelancer(const coop::SessionStatus& p_Status) {
    coop::FreelancerPlan s_Mine, s_Theirs;
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Mine = m_OverlayPlan;
        s_Theirs = m_OverlayTheirPlan;
    }

    if (!coop::IsFreelancer(s_Mine.site) && !coop::IsFreelancer(s_Theirs.site))
        return false;

    const auto Where = [](const coop::FreelancerPlan& p_Plan) -> std::string {
        switch (p_Plan.site) {
            case coop::FreelancerSite::Safehouse: return p_Plan.destination.empty() ? "In the safehouse" : "Travelling to " + p_Plan.destination;
            case coop::FreelancerSite::Mission: return p_Plan.destination.empty() ? "On a mission" : "Mission: " + p_Plan.destination;
            case coop::FreelancerSite::Showdown: return p_Plan.destination.empty() ? "In a showdown" : "Showdown: " + p_Plan.destination;
            default: return "Not in Freelancer";
        }
    };
    const auto After = [](const coop::FreelancerPlan& p_Plan) -> std::string {
        if (!p_Plan.targets.empty())
            return std::to_string(p_Plan.targets.size()) + (p_Plan.targets.size() == 1 ? " target left" : " targets left");

        return p_Plan.suspects.empty() ? std::string() : std::to_string(p_Plan.suspects.size()) + " suspects";
    };
    const bool s_Same = s_Mine.site == s_Theirs.site && !s_Mine.destination.empty() && s_Mine.destination == s_Theirs.destination;
    const bool s_Apart = !s_Mine.destination.empty() && !s_Theirs.destination.empty() && !s_Same;
    Kit::BeginPanel("##CoopFreelancer", 0.f, 0.f, s_Same || p_Status.synced ? &Kit::c_Good : &Kit::c_Red);
    Kit::Heading("Freelancer", p_Status.synced ? "You are in it together. Each other's targets are marked, and either of you can take them out." :
        s_Same ? "Same destination. Travel when you are both ready." : s_Apart ? "Different destinations. Pick the same one on your maps to play together." :
        "Pick the same destination on both maps, then travel.");
    const float s_W = Share(2), s_H = S(84.f);

    for (int i = 0; i < 2; ++i) {
        const coop::FreelancerPlan& s_Plan = i ? s_Theirs : s_Mine;
        const ImVec4 s_Colour = i ? Kit::c_Partner : ImVec4(m_Colour[0], m_Colour[1], m_Colour[2], 1.f);

        if (i)
            ImGui::SameLine();

        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        std::string s_Under = s_Plan.campaign;

        if (const std::string s_After = After(s_Plan); !s_After.empty())
            s_Under += (s_Under.empty() ? "" : ", ") + s_After;

        Kit::DrawMid(s_List, Weight::Bold, 14.f, s_At.x, s_At.y + S(12.f), Kit::Col(s_Colour), i ? Kit::Upper(Kit::Fit(Weight::Bold, 14.f, p_Status.peerName, s_W * 0.8f)) : "YOU", 1.f);
        Kit::DrawMid(s_List, Weight::Bold, Kit::c_BodySize, s_At.x, s_At.y + S(38.f), Kit::Col(Kit::c_Paper), Kit::Fit(Weight::Bold, Kit::c_BodySize, Where(s_Plan), s_W));
        Kit::DrawMid(s_List, Weight::Regular, Kit::c_Small, s_At.x, s_At.y + S(64.f), Kit::Col(Kit::c_Muted), Kit::Fit(Weight::Regular, Kit::c_Small, s_Under, s_W));
        ImGui::Dummy(ImVec2(s_W, s_H));
    }

    Kit::EndPanel();
    return true;
}

// ---- Chat --------------------------------------------------------------------------------------------
void HitmanCoop::DrawChatTab(const coop::SessionStatus& p_Status) {
    const auto s_Lines = m_World.CopyChat();
    m_ChatSeen = m_World.PartnerChatCount(); // read now
    const double s_Now = Now();
    const bool s_Connected = p_Status.state == coop::SessionState::Connected;
    const float s_Aside = AsideWidth(), s_Gap = S(28.f);

    BeginColumn("##CoopMain", ImGui::GetContentRegionAvail().x - s_Aside - s_Gap);
    const float s_InputH = std::round(S(46.f)) + ImGui::GetStyle().ItemSpacing.y;
    Kit::BeginPanel("##CoopChatLog", 0.f, ImGui::GetContentRegionAvail().y - s_InputH);

    if (s_Lines.empty()) {
        Kit::Heading(s_Connected ? "Say hello" : "Nobody to talk to yet", s_Connected ? "Your messages show on your partner's screen while you play." :
            "Chat opens when your partner is connected.");
    }

    for (const auto& s_Line : s_Lines) {
        // Theirs on the left, yours on the right, each as wide as its words.
        const float s_All = ImGui::GetContentRegionAvail().x, s_Pad = S(16.f), s_MaxW = s_All * 0.72f - s_Pad * 2.f;
        const float s_W = std::min(s_MaxW, Kit::TextWidth(Weight::Regular, Kit::c_BodySize, s_Line.text)) + 1.f;
        const float s_H = Kit::DrawWrapped(nullptr, Weight::Regular, Kit::c_BodySize, ImVec2(0, 0), s_W, 0, s_Line.text);
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const std::string s_Who = (s_Line.ours ? "You" : p_Status.peerName) + "   " + (s_Now - s_Line.time < 60.0 ? "now" : Clock(s_Now - s_Line.time) + " ago");
        const float s_WhoW = Kit::TextWidth(Weight::Medium, Kit::c_Label, s_Who);
        const float s_BoxW = s_W + s_Pad * 2.f, s_X = s_Line.ours ? s_At.x + s_All - s_BoxW : s_At.x, s_Top = s_At.y + S(22.f);
        const ImVec4 s_Colour = s_Line.ours ? ImVec4(m_Colour[0], m_Colour[1], m_Colour[2], 1.f) : Kit::c_Partner;
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        Kit::Draw(s_List, Weight::Medium, Kit::c_Label, ImVec2(s_Line.ours ? s_At.x + s_All - s_WhoW : s_At.x, s_At.y), Kit::Col(Kit::c_Muted), s_Who);
        s_List->AddRectFilled(ImVec2(s_X, s_Top), ImVec2(s_X + s_BoxW, s_Top + s_H + S(20.f)), Kit::Col(ImVec4(s_Colour.x, s_Colour.y, s_Colour.z, 0.13f)));
        s_List->AddRectFilled(ImVec2(s_Line.ours ? s_X + s_BoxW - S(3.f) : s_X, s_Top), ImVec2(s_Line.ours ? s_X + s_BoxW : s_X + S(3.f), s_Top + s_H + S(20.f)), Kit::Col(s_Colour));
        Kit::DrawWrapped(s_List, Weight::Regular, Kit::c_BodySize, ImVec2(s_X + s_Pad, s_Top + S(10.f)), s_W, Kit::Col(Kit::c_Paper), s_Line.text);
        ImGui::Dummy(ImVec2(s_All, S(22.f) + s_H + S(20.f)));
        Kit::Gap(14.f);
    }

    // A new line (by when it was written: the log keeps its last lines only, so its length stops
    // changing once full and new messages didn't scroll into view).
    const double s_Last = s_Lines.empty() ? 0.0 : s_Lines.back().time;

    if (s_Last != m_ChatLastShown)
        ImGui::SetScrollHereY(1.f);

    m_ChatLastShown = s_Last;
    Kit::EndPanel();

    ImGui::BeginDisabled(!s_Connected);
    const float s_SendW = std::round(S(130.f));
    const bool s_Enter = Kit::Field("##CoopChat", s_Connected ? "Message" : "Not connected", m_ChatBuffer, sizeof(m_ChatBuffer),
        ImGui::GetContentRegionAvail().x - s_SendW - ImGui::GetStyle().ItemSpacing.x, ImGuiInputTextFlags_EnterReturnsTrue);

    if (s_Enter)
        ImGui::SetKeyboardFocusHere(-1);

    ImGui::SameLine();

    if ((Kit::Button(ICON_MD_SEND, "Send", Kit::Style::Primary, s_SendW, s_Connected && m_ChatBuffer[0]) || s_Enter) && m_ChatBuffer[0]) {
        PushCommand({ Command::Kind::Chat, m_ChatBuffer });
        m_ChatBuffer[0] = '\0';
    }

    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);

    BeginColumn("##CoopAside", 0.f);
    Kit::BeginPanel("##CoopQuick");
    Kit::Heading("Quick messages", "Sent with one click, or with a key while you play.");

    for (int i = 0; i < 8; ++i) {
        const std::string s_Text = m_QuickBuffers[i][0] ? m_QuickBuffers[i] : c_DefaultQuickMessages[i];
        ImGui::PushID(i);

        if (Kit::Action(ICON_MD_CHAT_BUBBLE_OUTLINE, s_Text.c_str(), Hotkeys::Shown(Hotkeys::Get(static_cast<Hotkeys::Action>(static_cast<int>(Hotkeys::Action::Quick1) + i))),
                nullptr, ImGui::GetContentRegionAvail().x, s_Connected))
            PushCommand({ Command::Kind::QuickChat, s_Text });

        ImGui::PopID();
    }

    Kit::EndPanel();
    Kit::Gap(18.f);

    if (!s_Lines.empty() && Kit::Button(ICON_MD_DELETE_SWEEP, "Clear chat", Kit::Style::Ghost, -1.f))
        m_World.ClearChat();

    ImGui::EndChild();
}

// ---- Mission -----------------------------------------------------------------------------------------
void HitmanCoop::DrawStats(const coop::PlayerStats& p_Ours, const coop::PlayerStats* p_Theirs, const std::string& p_Partner) {
    static constexpr struct {
        const char* name;
        uint16_t coop::PlayerStats::*field;
    } c_Rows[] = {
        { "Targets eliminated", &coop::PlayerStats::targets }, { "Other kills", &coop::PlayerStats::nonTargetKills }, { "Knocked out", &coop::PlayerStats::knockouts },
        { "Times spotted", &coop::PlayerStats::spotted }, { "Bodies found", &coop::PlayerStats::bodiesFound }, { "Caught on camera", &coop::PlayerStats::recorded },
        { "Challenges", &coop::PlayerStats::challenges },
    };
    const ImVec4 s_Mine(m_Colour[0], m_Colour[1], m_Colour[2], 1.f);
    const float s_W = ImGui::GetContentRegionAvail().x, s_Mid = s_W * 0.5f, s_Num = S(64.f);
    ImDrawList* s_List = ImGui::GetWindowDrawList();
    ImVec2 s_At = ImGui::GetCursorScreenPos();
    const std::string s_You = Kit::Fit(Weight::Bold, 18.f, m_NameBuffer[0] ? m_NameBuffer : "You", s_W * 0.4f);
    const std::string s_Them = Kit::Fit(Weight::Bold, 18.f, p_Partner.empty() ? "Partner" : p_Partner, s_W * 0.4f);
    Kit::DrawMid(s_List, Weight::Bold, 18.f, s_At.x, s_At.y + S(12.f), Kit::Col(s_Mine), s_You);
    Kit::DrawMid(s_List, Weight::Bold, 18.f, s_At.x + s_W - Kit::TextWidth(Weight::Bold, 18.f, s_Them), s_At.y + S(12.f), Kit::Col(Kit::c_Partner), s_Them);
    ImGui::Dummy(ImVec2(s_W, S(26.f)));
    Kit::Rule();

    for (const auto& s_Row : c_Rows) {
        s_At = ImGui::GetCursorScreenPos();
        const float s_H = S(50.f), s_Y = s_At.y + S(18.f), s_BarY = s_At.y + S(40.f), s_BarH = std::max(2.f, S(4.f));
        const int a = p_Ours.*s_Row.field, b = p_Theirs ? p_Theirs->*s_Row.field : 0, s_Most = std::max(1, std::max(a, b));
        const std::string s_A = std::to_string(a), s_B = p_Theirs ? std::to_string(b) : "-";
        Kit::DrawMid(s_List, Weight::Black, 24.f, s_At.x, s_Y, Kit::Col(a ? Kit::c_Paper : Kit::c_Faint), s_A);
        Kit::DrawMid(s_List, Weight::Black, 24.f, s_At.x + s_W - Kit::TextWidth(Weight::Black, 24.f, s_B), s_Y, Kit::Col(b ? Kit::c_Paper : Kit::c_Faint), s_B);
        const std::string s_Name = Kit::Fit(Weight::Regular, 18.f, s_Row.name, s_W - s_Num * 2.f);
        Kit::DrawMid(s_List, Weight::Regular, 18.f, s_At.x + s_Mid - Kit::TextWidth(Weight::Regular, 18.f, s_Name) * 0.5f, s_Y, Kit::Col(Kit::c_Soft), s_Name);
        // Two bars growing from the middle.
        const float s_Reach = s_Mid - S(3.f);
        s_List->AddRectFilled(ImVec2(s_At.x, s_BarY), ImVec2(s_At.x + s_Reach, s_BarY + s_BarH), Kit::Col(Kit::White(0.08f)));
        s_List->AddRectFilled(ImVec2(s_At.x + s_W - s_Reach, s_BarY), ImVec2(s_At.x + s_W, s_BarY + s_BarH), Kit::Col(Kit::White(0.08f)));
        s_List->AddRectFilled(ImVec2(s_At.x + s_Reach - s_Reach * a / s_Most, s_BarY), ImVec2(s_At.x + s_Reach, s_BarY + s_BarH), Kit::Col(s_Mine));
        s_List->AddRectFilled(ImVec2(s_At.x + s_W - s_Reach, s_BarY), ImVec2(s_At.x + s_W - s_Reach + s_Reach * b / s_Most, s_BarY + s_BarH), Kit::Col(Kit::c_Partner));
        ImGui::Dummy(ImVec2(s_W, s_H));
    }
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
    const float s_Aside = AsideWidth(), s_Gap = S(28.f);
    BeginColumn("##CoopMain", ImGui::GetContentRegionAvail().x - s_Aside - s_Gap);
    Kit::BeginPanel("##CoopStats");
    Kit::Heading("This mission");
    DrawStats(s_Ours.stats, s_Theirs ? &p_Status.peerState.stats : nullptr, p_Status.peerName);
    Kit::EndPanel();
    Kit::Gap(18.f);
    const std::string s_Broken = coop::GameEvents::SilentAssassinBroken(s_Ours, s_Theirs ? p_Status.peerState : coop::MsgPlayerState {});

    if (m_Rated) {
        Kit::BeginPanel("##CoopSa", 0.f, 0.f, s_Broken.empty() ? &s_Palette.good : &Kit::c_Gold);
        Kit::IconText(s_Broken.empty() ? ICON_MD_STAR : ICON_MD_STAR_BORDER, s_Broken.empty() ? s_Palette.good : Kit::c_Gold,
            (s_Broken.empty() ? std::string("Silent Assassin as a team: on track") : "Silent Assassin as a team is gone: " + s_Broken).c_str(), Kit::c_Paper);
        Kit::Caption("Worked out from both games. The game's own score is what counts.");
        Kit::EndPanel();
    }

    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);

    BeginColumn("##CoopAside", 0.f);
    Kit::BeginPanel("##CoopRecord");
    Kit::Heading("Your co-op record");
    {
        const auto Number = [](const std::string& p_Value, const char* p_Name, float p_Width) {
            const ImVec2 s_At = ImGui::GetCursorScreenPos();
            ImDrawList* s_List = ImGui::GetWindowDrawList();
            Kit::DrawMid(s_List, Weight::Black, 34.f, s_At.x, s_At.y + S(20.f), Kit::Col(Kit::c_Paper), Kit::Fit(Weight::Black, 34.f, p_Value, p_Width));
            Kit::DrawMid(s_List, Weight::Regular, 16.f, s_At.x, s_At.y + S(50.f), Kit::Col(Kit::c_Muted), Kit::Fit(Weight::Regular, 16.f, p_Name, p_Width));
            ImGui::Dummy(ImVec2(p_Width, S(68.f)));
        };
        const float s_W = Share(3);
        Number(std::to_string(s_Record.missions), "missions", s_W);
        ImGui::SameLine();
        Number(std::to_string(s_Record.silentAssassins), "Silent Assassin", s_W);
        ImGui::SameLine();
        Number(std::to_string(static_cast<int>(s_Record.seconds / 3600.0)) + " h", "together", s_W);
        Number(std::to_string(s_Record.targets), "targets", s_W);
        ImGui::SameLine();
        Number(std::to_string(s_Record.kills), "kills", s_W);
        ImGui::SameLine();
        Number(std::to_string(s_Record.knockouts), "knock-outs", s_W);
    }
    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopLog", 0.f, std::max(S(200.f), ImGui::GetContentRegionAvail().y));
    Kit::Heading("What happened");
    DrawHistory();
    Kit::EndPanel();
    ImGui::EndChild();
}

void HitmanCoop::DrawHistory() {
    const auto s_History = m_World.CopyHistory();
    const double s_Now = Now();
    const Palette s_Palette = Colours(m_ColourBlind);

    if (s_History.empty())
        Kit::Caption("Nothing yet.");

    for (auto s_It = s_History.rbegin(); s_It != s_History.rend(); ++s_It) {
        const bool s_Bad = s_It->kind == SdkWorld::ToastKind::Warning;
        const ImVec4 s_Colour = s_Bad ? s_Palette.bad : s_It->kind == SdkWorld::ToastKind::Partner ? Kit::c_Partner : s_It->kind == SdkWorld::ToastKind::Chat ? c_Chat : Kit::c_Muted;
        const char* s_Icon = s_Bad ? ICON_MD_WARNING : s_It->kind == SdkWorld::ToastKind::Partner ? ICON_MD_PERSON : s_It->kind == SdkWorld::ToastKind::Chat ?
            ICON_MD_CHAT : ICON_MD_INFO;
        Kit::IconText(s_Icon, s_Colour, (s_It->text + (s_It->count > 1 ? "  x" + std::to_string(s_It->count) : "") + "  (" + Clock(s_Now - s_It->time) + ")").c_str(),
            Kit::c_Soft, Kit::c_Small);
    }
}

// ---- Settings ----------------------------------------------------------------------------------------
void HitmanCoop::DrawSettingsTab() {
    static constexpr struct {
        const char* icon;
        const char* name;
    } c_Groups[] = { { ICON_MD_GROUPS, "Playing together" }, { ICON_MD_CASINO, "Freelancer" }, { ICON_MD_DASHBOARD, "HUD" }, { ICON_MD_PERSON_PIN_CIRCLE, "Partner and marks" },
        { ICON_MD_NOTIFICATIONS, "Notifications" }, { ICON_MD_CHAT, "Quick messages" }, { ICON_MD_LAN, "Connection" }, { ICON_MD_BUG_REPORT, "Bug reports" } };
    bool s_Changed = false;
    m_SettingsGroup = std::clamp(m_SettingsGroup, 0, static_cast<int>(std::size(c_Groups)) - 1);

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, std::round(S(4.f))));
    BeginColumn("##CoopGroups", std::min(S(330.f), ImGui::GetContentRegionAvail().x * 0.28f));

    for (int i = 0; i < static_cast<int>(std::size(c_Groups)); ++i)
        if (Kit::SideItem(c_Groups[i].icon, c_Groups[i].name, m_SettingsGroup == i))
            m_SettingsGroup = i;

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::SameLine(0.f, S(36.f));
    ImGui::PushID(m_SettingsGroup); // each group scrolls by itself
    BeginColumn("##CoopRows", 0.f);
    Kit::Text(Weight::Black, Kit::c_Title, Kit::c_Paper, "%s", c_Groups[m_SettingsGroup].name);
    Kit::Gap(12.f);

    switch (m_SettingsGroup) {
        case 0:
            s_Changed |= Kit::RowToggle("Follow the host", "Starting a mission at the host's location takes you into theirs.", &m_FollowHost);
            s_Changed |= Kit::RowToggle("Start together", "Holds your mission until your partner has loaded in, up to 90 seconds.", &m_WaitForPartner);
            s_Changed |= Kit::RowToggle("Pause together", "Your partner's pause menu pauses your game too.", &m_PauseTogether);
            s_Changed |= Kit::RowToggle("Keep playing while they read the map", "The map, notebook and phone don't pause your game.", &m_MapNoPause, m_PauseTogether);

            if (Kit::RowButton("Pause screen", "How it looks when your partner pauses.", ICON_MD_VISIBILITY, "Preview", m_PauseTogether))
                m_PausePreviewUntil = Now() + 6.0;

            s_Changed |= Kit::RowToggle("Reconnect automatically", "When the connection drops.", &m_AutoReconnect);
            s_Changed |= Kit::RowToggle("Sounds", "For your partner's messages, marks and warnings.", &m_Sounds);
            break;
        case 1:
            DrawFreelancerSettings(s_Changed);
            break;
        case 2: {
            static constexpr const char* c_Corners[] = { "Top right", "Top left", "Bottom right", "Bottom left" };
            static constexpr const char* c_Ranges[] = { "25 m", "50 m", "100 m" };
            s_Changed |= Kit::RowSlider("Menu size", "This menu's text and everything in it.", &m_WindowScale, 0.8f, 1.6f, "%.2fx", 0.05f);
            s_Changed |= Kit::RowToggle("Co-op HUD", "Your partner's name, ping and what they are up to.", &m_ShowHud);
            s_Changed |= Kit::RowChoice("HUD position", nullptr, &m_HudCorner, c_Corners, 4, m_ShowHud);
            s_Changed |= Kit::RowSlider("HUD size", nullptr, &m_HudScale, 0.75f, 1.75f, "%.2fx", 0.05f);
            s_Changed |= Kit::RowSlider("HUD background", nullptr, &m_HudOpacity, 0.f, 1.f, "%.2f", 0.05f, m_ShowHud);
            s_Changed |= Kit::RowToggle("Radar", nullptr, &m_ShowRadar);
            s_Changed |= Kit::RowChoice("Radar range", nullptr, &m_RadarRange, c_Ranges, 3, m_ShowRadar);
            s_Changed |= Kit::RowSlider("Radar size", nullptr, &m_RadarSize, 0.6f, 2.f, "%.1fx", 0.1f, m_ShowRadar);
            s_Changed |= Kit::RowToggle("Show targets on the radar", "An easier game: red rings where the targets are.", &m_TargetAssist, m_ShowRadar);
            s_Changed |= Kit::RowToggle("Compass", "A strip along the top of the screen.", &m_ShowCompass);
            s_Changed |= Kit::RowToggle("Colour-blind friendly", "Blue and orange instead of green and red.", &m_ColourBlind);
            s_Changed |= Kit::RowToggle("Distances in feet", nullptr, &m_Feet);
            break;
        }
        case 3: {
            Kit::RowBegin("Your colour", "Your name tag, marks and radar dot on your partner's screen.", 40.f);
            {
                const float s_W = std::min(S(330.f), ImGui::GetContentRegionAvail().x);
                Kit::PushFont(Weight::Regular, Kit::c_BodySize);
                ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x + s_W - S(110.f), ImGui::GetCursorScreenPos().y));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(8.f), S(8.f)));

                if (ImGui::ColorButton("##colour", ImVec4(m_Colour[0], m_Colour[1], m_Colour[2], 1.f), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha,
                        ImVec2(S(110.f), S(40.f))))
                    ImGui::OpenPopup("##pick");

                if (ImGui::BeginPopup("##pick")) {
                    ImGui::SetNextItemWidth(S(280.f));
                    s_Changed |= ImGui::ColorPicker3("##picker", m_Colour, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoSidePreview);
                    ImGui::EndPopup();
                }

                ImGui::PopStyleVar();
                Kit::PopFont();
            }
            Kit::RowEnd();
            s_Changed |= Kit::RowToggle("Name over their head", nullptr, &m_ShowNameTag);
            s_Changed |= Kit::RowToggle("Partner in Instinct", "They glow purple through walls, the way the game shows its targets.", &m_ShowSilhouette);
            s_Changed |= Kit::RowToggle("Instinct is a toggle", "Turn on if your game options have Instinct on toggle, not hold.", &m_World.m_InstinctToggle);
            s_Changed |= Kit::RowToggle("Marks", "Points you place for each other with the mark key.", &m_ShowMarks);
            s_Changed |= Kit::RowSliderInt("Marks at once", nullptr, &m_MaxMarks, 1, 3, "%d");
            s_Changed |= Kit::RowSliderInt("Marks last", nullptr, &m_MarkSeconds, 10, 120, "%d s", 5);
            s_Changed |= Kit::RowSlider("Name and mark size", nullptr, &m_OverlayScale, 0.75f, 2.f, "%.2fx", 0.05f);
            break;
        }
        case 4:
            s_Changed |= Kit::RowToggle("Notifications", nullptr, &m_ShowToasts);
            s_Changed |= Kit::RowSlider("On screen for", nullptr, &m_ToastSeconds, 3.f, 20.f, "%.0f s", 1.f, m_ShowToasts);
            s_Changed |= Kit::RowToggle("Kills and knock-outs", "Your partner's.", &m_ToastKillFeed, m_ShowToasts);
            s_Changed |= Kit::RowToggle("Challenges", "Your partner's.", &m_ToastChallenges, m_ShowToasts);
            s_Changed |= Kit::RowToggle("Alerts", "When your partner is spotted or hunted.", &m_ToastAlerts, m_ShowToasts);
            s_Changed |= Kit::RowToggle("Chat messages", nullptr, &m_ToastChat, m_ShowToasts);
            break;
        case 5:
            for (int i = 0; i < 8; ++i) {
                const std::string s_Key = Hotkeys::Shown(Hotkeys::Get(static_cast<Hotkeys::Action>(static_cast<int>(Hotkeys::Action::Quick1) + i)));
                s_Changed |= Kit::RowField(("Message " + std::to_string(i + 1)).c_str(), s_Key.empty() ? "No key" : ("Key: " + s_Key).c_str(), m_QuickBuffers[i],
                    sizeof(m_QuickBuffers[i]));
            }

            if (Kit::RowButton("Standard messages", "Puts all eight back as they came.", ICON_MD_RESTART_ALT, "Reset")) {
                for (int i = 0; i < 8; ++i)
                    strncpy_s(m_QuickBuffers[i], c_DefaultQuickMessages[i], _TRUNCATE);

                s_Changed = true;
            }
            break;
        case 6: {
            static constexpr const char* c_Quality[] = { "Low", "Normal", "High" };
            s_Changed |= Kit::RowChoice("NPC detail", "How much of the NPCs' movement you send. Low for slow connections, High for a home network.", &m_SyncQuality, c_Quality, 3);
            s_Changed |= Kit::RowToggle("Streamer mode", "Hides join codes and addresses.", &m_Streamer);
            s_Changed |= Kit::RowToggle("Copy my join code", "To the clipboard, as soon as you host.", &m_AutoCopyCode);
            s_Changed |= Kit::RowField("Co-op server", "Hands out join codes (host[:port]). Empty: direct connections only.", m_RelayBuffer, sizeof(m_RelayBuffer),
                m_Streamer ? ImGuiInputTextFlags_Password : 0);
            const float s_W = Kit::RowBegin("Direct port", "UDP, for direct connections (1024 to 65535).", 46.f);
            char s_Port[8];
            std::snprintf(s_Port, sizeof(s_Port), "%d", m_Port);

            if (Kit::Field("##port", "", s_Port, sizeof(s_Port), s_W, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue)) {
                m_Port = std::clamp(std::atoi(s_Port), 1024, 65535);
                s_Changed = true;
            }

            Kit::RowEnd();
            break;
        }
        default: {
            static constexpr const char* c_Levels[] = { "Errors only", "Warnings", "Normal", "Verbose", "Everything" };

            if (Kit::RowChoice("Log detail", "Verbose adds why things happened. Everything is very large: only for chasing one bug.", &m_LogLevel, c_Levels, 5)) {
                CoopLog::SetLevel(static_cast<coop::LogLevel>(m_LogLevel));
                CoopLog::Fmt(coop::LogLevel::Info, "log", "log level now %s", coop::LogLevelName(static_cast<coop::LogLevel>(m_LogLevel)));
                s_Changed = true;
            }

            if (bool s_Debug = m_ShowDebug; Kit::RowToggle("Sync details on screen", "Numbers about the connection and what differed. Good to have in a screenshot.", &s_Debug)) {
                m_ShowDebug = s_Debug;
                s_Changed = true;
            }

            if (bool s_Record = m_RecordSessions; Kit::RowToggle("Record sessions",
                    "What the two games tell each other, from your next session. Names and chat are in it; it stays on this PC (mods\\HitmanCoop-recordings).", &s_Record)) {
                m_RecordSessions = s_Record;
                s_Changed = true;
            }

            if (Kit::RowToggle("Addresses in the log", "Off: written as 203.0.x.x, safe to post publicly.", &m_LogAddresses)) {
                CoopLog::SetShowAddresses(m_LogAddresses);
                s_Changed = true;
            }

            Kit::Gap(12.f);
            Kit::Caption("The log is mods\\HitmanCoop.log, the last session's is HitmanCoop-previous.log. About > Save bug report collects everything.");
            break;
        }
    }

    ImGui::EndChild();
    ImGui::PopID();

    if (s_Changed) {
        ApplySettings();
        SaveSettings();
    }
}

void HitmanCoop::DrawFreelancerSettings(bool& p_Changed) {
    p_Changed |= Kit::RowToggle("Show your partner's targets", "On the radar, and over their heads when near or in Instinct. Taking one out counts for your partner.", &m_PartnerTargets);
    p_Changed |= Kit::RowToggle("Everyone gets their own loot", "What your partner picks up stays in your game too, so nobody misses out on Merces or gear. Off: things are shared, as in the campaign.", &m_OwnLoot);
    p_Changed |= Kit::RowToggle("Same campaign as the host", "Experimental. The next campaigns you generate are made from the host's numbers, so you both get the same "
        "syndicates, places and targets. Campaigns you already have stay as they are.", &m_SameCampaign);
    Kit::Gap(12.f);
    Kit::Caption("Each of you plays your own Freelancer: your progress, Merces, tools and losses stay yours, and nothing of your partner's ever changes them.");
}

// ---- Controls ----------------------------------------------------------------------------------------
void HitmanCoop::DrawHotkeysTab() {
    bool s_Changed = false;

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

    // One group under the other, in two columns filled evenly.
    const auto Rows = [&](int p_From, int p_To) {
        const char* s_Group = "";

        for (int i = p_From; i < p_To; ++i) {
            const auto s_Action = static_cast<Hotkeys::Action>(i);
            const auto& s_Info = Hotkeys::Describe(s_Action);

            if (std::strcmp(s_Group, s_Info.group) != 0) {
                if (*s_Group)
                    Kit::Gap(18.f);

                s_Group = s_Info.group;
                Kit::Label(s_Group);
                Kit::Gap(2.f);
            }

            std::string s_Name = s_Info.name;

            if (s_Action >= Hotkeys::Action::Quick1 && s_Action <= Hotkeys::Action::Quick8) {
                const int s_Index = i - static_cast<int>(Hotkeys::Action::Quick1);
                s_Name = "\"" + std::string(m_QuickBuffers[s_Index][0] ? m_QuickBuffers[s_Index] : c_DefaultQuickMessages[s_Index]) + "\"";
            }

            const float s_W = ImGui::GetContentRegionAvail().x - S(4.f), s_H = std::round(S(52.f)), s_Small = std::round(S(36.f));
            const ImVec2 s_At = ImGui::GetCursorScreenPos();
            const float s_Mid = s_At.y + s_H * 0.5f;
            const bool s_Waiting = m_Capturing == i;
            ImDrawList* s_List = ImGui::GetWindowDrawList();
            const std::string s_Key = Hotkeys::Shown(Hotkeys::Get(s_Action));
            const std::string s_Shown = s_Waiting ? "Press a key" : s_Key.empty() ? "None" : s_Key;
            const float s_KeyW = std::max(S(120.f), Kit::TextWidth(Weight::Bold, 16.f, Kit::Upper(s_Shown)) + S(28.f));
            ImGui::PushID(i);
            s_List->AddRectFilled(s_At, ImVec2(s_At.x + s_W, s_At.y + s_H), Kit::Col(Kit::White(0.05f)));
            const float s_KeyX = s_At.x + s_W - s_Small * 2.f - S(20.f) - s_KeyW;
            Kit::DrawMid(s_List, Weight::Regular, 19.f, s_At.x + S(18.f), s_Mid, Kit::Col(Kit::c_Paper), Kit::Fit(Weight::Regular, 19.f, s_Name, s_KeyX - s_At.x - S(30.f)));

            // The key itself is the button: click it, press the new one.
            ImGui::SetCursorScreenPos(ImVec2(s_KeyX, std::round(s_Mid - s_Small * 0.5f)));

            if (ImGui::InvisibleButton("##key", ImVec2(s_KeyW, s_Small))) {
                m_Capturing = i;
                Hotkeys::BeginCapture();
            }

            const float s_Lit = Kit::Ease(ImGui::GetItemID(), ImGui::IsItemHovered());
            const ImVec4 s_Fill = s_Waiting ? Kit::c_Gold : s_Clash[i] ? Kit::c_Red : Kit::Mix(Kit::White(s_Key.empty() ? 0.06f : 0.14f), Kit::c_Paper, s_Lit);
            const ImVec4 s_Ink = s_Waiting ? Kit::c_Ink : Kit::Mix(s_Key.empty() ? Kit::c_Faint : Kit::c_Paper, s_Clash[i] ? Kit::c_Paper : Kit::c_Ink, s_Lit);
            s_List->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), Kit::Col(s_Fill), S(4.f));
            const std::string s_Caps = Kit::Upper(s_Shown);
            Kit::DrawMid(s_List, Weight::Bold, 16.f, s_KeyX + (s_KeyW - Kit::TextWidth(Weight::Bold, 16.f, s_Caps)) * 0.5f, s_Mid, Kit::Col(s_Ink), s_Caps);
            Kit::Tooltip(s_Clash[i] ? "Two actions have this key. Click to change it." : "Click, then press the new key. Hold Ctrl, Shift or Alt for a combination.");

            ImGui::SetCursorScreenPos(ImVec2(s_At.x + s_W - s_Small * 2.f - S(12.f), std::round(s_Mid - s_Small * 0.5f)));

            if (Kit::IconButton(ICON_MD_RESTART_ALT, "default", "Back to the standard key", true, 36.f)) {
                Hotkeys::Bind s_Bind;
                Hotkeys::Parse(s_Info.fallback, s_Bind);
                Hotkeys::Set(s_Action, s_Bind);
                s_Changed = true;
            }

            ImGui::SetCursorScreenPos(ImVec2(s_At.x + s_W - s_Small - S(8.f), std::round(s_Mid - s_Small * 0.5f)));

            if (Kit::IconButton(ICON_MD_CLOSE, "clear", "No key", !s_Key.empty(), 36.f)) {
                Hotkeys::Set(s_Action, {});
                s_Changed = true;
            }

            ImGui::PopID();
            Kit::Advance(s_At, ImVec2(s_W, s_H), 3.f);
        }
    };

    // Split where a group ends, nearest the middle.
    int s_Split = Hotkeys::c_Count;

    for (int i = 1; i < Hotkeys::c_Count; ++i)
        if (std::strcmp(Hotkeys::Describe(static_cast<Hotkeys::Action>(i)).group, Hotkeys::Describe(static_cast<Hotkeys::Action>(i - 1)).group) != 0 &&
            std::abs(i - Hotkeys::c_Count / 2) < std::abs(s_Split - Hotkeys::c_Count / 2))
            s_Split = i;

    const float s_Bar = std::round(S(46.f)) + ImGui::GetStyle().ItemSpacing.y * 2.f;
    BeginColumn("##CoopKeys", 0.f, ImGui::GetContentRegionAvail().y - s_Bar);
    const float s_Gap = S(36.f), s_W = std::floor((ImGui::GetContentRegionAvail().x - s_Gap) * 0.5f);
    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::BeginChild("##left", ImVec2(s_W, 0.f), ImGuiChildFlags_AutoResizeY);
    Rows(0, s_Split);
    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);
    ImGui::BeginChild("##right", ImVec2(s_W, 0.f), ImGuiChildFlags_AutoResizeY);
    Rows(s_Split, Hotkeys::c_Count);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::EndGroup();
    ImGui::EndChild();
    Kit::Gap(10.f);

    if (Kit::Button(m_Hotkeys ? ICON_MD_CHECK_BOX : ICON_MD_CHECK_BOX_OUTLINE_BLANK, m_Hotkeys ? "Keys are on##hotkeys" : "Keys are off##hotkeys")) {
        m_Hotkeys = !m_Hotkeys;
        s_Changed = true;
    }

    ImGui::SameLine();

    if (Kit::Button(ICON_MD_RESTART_ALT, "Reset all")) {
        Hotkeys::ResetAll();
        m_Capturing = -1;
        s_Changed = true;
    }

    ImGui::SameLine(0.f, S(20.f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(13.f));
    Kit::Caption("Number pad keys need Num Lock on.");

    if (s_Changed) {
        ApplySettings();
        SaveSettings();
    }
}

// ---- About -------------------------------------------------------------------------------------------
void HitmanCoop::DrawAboutTab(const coop::SessionStatus& p_Status) {
    const float s_Aside = AsideWidth(), s_Gap = S(28.f);
    BeginColumn("##CoopMain", ImGui::GetContentRegionAvail().x - s_Aside - s_Gap);
    Kit::BeginPanel("##CoopWho", 0.f, 0.f, &Kit::c_Red);
    Kit::Text(Weight::Black, Kit::c_Title, Kit::c_Paper, "HITMAN Co-op %s", c_ModVersion);
    Kit::Body("Created by %s", c_Author);
    Kit::Caption("A fan-made two-player mod for HITMAN World of Assassination. It isn't made, endorsed or supported by IO Interactive. Use it at your own risk.");
    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopHow");
    Kit::Heading("How to play");
    static constexpr const char* c_Steps[] = {
        "One of you hosts: invite a Steam friend, or read out the join code.",
        "The other accepts the invite, or types the code and joins.",
        "The host starts a mission. The other starts any mission at the same location and is taken into it.",
        "Mark things for each other, chat, and use the signals. Every key is under Controls.",
    };

    for (size_t i = 0; i < std::size(c_Steps); ++i) {
        const ImVec2 s_At = ImGui::GetCursorScreenPos();
        const float s_X = S(46.f), s_W = ImGui::GetContentRegionAvail().x - s_X;
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        const float s_H = Kit::DrawWrapped(s_List, Weight::Regular, Kit::c_BodySize, ImVec2(s_At.x + s_X, s_At.y + S(4.f)), s_W, Kit::Col(Kit::c_Soft), c_Steps[i]);
        const std::string s_Number = std::to_string(i + 1);
        s_List->AddRectFilled(s_At, ImVec2(s_At.x + S(30.f), s_At.y + S(30.f)), Kit::Col(Kit::c_Red));
        Kit::DrawMid(s_List, Weight::Black, 18.f, s_At.x + (S(30.f) - Kit::TextWidth(Weight::Black, 18.f, s_Number)) * 0.5f, s_At.y + S(15.f), Kit::Col(Kit::c_Paper), s_Number);
        ImGui::Dummy(ImVec2(s_X + s_W, std::max(S(30.f), s_H + S(4.f))));
        Kit::Gap(12.f);
    }

    Kit::EndPanel();
    std::string s_Notes;
    {
        std::lock_guard s_Lock(m_StatusMutex);
        s_Notes = m_WhatsNew;
    }

    if (!s_Notes.empty()) {
        Kit::Gap(18.f);
        Kit::BeginPanel("##CoopNew");
        Kit::Heading(("New in " + std::string(c_ModVersion)).c_str());
        Kit::Body("%s", s_Notes.c_str());
        Kit::EndPanel();
    }

    ImGui::EndChild();
    ImGui::SameLine(0.f, s_Gap);
    BeginColumn("##CoopAside", 0.f);
    Kit::BeginPanel("##CoopUpdates");
    Kit::Heading("Updates");
    {
        const Updater::Status s_Update = m_Updater.Get();
        Kit::Body("%s", s_Update.state == Updater::State::Checking ? "Checking for a new version..." :
            s_Update.state == Updater::State::UpToDate ? "You have the latest version." :
            s_Update.state == Updater::State::Staged ? ("Version " + s_Update.version + " is ready. It starts the next time you start the game.").c_str() :
            s_Update.state == Updater::State::Failed ? "Couldn't check for a new version this time." :
            m_AutoUpdate ? "Checked when the game starts." : "Off. New versions are on the GitHub page.");

        if (Kit::Button(m_AutoUpdate ? ICON_MD_CHECK_BOX : ICON_MD_CHECK_BOX_OUTLINE_BLANK, "Update automatically", Kit::Style::Secondary, -1.f)) {
            m_AutoUpdate = !m_AutoUpdate;
            SaveSettings();
        }
    }
    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopSupport");
    Kit::Heading("Something wrong?", "A bug report holds the logs, any crash and your settings, in one zip. Send it from both PCs.");

    if (Kit::Button(ICON_MD_ARCHIVE, "Save bug report", Kit::Style::Primary, -1.f))
        SaveBugReport(Diagnostics(p_Status));

    if (Kit::Button(ICON_MD_CONTENT_COPY, "Copy diagnostics", Kit::Style::Secondary, -1.f))
        ImGui::SetClipboardText(Diagnostics(p_Status).c_str());

    if (const std::string s_Report = BugReportResult(); !s_Report.empty())
        Kit::Caption("%s", s_Report.c_str());

    Kit::EndPanel();
    Kit::Gap(18.f);
    Kit::BeginPanel("##CoopNumbers");
    Kit::Label("Versions");
    Kit::Caption("Game %s, made for %s. Protocol %u.", m_GameVersion.c_str(), c_GameTarget, coop::kProtocolVersion);
    Kit::Caption("Game patches: %s", CrashGuards::Report().c_str());
    Kit::EndPanel();
    ImGui::EndChild();
}

// ---- The screen --------------------------------------------------------------------------------------
void HitmanCoop::DrawWindow(const coop::SessionStatus& p_Status, bool p_InMission, const std::optional<coop::RelayState>& p_Relay) {
    const ImGuiViewport* s_View = ImGui::GetMainViewport();
    Kit::Begin(m_WindowScale);
    Kit::PushTheme();
    ImGui::SetNextWindowPos(s_View->Pos);
    ImGui::SetNextWindowSize(s_View->Size);

    // In front of the mod loader's bar and console when it opens; they are back once it is closed.
    if (ImGui::GetFrameCount() > m_WindowFrame + 1)
        ImGui::SetNextWindowFocus();

    m_WindowFrame = ImGui::GetFrameCount();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.f, 0.f, 0.f, 0.f));
    const bool s_Open = ImGui::Begin("HITMAN Co-op###HitmanCoopWindow", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    if (s_Open) {
        ImDrawList* s_List = ImGui::GetWindowDrawList();
        const ImVec2 s_Min = s_View->Pos, s_Size = s_View->Size, s_Max(s_Min.x + s_Size.x, s_Min.y + s_Size.y);
        // The game stays there, dimmed, a little more visible towards the right.
        s_List->AddRectFilledMultiColor(s_Min, s_Max, Kit::Col(ImVec4(0.015f, 0.015f, 0.02f, 0.97f)), Kit::Col(ImVec4(0.015f, 0.015f, 0.02f, 0.88f)),
            Kit::Col(ImVec4(0.015f, 0.015f, 0.02f, 0.92f)), Kit::Col(ImVec4(0.015f, 0.015f, 0.02f, 0.98f)));

        const float s_W = std::min(s_Size.x - S(88.f) * 2.f, S(1744.f)), s_X = std::round(s_Min.x + (s_Size.x - s_W) * 0.5f), s_Right = s_X + s_W;

        // ---- The name, and where things stand.
        const float s_NameY = s_Min.y + S(64.f);
        s_List->AddRectFilled(ImVec2(s_X, s_NameY - S(19.f)), ImVec2(s_X + S(38.f), s_NameY + S(19.f)), Kit::Col(Kit::c_Red));
        Kit::DrawIcon(s_List, ICON_MD_PEOPLE, 26.f, ImVec2(s_X + S(19.f), s_NameY), Kit::Col(Kit::c_Paper));
        float s_At = s_X + S(56.f);
        Kit::DrawMid(s_List, Weight::Black, 34.f, s_At, s_NameY, Kit::Col(Kit::c_Paper), "HITMAN");
        s_At += Kit::TextWidth(Weight::Black, 34.f, "HITMAN") + S(12.f);
        Kit::DrawMid(s_List, Weight::Light, 34.f, s_At, s_NameY, Kit::Col(Kit::c_Paper), "CO-OP");
        {
            ImVec4 s_Colour;
            std::string s_Text;
            StatusLine(p_Status, p_InMission, s_Colour, s_Text);
            const float s_CloseW = std::round(S(46.f));
            ImGui::SetCursorScreenPos(ImVec2(s_Right - s_CloseW, std::round(s_NameY - S(23.f))));

            if (Kit::IconButton(ICON_MD_CLOSE, "close", nullptr))
                m_ShowWindow = false;

            float s_End = s_Right - s_CloseW - S(26.f);

            if (p_Status.state == coop::SessionState::Connected) {
                char s_Ping[32];
                std::snprintf(s_Ping, sizeof(s_Ping), "%.0f ms", p_Status.stats.pingMs);
                s_End -= Kit::TextWidth(Weight::Regular, 19.f, s_Ping);
                Kit::DrawMid(s_List, Weight::Regular, 19.f, s_End, s_NameY, Kit::Col(Kit::c_Muted), s_Ping);
                s_End -= S(18.f);
            }

            s_Text = Kit::Fit(Weight::Medium, 19.f, s_Text, s_W * 0.4f);
            s_End -= Kit::TextWidth(Weight::Medium, 19.f, s_Text);
            Kit::DrawMid(s_List, Weight::Medium, 19.f, s_End, s_NameY, Kit::Col(Kit::c_Paper), s_Text);
            s_List->AddCircleFilled(ImVec2(s_End - S(16.f), s_NameY), S(5.f), Kit::Col(s_Colour), 24);
        }

        // ---- The pages.
        const float s_TabsY = std::round(s_Min.y + S(106.f)), s_TabsH = std::round(S(58.f));
        s_List->AddRectFilled(ImVec2(s_X, s_TabsY + s_TabsH - std::max(1.f, S(1.f))), ImVec2(s_Right, s_TabsY + s_TabsH), Kit::Col(Kit::White(0.14f)));
        ImGui::SetCursorScreenPos(ImVec2(s_X, s_TabsY));
        const size_t s_Unread = m_World.PartnerChatCount() - std::min(m_ChatSeen, m_World.PartnerChatCount());

        for (int i = 0; i < static_cast<int>(std::size(c_PageNames)); ++i) {
            if (i > 0)
                ImGui::SameLine(0.f, S(46.f));

            if (Kit::Tab(c_PageNames[i], m_Page == i, i == 1 ? static_cast<int>(s_Unread) : 0) && m_Page != i) {
                m_Page = i;
                m_Capturing = -1;
                SaveSettings(); // the menu reopens on this page
            }
        }

        // ---- The page.
        const float s_Top = s_TabsY + s_TabsH + S(30.f), s_FootH = S(72.f);
        ImGui::SetCursorScreenPos(ImVec2(s_X, std::round(s_Top)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
        ImGui::BeginChild("##CoopPage", ImVec2(s_W, std::round(s_Max.y - s_FootH - s_Top)), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PushID(m_Page);

        switch (m_Page) {
            case 1: DrawChatTab(p_Status); break;
            case 2: DrawMissionTab(p_Status); break;
            case 3: DrawSettingsTab(); break;
            case 4: DrawHotkeysTab(); break;
            case 5: DrawAboutTab(p_Status); break;
            default: DrawPlayTab(p_Status, p_InMission, p_Relay); break;
        }

        ImGui::PopID();
        ImGui::EndChild();

        // ---- The foot: the keys, and whose this is.
        const float s_FootY = s_Max.y - S(38.f);
        const std::string s_Key = Hotkeys::Shown(Hotkeys::Get(Hotkeys::Action::OpenWindow));
        float s_FootX = s_X;

        for (const auto& [s_Cap, s_Does] : std::initializer_list<std::pair<std::string, const char*>> { { "Esc", "Close" }, { s_Key, "Open or close" } }) {
            if (s_Cap.empty())
                continue;

            Kit::DrawKeyCap(s_List, s_Cap, s_FootX, s_FootY, 14.f);
            s_FootX += Kit::KeyCapWidth(s_Cap, 14.f) + S(10.f);
            Kit::DrawMid(s_List, Weight::Regular, Kit::c_Small, s_FootX, s_FootY, Kit::Col(Kit::c_Muted), s_Does);
            s_FootX += Kit::TextWidth(Weight::Regular, Kit::c_Small, s_Does) + S(28.f);
        }

        const std::string s_By = "HITMAN Co-op " + std::string(c_ModVersion) + " by " + c_Author;
        Kit::DrawMid(s_List, Weight::Regular, Kit::c_Small, s_Right - Kit::TextWidth(Weight::Regular, Kit::c_Small, s_By), s_FootY, Kit::Col(Kit::c_Faint), s_By);

        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive() && m_Capturing < 0 && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup))
            m_ShowWindow = false;
    }

    ImGui::End();
    Kit::PopTheme();
}
