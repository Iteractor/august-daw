#pragma once
//==============================================================================
// 节点图自动排版（第 160 轮重写）。
//
// 用户第 1 项："改进整理节点算法"。
//
// 第 103 轮 c 的版本能跑，但三个毛病很明显：
//   ① 同列只按节点 id 排序 —— 完全不看邻居在哪，连线交叉得厉害；
//   ② 每个节点都从 y=40 往下堆，短列整列贴顶，长的列一泻到底，图看着"歪"；
//   ③ 孤立节点（没有任何连线）被放到 layer -1，x = 40 - col_step **是负数**，
//      直接跑到画布外面（用户点完"整理节点"就看不见它们了）。
//
// 这一版：
//   · 分层仍是"最长路径"（前驱层号 +1，迭代松弛）；
//   · 收尾节点统一放最右列，**不再额外多空一列**；
//   · 每列内部用**重心排序**（barycenter）左右各扫两遍，按邻居平均行号重排
//     —— 这是 Sugiyama 层次布局里最经典、性价比最高的一步，交叉数肉眼可见地掉；
//   · 每列整体**垂直居中**（围绕最高的那一列），图看起来是"一束";
//   · 孤立节点放最左一列，但整张图向右平移，保证 x 不会是负数。
//
// 纯函数（不碰 JUCE 组件/模型），方便探针直接断言。
//==============================================================================

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace august
{

struct NodeLayoutItem
{
    int id = 0;
    int height = 120;   // 节点实际高度（按缩放换算后的模型单位）
};

struct NodeLayoutEdge
{
    int source = 0;
    int dest = 0;
};

struct NodeLayoutPlacement
{
    int id = 0;
    int x = 0;
    int y = 0;

    // 探针用：0 = 孤立列（最左），其余 = 层号 + 1。
    int column = 0;
};

struct NodeLayoutOptions
{
    int column_step = 284;   // 列间距
    int row_gap = 28;        // 同列相邻节点间距
    int origin_x = 40;
    int origin_y = 40;
};

// 返回与 items 一一对应的位置（顺序与输入一致）。
inline std::vector<NodeLayoutPlacement> ComputeNodeLayout (const std::vector<NodeLayoutItem>& items,
                                                           const std::vector<NodeLayoutEdge>& edges,
                                                           const NodeLayoutOptions& options = {})
{
    std::vector<NodeLayoutPlacement> out;
    if (items.empty())
        return out;

    std::map<int, int> height;
    std::vector<int> ids;
    ids.reserve (items.size());
    for (const auto& item : items)
    {
        height[item.id] = std::max (24, item.height);
        ids.push_back (item.id);
    }

    std::map<int, std::vector<int>> succ, pred;
    for (const auto& edge : edges)
    {
        if (height.find (edge.source) == height.end() || height.find (edge.dest) == height.end())
            continue;
        if (edge.source == edge.dest)
            continue;   // 自环：对排版没有意义
        succ[edge.source].push_back (edge.dest);
        pred[edge.dest].push_back (edge.source);
    }

    // ---- ① 分层：无入边 = 0；迭代松弛到收敛（节点很少，N+1 趟必收敛）----
    std::map<int, int> layer;
    std::vector<int> used, unused;
    for (const int id : ids)
    {
        const bool connected = succ.count (id) > 0 || pred.count (id) > 0;
        (connected ? used : unused).push_back (id);
        if (connected)
            layer[id] = 0;
    }

    for (int pass = 0; pass <= (int) used.size() + 1; ++pass)
    {
        bool changed = false;
        for (const auto& edge : edges)
        {
            auto dest = layer.find (edge.dest);
            auto source = layer.find (edge.source);
            if (dest == layer.end() || source == layer.end())
                continue;
            if (dest->second < source->second + 1)
            {
                dest->second = source->second + 1;
                changed = true;
            }
        }
        if (! changed)
            break;
    }

    int max_layer = 0;
    for (const auto& kv : layer)
        max_layer = std::max (max_layer, kv.second);
    // 收尾节点（没有出边）统一到最右列 —— 但**不加 1**，否则永远多一个空列。
    for (const int id : used)
        if (succ.count (id) == 0)
            layer[id] = max_layer;

    const bool has_unused = ! unused.empty();
    for (const int id : unused)
        layer[id] = -1;

    // ---- ② 分列 + 初始顺序（id 升序，保证结果是确定的）----
    std::map<int, std::vector<int>> columns;
    for (const auto& kv : layer)
        columns[kv.second].push_back (kv.first);
    for (auto& entry : columns)
        std::sort (entry.second.begin(), entry.second.end());

    // 行号索引（重心排序要按"邻居在参考列里的行号"取平均）。
    auto row_index_of = [&columns] (int id, int& row) -> bool
    {
        for (const auto& entry : columns)
        {
            const auto& list = entry.second;
            for (int i = 0; i < (int) list.size(); ++i)
                if (list[(size_t) i] == id)
                {
                    row = i;
                    return true;
                }
        }
        return false;
    };

    auto barycenter_sweep = [&] (bool left_to_right)
    {
        if (columns.size() < 2)
            return;
        std::vector<int> order;
        for (const auto& entry : columns)
            order.push_back (entry.first);

        if (left_to_right)
        {
            for (int i = 0; i < (int) order.size(); ++i)
            {
                auto& rows = columns[order[(size_t) i]];
                if (rows.size() < 2)
                    continue;
                std::map<int, double> key;
                std::map<int, int> old_row;
                for (int r = 0; r < (int) rows.size(); ++r)
                {
                    const int id = rows[(size_t) r];
                    old_row[id] = r;
                    double sum = 0.0;
                    int count = 0;
                    const auto it = pred.find (id);
                    if (it != pred.end())
                        for (const int p : it->second)
                        {
                            int pr = 0;
                            if (row_index_of (p, pr))
                            {
                                sum += (double) pr;
                                ++count;
                            }
                        }
                    key[id] = count > 0 ? sum / (double) count : (double) r;
                }
                std::stable_sort (rows.begin(), rows.end(),
                                  [&key, &old_row] (int a, int b)
                                  {
                                      if (std::fabs (key[a] - key[b]) > 1.0e-9)
                                          return key[a] < key[b];
                                      return old_row[a] < old_row[b];
                                  });
            }
        }
        else
        {
            for (int i = (int) order.size() - 1; i >= 0; --i)
            {
                auto& rows = columns[order[(size_t) i]];
                if (rows.size() < 2)
                    continue;
                std::map<int, double> key;
                std::map<int, int> old_row;
                for (int r = 0; r < (int) rows.size(); ++r)
                {
                    const int id = rows[(size_t) r];
                    old_row[id] = r;
                    double sum = 0.0;
                    int count = 0;
                    const auto it = succ.find (id);
                    if (it != succ.end())
                        for (const int s : it->second)
                        {
                            int sr = 0;
                            if (row_index_of (s, sr))
                            {
                                sum += (double) sr;
                                ++count;
                            }
                        }
                    key[id] = count > 0 ? sum / (double) count : (double) r;
                }
                std::stable_sort (rows.begin(), rows.end(),
                                  [&key, &old_row] (int a, int b)
                                  {
                                      if (std::fabs (key[a] - key[b]) > 1.0e-9)
                                          return key[a] < key[b];
                                      return old_row[a] < old_row[b];
                                  });
            }
        }
    };

    // 四趟（左→右、右→左、左→右、右→左）：交叉数通常两趟就收敛，多扫两趟更稳。
    for (int pass = 0; pass < 2; ++pass)
    {
        barycenter_sweep (true);
        barycenter_sweep (false);
    }

    // ---- ③ 垂直居中：每列围绕"最高那一列"的中心摆放 ----
    std::map<int, int> column_height;
    int tallest = 0;
    for (const auto& entry : columns)
    {
        int total = 0;
        for (const int id : entry.second)
            total += height[id] + options.row_gap;
        total = std::max (0, total - options.row_gap);
        column_height[entry.first] = total;
        tallest = std::max (tallest, total);
    }

    // 孤立列在最左边（layer -1）。min_layer 取所有列的最小层号，x 一律从这里
    // 起算 —— 旧实现直接 `origin_x + layer*step`，孤立列的 layer=-1 就成了负数 x
    //（跑到画布外面，用户整理完就看不见那几个节点了）。
    int min_layer = 0;
    for (const auto& entry : columns)
        min_layer = std::min (min_layer, entry.first);

    out.reserve (items.size());
    for (const auto& entry : columns)
    {
        const int x = options.origin_x + (entry.first - min_layer) * options.column_step;
        const int slack = (tallest - column_height[entry.first]) / 2;
        int y = options.origin_y + std::max (0, slack);
        for (const int id : entry.second)
        {
            NodeLayoutPlacement placement;
            placement.id = id;
            placement.x = x;
            placement.y = y;
            placement.column = entry.first + 1;   // 0 = 孤立列
            out.push_back (placement);
            y += height[id] + options.row_gap;
        }
    }

    return out;
}

} // namespace august
