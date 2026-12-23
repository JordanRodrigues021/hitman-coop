// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <cstdint>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Socket.h"

namespace coop {

// A session's packets, both ways, with when they came: what a desync is worked out from afterwards.
// The file says nothing of who was at the other end: addresses are left out, each is only a number in
// the order they turned up.
//
//   "HCREC1\n", one line about the recording, then per packet:
//   u32 milliseconds since the start | u8 1 sent, 0 received | u8 peer number | u16 size | bytes
struct RecordedPacket {
    double at = 0.0;
    bool sent = false;
    uint8_t peer = 0;
    std::vector<uint8_t> data;
};

// Passes everything on to the socket it wraps, and writes it down. Stops writing (never sending) at
// p_MaxBytes, so a forgotten setting can't fill a disk.
class RecordingSocket final : public IDatagramSocket {
public:
    using Clock = std::function<double()>;

    RecordingSocket(std::unique_ptr<IDatagramSocket> p_Socket, const std::string& p_Path, const std::string& p_About, Clock p_Clock,
        uint64_t p_MaxBytes = 256ull << 20);

    bool SendTo(const Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) override;
    int RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) override;
    double LastWaited() const override { return m_Socket->LastWaited(); }

    bool Recording() const { return m_File.is_open(); }

private:
    void Write(bool p_Sent, const Endpoint& p_Peer, const uint8_t* p_Data, size_t p_Size);

    std::unique_ptr<IDatagramSocket> m_Socket;
    std::ofstream m_File;
    Clock m_Clock;
    double m_Start = 0.0;
    uint64_t m_Left;
    std::vector<Endpoint> m_Peers;
};

// Reads a recording whole. False (with why) if it isn't one; one cut short gives what is there.
bool LoadRecording(const std::string& p_Path, std::string& p_About, std::vector<RecordedPacket>& p_Packets, std::string& p_Error);

} // namespace coop
