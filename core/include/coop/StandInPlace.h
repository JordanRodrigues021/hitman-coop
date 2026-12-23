// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <algorithm>
#include <cmath>

#include "Math.h"

// Where the partner's 47 is drawn when it would be in our way. Only this game's picture changes:
// nothing here is ever sent.
namespace coop {

// Both players start a mission on the same spot, and one 47 stood inside the other (on a sniper map for
// all of it). Closer than c_Room to ours the partner's is drawn beside it instead, moving there and back
// smoothly.
class StepAside {
public:
    static constexpr float c_Room = 0.7f;    // m between the two, from middle to middle
    static constexpr float c_Storey = 1.2f;  // higher or lower than this, they aren't in each other's way
    static constexpr float c_Speed = 6.f;    // m/s at most; slower, and it shoves our 47 about meanwhile

    // p_Free(place): can somebody stand there, seen from ours (no wall between, floor under it)?
    template <typename TFree>
    Vec3 Place(const Transform& p_Ours, Vec3 p_Theirs, float p_Dt, const TFree& p_Free) {
        const Vec3 s_Goal = Goal(p_Ours, p_Theirs, p_Free);
        const Vec3 s_Left = s_Goal - m_Offset;
        const float s_Far = Length(s_Left);
        const float s_Step = c_Speed * std::clamp(p_Dt, 0.f, 0.1f);
        m_Offset = !m_Placed || s_Far <= s_Step ? s_Goal : m_Offset + s_Left * (s_Step / s_Far);
        m_Placed = true; // (just appeared: there at once)
        return p_Theirs + m_Offset;
    }

    void Reset() { *this = {}; }

private:
    template <typename TFree>
    Vec3 Goal(const Transform& p_Ours, Vec3 p_Theirs, const TFree& p_Free) {
        const Vec3 s_Apart { p_Theirs.x - p_Ours.pos.x, p_Theirs.y - p_Ours.pos.y, 0.f };
        const float s_Distance = std::sqrt(s_Apart.x * s_Apart.x + s_Apart.y * s_Apart.y);

        if (s_Distance >= c_Room || std::fabs(p_Theirs.z - p_Ours.pos.z) > c_Storey) {
            m_Chosen = false;
            return {};
        }

        // On the side they are on; on the very same spot, to our left (the camera
        // looks over our right shoulder), and then wherever that was.
        if (s_Distance > 0.2f)
            m_Side = s_Apart * (1.f / s_Distance);
        else if (!m_Chosen)
            m_Side = Left(p_Ours.rot);

        m_Chosen = true;

        for (const float s_Turn : { 0.f, 0.785f, -0.785f, 1.571f, -1.571f, 2.356f, -2.356f, 3.1416f }) {
            const float c = std::cos(s_Turn), s = std::sin(s_Turn);
            const Vec3 s_Side { m_Side.x * c - m_Side.y * s, m_Side.x * s + m_Side.y * c, 0.f };
            Vec3 s_Place = p_Ours.pos + s_Side * c_Room;
            s_Place.z = p_Theirs.z;

            if (p_Free(s_Place)) {
                m_Side = s_Side;
                return s_Place - p_Theirs;
            }
        }

        return {}; // nowhere to go: as they really stand
    }

    // Characters face their local -Y, so their left is local +X.
    static Vec3 Left(const Quat& q) {
        const Vec3 s_Left { 1.f - 2.f * (q.y * q.y + q.z * q.z), 2.f * (q.x * q.y + q.w * q.z), 0.f };
        const float s_Long = std::sqrt(s_Left.x * s_Left.x + s_Left.y * s_Left.y);
        return s_Long > 0.01f ? s_Left * (1.f / s_Long) : Vec3 { 1.f, 0.f, 0.f };
    }

    Vec3 m_Offset;
    Vec3 m_Side;
    bool m_Chosen = false;
    bool m_Placed = false;
};

// Someone standing at p_Feet, right before a scope: they fill it. p_Now: they are hidden for it already
// (they come back a little later than they go, so they don't flicker at the edge).
inline bool BlocksSight(Vec3 p_Eye, Vec3 p_Forward, Vec3 p_Feet, bool p_Now) {
    const float s_Wide = p_Now ? 0.75f : 0.55f, s_Far = p_Now ? 5.f : 4.f;

    // Along the line of sight, a hand's width at a time.
    for (float s_At = 0.f; s_At <= s_Far; s_At += 0.1f) {
        const Vec3 s_Point = p_Eye + p_Forward * s_At;
        const float x = s_Point.x - p_Feet.x, y = s_Point.y - p_Feet.y, z = s_Point.z - p_Feet.z;

        if (x * x + y * y < s_Wide * s_Wide && z > -0.2f && z < 2.1f)
            return true;
    }

    return false;
}

} // namespace coop
