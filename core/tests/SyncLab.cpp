// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// The sync lab: two sessions through the real protocol and session code, playing a long mission over a
// simulated link, with everything two players do to a level happening at random. It measures what they
// would see: things that differ between the two games and never get put right, characters that snap,
// how far behind they are, what it costs in bandwidth and CPU.
//
//   coop_lab                      every link profile, 30 simulated minutes each
//   coop_lab --minutes 5 --only 200ms --seed 7
//   coop_lab --record <folder>    also writes each run's packets (host side)
//   coop_lab replay <file>        reads a recording (from the lab or the game) and says what was in it
//
// Exit code: how many profiles failed their targets.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "FakeWorld.h"
#include "SimNetwork.h"
#include "coop/Connection.h"
#include "coop/Recorder.h"
#include "coop/Session.h"

using namespace coop;

namespace {
const Endpoint c_HostEp { 0x0A000001, kDefaultPort };
constexpr float c_PlayerSpeed = 4.5f;
constexpr float c_NpcSpeed = 1.2f;
constexpr double c_RepairTime = 10.0; // a difference older than this counts as not repaired

SceneDesc Mission(int p_Number) {
    const std::string s_Brick = "assembly:/_pro/scenes/missions/paris/mission_" + std::to_string(p_Number) + ".brick";
    return { "assembly:/_pro/scenes/missions/paris/_scene_paris.entity", { s_Brick }, "lab" + std::to_string(p_Number) };
}

struct Item {
    bool taken = false;
    bool byUs = false;
    Vec3 pos;
};

// The fake world, with items that have a state, and an engine that doesn't always do as it is told
// (an actor not streamed in ignores the call, some deaths come with no Kill event).
class LabWorld final : public FakeWorld {
public:
    LabWorld(const std::string& p_Name, uint32_t p_Seed) : FakeWorld(p_Name), rng(p_Seed) { logLevel = LogLevel::Error; }

    void Load(const SceneDesc& p_Scene, int p_Npcs, int p_Items, float p_Phase) {
        LoadScene(p_Scene, p_Npcs, p_Phase);
        items.clear();
        itemChanges.clear();

        for (int i = 0; i < p_Items; ++i)
            items[0x900000ull + i].pos = { static_cast<float>(i % 20) * 9.f, static_cast<float>(i / 20) * 9.f, 0.f };
    }

    void KillNpc(uint64_t p_Id) override {
        ++killCalls[p_Id];

        if (Chance(ignoreCall))
            return;

        if (const auto s_It = npcs.find(p_Id); s_It != npcs.end())
            s_It->second.flags &= ~NpcFlag_Alive;
    }

    void KnockOutNpc(uint64_t p_Id) override {
        ++knockOuts[p_Id];

        if (Chance(ignoreCall))
            return;

        if (const auto s_It = npcs.find(p_Id); s_It != npcs.end())
            s_It->second.flags |= NpcFlag_Pacified;
    }

    void WakeNpc(uint64_t p_Id) override {
        if (Chance(ignoreCall))
            return;

        if (const auto s_It = npcs.find(p_Id); s_It != npcs.end())
            s_It->second.flags = static_cast<uint8_t>((s_It->second.flags | NpcFlag_Alive) & ~NpcFlag_Pacified);
    }

    void CollectItemChanges(std::vector<ItemChange>& p_Out) override {
        for (const uint64_t s_Id : itemsTouched) {
            const Item& s_Item = items[s_Id];
            ItemChange s_Change;
            s_Change.id = s_Id;
            s_Change.flags = s_Item.taken ? ItemFlag_Taken : 0;
            s_Change.xf.pos = s_Item.pos;
            p_Out.push_back(s_Change);
        }

        itemsTouched.clear();
    }

    void ApplyPeerItem(const ItemChange& p_Change) override {
        const auto s_It = items.find(p_Change.id);

        if (s_It == items.end())
            return;

        s_It->second.taken = p_Change.Taken();
        s_It->second.byUs = false;
        s_It->second.pos = p_Change.xf.pos;
    }

