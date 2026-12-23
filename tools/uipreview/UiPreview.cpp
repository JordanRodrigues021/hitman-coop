// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// Draws the mod's real UI code (UiKit, HitmanCoopUi, CoopWindow) to pictures, without the game: made-up
// sessions, every page, any screen size. For looking at the UI while changing it; not shipped.
//   uipreview <out folder> <width> <height> [only this name] [background.bmp]
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "CoopText.h"
#include "HitmanCoop.h"
#include "SteamLink.h"

#include <IconsMaterialDesign.h>
#include <imgui.h>

#include "../../ref/ZHMModSDK/ZHMModSDK/Src/Rendering/Renderers/Fonts.h"
#include <Logging.h>

// The game's log: nobody listens here.
LoggerList GetLoggers() { return { nullptr, 0 }; }


// ---- The parts of ZHMModSDK the UI asks for ------------------------------------------------------
static ImFont* g_Fonts[5];
static uintptr_t __fastcall Nothing() { return 0; }
static ImFont* __fastcall FontAt0(void*) { return g_Fonts[0]; }
static ImFont* __fastcall FontAt1(void*) { return g_Fonts[1]; }
static ImFont* __fastcall FontAt2(void*) { return g_Fonts[2]; }
static ImFont* __fastcall FontAt3(void*) { return g_Fonts[3]; }
static ImFont* __fastcall FontAt4(void*) { return g_Fonts[4]; }

// A camera at the origin looking along +Y, 60 degrees high.
static bool __fastcall ToScreen(void*, const SVector3& p, SVector2& o) {
    if (p.y < 0.1f)
        return false;

    const ImVec2 s = ImGui::GetIO().DisplaySize;
    const float f = s.y * 0.5f / std::tan(0.5236f);
    o.x = s.x * 0.5f + p.x / p.y * f;
    o.y = s.y * 0.5f - (p.z - 1.6f) / p.y * f;
    return true;
}

struct FakeSdk { void** table; };
static void* g_Table[96];
static FakeSdk g_Sdk { g_Table };
IModSDK* SDK() { return reinterpret_cast<IModSDK*>(&g_Sdk); }

// The virtual functions' places, read from the interface itself (a call through a member pointer
// lands in its slot): each slot answers with its number.
template <int N> static uintptr_t __fastcall SlotNumber() { return N; }
template <int... N> static void Number(std::integer_sequence<int, N...>) { ((g_Table[N] = reinterpret_cast<void*>(&SlotNumber<N>)), ...); }

static void SetUpSdk() {
    Number(std::make_integer_sequence<int, 96> {});
    const auto Slot = [](auto p_Call) { return static_cast<size_t>(reinterpret_cast<uintptr_t>(p_Call())); };
    const size_t s_Light = Slot([] { return SDK()->GetImGuiLightFont(); }), s_Regular = Slot([] { return SDK()->GetImGuiRegularFont(); }),
        s_Medium = Slot([] { return SDK()->GetImGuiMediumFont(); }), s_Bold = Slot([] { return SDK()->GetImGuiBoldFont(); }),
        s_Black = Slot([] { return SDK()->GetImGuiBlackFont(); });

    for (auto& s_Entry : g_Table)
        s_Entry = reinterpret_cast<void*>(&Nothing);

    g_Table[s_Light] = reinterpret_cast<void*>(&FontAt0);
    g_Table[s_Regular] = reinterpret_cast<void*>(&FontAt1);
    g_Table[s_Medium] = reinterpret_cast<void*>(&FontAt2);
    g_Table[s_Bold] = reinterpret_cast<void*>(&FontAt3);
    g_Table[s_Black] = reinterpret_cast<void*>(&FontAt4);
    // GetImPlotContext, GetPinName, then WorldToScreen come right after the fonts.
    g_Table[s_Black + 3] = reinterpret_cast<void*>(&ToScreen);
}

// ---- Steam, made up --------------------------------------------------------------------------------
static bool g_Steam = true;

