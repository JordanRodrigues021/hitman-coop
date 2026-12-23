// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace coop {

// Where a peer is: an IPv4 address and port (host byte order), a peer reached through the co-op
// relay server when relayPeer is set (see RelaySocket), or a Steam friend reached through Steam when
// steamId is set (their SteamID64; the plugin's SteamLink carries it).
struct Endpoint {
    uint32_t ip = 0;
    uint16_t port = 0;
    uint32_t relayPeer = 0;
    uint64_t steamId = 0;

    bool IsRelay() const { return relayPeer != 0; }
    bool IsSteam() const { return steamId != 0; }

    bool operator==(const Endpoint& p_Other) const {
        return ip == p_Other.ip && port == p_Other.port && relayPeer == p_Other.relayPeer && steamId == p_Other.steamId;
    }

    bool operator!=(const Endpoint& p_Other) const { return !(*this == p_Other); }

    static Endpoint Relay(uint32_t p_Peer) { return { 0, 0, p_Peer, 0 }; }
    static Endpoint Steam(uint64_t p_Id) { return { 0, 0, 0, p_Id }; }

    std::string ToString() const;
};

class IDatagramSocket {
public:
    virtual ~IDatagramSocket() = default;

    virtual bool SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) = 0;

    // Non-blocking. Returns the datagram size, or -1 when nothing is waiting.
    virtual int RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) = 0;

    // How long the datagram RecvFrom returned last had been waiting here, in seconds (0: not known).
    virtual double LastWaited() const { return 0.0; }
};

// Winsock UDP socket. Bind port 0 to get an ephemeral port. A thread of its own does the sending and
// receiving: the game's frame only touches two queues, and what arrives during a long frame or a load
// is taken (and its time noted) when it arrives.
class UdpSocket final : public IDatagramSocket {
public:
    ~UdpSocket() override;

    static std::unique_ptr<UdpSocket> Open(uint16_t p_Port, std::string& p_Error);

    bool SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) override;
    int RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) override;
    double LastWaited() const override { return m_LastWaited; }

    uint16_t LocalPort() const { return m_Port; }

    // Sent to p_To by the socket's own thread whenever nothing else has gone out for p_Every seconds:
    // whoever is there goes on hearing from us while the game stands still in a load.
    void KeepAlive(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size, double p_Every);

private:
    struct Worker;

    UdpSocket();

    uintptr_t m_Socket = ~static_cast<uintptr_t>(0);
    uint16_t m_Port = 0;
    double m_LastWaited = 0.0;
    std::unique_ptr<Worker> m_Worker;
};

// One socket over up to three transports: relay endpoints go to p_Relay, Steam ones to p_Steam,
// everything else to p_Udp. Any may be null. A host listens on all, so friends can join with a
// code, by address, or through Steam.
class MultiSocket final : public IDatagramSocket {
public:
    MultiSocket(std::unique_ptr<IDatagramSocket> p_Udp, std::unique_ptr<IDatagramSocket> p_Relay,
        std::unique_ptr<IDatagramSocket> p_Steam = nullptr) :
        m_Udp(std::move(p_Udp)), m_Relay(std::move(p_Relay)), m_Steam(std::move(p_Steam)) {}

    bool SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) override {
        IDatagramSocket* s_Socket = p_To.IsSteam() ? m_Steam.get() : p_To.IsRelay() ? m_Relay.get() : m_Udp.get();
        return s_Socket && s_Socket->SendTo(p_To, p_Data, p_Size);
    }

    int RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) override {
        // Round robin so a flood on one transport can't starve the others.
        IDatagramSocket* const s_Sockets[3] = { m_Udp.get(), m_Relay.get(), m_Steam.get() };

        for (int i = 0; i < 3; ++i) {
            m_Next = (m_Next + 1) % 3;
            IDatagramSocket* s_Socket = s_Sockets[m_Next];

            if (s_Socket) {
                const int s_Size = s_Socket->RecvFrom(p_From, p_Buffer, p_Capacity);

                if (s_Size >= 0) {
                    m_LastWaited = s_Socket->LastWaited();
                    return s_Size;
                }
            }
        }

        return -1;
    }

    double LastWaited() const override { return m_LastWaited; }

    bool HasSteam() const { return m_Steam != nullptr; }

private:
    std::unique_ptr<IDatagramSocket> m_Udp;
    std::unique_ptr<IDatagramSocket> m_Relay;
    std::unique_ptr<IDatagramSocket> m_Steam;
    int m_Next = 0;
    double m_LastWaited = 0.0;
};

// Resolves "host", "host:port", "a.b.c.d:port", or "steam:<SteamID64>" (a Steam friend). Uses
// p_DefaultPort when no port is given.
bool ResolveEndpoint(const std::string& p_Address, uint16_t p_DefaultPort, Endpoint& p_Out, std::string& p_Error);

// This PC's address on the local network (the one a router's port forward should point at),
// or empty if there is no network. Sends no packets.
std::string LocalLanAddress();

// This PC's Tailscale address (100.64.0.0/10), or empty when Tailscale isn't running.
std::string LocalTailscaleAddress();

} // namespace coop
