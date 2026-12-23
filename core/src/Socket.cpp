// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "coop/Socket.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace coop {

std::string Endpoint::ToString() const {
    if (IsSteam())
        return "steam:" + std::to_string(steamId);

    if (IsRelay())
        return "relay peer " + std::to_string(relayPeer);

    return std::to_string((ip >> 24) & 0xFF) + "." + std::to_string((ip >> 16) & 0xFF) + "." +
        std::to_string((ip >> 8) & 0xFF) + "." + std::to_string(ip & 0xFF) + ":" + std::to_string(port);
}

static bool EnsureWinsock() {
    static const bool s_Ok = [] {
        WSADATA s_Data;
        return WSAStartup(MAKEWORD(2, 2), &s_Data) == 0;
    }();

    return s_Ok;
}

struct UdpSocket::Worker {
    using Clock = std::chrono::steady_clock;

    struct Datagram {
        Endpoint peer;
        std::vector<uint8_t> data;
        Clock::time_point at;
    };

    // Far more than a session ever has waiting; past it, datagrams are dropped as the network would.
    static constexpr size_t c_MostWaiting = 4096;
    static constexpr size_t c_LargestDatagram = 2048;

    explicit Worker(SOCKET p_Socket) : socket(p_Socket) {
        wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        readable = WSACreateEvent();
    }

    ~Worker() {
        if (thread.joinable()) {
            {
                std::lock_guard s_Lock(mutex);
                stop = true;
            }

            SetEvent(wake);
            thread.join();
        }

        if (readable != WSA_INVALID_EVENT)
            WSACloseEvent(readable);

        if (wake)
            CloseHandle(wake);
    }

    bool Start() {
        if (!wake || readable == WSA_INVALID_EVENT || WSAEventSelect(socket, readable, FD_READ) != 0)
            return false;

        thread = std::thread([this] { Run(); });
        SetThreadPriority(thread.native_handle(), THREAD_PRIORITY_ABOVE_NORMAL); // (a loading game keeps every core busy)
        return true;
    }

    void Run() {
        const HANDLE s_Events[] = { wake, readable };
        std::deque<Datagram> s_Sending;

        for (;;) {
            // (The timeout only guards against a missed event.)
            WaitForMultipleObjects(2, s_Events, FALSE, waitMs);
            WSAResetEvent(readable);

            bool s_Stop;
            {
                std::lock_guard s_Lock(mutex);
                s_Sending.swap(outgoing);
                s_Stop = stop;

                if (!s_Sending.empty())
                    lastSent = Clock::now();
                else if (!s_Stop && keepEvery > 0.0 && std::chrono::duration<double>(Clock::now() - lastSent).count() >= keepEvery) {
                    lastSent = Clock::now();
                    s_Sending.push_back(keepAlive);
                }
            }

            for (const auto& s_Out : s_Sending)
                Send(s_Out);

            s_Sending.clear();

            if (s_Stop) // what was queued before (that we are leaving) has gone out
                return;

            Receive();
        }
    }

    void Send(const Datagram& p_Out) const {
        sockaddr_in s_Addr {};
        s_Addr.sin_family = AF_INET;
        s_Addr.sin_addr.s_addr = htonl(p_Out.peer.ip);
        s_Addr.sin_port = htons(p_Out.peer.port);
        sendto(socket, reinterpret_cast<const char*>(p_Out.data.data()), static_cast<int>(p_Out.data.size()), 0,
            reinterpret_cast<sockaddr*>(&s_Addr), sizeof(s_Addr));
    }

