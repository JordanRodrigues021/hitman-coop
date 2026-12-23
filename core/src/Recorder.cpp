// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "coop/Recorder.h"

#include <algorithm>
#include <cstring>

namespace coop {

static constexpr char c_Magic[] = "HCREC1\n";
static constexpr size_t c_MagicSize = sizeof(c_Magic) - 1;

RecordingSocket::RecordingSocket(std::unique_ptr<IDatagramSocket> p_Socket, const std::string& p_Path, const std::string& p_About, Clock p_Clock,
    uint64_t p_MaxBytes) :
    m_Socket(std::move(p_Socket)), m_File(p_Path, std::ios::binary | std::ios::trunc), m_Clock(std::move(p_Clock)), m_Left(p_MaxBytes) {
    m_Start = m_Clock();

    if (!m_File)
        return;

    std::string s_About = p_About;
    std::replace(s_About.begin(), s_About.end(), '\n', ' ');
    m_File.write(c_Magic, c_MagicSize);
    m_File << s_About << '\n';
}

bool RecordingSocket::SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) {
    Write(true, p_To, p_Data, p_Size);
    return m_Socket->SendTo(p_To, p_Data, p_Size);
}

int RecordingSocket::RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) {
    const int s_Size = m_Socket->RecvFrom(p_From, p_Buffer, p_Capacity);

    if (s_Size > 0)
        Write(false, p_From, p_Buffer, static_cast<size_t>(s_Size));

    return s_Size;
}

void RecordingSocket::Write(bool p_Sent, const Endpoint& p_Peer, const uint8_t* p_Data, size_t p_Size) {
    if (!m_File.is_open() || p_Size > 0xFFFF)
        return;

    if (m_Left < p_Size + 8) {
        m_File.close();
        return;
    }

    auto s_It = std::find(m_Peers.begin(), m_Peers.end(), p_Peer);

    if (s_It == m_Peers.end())
        s_It = m_Peers.insert(m_Peers.end(), p_Peer);

    const uint32_t s_At = static_cast<uint32_t>(std::max(0.0, (m_Clock() - m_Start) * 1000.0));
    const uint16_t s_Size = static_cast<uint16_t>(p_Size);
    uint8_t s_Head[8];
    std::memcpy(s_Head, &s_At, 4);
    s_Head[4] = p_Sent ? 1 : 0;
    s_Head[5] = static_cast<uint8_t>(std::min<std::ptrdiff_t>(s_It - m_Peers.begin(), 255));
    std::memcpy(s_Head + 6, &s_Size, 2);
    m_File.write(reinterpret_cast<const char*>(s_Head), sizeof(s_Head));
    m_File.write(reinterpret_cast<const char*>(p_Data), static_cast<std::streamsize>(p_Size));
    m_Left -= p_Size + 8;
}

bool LoadRecording(const std::string& p_Path, std::string& p_About, std::vector<RecordedPacket>& p_Packets, std::string& p_Error) {
    std::ifstream s_File(p_Path, std::ios::binary);
    char s_Magic[c_MagicSize] {};

    if (!s_File.read(s_Magic, c_MagicSize) || std::memcmp(s_Magic, c_Magic, c_MagicSize) != 0) {
        p_Error = s_File.is_open() ? "not a HITMAN Co-op recording" : "can't open it";
        return false;
    }

    std::getline(s_File, p_About);
    p_Packets.clear();
    uint8_t s_Head[8];

    while (s_File.read(reinterpret_cast<char*>(s_Head), sizeof(s_Head))) {
        uint32_t s_At;
        uint16_t s_Size;
        std::memcpy(&s_At, s_Head, 4);
        std::memcpy(&s_Size, s_Head + 6, 2);
        RecordedPacket s_Packet { s_At / 1000.0, s_Head[4] != 0, s_Head[5], std::vector<uint8_t>(s_Size) };

        if (!s_File.read(reinterpret_cast<char*>(s_Packet.data.data()), s_Size))
            break; // cut off in the middle of a packet

        p_Packets.push_back(std::move(s_Packet));
    }

    return true;
}

} // namespace coop