namespace SteamLink {
bool Available() { return g_Steam; }
std::string Describe() { return "not signed in"; }
std::string SelfName() { return "Agent 47"; }
std::vector<Friend> Friends() {
    if (!g_Steam)
        return {};

    std::vector<Friend> f;
    f.push_back({ 11, "Diana", true, true, true, true });
    f.push_back({ 12, "Lucas Grey", true, true, false, true });
    f.push_back({ 13, "a_really_long_steam_name_that_goes_on_and_on", true, true, false, false });
    f.push_back({ 14, "Olivia Hall", true, false, false, true });
    for (int i = 0; i < 9; ++i)
        f.push_back({ static_cast<uint64_t>(20 + i), "Friend " + std::to_string(i + 1), true, false, false, false });
    return f;
}
std::string NameOf(uint64_t) { return "Diana"; }
bool Invite(uint64_t) { return true; }
bool OverlayEnabled() { return true; }
bool OpenInviteWindow() { return true; }
void SetPlayedWith(const std::vector<uint64_t>&) {}
std::string Address(uint64_t p) { return "steam:" + std::to_string(p); }
bool ParseAddress(const std::string& p, uint64_t& o) { o = 11; return p.rfind("steam:", 0) == 0; }
}

// ---- Drawing, in software --------------------------------------------------------------------------
struct Picture {
    int w = 0, h = 0;
    std::vector<uint8_t> px; // RGBA
};

static Picture ReadBmp(const char* p_Path) {
    Picture s_Out;
    std::ifstream s_File(p_Path, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(s_File)), {});

    if (d.size() < 54)
        return s_Out;

    const int s_Off = *reinterpret_cast<int*>(&d[10]), w = *reinterpret_cast<int*>(&d[18]), h = *reinterpret_cast<int*>(&d[22]);
    const int s_Stride = (w * 3 + 3) & ~3;
    s_Out.w = w;
    s_Out.h = h;
    s_Out.px.resize(size_t(w) * h * 4);

    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint8_t* s = &d[s_Off + size_t(h - 1 - y) * s_Stride + x * 3];
            uint8_t* o = &s_Out.px[(size_t(y) * w + x) * 4];
            o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = 255;
        }

    return s_Out;
}

static void WriteBmp(const std::string& p_Path, const Picture& p) {
    const int s_Stride = (p.w * 3 + 3) & ~3;
    std::vector<uint8_t> d(54 + size_t(s_Stride) * p.h);
    d[0] = 'B'; d[1] = 'M';
    *reinterpret_cast<uint32_t*>(&d[2]) = static_cast<uint32_t>(d.size());
    *reinterpret_cast<uint32_t*>(&d[10]) = 54;
    *reinterpret_cast<uint32_t*>(&d[14]) = 40;
    *reinterpret_cast<int*>(&d[18]) = p.w;
    *reinterpret_cast<int*>(&d[22]) = p.h;
    d[26] = 1; d[28] = 24;

    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            const uint8_t* s = &p.px[(size_t(y) * p.w + x) * 4];
            uint8_t* o = &d[54 + size_t(p.h - 1 - y) * s_Stride + x * 3];
            o[0] = s[2]; o[1] = s[1]; o[2] = s[0];
        }

    std::ofstream(p_Path, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
}