    void Receive() {
        uint8_t s_Buffer[c_LargestDatagram];

        // (A bounded burst, so a flood can't keep what we want to send waiting.)
        for (int i = 0; i < 256; ++i) {
            sockaddr_in s_Addr {};
            int s_AddrLen = sizeof(s_Addr);
            const int s_Received = recvfrom(socket, reinterpret_cast<char*>(s_Buffer), sizeof(s_Buffer), 0,
                reinterpret_cast<sockaddr*>(&s_Addr), &s_AddrLen);

            if (s_Received < 0) {
                // WSAEMSGSIZE means an oversized datagram; drop it and keep reading.
                if (WSAGetLastError() == WSAEMSGSIZE)
                    continue;

                return;
            }

            Datagram s_In;
            s_In.peer.ip = ntohl(s_Addr.sin_addr.s_addr);
            s_In.peer.port = ntohs(s_Addr.sin_port);
            s_In.data.assign(s_Buffer, s_Buffer + s_Received);
            s_In.at = Clock::now();

            std::lock_guard s_Lock(mutex);

            if (incoming.size() < c_MostWaiting)
                incoming.push_back(std::move(s_In));
        }

        SetEvent(wake); // more may be waiting
    }

    SOCKET socket;
    HANDLE wake = nullptr;
    WSAEVENT readable = WSA_INVALID_EVENT;
    std::thread thread;
    std::mutex mutex; // the rest below
    std::deque<Datagram> incoming;
    std::deque<Datagram> outgoing;
    Datagram keepAlive;
    double keepEvery = 0.0; // 0: none
    Clock::time_point lastSent {};
    bool stop = false;
    std::atomic<DWORD> waitMs = 250;
};

UdpSocket::UdpSocket() = default;

UdpSocket::~UdpSocket() {
    m_Worker.reset(); // before its socket closes

    if (m_Socket != static_cast<uintptr_t>(INVALID_SOCKET))
        closesocket(static_cast<SOCKET>(m_Socket));
}

std::unique_ptr<UdpSocket> UdpSocket::Open(uint16_t p_Port, std::string& p_Error) {
    if (!EnsureWinsock()) {
        p_Error = "WSAStartup failed";
        return nullptr;
    }

    const SOCKET s_Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (s_Socket == INVALID_SOCKET) {
        p_Error = "socket() failed: " + std::to_string(WSAGetLastError());
        return nullptr;
    }

    std::unique_ptr<UdpSocket> s_Result(new UdpSocket());
    s_Result->m_Socket = static_cast<uintptr_t>(s_Socket);

    u_long s_NonBlocking = 1;
    ioctlsocket(s_Socket, FIONBIO, &s_NonBlocking);

    // Stop Windows from reporting ICMP port-unreachable as WSAECONNRESET on later recvfrom calls.
    BOOL s_NewBehavior = FALSE;
    DWORD s_Returned = 0;
    WSAIoctl(s_Socket, _WSAIOW(IOC_VENDOR, 12), &s_NewBehavior, sizeof(s_NewBehavior), nullptr, 0, &s_Returned,
        nullptr, nullptr);

    // Room for about a second of the partner's traffic: a frame that takes long (a load, a hitch)
    // would otherwise lose what arrived meanwhile to the default 64 KB buffer.
    int s_Buffer = 1 << 20;
    setsockopt(s_Socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&s_Buffer), sizeof(s_Buffer));
    setsockopt(s_Socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&s_Buffer), sizeof(s_Buffer));

    sockaddr_in s_Addr {};
    s_Addr.sin_family = AF_INET;
    s_Addr.sin_addr.s_addr = htonl(INADDR_ANY);
    s_Addr.sin_port = htons(p_Port);

    if (bind(s_Socket, reinterpret_cast<sockaddr*>(&s_Addr), sizeof(s_Addr)) != 0) {
        p_Error = "Could not bind UDP port " + std::to_string(p_Port) + " (error " + std::to_string(WSAGetLastError()) +
            "). Is another copy already hosting?";
        return nullptr;
    }

    int s_Len = sizeof(s_Addr);
    getsockname(s_Socket, reinterpret_cast<sockaddr*>(&s_Addr), &s_Len);
    s_Result->m_Port = ntohs(s_Addr.sin_port);
    s_Result->m_Worker = std::make_unique<Worker>(s_Socket);

    if (!s_Result->m_Worker->Start()) {
        p_Error = "Could not start receiving (error " + std::to_string(WSAGetLastError()) + ").";
        return nullptr;
    }

    return s_Result;
}