    // As the game's world does: what the partner held is back, what we hold is reported again.
    void ResetItems() override {
        itemsTouched.clear();

        for (auto& [s_Id, s_Item] : items) {
            if (s_Item.taken && !s_Item.byUs)
                s_Item.taken = false;
            else if (s_Item.taken)
                itemsTouched.insert(s_Id);
        }
    }

    void Take(uint64_t p_Id) {
        Item& s_Item = items[p_Id];

        if (!s_Item.taken) {
            s_Item.taken = s_Item.byUs = true;
            itemsTouched.insert(p_Id);
        }
    }

    void Drop(uint64_t p_Id) {
        Item& s_Item = items[p_Id];

        if (s_Item.taken && s_Item.byUs) {
            s_Item.taken = s_Item.byUs = false;
            s_Item.pos = player.pos;
            itemsTouched.insert(p_Id);
        }
    }

    bool Chance(double p_Of) { return std::uniform_real_distribution<double>(0.0, 1.0)(rng) < p_Of; }
    size_t Pick(size_t p_Below) { return std::uniform_int_distribution<size_t>(0, p_Below - 1)(rng); }

    std::mt19937 rng;
    double ignoreCall = 0.05;
    std::map<uint64_t, Item> items;
    std::set<uint64_t> itemsTouched;
    std::map<uint64_t, double> wakeAt;
};

struct Profile {
    const char* name;
    double rtt;
    double jitter;
    double loss;
    bool drops;    // the link goes down for 15 s twice, and the client joins again
};

const Profile c_Profiles[] = {
    { "0ms", 0.0, 0.0, 0.0, false },
    { "80ms", 0.080, 0.010, 0.0, false },
    { "200ms", 0.200, 0.030, 0.0, false },
    { "80ms+5%loss", 0.080, 0.010, 0.05, false },
    { "200ms+5%loss", 0.200, 0.040, 0.05, false },
    { "80ms+drops", 0.080, 0.010, 0.01, true },
};

struct Result {
    std::string name;
    size_t events = 0;
    size_t unrepairedLife = 0;    // NPCs alive in one game and down or dead in the other, for good
    size_t unrepairedItems = 0;
    double longestDesync = 0.0;   // that did get put right
    double worstLife = 0.0;
    size_t snaps = 0;             // the partner or a puppet near the player moving faster than it can
    size_t handoverJumps = 0;
    double npcErrorP95 = 0.0;
    double avatarErrorP95 = 0.0;
    double hostKbps = 0.0, clientKbps = 0.0, peakKbps = 0.0;
    double tickUs = 0.0, tickMaxUs = 0.0;
    double apart = 0.0;           // seconds not in sync together
    bool endedSynced = false;
    std::vector<std::string> examples;

    // The targets this project holds itself to (COOP_LOOP.md): nothing left different, no snapping at
    // 80 ms, well under a millisecond a frame.
    std::string Failure(const Profile& p) const {
        std::string s;
        if (unrepairedLife + unrepairedItems) s += "desync ";
        if (p.rtt <= 0.081 && !p.drops && snaps) s += "snapping ";
        if (tickUs > 1000.0) s += "cpu ";
        if (!endedSynced) s += "apart ";
        return s;
    }
};

double Percentile(std::vector<float>& p_Values, double p_At) {
    if (p_Values.empty())
        return 0.0;

    const size_t s_N = static_cast<size_t>(p_At * static_cast<double>(p_Values.size() - 1));
    std::nth_element(p_Values.begin(), p_Values.begin() + static_cast<std::ptrdiff_t>(s_N), p_Values.end());
    return p_Values[s_N];
}

const char* Life(const NpcState& p_Npc) {
    return !p_Npc.Alive() ? "dead" : (p_Npc.flags & NpcFlag_Pacified) ? "down" : "up";
}

// A player wandering about the level: to a random place, a while there, on to the next.
struct Walker {
    Vec3 to;
    double restUntil = 0.0;