static void UpdateTextures() {
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
        if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
            t->SetTexID(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
            t->SetStatus(ImTextureStatus_OK);
        }
        else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0) {
            t->SetTexID(ImTextureID_Invalid);
            t->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

static void Triangle(Picture& o, const ImVec4& p_Clip, const ImTextureData* t, const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c) {
    const auto Edge = [](const ImVec2& p, const ImVec2& q, float x, float y) { return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x); };
    const float s_Area = Edge(a.pos, b.pos, c.pos.x, c.pos.y);

    if (std::fabs(s_Area) < 1e-6f)
        return;

    const int x0 = std::max({ 0, (int) p_Clip.x, (int) std::floor(std::min({ a.pos.x, b.pos.x, c.pos.x })) });
    const int x1 = std::min({ o.w, (int) p_Clip.z, (int) std::ceil(std::max({ a.pos.x, b.pos.x, c.pos.x })) + 1 });
    const int y0 = std::max({ 0, (int) p_Clip.y, (int) std::floor(std::min({ a.pos.y, b.pos.y, c.pos.y })) });
    const int y1 = std::min({ o.h, (int) p_Clip.w, (int) std::ceil(std::max({ a.pos.y, b.pos.y, c.pos.y })) + 1 });
    const float s_Sign = s_Area < 0 ? -1.f : 1.f, s_Inv = 1.f / std::fabs(s_Area);
    // The top-left rule, so that shared edges aren't drawn twice.
    const auto TopLeft = [&](const ImVec2& p, const ImVec2& q) { const float dx = (q.x - p.x) * s_Sign, dy = (q.y - p.y) * s_Sign; return dy < 0 || (dy == 0 && dx > 0); };
    const bool ta = TopLeft(b.pos, c.pos), tb = TopLeft(c.pos, a.pos), tc = TopLeft(a.pos, b.pos);

    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            const float wa = Edge(b.pos, c.pos, px, py) * s_Sign, wb = Edge(c.pos, a.pos, px, py) * s_Sign, wc = Edge(a.pos, b.pos, px, py) * s_Sign;

            if (wa < 0 || wb < 0 || wc < 0 || (wa == 0 && !ta) || (wb == 0 && !tb) || (wc == 0 && !tc))
                continue;

            const float la = wa * s_Inv, lb = wb * s_Inv, lc = wc * s_Inv;
            float s_Col[4];

            for (int k = 0; k < 4; ++k)
                s_Col[k] = ((a.col >> (k * 8)) & 255) * la + ((b.col >> (k * 8)) & 255) * lb + ((c.col >> (k * 8)) & 255) * lc;

            if (t && t->Pixels) {
                const float u = std::clamp((a.uv.x * la + b.uv.x * lb + c.uv.x * lc) * t->Width - 0.5f, 0.f, t->Width - 1.001f);
                const float v = std::clamp((a.uv.y * la + b.uv.y * lb + c.uv.y * lc) * t->Height - 0.5f, 0.f, t->Height - 1.001f);
                const int ui = (int) u, vi = (int) v;
                const float fu = u - ui, fv = v - vi;
                const auto At = [&](int xx, int yy, int k) -> float {
                    const uint8_t* s = t->Pixels + (size_t(yy) * t->Width + xx) * t->BytesPerPixel;
                    return t->BytesPerPixel == 1 ? (k == 3 ? s[0] : 255.f) : s[k];
                };

                for (int k = 0; k < 4; ++k)
                    s_Col[k] *= ((At(ui, vi, k) * (1 - fu) + At(ui + 1, vi, k) * fu) * (1 - fv) + (At(ui, vi + 1, k) * (1 - fu) + At(ui + 1, vi + 1, k) * fu) * fv) / 255.f;
            }

            const float s_A = s_Col[3] / 255.f;
            uint8_t* d = &o.px[(size_t(y) * o.w + x) * 4];

            for (int k = 0; k < 3; ++k)
                d[k] = static_cast<uint8_t>(std::clamp(s_Col[k] * s_A + d[k] * (1.f - s_A) + 0.5f, 0.f, 255.f));
        }
}

static void Render(Picture& o, ImDrawData* p_Data) {
    for (const ImDrawList* l : p_Data->CmdLists)
        for (const ImDrawCmd& c : l->CmdBuffer) {
            if (c.UserCallback)
                continue;

            const auto* t = reinterpret_cast<const ImTextureData*>(static_cast<uintptr_t>(c.GetTexID()));

            for (unsigned i = 0; i + 2 < c.ElemCount; i += 3) {
                const ImDrawIdx* x = &l->IdxBuffer[static_cast<int>(c.IdxOffset + i)];
                const ImDrawVert* v = &l->VtxBuffer[static_cast<int>(c.VtxOffset)];
                Triangle(o, c.ClipRect, t, v[x[0]], v[x[1]], v[x[2]]);
            }
        }
}

