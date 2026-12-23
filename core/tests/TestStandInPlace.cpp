// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include <algorithm>
#include <cmath>

#include "TestFramework.h"
#include "coop/StandInPlace.h"

using namespace coop;

namespace {
constexpr float c_Frame = 1.f / 60.f;
const auto c_Anywhere = [](Vec3) { return true; };
}

// Both on one spot: the partner's 47 is drawn beside ours, not in it.
TEST(StandIn_StepsAsideFromTheSameSpot) {
    StepAside s_Aside;
    const Transform s_Ours { { 10.f, 5.f, 2.f }, {} };
    Vec3 s_At = s_Aside.Place(s_Ours, { 13.f, 5.f, 2.f }, c_Frame, c_Anywhere), s_Last = s_Ours.pos;
    float s_Longest = 0.f;

    for (int i = 0; i < 120; ++i) {
        s_At = s_Aside.Place(s_Ours, s_Ours.pos, c_Frame, c_Anywhere);
        s_Longest = std::max(s_Longest, Distance(s_At, s_Last));
        s_Last = s_At;
    }

    CHECK(std::fabs(Distance(s_At, s_Ours.pos) - StepAside::c_Room) < 0.01f);
    CHECK(s_At.x > s_Ours.pos.x); // facing -Y, to our left
    CHECK(s_Longest < 0.11f);     // no jump

    // They walk off: back to exactly where they are.
    for (int i = 0; i < 120; ++i)
        s_At = s_Aside.Place(s_Ours, { 13.f, 5.f, 2.f }, c_Frame, c_Anywhere);

    CHECK(Distance(s_At, { 13.f, 5.f, 2.f }) < 0.001f);
}

// Appearing on our spot (a mission starts): beside us from the first frame.
TEST(StandIn_AppearsBesideUs) {
    StepAside s_Aside;
    const Transform s_Ours { { 1.f, 2.f, 3.f }, {} };
    CHECK(std::fabs(Distance(s_Aside.Place(s_Ours, s_Ours.pos, 0.f, c_Anywhere), s_Ours.pos) - StepAside::c_Room) < 0.01f);
}

TEST(StandIn_StepsAsideOnlyWhereThereIsRoom) {
    const Transform s_Ours { { 0.f, 0.f, 0.f }, {} };
    StepAside s_Aside;
    Vec3 s_At;

    // A wall to our left.
    for (int i = 0; i < 120; ++i)
        s_At = s_Aside.Place(s_Ours, {}, c_Frame, [](Vec3 p_At) { return p_At.x < 0.3f; });

    CHECK(s_At.x < 0.3f);
    CHECK(Distance(s_At, {}) > 0.6f);

    // Nowhere at all: where they really are.
    s_Aside.Reset();

    for (int i = 0; i < 120; ++i)
        s_At = s_Aside.Place(s_Ours, { 0.1f, 0.f, 0.f }, c_Frame, [](Vec3) { return false; });

    CHECK(Distance(s_At, { 0.1f, 0.f, 0.f }) < 0.001f);

    // A floor above us is none of our business.
    s_Aside.Reset();
    s_At = s_Aside.Place(s_Ours, { 0.f, 0.f, 3.f }, 0.1f, c_Anywhere);
    CHECK(Distance(s_At, { 0.f, 0.f, 3.f }) < 0.001f);
}

TEST(StandIn_InTheWayOnlyRightBeforeTheScope) {
    const Vec3 s_Eye { 0.f, 0.f, 1.6f }, s_Forward { 0.f, -1.f, 0.f };
    CHECK(BlocksSight(s_Eye, s_Forward, { 0.f, -2.f, 0.f }, false));
    CHECK(!BlocksSight(s_Eye, s_Forward, { 0.f, 2.f, 0.f }, false));    // behind us
    CHECK(!BlocksSight(s_Eye, s_Forward, { -0.7f, 0.f, 0.f }, false));  // beside us, stepped aside
    CHECK(!BlocksSight(s_Eye, s_Forward, { 0.f, -30.f, 0.f }, false));  // far off: seen, as they should be
    CHECK(!BlocksSight(s_Eye, s_Forward, { 0.f, -2.f, -3.f }, false));  // a floor below
}