void UdpSocket::KeepAlive(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size, double p_Every) {
    std::lock_guard s_Lock(m_Worker->mutex);
    m_Worker->keepAlive = { p_To, { p_Data, p_Data + p_Size }, {} };
    m_Worker->keepEvery = p_Every;
    m_Worker->waitMs = static_cast<DWORD>(std::clamp(p_Every * 500.0, 10.0, 250.0));
}

bool UdpSocket::SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) {
    {
        std::lock_guard s_Lock(m_Worker->mutex);

        if (m_Worker->outgoing.size() >= Worker::c_MostWaiting)
            return false;

        m_Worker->outgoing.push_back({ p_To, { p_Data, p_Data + p_Size }, {} });
    }

    SetEvent(m_Worker->wake);
    return true;
}

int UdpSocket::RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) {
    for (;;) {
        Worker::Datagram s_In;
        {
            std::lock_guard s_Lock(m_Worker->mutex);

            if (m_Worker->incoming.empty())
                return -1;

            s_In = std::move(m_Worker->incoming.front());
            m_Worker->incoming.pop_front();
        }

        if (s_In.data.size() > p_Capacity)
            continue; // oversized: dropped

        std::copy(s_In.data.begin(), s_In.data.end(), p_Buffer);
        p_From.ip = s_In.peer.ip;
        p_From.port = s_In.peer.port;
        m_LastWaited = std::chrono::duration<double>(Worker::Clock::now() - s_In.at).count();
        return static_cast<int>(s_In.data.size());
    }
}

bool ResolveEndpoint(const std::string& p_Address, uint16_t p_DefaultPort, Endpoint& p_Out, std::string& p_Error) {
    if (!EnsureWinsock()) {
        p_Error = "WSAStartup failed";
        return false;
    }

    // Pasted from a chat, an address often comes with a space, a tab or a line end around it: those
    // made "100.64.1.2:47047 " an "Invalid port".
    std::string s_Address = p_Address;
    const auto s_Space = [](char c) { return c == ' ' || c == 9 || c == 13 || c == 10; };

    while (!s_Address.empty() && s_Space(s_Address.front()))
        s_Address.erase(s_Address.begin());

    while (!s_Address.empty() && s_Space(s_Address.back()))
        s_Address.pop_back();

    // A Steam friend: "steam:<SteamID64>" (an individual account's id has 17 digits).
    if (s_Address.rfind("steam:", 0) == 0) {
        const std::string s_Digits = s_Address.substr(6);
        char* s_End = nullptr;
        const unsigned long long s_Id = std::strtoull(s_Digits.c_str(), &s_End, 10);

        if (s_Digits.size() < 15 || s_Digits.size() > 20 || *s_End != 0 || !s_Id) {
            p_Error = "Not a Steam friend's id: " + s_Digits;
            return false;
        }

        p_Out = Endpoint::Steam(s_Id);
        return true;
    }

    // Co-op is IPv4 only: an IPv6 address said so, instead of failing as a "port".
    if (std::count(s_Address.begin(), s_Address.end(), ':') > 1) {
        p_Error = "IPv6 addresses aren't supported: use the host's IPv4 address (like 100.64.1.2 or 192.168.1.20), or a join code";
        return false;
    }

    std::string s_Host = s_Address;
    uint16_t s_Port = p_DefaultPort;

    if (const auto s_Colon = s_Address.rfind(':'); s_Colon != std::string::npos) {
        s_Host = s_Address.substr(0, s_Colon);
        const std::string s_PortStr = s_Address.substr(s_Colon + 1);

        char* s_End = nullptr;
        const long s_Value = std::strtol(s_PortStr.c_str(), &s_End, 10);

        if (s_PortStr.empty() || *s_End != '\0' || s_Value <= 0 || s_Value > 65535) {
            p_Error = "Invalid port: " + s_PortStr;
            return false;
        }

        s_Port = static_cast<uint16_t>(s_Value);
    }

    while (!s_Host.empty() && s_Host.front() == ' ')
        s_Host.erase(s_Host.begin());

    while (!s_Host.empty() && s_Host.back() == ' ')
        s_Host.pop_back();

    if (s_Host.empty()) {
        p_Error = "No address given";
        return false;
    }

    addrinfo s_Hints {};
    s_Hints.ai_family = AF_INET;
    s_Hints.ai_socktype = SOCK_DGRAM;

    addrinfo* s_Result = nullptr;

    if (getaddrinfo(s_Host.c_str(), nullptr, &s_Hints, &s_Result) != 0 || !s_Result) {
        p_Error = "Could not resolve " + s_Host;
        return false;
    }

    const auto* s_Addr = reinterpret_cast<const sockaddr_in*>(s_Result->ai_addr);
    p_Out.ip = ntohl(s_Addr->sin_addr.s_addr);
    p_Out.port = s_Port;

    freeaddrinfo(s_Result);
    return true;
}