// ---- The scenes ------------------------------------------------------------------------------------
struct UiPreview {
    static void Reset(HitmanCoop& m) {
        g_Steam = true;
        m.m_Status = {};
        m.m_RelayStatus.reset();
        m.m_Overlay = {};
        m.m_InMission = false;
        m.m_ShowWindow = true;
        m.m_Page = 0;
        m.m_GameVersion = "3.300.1.0";
        m.m_LanAddress = "192.168.1.20";
        m.m_Unsupported.clear();
        m.m_WrongGame.clear();
        m.m_OverlayCanReconnect = false;
        m.m_OverlayWaiting = false;
        m.m_OverlayReady = 0;
        m.m_ShowDebug = false;
        m.m_Summary = {};
        m.m_Summary.at = -100.0;
        m.m_WhatsNew.clear();
        m.m_WhatsNewAt = -1.0;
        m.m_RecentJoins = { "K7P2QX", "steam:11", "203.0.113.7:47640" };
        m.m_Record = { 14, 3, 96, 31, 122, 41230.0 };
        m.m_World.SetClock(HitmanCoop::Now());
        m.m_World.ClearChat();
        strcpy_s(m.m_NameBuffer, "Agent 47");
        strcpy_s(m.m_RelayBuffer, "relay.example.net");
    }

    static void Connected(HitmanCoop& m, bool p_Synced, coop::SessionRole p_Role = coop::SessionRole::Host) {
        auto& s = m.m_Status;
        s.role = p_Role;
        s.state = coop::SessionState::Connected;
        s.peerName = "Diana";
        s.peerModVersion = c_ModVersion;
        s.peerGameVersion = "3.300.1.0";
        s.peerAddress = "steam:11";
        s.synced = p_Synced;
        s.stats.pingMs = 34;
        s.stats.jitterMs = 3;
        s.stats.lossPercent = 0.2f;
        s.peerStateKnown = true;
        s.peerState.stats = { 5, 1, 7, 4, 2, 1, 0, 3 };
        s.npcCheck.at = p_Synced ? 10.0 : -1.0;
        s.npcCheck.compared = 183;
        s.npcCheck.same = 180;
        s.npcCheck.fewMetres = 3;
        m.m_InMission = p_Synced;
        m.m_OverlayOurs.stats = { 3, 1, 4, 2, 0, 0, 0, 2 };
        m.m_OverlayTogether = p_Synced ? 1263.0 : -1.0;

        if (m.m_PingHistory.empty())
            for (int i = 0; i < 100; ++i)
                m.m_PingHistory.push_back(34.f + 9.f * std::sin(i * 0.35f) + (i % 17 == 0 ? 30.f : 0.f));
    }

    static void Talk(HitmanCoop& m) {
        m.m_World.SetClock(HitmanCoop::Now() - 65.0);
        m.m_World.AddChat("In position by the east stairs", false, false);
        m.m_World.AddChat("Wait for my signal, there are two guards on the balcony and one of them is about to walk past the statue room", true, false);
        m.m_World.SetClock(HitmanCoop::Now());
        m.m_World.AddChat("On my way", false, true);
        m.m_World.AddChat("Ready", true, true);
    }

    static void Tell(HitmanCoop& m) {
        using K = SdkWorld::ToastKind;
        m.m_World.SetClock(HitmanCoop::Now());
        m.m_World.NotifyAs(K::Partner, "Diana eliminated Viktor Novikov");
        m.m_World.NotifyAs(K::Chat, "Diana: On my way");
        m.m_World.NotifyAs(K::Warning, "Diana is being hunted");
    }

