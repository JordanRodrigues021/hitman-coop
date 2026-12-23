// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// A walk through a big tree (a level: two million entities in Paris) that can stop after any node and go on
// in a later frame. A walk in one go stood the game still for up to a third of a second.
namespace coop {

// Tree: using Node = ... (copyable, ==); bool Lives(Node root); int64_t Count(Node);
//       bool Child(Node, int64_t, Node& out); uint64_t ChildId(Node, int64_t).
template <typename Tree>
class TreeWalk {
public:
    using Node = typename Tree::Node;
    static constexpr size_t c_Deepest = 17;

    void Begin(std::vector<std::pair<Node, uint64_t>> p_Roots) {
        m_Roots = std::move(p_Roots);
        m_NextRoot = 0;
        m_Path.clear();
    }

    // Goes on until everything was visited (true) or p_Enough() says so (false: call it again later).
    // p_Visit(key, node) gets every node below the roots once, parents first. Its key is made of the ids on
    // the way down from its root: the same in both games.
    template <typename TVisit, typename TEnough>
    bool Step(Tree& p_Tree, TVisit&& p_Visit, TEnough&& p_Enough) {
        DropWhatIsGone(p_Tree);

        for (;;) {
            if (m_Path.empty()) {
                if (m_NextRoot >= m_Roots.size())
                    return true;

                const auto s_Root = m_Roots[m_NextRoot++];

                if (p_Tree.Lives(s_Root.first))
                    m_Path.push_back({ s_Root.first, s_Root.second, 0, p_Tree.Count(s_Root.first) });
            }
            else if (m_Path.back().next >= m_Path.back().count) {
                m_Path.pop_back();
            }
            else {
                Level& s_Level = m_Path.back();
                const int64_t s_Index = s_Level.next++;
                Node s_Child {};

                if (p_Tree.Child(s_Level.node, s_Index, s_Child)) {
                    const uint64_t s_Key = (s_Level.key ^ p_Tree.ChildId(s_Level.node, s_Index)) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull;
                    p_Visit(s_Key, s_Child);

                    if (m_Path.size() < c_Deepest)
                        m_Path.push_back({ s_Child, s_Key, 0, p_Tree.Count(s_Child) }); // (s_Level is gone now)
                }
            }

            if (p_Enough())
                return false;
        }
    }

private:
    struct Level {
        Node node;
        uint64_t key;
        int64_t next;  // the child to visit next
        int64_t count;
    };

    // Between two steps the game may have removed something we were in the middle of: its nodes aren't
    // touched again, the walk goes on beside it.
    void DropWhatIsGone(Tree& p_Tree) {
        if (m_Path.empty())
            return;

        if (!p_Tree.Lives(m_Path.front().node)) {
            m_Path.clear();
            return;
        }

        for (size_t i = 0; i + 1 < m_Path.size(); ++i) {
            Node s_Now {};
            m_Path[i].count = p_Tree.Count(m_Path[i].node);

            if (m_Path[i].next > m_Path[i].count || !p_Tree.Child(m_Path[i].node, m_Path[i].next - 1, s_Now) || !(s_Now == m_Path[i + 1].node)) {
                m_Path.resize(i + 1);
                return;
            }
        }

        m_Path.back().count = p_Tree.Count(m_Path.back().node);
    }

    std::vector<std::pair<Node, uint64_t>> m_Roots;
    size_t m_NextRoot = 0;
    std::vector<Level> m_Path;
};
}
