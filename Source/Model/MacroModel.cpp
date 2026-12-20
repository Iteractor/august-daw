#include "MacroModel.h"

#include <algorithm>
#include <set>

namespace august {

namespace
{
constexpr const char* kKeyId         = "id";
constexpr const char* kKeyName       = "name";
constexpr const char* kKeyBase       = "base";
constexpr const char* kKeyExpression = "expr";
constexpr const char* kKeyMods       = "mods";
constexpr const char* kKeySource     = "source";
constexpr const char* kKeyScale      = "scale";
constexpr const char* kKeyOffset     = "offset";
constexpr const char* kKeyBindings   = "bindings";
constexpr const char* kKeyTarget     = "target";

juce::String Number (double v)
{
    return juce::String (v, 4).trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
}

// 旧版 mods（0..1 域）翻译成 % 域表达式：
//   v = base + Σ(scale*src + offset)
//   v% = base*100 + Σ(scale*#src + offset*100)
juce::String ModsToExpression (const Macro& m)
{
    juce::String s = Number (m.base * 100.0);
    for (const auto& mod : m.mods)
    {
        if (mod.source_macro_id > 0 && std::abs (mod.scale) > 1.0e-12)
            s << " + " << Number (mod.scale) << "*#" << juce::String (mod.source_macro_id);
        if (std::abs (mod.offset) > 1.0e-12)
            s << " + " << Number (mod.offset * 100.0);
    }
    return s;
}
} // namespace

const Macro* MacroBank::Find (int id) const noexcept
{
    for (const auto& m : _macros)
        if (m.id == id)
            return &m;
    return nullptr;
}

Macro* MacroBank::Find (int id) noexcept
{
    for (auto& m : _macros)
        if (m.id == id)
            return &m;
    return nullptr;
}

int MacroBank::IndexOf (int id) const noexcept
{
    for (int i = 0; i < (int) _macros.size(); ++i)
        if (_macros[(size_t) i].id == id)
            return i;
    return -1;
}

int MacroBank::Add (const juce::String& name, double base)
{
    if ((int) _macros.size() >= kMaxMacros)
        return 0;

    Macro m;
    m.id = _next_id++;
    m.name = name.isNotEmpty() ? name : juce::String (u8"宏 ") + juce::String (m.id);
    m.base = juce::jlimit (0.0, 1.0, base);
    _macros.push_back (m);
    return m.id;
}

bool MacroBank::Remove (int id)
{
    const int idx = IndexOf (id);
    if (idx < 0)
        return false;
    _macros.erase (_macros.begin() + idx);

    // 其它宏里指向被删宏的旧调制项一并清掉；表达式里的 #id 留着（运行时按 0 处理，
    // 且不改用户写过的文本），UI 会在图例里标出"编号不存在"。
    for (auto& m : _macros)
        for (auto it = m.mods.begin(); it != m.mods.end();)
            it = (it->source_macro_id == id) ? m.mods.erase (it) : it + 1;
    return true;
}

void MacroBank::SetName (int id, const juce::String& name)
{
    if (auto* m = Find (id))
        m->name = name;
}

void MacroBank::SetBase (int id, double base_01)
{
    if (auto* m = Find (id))
        m->base = juce::jlimit (0.0, 1.0, base_01);
}

void MacroBank::SetExpression (int id, const juce::String& expression)
{
    if (auto* m = Find (id))
        m->expression = expression;
}

juce::String MacroBank::GetExpression (int id) const
{
    const auto* m = Find (id);
    return m != nullptr ? m->expression : juce::String();
}

void MacroBank::AddModulation (int id, const MacroModulation& mod)
{
    if (auto* m = Find (id))
        if ((int) m->mods.size() < 16)
            m->mods.push_back (mod);
}

void MacroBank::RemoveModulation (int id, int index)
{
    if (auto* m = Find (id))
        if (index >= 0 && index < (int) m->mods.size())
            m->mods.erase (m->mods.begin() + index);
}

void MacroBank::SetModulation (int id, int index, const MacroModulation& mod)
{
    if (auto* m = Find (id))
        if (index >= 0 && index < (int) m->mods.size())
            m->mods[(size_t) index] = mod;
}

void MacroBank::AddBinding (int id, const juce::String& target)
{
    if (target.isEmpty())
        return;
    if (auto* m = Find (id))
    {
        for (const auto& b : m->bindings)
            if (b.target == target)
                return;
        if ((int) m->bindings.size() < 16)
            m->bindings.push_back ({ target });
    }
}

void MacroBank::RemoveBinding (int id, int index)
{
    if (auto* m = Find (id))
        if (index >= 0 && index < (int) m->bindings.size())
            m->bindings.erase (m->bindings.begin() + index);
}

//==============================================================================
juce::var MacroBank::ToJson() const
{
    juce::Array<juce::var> arr;
    for (const auto& m : _macros)
    {
        juce::var obj (new juce::DynamicObject());
        auto* d = obj.getDynamicObject();
        d->setProperty (kKeyId, m.id);
        d->setProperty (kKeyName, m.name);
        d->setProperty (kKeyBase, m.base);
        d->setProperty (kKeyExpression, m.expression);

        juce::Array<juce::var> mods;
        for (const auto& mod : m.mods)
        {
            juce::var mo (new juce::DynamicObject());
            auto* md = mo.getDynamicObject();
            md->setProperty (kKeySource, mod.source_macro_id);
            md->setProperty (kKeyScale, mod.scale);
            md->setProperty (kKeyOffset, mod.offset);
            mods.add (mo);
        }
        d->setProperty (kKeyMods, mods);

        juce::Array<juce::var> bindings;
        for (const auto& b : m.bindings)
        {
            juce::var bo (new juce::DynamicObject());
            bo.getDynamicObject()->setProperty (kKeyTarget, b.target);
            bindings.add (bo);
        }
        d->setProperty (kKeyBindings, bindings);
        arr.add (obj);
    }
    return juce::var (arr);
}

void MacroBank::FromJson (const juce::var& v)
{
    Clear();
    if (! v.isArray())
        return;
    for (const auto& item : *v.getArray())
    {
        auto* d = item.getDynamicObject();
        if (d == nullptr)
            continue;
        Macro m;
        m.id = (int) d->getProperty (kKeyId);
        m.name = d->getProperty (kKeyName).toString();
        m.base = juce::jlimit (0.0, 1.0, (double) d->getProperty (kKeyBase));
        m.expression = d->getProperty (kKeyExpression).toString();
        if (m.id <= 0)
            continue;

        const auto mods = d->getProperty (kKeyMods);
        if (mods.isArray())
            for (const auto& mi : *mods.getArray())
                if (auto* md = mi.getDynamicObject())
                {
                    MacroModulation mod;
                    mod.source_macro_id = (int) md->getProperty (kKeySource);
                    mod.scale = (double) md->getProperty (kKeyScale);
                    mod.offset = (double) md->getProperty (kKeyOffset);
                    m.mods.push_back (mod);
                }

        // 第 114 轮迁移：旧工程只有 mods、没有 expr → 翻成等价表达式。
        // mods 原样保留（旧版程序打开仍能用），但新求值以表达式为准。
        if (m.expression.trim().isEmpty() && ! m.mods.empty())
            m.expression = ModsToExpression (m);

        const auto bindings = d->getProperty (kKeyBindings);
        if (bindings.isArray())
            for (const auto& bi : *bindings.getArray())
                if (auto* bd = bi.getDynamicObject())
                    m.bindings.push_back ({ bd->getProperty (kKeyTarget).toString() });

        _macros.push_back (m);
        _next_id = juce::jmax (_next_id, m.id + 1);
    }
}

//==============================================================================
// 第 114 轮编译：
//   ① 消息线程解析所有表达式，收集 #编号 依赖；
//   ② Kahn 拓扑排序；成环/自引用时把剩余宏标记 degraded（表达式作废，
//      降级到自动化 / 默认值），绝不产生递归求值或读到未初始化的值；
//   ③ 把 kPushMacro 的 macro_id 翻成拓扑序下标，且只准引用已算好的（rank < 当前）；
//   ④ 没有表达式的宏仍走旧版 mods 路径（兼容旧探针 / 旧工程）。
//==============================================================================
MacroProgram MacroBank::Compile() const
{
    MacroProgram program;
    const int n = juce::jmin (kMaxMacros, (int) _macros.size());

    std::vector<ExprCompileResult> compiled ((size_t) n);
    for (int i = 0; i < n; ++i)
        compiled[(size_t) i] = CompileMacroExpression (_macros[(size_t) i].expression);

    auto dependencies = [&] (int i) -> std::vector<int>
    {
        std::vector<int> d = compiled[(size_t) i].deps;
        for (const auto& mod : _macros[(size_t) i].mods)
            if (mod.source_macro_id > 0)
                d.push_back (mod.source_macro_id);
        std::sort (d.begin(), d.end());
        d.erase (std::unique (d.begin(), d.end()), d.end());
        return d;
    };

    std::vector<int> order;
    order.reserve ((size_t) n);
    std::vector<bool> done ((size_t) n, false);
    std::set<int> degraded_ids;

    while ((int) order.size() < n)
    {
        int picked = -1;
        for (int i = 0; i < n; ++i)
        {
            if (done[(size_t) i])
                continue;
            bool ready = true;
            for (int dep_id : dependencies (i))
            {
                const int dep = IndexOf (dep_id);
                if (dep >= 0 && dep < n && ! done[(size_t) dep])
                {
                    // 自引用也走这里 → 永远 ready=false → 判为环。
                    ready = false;
                    break;
                }
            }
            if (ready)
            {
                picked = i;
                break;
            }
        }
        if (picked < 0)
        {
            // 环：剩下的全部降级，按原顺序追加，保证程序仍然完整可求值。
            for (int i = 0; i < n; ++i)
                if (! done[(size_t) i])
                    degraded_ids.insert (_macros[(size_t) i].id);
            for (int i = 0; i < n; ++i)
                if (! done[(size_t) i]) { picked = i; break; }
        }
        if (picked < 0)
            break;
        done[(size_t) picked] = true;
        order.push_back (picked);
    }

    // macro_id -> 拓扑序下标
    auto rankOf = [&] (int macro_id) -> int
    {
        for (int r = 0; r < (int) order.size(); ++r)
            if (_macros[(size_t) order[(size_t) r]].id == macro_id)
                return r;
        return -1;
    };

    for (int rank = 0; rank < (int) order.size(); ++rank)
    {
        const int src_idx = order[(size_t) rank];
        const Macro& m = _macros[(size_t) src_idx];
        MacroProgram::Node node;
        node.macro_id = m.id;
        node.base = (float) juce::jlimit (0.0, 1.0, m.base);

        const bool has_text = ! m.expression.trim().isEmpty();
        const bool degraded = degraded_ids.count (m.id) > 0;
        const bool expr_ok = compiled[(size_t) src_idx].ok && ! degraded;
        node.has_expression = expr_ok;
        node.degraded = degraded || (has_text && ! expr_ok);

        if (expr_ok)
        {
            node.first_op = (int) program.ops.size();
            for (ExprOp op : compiled[(size_t) src_idx].ops)
            {
                if (op.kind == ExprOp::kPushMacro)
                {
                    const int r = rankOf (op.macro_id);
                    // 只允许引用已经算好的宏；未来/环/不存在的编号按 0 处理。
                    op.macro_index = (r >= 0 && r < rank) ? r : -1;
                }
                program.ops.push_back (op);
            }
            node.op_count = (int) program.ops.size() - node.first_op;
        }
        else
        {
            // 旧版 mods 路径（含降级宏）：拓扑序之前的依赖才允许引用。
            node.first_term = (int) program.terms.size();
            for (const auto& mod : m.mods)
            {
                MacroProgram::Term term;
                term.offset = (float) mod.offset;
                term.scale = (float) mod.scale;
                const int r = mod.source_macro_id > 0 ? rankOf (mod.source_macro_id) : -1;
                if (r >= 0 && r < rank)
                    term.source_index = r;
                else
                {
                    term.source_index = -1;
                    term.scale = 0.0f;
                }
                program.terms.push_back (term);
            }
            node.term_count = (int) program.terms.size() - node.first_term;
        }

        if (program.count < kMaxMacros)
        {
            program.nodes[(size_t) program.count] = node;
            ++program.count;
        }
    }
    return program;
}

} // namespace august