    static void InGame(HitmanCoop& m) {
        Connected(m, true);
        m.m_ShowWindow = false;
        auto& o = m.m_Overlay;
        o.inMission = o.partnerShown = true;
        o.partnerHead = { 2.f, 9.f, 1.8f };
        o.partnerFeet = { 2.f, 9.f, 0.f };
        o.partnerDistance = 9.f;
        o.partnerDisguise = "Palace Guard";
        o.cameraForward = { 0, 1, 0 };
        o.cameraRight = { 1, 0, 0 };
        SdkWorld::Overlay::Marker a, b;
        a.pos = a.ground = { -6.f, 18.f, 1.f };
        a.label = "Diana";
        a.distance = 19.f;
        b = a;
        b.pos = b.ground = { 7.f, 24.f, 2.f };
        b.danger = true;
        b.ours = true;
        b.label = "You";
        b.distance = 25.f;
        o.marks = { a, b };
        o.targets = { { 10.f, 30.f, 0.f } };
        m.m_Status.peerState.threat = coop::Threat_Hunted;
    }
};

int main(int argc, char** argv) {
    if (argc < 4)
        return std::puts("uipreview <out folder> <width> <height> [name] [background.bmp]"), 2;

    const std::string s_Out = argv[1];
    const int w = std::atoi(argv[2]), h = std::atoi(argv[3]);
    const std::string s_Only = argc > 4 ? argv[4] : "";
    const Picture s_Back = argc > 5 ? ReadBmp(argv[5]) : Picture {};
    SetUpSdk();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.DisplaySize = ImVec2((float) w, (float) h);
    io.DeltaTime = 1.f / 60.f;
    ImFontConfig s_Icons;
    s_Icons.MergeMode = true;
    s_Icons.GlyphOffset = { 0.f, 6.f };
    const std::pair<const void*, int> s_Files[] = { { RobotoLight_compressed_data, (int) RobotoLight_compressed_size }, { RobotoRegular_compressed_data, (int) RobotoRegular_compressed_size },
        { RobotoMedium_compressed_data, (int) RobotoMedium_compressed_size }, { RobotoBold_compressed_data, (int) RobotoBold_compressed_size },
        { RobotoBlack_compressed_data, (int) RobotoBlack_compressed_size } };

    for (int i = 0; i < 5; ++i) {
        g_Fonts[i] = io.Fonts->AddFontFromMemoryCompressedTTF(s_Files[i].first, s_Files[i].second, 28.f);
        io.Fonts->AddFontFromMemoryCompressedTTF(MaterialIconsRegular_compressed_data, (int) MaterialIconsRegular_compressed_size, 28.f, &s_Icons);
    }

    io.FontDefault = g_Fonts[1];
    ImGui::GetStyle().FontScaleMain = h / 1800.f; // as the SDK does (io.FontGlobalScale)

    auto* m = new HitmanCoop();
    using U = UiPreview;
    std::vector<std::pair<std::string, std::function<void()>>> s_Scenes;
    #include "Scenes.inl"

    for (auto& [s_Name, s_Set] : s_Scenes) {
        if (!s_Only.empty() && s_Name.rfind(s_Only, 0) != 0)
            continue;

        U::Reset(*m);
        s_Set();

        for (int f = 0; f < 14; ++f) {
            ImGui::NewFrame();
            m->OnDrawUI(m->IsWindowOpenForPreview());
            ImGui::Render();
            UpdateTextures();

            if (f > 1)
                Sleep(f < 13 ? 30 : 0);
        }

        Picture p { w, h, std::vector<uint8_t>(size_t(w) * h * 4, 40) };

        if (s_Back.w)
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    std::memcpy(&p.px[(size_t(y) * w + x) * 4], &s_Back.px[(size_t(y * s_Back.h / h) * s_Back.w + x * s_Back.w / w) * 4], 4);

        Render(p, ImGui::GetDrawData());
        WriteBmp(s_Out + "/" + s_Name + ".bmp", p);
        std::printf("%s\n", s_Name.c_str());
        std::fflush(stdout);
    }

    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0); // nothing of the mod's is torn down: there is no game under it
}
