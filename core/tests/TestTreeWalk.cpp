// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include <functional>
#include <map>
#include <set>

#include "TestFramework.h"
#include "coop/TreeWalk.h"

using namespace coop;

namespace {
// Nodes by number, with their children; looking at a removed one is an error.
struct Forest {
    using Node = int;
    std::map<int, std::vector<int>> nodes;
    int touchedRemoved = 0;

    bool Lives(int p_Node) const { return nodes.contains(p_Node); }
    int64_t Count(int p_Node) {
        if (!nodes.contains(p_Node)) {
            ++touchedRemoved;
            return 0;
        }

        return static_cast<int64_t>(nodes[p_Node].size());
    }
    bool Child(int p_Node, int64_t p_Index, int& p_Out) {
        if (p_Index < 0 || p_Index >= Count(p_Node))
            return false;

        p_Out = nodes[p_Node][static_cast<size_t>(p_Index)];
        return p_Out != 0; // 0: an empty place
    }
    uint64_t ChildId(int, int64_t p_Index) const { return 1000 + static_cast<uint64_t>(p_Index); }
};

using Visits = std::vector<std::pair<uint64_t, int>>;

Forest Sample() {
    Forest s_Forest;
    s_Forest.nodes = { { 1, { 11, 0, 12 } }, { 11, { 111, 112 } }, { 12, { 121 } }, { 111, {} }, { 112, { 1121 } }, { 1121, {} }, { 121, {} },
        { 2, { 21 } }, { 21, {} } };
    return s_Forest;
}

Visits InSteps(Forest& p_Forest, int p_NodesAStep, const std::function<void(int)>& p_Between = {}) {
    TreeWalk<Forest> s_Walk;
    s_Walk.Begin({ { 1, 7 }, { 2, 9 } });
    Visits s_Out;

    for (int s_Step = 0; s_Step < 1000; ++s_Step) {
        int s_Left = p_NodesAStep;

        if (s_Walk.Step(p_Forest, [&](uint64_t p_Key, int p_Node) { s_Out.emplace_back(p_Key, p_Node); }, [&] { return --s_Left <= 0; }))
            return s_Out;

        if (p_Between)
            p_Between(s_Step);
    }

    return {};
}
}

// However it is cut up, the walk gives the same nodes, in the same order, with the same keys.
TEST(TreeWalk_TheSameInAnySteps) {
    Forest s_Forest = Sample();
    const Visits s_Whole = InSteps(s_Forest, 1 << 30);
    std::vector<int> s_Order;
    std::set<uint64_t> s_Keys;

    for (const auto& [s_Key, s_Node] : s_Whole) {
        s_Order.push_back(s_Node);
        s_Keys.insert(s_Key);
    }

    CHECK((s_Order == std::vector<int> { 11, 111, 112, 1121, 12, 121, 21 }));
    CHECK(s_Keys.size() == s_Whole.size());
    // (Both games name doors and items by these: they must never change between versions of one protocol.)
    CHECK(s_Whole[0].first == (7ull ^ 1000ull) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull);

    for (int s_Size : { 1, 2, 3, 5 })
        CHECK(InSteps(s_Forest, s_Size) == s_Whole);
}

// Things removed between two steps are left alone, and the rest is still visited.
TEST(TreeWalk_SurvivesRemovalsBetweenSteps) {
    for (int s_When = 0; s_When < 14; ++s_When) {
        Forest s_Forest = Sample();
        const Visits s_Seen = InSteps(s_Forest, 1, [&](int p_Step) {
            if (p_Step == s_When) {
                s_Forest.nodes[1] = { 0, 0, 12 }; // 11 and all below it
                for (int s_Gone : { 11, 111, 112, 1121 })
                    s_Forest.nodes.erase(s_Gone);
            }
        });

        CHECK(s_Forest.touchedRemoved == 0);
        CHECK(s_Seen.size() >= 3 && s_Seen.back().second == 21);
    }

    for (int s_When = 0; s_When < 14; ++s_When) { // a whole root (a brick of the level)
        Forest s_Forest = Sample();
        const Visits s_Seen = InSteps(s_Forest, 1, [&](int p_Step) {
            if (p_Step == s_When)
                for (int s_Gone : { 1, 11, 12, 111, 112, 1121, 121 })
                    s_Forest.nodes.erase(s_Gone);
        });

        CHECK(s_Forest.touchedRemoved == 0);
        CHECK(!s_Seen.empty() && s_Seen.back().second == 21);
    }
}

// A tree that contains itself ends.
TEST(TreeWalk_EndsInALoop) {
    Forest s_Forest;
    s_Forest.nodes = { { 1, { 1 } }, { 2, {} } };
    CHECK(InSteps(s_Forest, 4).size() == TreeWalk<Forest>::c_Deepest);
}