    void Step(LabWorld& w, double p_Now, float p_Dt) {
        if (p_Now < restUntil)
            return;

        const Vec3 s_Left = to - w.player.pos;
        const float s_Far = Length(s_Left);

        if (s_Far < 0.2f) {
            restUntil = p_Now + 1.0 + static_cast<double>(w.Pick(12));
            to = { static_cast<float>(w.Pick(170)), static_cast<float>(w.Pick(170)), 0.f };
            return;
        }

        w.player.pos = w.player.pos + s_Left * (std::min(s_Far, c_PlayerSpeed * p_Dt) / s_Far);
    }
};

Result Run(const Profile& p_Profile, double p_Minutes, uint32_t p_Seed, const std::string& p_Record) {
    constexpr int c_Npcs = 200, c_Items = 120;
    constexpr double c_Dt = 1.0 / 60.0;
    Result r;
    r.name = p_Profile.name;

    auto s_Net = SimNetwork::Create(p_Seed);
    const double s_OneWay = p_Profile.rtt / 2;
    s_Net->config = { s_OneWay, s_OneWay + p_Profile.jitter, p_Profile.loss, p_Profile.loss / 5, false };
    LabWorld s_Worlds[2] = { { "host", p_Seed + 1 }, { "client", p_Seed + 2 } };
    SessionConfig s_Cfg[2];
    s_Cfg[0].playerName = "Host";
    s_Cfg[1].playerName = "Client";
    Session s_Host(s_Worlds[0], s_Cfg[0]), s_Client(s_Worlds[1], s_Cfg[1]);
    Session* s_Sessions[2] = { &s_Host, &s_Client };
    double t = 0.0;
    uint16_t s_Port = 50000;

    std::unique_ptr<IDatagramSocket> s_HostSocket = s_Net->Open(c_HostEp);

    if (!p_Record.empty())
        s_HostSocket = std::make_unique<RecordingSocket>(std::move(s_HostSocket), p_Record + "/" + p_Profile.name + ".hcrec",
            std::string("lab ") + p_Profile.name + ", protocol " + std::to_string(kProtocolVersion), [&t] { return t; });

    auto s_Load = [&](int p_World, int p_Mission) {
        s_Worlds[p_World].Load(Mission(p_Mission), c_Npcs, c_Items, p_World ? 0.6f : 0.f);
        s_Sessions[p_World]->OnLocalSceneLoaded();
    };

    s_Load(0, 1);
    s_Load(1, 1);
    s_Host.Host(std::move(s_HostSocket));
    s_Client.Join(s_Net->Open({ 0x0A000002, s_Port }), c_HostEp, t);

    Walker s_Walk[2];
    s_Walk[1].to = { 40.f, 40.f, 0.f };
    std::map<std::string, std::pair<double, std::string>> s_Differs; // what, since when, how
    std::set<std::string> s_Counted;
    std::vector<float> s_NpcError, s_AvatarError;
    std::map<uint64_t, Vec3> s_PuppetWas[2];
    Vec3 s_RemoteWas[2];
    bool s_RemoteWasShown[2] = {};
    std::deque<std::pair<double, Vec3>> s_Trail[2];
    const double s_End = p_Minutes * 60.0;
    double s_NextEvent = 5.0, s_NextCheck = 1.0, s_TickTotal = 0.0;
    uint64_t s_Ticks = 0, s_BytesWas[2] = {}, s_BytesAll[2] = {};
    double s_CutUntil = -1.0, s_NextCut = p_Profile.drops ? s_End * 0.2 : 1e18, s_Rejoin = 1e18;
    double s_NewMission = s_End * 0.7, s_ClientLoads = 1e18, s_TogetherSince = -1.0;

    while (t < s_End) {
        t += c_Dt;
        s_Net->SetTime(t);

        // The last half minute is quiet: what still differs then was never going to be put right.
        if (t >= s_NextEvent && t < s_End - 30.0) {
            s_NextEvent = t + 0.5 + static_cast<double>(s_Worlds[0].Pick(300)) / 100.0;
            const int s_Who = static_cast<int>(s_Worlds[0].Pick(2));
            LabWorld& w = s_Worlds[s_Who];

            if (w.inScene) {
                ++r.events;
                const uint64_t s_Npc = 0x1000 + w.Pick(c_Npcs);
                const uint64_t s_Item = 0x900000ull + w.Pick(c_Items);
                NpcState& n = w.npcs[s_Npc];
                const size_t s_What = w.Pick(100);

                if (s_What < 6 && n.Alive()) {
                    n.flags &= ~NpcFlag_Alive;

                    if (w.Chance(0.1))
                        w.noKillEvent.insert(s_Npc); // an accident the game told nobody about
                }
                else if (s_What < 16 && n.Alive() && !(n.flags & NpcFlag_Pacified)) {
                    n.flags |= NpcFlag_Pacified;

                    if (w.Chance(0.4))
                        w.wakeAt[s_Npc] = t + 20.0 + static_cast<double>(w.Pick(60)); // found, and woken up
                }
                else if (s_What < 60)
                    w.Take(s_Item);
                else if (s_What < 95) {
                    for (auto& [s_Id, s_Held] : w.items)
                        if (s_Held.taken && s_Held.byUs) {
                            w.Drop(s_Id);
                            break;
                        }
                }
                else
                    s_Sessions[s_Who]->SendChat("on my way");
            }
        }

        for (int i = 0; i < 2; ++i) {
            LabWorld& w = s_Worlds[i];
            w.StepNpcs(static_cast<float>(c_Dt));
            s_Walk[i].Step(w, t, static_cast<float>(c_Dt));

            for (auto s_It = w.wakeAt.begin(); s_It != w.wakeAt.end();) {
                if (t < s_It->second) {
                    ++s_It;
                    continue;
                }

                if (NpcState& n = w.npcs[s_It->first]; n.Alive())
                    n.flags &= ~NpcFlag_Pacified;

                s_It = w.wakeAt.erase(s_It);
            }

            s_Trail[i].emplace_back(t, w.player.pos);

            while (s_Trail[i].size() > 120)
                s_Trail[i].pop_front();
        }

        if (t >= s_NextCut) {
            s_CutUntil = t + 15.0;
            s_Rejoin = s_CutUntil + 3.0;
            s_NextCut = s_NextCut < s_End * 0.3 ? s_End * 0.5 : 1e18;
        }

        s_Net->config.cut = t < s_CutUntil;

        if (t >= s_Rejoin) {
            s_Rejoin = 1e18;
            s_Client.Leave("lab", t);
            s_Client.Join(s_Net->Open({ 0x0A000002, ++s_Port }), c_HostEp, t);
        }

        // On to the next mission, the client's PC taking 8 s longer over it.
        if (t >= s_NewMission) {
            s_NewMission = 1e18;
            s_Host.OnLocalSceneUnloaded();
            s_Client.OnLocalSceneUnloaded();
            s_Worlds[0].UnloadScene();
            s_Worlds[1].UnloadScene();
            s_Worlds[0].wakeAt.clear();
            s_Worlds[1].wakeAt.clear();
            s_Load(0, 2);
            s_ClientLoads = t + 8.0;
        }

        if (t >= s_ClientLoads) {
            s_ClientLoads = 1e18;
            s_Load(1, 2);
        }

        for (Session* s : s_Sessions) {
            const auto s_Before = std::chrono::steady_clock::now();
            s->Tick(t, static_cast<float>(c_Dt));
            const double s_Us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - s_Before).count();
            s_TickTotal += s_Us;
            r.tickMaxUs = std::max(r.tickMaxUs, s_Us);
            ++s_Ticks;
        }

        const bool s_Together = s_Host.Synced() && s_Client.Synced();

        if (!s_Together) {
            r.apart += c_Dt;
            s_TogetherSince = -1.0;
            s_Differs.clear();
            s_PuppetWas[0].clear();
            s_PuppetWas[1].clear();
            s_RemoteWasShown[0] = s_RemoteWasShown[1] = false;
            continue;
        }

        if (s_TogetherSince < 0.0)
            s_TogetherSince = t;

        const bool s_Settled = t - s_TogetherSince > 3.0;

        // What each player sees move.
        for (int i = 0; i < 2; ++i) {
            LabWorld &w = s_Worlds[i], &o = s_Worlds[1 - i];

            if (w.remoteShown) {
                if (s_RemoteWasShown[i] && s_Settled && Distance(w.remoteXf.pos, s_RemoteWas[i]) > c_PlayerSpeed * c_Dt * 3 + 0.15f)
                    ++r.snaps;

                if (s_Settled)
                    s_AvatarError.push_back(Distance(w.remoteXf.pos, o.player.pos));

                s_RemoteWas[i] = w.remoteXf.pos;
            }

            s_RemoteWasShown[i] = w.remoteShown;
            auto& s_Was = s_PuppetWas[i];

            for (auto s_It = s_Was.begin(); s_It != s_Was.end();)
                s_It = w.puppets.count(s_It->first) ? std::next(s_It) : s_Was.erase(s_It);

            for (const uint64_t s_Id : w.puppets) {
                const Vec3 s_At = w.npcs[s_Id].xf.pos;
                const auto s_It = s_Was.find(s_Id);
                const bool s_Near = Distance(s_At, w.player.pos) < 40.f;

                if (s_It != s_Was.end() && s_Near && s_Settled) {
                    const float s_Step = Distance(s_At, s_It->second);

                    if (s_Step > 1.f)
                        ++r.handoverJumps; // taking up its place in the partner's game
                    else if (s_Step > c_NpcSpeed * c_Dt * 4 + 0.15f)
                        ++r.snaps;

                    if ((s_Ticks & 15) == 0)
                        s_NpcError.push_back(Distance(s_At, o.npcs[s_Id].xf.pos));
                }

                s_Was[s_Id] = s_At;
            }
        }

        if (t < s_NextCheck)
            continue;

        s_NextCheck = t + 0.5;

        for (int i = 0; i < 2; ++i) {
            const uint64_t s_Bytes = s_Sessions[i]->Status().stats.bytesSent;
            const uint64_t s_Sent = s_Bytes >= s_BytesWas[i] ? s_Bytes - s_BytesWas[i] : s_Bytes;
            s_BytesAll[i] += s_Sent;
            r.peakKbps = std::max(r.peakKbps, static_cast<double>(s_Sent) * 8 / 1000 / 0.5);
            s_BytesWas[i] = s_Bytes;
        }

        // What differs between the two games now, and since when.
        std::map<std::string, std::string> s_Now;

        for (const auto& [s_Id, n] : s_Worlds[0].npcs) {
            const auto& m = s_Worlds[1].npcs[s_Id];

            if (std::strcmp(Life(n), Life(m)) != 0)
                s_Now["npc " + std::to_string(s_Id - 0x1000)] = std::string(Life(n)) + " for the host, " + Life(m) + " for the client";
        }

        for (const auto& [s_Id, a] : s_Worlds[0].items) {
            const auto& b = s_Worlds[1].items[s_Id];

            if (a.taken != b.taken)
                s_Now["item " + std::to_string(s_Id - 0x900000)] = a.taken ? "gone for the host only" : "gone for the client only";
            else if (!a.taken && Distance(a.pos, b.pos) > 0.5f)
                s_Now["item " + std::to_string(s_Id - 0x900000)] = "in two places";
        }

        for (auto s_It = s_Differs.begin(); s_It != s_Differs.end();) {
            if (s_Now.count(s_It->first)) {
                ++s_It;
                continue;
            }

            r.longestDesync = std::max(r.longestDesync, t - s_It->second.first);
            s_It = s_Differs.erase(s_It);
        }

        for (const auto& [s_What, s_How] : s_Now) {
            auto [s_It, s_New] = s_Differs.try_emplace(s_What, t, s_How);
            s_It->second.second = s_How;

            if (!s_New && t - s_It->second.first > c_RepairTime && s_Counted.insert(s_What).second) {
                (s_What[0] == 'n' ? r.unrepairedLife : r.unrepairedItems)++;

                if (r.examples.size() < 6) {
                    char s_Text[160];
                    std::snprintf(s_Text, sizeof(s_Text), "%s: %s (since %.0f s)", s_What.c_str(), s_How.c_str(), s_It->second.first);
                    r.examples.push_back(s_Text);
                }
            }
        }
    }

