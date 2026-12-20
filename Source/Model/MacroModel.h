#pragma once

#include <JuceHeader.h>

#include "MacroExpression.h"

#include <array>
#include <cmath>
#include <vector>

//==============================================================================
// 第 112 轮：宏（Macro）模型。
// 第 114 轮：**被调制改成函数表达式**。
//
// 用户规格（第 114 轮）：
//   · 单位是 %（内部 0..1）；
//   · 写固定编号（#1 = 宏 id 1），改名不变编号；
//   · 支持 + - * / ( ) 与 min/max/clamp；
//   · 优先级 **表达式 > 自动化 > 默认值**，高优先级直接覆盖（不是相加）；
//   · 注意递归：表达式引用其它宏要拓扑排序，成环 / 自引用要安全降级。
//
// 兼容：旧的"源宏 x 倍数 + 常数"调制项（mods）仍保留为数据，
//   ① 旧工程读取时自动翻译成等价表达式；
//   ② 没有表达式时仍按旧语义叠加（历史回归探针不炸）。
//
// ★ 音频线程硬约束：表达式在**消息线程**编译成扁平 ExprOp 数组，
//   音频线程只跑 Evaluate（栈上定长数组、只读 vector），零分配、无字符串。
//==============================================================================

namespace august {

constexpr int kMaxMacros = 32;

// 旧版调制项（保留用于迁移与兼容）：value += scale * source_value + offset。
struct MacroModulation
{
    int source_macro_id = 0;
    double scale = 1.0;
    double offset = 0.0;
};

struct MacroBinding
{
    juce::String target;
};

struct Macro
{
    int id = 0;
    juce::String name;
    double base = 0.0;                       // 默认值 0..1（UI 显示 0..100%）
    juce::String expression;                 // 第 114 轮：函数表达式（% 域），空 = 用自动化/默认值
    std::vector<MacroModulation> mods;       // 旧版调制项（迁移用）
    std::vector<MacroBinding> bindings;      // 本宏控制的参数
};

//==============================================================================
// 编译后的求值程序（消息线程构建，音频线程只读）。
//==============================================================================
struct MacroProgram
{
    struct Term
    {
        int source_index = -1;   // < 0 = 纯常数项
        float scale = 0.0f;
        float offset = 0.0f;
    };
    struct Node
    {
        int macro_id = 0;
        float base = 0.0f;
        int first_term = 0;
        int term_count = 0;
        bool has_expression = false;   // 表达式有效 → 优先级最高，直接覆盖
        bool degraded = false;         // 成环/自引用 → 表达式作废，走自动化/默认值
        int first_op = 0;
        int op_count = 0;
    };

    // nodes 已按依赖拓扑排序：表达式引用的 macro_index 一定 < 自身下标。
    std::array<Node, kMaxMacros> nodes {};
    std::vector<Term> terms;      // 旧版 mods 兼容
    std::vector<ExprOp> ops;      // 表达式扁平指令
    int count = 0;

    // base_override[i] >= 0 时是自动化曲线本块给的值。
    // out 长度至少 kMaxMacros。全程无分配、无锁、无字符串。
    void Evaluate (const float* base_override, float* out) const noexcept
    {
        for (int i = 0; i < count; ++i)
        {
            const Node& node = nodes[(size_t) i];
            double v = 0.0;

            if (node.has_expression)
            {
                // ① 表达式 > 自动化 > 默认值：直接覆盖，忽略 base_override 与 mods。
                v = (double) EvalMacroExpression (
                    ops.empty() ? nullptr : ops.data() + node.first_op,
                    node.op_count, out);
            }
            else
            {
                // ② 没有表达式（或环降级）：自动化覆盖默认值，再叠加旧版 mods。
                v = (base_override != nullptr && base_override[i] >= 0.0f)
                        ? (double) base_override[i] : (double) node.base;
                const int end = node.first_term + node.term_count;
                for (int t = node.first_term; t < end && t < (int) terms.size(); ++t)
                {
                    const Term& term = terms[(size_t) t];
                    const double src = term.source_index >= 0 && term.source_index < i
                                           ? (double) out[term.source_index] : 0.0;
                    v += (double) term.scale * src + (double) term.offset;
                }
            }

            if (! std::isfinite (v))
                v = 0.0;
            out[i] = (float) juce::jlimit (0.0, 1.0, v);
        }
    }

    int IndexOf (int macro_id) const noexcept
    {
        for (int i = 0; i < count; ++i)
            if (nodes[(size_t) i].macro_id == macro_id)
                return i;
        return -1;
    }

    // UI：某宏的表达式是否被降级（环/自引用）或编译失败。
    bool IsDegraded (int macro_id) const noexcept
    {
        const int idx = IndexOf (macro_id);
        return idx >= 0 && nodes[(size_t) idx].degraded;
    }
};

//==============================================================================
class MacroBank
{
public:
    const std::vector<Macro>& GetMacros() const noexcept { return _macros; }
    std::vector<Macro>& GetMacros() noexcept { return _macros; }

    int GetNumMacros() const noexcept { return (int) _macros.size(); }
    const Macro* Find (int id) const noexcept;
    Macro* Find (int id) noexcept;
    int IndexOf (int id) const noexcept;

    int Add (const juce::String& name, double base = 0.0);
    bool Remove (int id);

    void SetName (int id, const juce::String& name);
    void SetBase (int id, double base_01);
    void SetExpression (int id, const juce::String& expression);
    juce::String GetExpression (int id) const;

    // 旧版调制 API 保留（迁移/兼容用），新 UI 不再编辑 mods。
    void AddModulation (int id, const MacroModulation& mod);
    void RemoveModulation (int id, int index);
    void SetModulation (int id, int index, const MacroModulation& mod);
    void AddBinding (int id, const juce::String& target);
    void RemoveBinding (int id, int index);

    void Clear() { _macros.clear(); _next_id = 1; }

    juce::var ToJson() const;
    void FromJson (const juce::var& v);

    // 编译：解析表达式 → 收集依赖 → 拓扑排序 → 环/自引用降级。
    MacroProgram Compile() const;

private:
    std::vector<Macro> _macros;
    int _next_id = 1;
};

} // namespace august