std::string LocalLanAddress() {
    if (!EnsureWinsock())
        return {};

    const SOCKET s_Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (s_Socket == INVALID_SOCKET)
        return {};

    // Connecting a UDP socket sends nothing; it only makes Windows pick the outgoing interface.
    sockaddr_in s_Remote {};
    s_Remote.sin_family = AF_INET;
    s_Remote.sin_port = htons(53);
    s_Remote.sin_addr.s_addr = htonl(0x08080808);

    std::string s_Result;
    sockaddr_in s_Local {};
    int s_Len = sizeof(s_Local);

    if (connect(s_Socket, reinterpret_cast<const sockaddr*>(&s_Remote), sizeof(s_Remote)) == 0 &&
        getsockname(s_Socket, reinterpret_cast<sockaddr*>(&s_Local), &s_Len) == 0 && s_Local.sin_addr.s_addr != 0)
        s_Result = Endpoint { ntohl(s_Local.sin_addr.s_addr), 0 }.ToString();

    closesocket(s_Socket);

    // ToString appends ":port".
    if (const auto s_Colon = s_Result.rfind(':'); s_Colon != std::string::npos)
        s_Result.resize(s_Colon);

    return s_Result;
}

std::string LocalTailscaleAddress() {
    // The network adapters' own addresses, read locally (no name lookup: looking up this PC's
    // name could wait on the network for seconds, and the mod checks every 15 s while idle). Only
    // an adapter that is up counts: a Tailscale that is installed but off has none.
    ULONG s_Size = 16 * 1024;
    std::vector<uint8_t> s_Buffer;
    ULONG s_Result = ERROR_BUFFER_OVERFLOW;

    for (int s_Try = 0; s_Try < 3 && s_Result == ERROR_BUFFER_OVERFLOW; ++s_Try) {
        s_Buffer.resize(s_Size);
        s_Result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(s_Buffer.data()), &s_Size);
    }

    if (s_Result != NO_ERROR)
        return {};

    for (auto* s_Adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(s_Buffer.data()); s_Adapter; s_Adapter = s_Adapter->Next) {
        if (s_Adapter->OperStatus != IfOperStatusUp)
            continue;

        for (auto* s_Unicast = s_Adapter->FirstUnicastAddress; s_Unicast; s_Unicast = s_Unicast->Next) {
            if (!s_Unicast->Address.lpSockaddr || s_Unicast->Address.lpSockaddr->sa_family != AF_INET)
                continue;

            const uint32_t s_Ip = ntohl(reinterpret_cast<const sockaddr_in*>(s_Unicast->Address.lpSockaddr)->sin_addr.s_addr);

            // Tailscale hands out addresses from the carrier-grade NAT block 100.64.0.0/10.
            if ((s_Ip & 0xFFC00000u) == 0x64400000u) {
                std::string s_Found = Endpoint { s_Ip, 0 }.ToString();
                s_Found.resize(s_Found.rfind(':'));
                return s_Found;
            }
        }
    }

    return {};
}

} // namespace coop