    r.endedSynced = s_Host.Synced() && s_Client.Synced();
    r.npcErrorP95 = Percentile(s_NpcError, 0.95);
    r.avatarErrorP95 = Percentile(s_AvatarError, 0.95);
    r.hostKbps = static_cast<double>(s_BytesAll[0]) * 8 / 1000 / s_End;
    r.clientKbps = static_cast<double>(s_BytesAll[1]) * 8 / 1000 / s_End;
    r.tickUs = s_TickTotal / static_cast<double>(std::max<uint64_t>(s_Ticks, 1));
    return r;
}

int Replay(const std::string& p_Path) {
    std::string s_About, s_Error;
    std::vector<RecordedPacket> s_Packets;

    if (!LoadRecording(p_Path, s_About, s_Packets, s_Error)) {
        std::printf("%s: %s\n", p_Path.c_str(), s_Error.c_str());
        return 1;
    }

    std::printf("%s\n%zu packets over %.1f s\n", s_About.c_str(), s_Packets.size(), s_Packets.empty() ? 0.0 : s_Packets.back().at);

    // Each direction and peer read by a Connection of its own, as its receiver would.
    struct Side {
        std::unique_ptr<Connection> conn;
        std::map<std::string, std::pair<size_t, size_t>> types; // count, bytes
        size_t packets = 0, bytes = 0, other = 0;
        double last = -1.0, gap = 0.0, gapAt = 0.0;
    };
    std::map<std::pair<bool, uint8_t>, Side> s_Sides;

    for (const auto& s_Packet : s_Packets) {
        Side& s = s_Sides[{ s_Packet.sent, s_Packet.peer }];
        ++s.packets;
        s.bytes += s_Packet.data.size();

        if (s.last >= 0.0 && s_Packet.at - s.last > s.gap) {
            s.gap = s_Packet.at - s.last;
            s.gapAt = s.last;
        }

        s.last = s_Packet.at;

        if (!Connection::IsPacket(s_Packet.data.data(), s_Packet.data.size())) {
            ++s.other;
            continue;
        }

        if (!s.conn)
            s.conn = std::make_unique<Connection>(Endpoint {});

        s.conn->Receive(s_Packet.data.data(), s_Packet.data.size(), s_Packet.at);

        for (Message m; s.conn->PopMessage(m);) {
            auto& [s_Count, s_Bytes] = s.types[MsgTypeName(m.type)];
            ++s_Count;
            s_Bytes += m.payload.size();

            // What happened, and when: events only, the streams are just counted.
            MsgNpcDied s_Npc;
            MsgItem s_Item;
            ByteReader s_Reader(m.payload.data(), m.payload.size());
            const char* s_Way = s_Packet.sent ? "->" : "<-";

            if ((m.type == MsgType::NpcDied || m.type == MsgType::NpcKillRequest || m.type == MsgType::NpcKnockedOut) && s_Npc.Read(s_Reader))
                std::printf("%9.2f %s %-14s npc %016llx\n", s_Packet.at, s_Way, MsgTypeName(m.type), static_cast<unsigned long long>(s_Npc.id));
            else if (m.type == MsgType::Item && s_Item.Read(s_Reader))
                std::printf("%9.2f %s %-14s %016llx flags %02x at (%.1f %.1f %.1f)\n", s_Packet.at, s_Way, "Item",
                    static_cast<unsigned long long>(s_Item.change.id), s_Item.change.flags, s_Item.change.xf.pos.x, s_Item.change.xf.pos.y,
                    s_Item.change.xf.pos.z);
            else if (m.type == MsgType::SceneInfo || m.type == MsgType::SceneReady || m.type == MsgType::Hello || m.type == MsgType::Welcome ||
                m.type == MsgType::Reject || m.type == MsgType::Disconnect || m.type == MsgType::Restart)
                std::printf("%9.2f %s %s\n", s_Packet.at, s_Way, MsgTypeName(m.type));
        }
    }

    for (const auto& [s_Key, s] : s_Sides) {
        std::printf("\n%s peer %u: %zu packets, %.1f KB, longest silence %.2f s (at %.1f s)%s\n", s_Key.first ? "sent to" : "received from",
            s_Key.second, s.packets, static_cast<double>(s.bytes) / 1024, s.gap, s.gapAt, s.other ? " (some not session packets)" : "");

        for (const auto& [s_Type, s_Sum] : s.types)
            std::printf("  %-14s %7zu  %9.1f KB\n", s_Type.c_str(), s_Sum.first, static_cast<double>(s_Sum.second) / 1024);
    }

    return 0;
}
}

int main(int argc, char** argv) {
    double s_Minutes = 30.0;
    uint32_t s_Seed = 1;
    std::string s_Only, s_Record;

    for (int i = 1; i < argc; ++i) {
        const std::string s_Arg = argv[i];
        const char* s_Next = i + 1 < argc ? argv[i + 1] : nullptr;

        if (s_Arg == "replay" && s_Next)
            return Replay(s_Next);
        if (s_Arg == "--minutes" && s_Next)
            s_Minutes = std::atof(argv[++i]);
        else if (s_Arg == "--seed" && s_Next)
            s_Seed = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (s_Arg == "--only" && s_Next)
            s_Only = argv[++i];
        else if (s_Arg == "--record" && s_Next)
            s_Record = argv[++i];
        else {
            std::printf("coop_lab [--minutes n] [--seed n] [--only profile] [--record folder] | replay <file>\n");
            return 2;
        }
    }

    std::vector<const Profile*> s_Chosen;

    for (const auto& p : c_Profiles)
        if (s_Only.empty() || s_Only == p.name)
            s_Chosen.push_back(&p);

    std::vector<Result> s_Results(s_Chosen.size());
    std::vector<std::thread> s_Threads;

    for (size_t i = 0; i < s_Chosen.size(); ++i)
        s_Threads.emplace_back([&, i] { s_Results[i] = Run(*s_Chosen[i], s_Minutes, s_Seed * 1000 + static_cast<uint32_t>(i), s_Record); });

    for (auto& s_Thread : s_Threads)
        s_Thread.join();

    std::printf("%.0f simulated minutes, 200 NPCs, 120 items, seed %u\n\n", s_Minutes, s_Seed);
    std::printf("%-13s %6s | %5s %5s %8s | %6s %6s | %7s %7s | %6s %6s %6s | %7s %8s | %s\n", "link", "events", "life", "items", "longest", "snaps",
        "jumps", "npc p95", "avatar", "host", "client", "peak", "tick", "max", "verdict");
    std::printf("%-13s %6s | %5s %5s %8s | %6s %6s | %7s %7s | %6s %6s %6s | %7s %8s |\n", "", "", "stuck", "stuck", "repair s", "", "", "m", "m", "kbps",
        "kbps", "kbps", "us", "us");
    int s_Failed = 0;

    for (size_t i = 0; i < s_Results.size(); ++i) {
        const Result& r = s_Results[i];
        const std::string s_Why = r.Failure(*s_Chosen[i]);
        s_Failed += s_Why.empty() ? 0 : 1;
        std::printf("%-13s %6zu | %5zu %5zu %8.1f | %6zu %6zu | %7.2f %7.2f | %6.0f %6.0f %6.0f | %7.1f %8.0f | %s\n", r.name.c_str(), r.events,
            r.unrepairedLife, r.unrepairedItems, r.longestDesync, r.snaps, r.handoverJumps, r.npcErrorP95, r.avatarErrorP95, r.hostKbps, r.clientKbps,
            r.peakKbps, r.tickUs, r.tickMaxUs, s_Why.empty() ? "PASS" : ("FAIL: " + s_Why).c_str());
    }

    for (const auto& r : s_Results)
        for (const auto& s_Example : r.examples)
            std::printf("  %s: %s\n", r.name.c_str(), s_Example.c_str());

    return s_Failed;
}
