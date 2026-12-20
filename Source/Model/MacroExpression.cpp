#include "MacroExpression.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace august {

namespace {

// 递归下降解析器：直接生成逆波兰指令，不建 AST（编译期一次性，简单可靠）。
class Parser
{
public:
    Parser (const juce::String& text, ExprCompileResult& out)
        : _text (text), _out (out) {}

    void Parse()
    {
        SkipSpaces();
        if (_pos >= _text.length())
        {
            _out.error = juce::String (u8"表达式为空（留空 = 用自动化 / 默认值）");
            return;
        }
        if (! ParseExpr())
            return;
        SkipSpaces();
        if (_pos < _text.length())
        {
            Fail (juce::String (u8"多余的字符"));
            return;
        }
        _out.ok = true;
        _out.error.clear();
        std::sort (_out.deps.begin(), _out.deps.end());
        _out.deps.erase (std::unique (_out.deps.begin(), _out.deps.end()), _out.deps.end());
    }

private:
    const juce::String& _text;
    ExprCompileResult& _out;
    int _pos = 0;

    void SkipSpaces() noexcept
    {
        while (_pos < _text.length() && juce::CharacterFunctions::isWhitespace (_text[_pos]))
            ++_pos;
    }

    void Fail (const juce::String& why)
    {
        if (_out.error.isEmpty())
            _out.error = juce::String (u8"第 ") + juce::String (_pos + 1)
                         + juce::String (u8" 字符：") + why;
        _out.ok = false;
    }

    bool Consume (juce_wchar c)
    {
        SkipSpaces();
        if (_pos < _text.length() && _text[_pos] == c)
        {
            ++_pos;
            return true;
        }
        return false;
    }

    bool MatchWord (const char* word)
    {
        SkipSpaces();
        int i = 0;
        while (word[i] != 0)
        {
            if (_pos + i >= _text.length())
                return false;
            const auto ch = juce::CharacterFunctions::toLowerCase (_text[_pos + i]);
            if (ch != (juce_wchar) (unsigned char) word[i])
                return false;
            ++i;
        }
        return true;
    }

    bool ParseNumber (double& out)
    {
        SkipSpaces();
        const int start = _pos;
        while (_pos < _text.length()
               && (juce::CharacterFunctions::isDigit (_text[_pos]) || _text[_pos] == '.'))
            ++_pos;
        if (_pos == start)
            return false;
        out = _text.substring (start, _pos).getDoubleValue();
        // 允许 "50%" 这种写法；% 只是单位标记，域本来就是 %。
        if (_pos < _text.length() && _text[_pos] == '%')
            ++_pos;
        return true;
    }

    void Emit (ExprOp::Kind kind)
    {
        ExprOp op;
        op.kind = kind;
        _out.ops.push_back (op);
    }

    bool ParseExpr()
    {
        if (! ParseTerm())
            return false;
        for (;;)
        {
            SkipSpaces();
            if (_pos >= _text.length())
                return true;
            const auto c = _text[_pos];
            if (c != '+' && c != '-')
                return true;
            ++_pos;
            if (! ParseTerm())
                return false;
            Emit (c == '+' ? ExprOp::kAdd : ExprOp::kSub);
        }
    }

    bool ParseTerm()
    {
        if (! ParseUnary())
            return false;
        for (;;)
        {
            SkipSpaces();
            if (_pos >= _text.length())
                return true;
            const auto c = _text[_pos];
            if (c != '*' && c != '/')
                return true;
            ++_pos;
            if (! ParseUnary())
                return false;
            Emit (c == '*' ? ExprOp::kMul : ExprOp::kDiv);
        }
    }

    bool ParseUnary()
    {
        SkipSpaces();
        if (Consume ('-'))
        {
            if (! ParseUnary())
                return false;
            Emit (ExprOp::kNeg);
            return true;
        }
        if (Consume ('+'))
            return ParseUnary();
        return ParsePrimary();
    }

    bool ParsePrimary()
    {
        SkipSpaces();
        if (_pos >= _text.length())
        {
            Fail (juce::String (u8"这里缺少数字或变量"));
            return false;
        }

        if (Consume ('('))
        {
            if (! ParseExpr())
                return false;
            if (! Consume (')'))
            {
                Fail (juce::String (u8"缺少右括号 )"));
                return false;
            }
            return true;
        }

        // #编号：固定编号变量（改名不变编号）。
        if (_text[_pos] == '#')
        {
            ++_pos;
            double id = 0.0;
            if (! ParseNumber (id) || id < 1.0 || id > 100000.0)
            {
                Fail (juce::String (u8"# 后面要跟宏编号，例如 #1"));
                return false;
            }
            ExprOp op;
            op.kind = ExprOp::kPushMacro;
            op.macro_id = (int) id;
            _out.ops.push_back (op);
            _out.deps.push_back ((int) id);
            return true;
        }

        // 函数 min / max / clamp / rand。
        struct Named { const char* name; ExprOp::Kind kind; int args; bool variadic; };
        static const Named kFuncs[] = {
            { "min",   ExprOp::kMin,   2, true  },
            { "max",   ExprOp::kMax,   2, true  },
            { "clamp", ExprOp::kClamp, 3, false },
            // 第 166 轮：rand(f, s) —— 频率 + 种子的确定性随机（0..100%）。
            { "rand",  ExprOp::kRand,  2, false }
        };
        for (const auto& f : kFuncs)
        {
            if (! MatchWord (f.name))
                continue;
            // 必须后面紧跟 '('，否则当成普通标识符报错。
            const int save = _pos;
            _pos += (int) strlen (f.name);
            SkipSpaces();
            if (_pos >= _text.length() || _text[_pos] != '(')
            {
                _pos = save;
                break;
            }
            ++_pos;
            int argc = 0;
            for (;;)
            {
                if (! ParseExpr())
                    return false;
                ++argc;
                if (Consume (','))
                    continue;
                break;
            }
            if (! Consume (')'))
            {
                Fail (juce::String (u8"函数缺少右括号 )"));
                return false;
            }
            if (argc < f.args || (! f.variadic && argc != f.args))
            {
                Fail (juce::String (f.name) + juce::String (u8" 参数个数不对"));
                return false;
            }
            ExprOp op;
            op.kind = f.kind;
            op.argc = argc;
            _out.ops.push_back (op);
            return true;
        }

        double value = 0.0;
        if (! ParseNumber (value))
        {
            Fail (juce::String (u8"不认识的写法（可用数字、#编号、min/max/clamp、括号）"));
            return false;
        }
        ExprOp op;
        op.kind = ExprOp::kConst;
        op.value = (float) value;
        _out.ops.push_back (op);
        return true;
    }
};

} // namespace

//==============================================================================
// 第 166 轮：rand 的时间源与确定性哈希。
//
// 为什么用"时间 → 步进序号 → 哈希"而不是有状态的随机数生成器：
//   · 求值在音频线程、每块一次，且**不允许分配/加锁**；有状态 RNG 会因为
//     "块边界落在哪里"而给出不同结果（同一段音频导出两次都不一样）；
//   · 纯函数（时间, 频率, 种子）→ 值，离线导出与实时播放逐块一致，也能被探针验证；
//   · 同一 (f, s) 永远同一串值：用户把种子写死就能复现一条"抖动"。
//==============================================================================
static std::atomic<double> g_macro_seconds { 0.0 };

void SetMacroExpressionSeconds (double seconds) noexcept
{
    g_macro_seconds.store (seconds, std::memory_order_relaxed);
}

double MacroExpressionSeconds() noexcept
{
    return g_macro_seconds.load (std::memory_order_relaxed);
}

namespace {

// splitmix64 尾段：把 64 位种子揉成均匀分布（常量来自 SplitMix64，广泛用于
// 音频/图形领域的无状态哈希）。
inline float RandPercent (double seconds, float freq, float seed) noexcept
{
    const double f = (double) juce::jlimit (0.01f, 1000.0f, freq);
    const double step_d = std::floor (juce::jmax (0.0, seconds) * f);
    juce::uint64 x = (juce::uint64) (juce::int64) step_d;

    // 种子：float 的位模式（避免 0.1 之类的小数被截断成同一个整数）。
    juce::uint32 seed_bits = 0;
    std::memcpy (&seed_bits, &seed, sizeof (seed_bits));
    x ^= ((juce::uint64) seed_bits << 32) | (juce::uint64) 0x9E3779B97F4A7C15ULL;

    x += 0x9E3779B97F4A7C15ULL;
    juce::uint64 z = x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z = z ^ (z >> 31);

    // 取高 24 位 → [0,1)（float 尾数精度，粒度足够且不会有 1.0）。
    return (float) ((z >> 40) * (1.0 / 16777216.0));
}

} // namespace

//==============================================================================
bool ExprCompileResult::References (int macro_id) const noexcept
{
    for (int d : deps)
        if (d == macro_id)
            return true;
    return false;
}

ExprCompileResult CompileMacroExpression (const juce::String& text)
{
    ExprCompileResult result;
    if (text.trim().isEmpty())
    {
        result.ok = false;
        result.error = juce::String();   // 空 = 用户没写表达式，不是错误
        return result;
    }
    Parser parser (text, result);
    parser.Parse();
    if (! result.ok)
    {
        result.ops.clear();
        result.deps.clear();
    }
    return result;
}

float EvalMacroExpression (const ExprOp* ops, int count, const float* values_01) noexcept
{
    if (ops == nullptr || count <= 0)
        return 0.0f;

    float stack[64];
    int sp = 0;
    auto push = [&] (float v) noexcept { if (sp < 64) stack[sp++] = v; };
    auto pop  = [&] () noexcept -> float { return sp > 0 ? stack[--sp] : 0.0f; };

    for (int i = 0; i < count; ++i)
    {
        const ExprOp& op = ops[i];
        switch (op.kind)
        {
            case ExprOp::kConst:
                push (op.value);
                break;
            case ExprOp::kPushMacro:
            {
                const int idx = op.macro_index;
                // 只引用已经算好的宏；环 / 未来引用按 0 处理，绝不读未初始化的值。
                const float v = (idx >= 0 && values_01 != nullptr)
                                    ? values_01[idx] * 100.0f : 0.0f;
                push (v);
                break;
            }
            case ExprOp::kNeg:
                push (-pop());
                break;
            case ExprOp::kAdd: { const float b = pop(), a = pop(); push (a + b); break; }
            case ExprOp::kSub: { const float b = pop(), a = pop(); push (a - b); break; }
            case ExprOp::kMul: { const float b = pop(), a = pop(); push (a * b); break; }
            case ExprOp::kDiv:
            {
                const float b = pop(), a = pop();
                push (std::abs (b) < 1.0e-9f ? 0.0f : a / b);   // 除零不产生 inf/NaN
                break;
            }
            case ExprOp::kMin:
            case ExprOp::kMax:
            {
                const int n = juce::jlimit (1, 32, op.argc);
                if (sp < n) { sp = 0; push (0.0f); break; }
                float v = stack[sp - n];
                for (int k = 1; k < n; ++k)
                    v = op.kind == ExprOp::kMin ? juce::jmin (v, stack[sp - n + k])
                                                : juce::jmax (v, stack[sp - n + k]);
                sp -= n;
                push (v);
                break;
            }
            case ExprOp::kClamp:
            {
                const float hi = pop(), lo = pop(), x = pop();
                push (juce::jlimit (juce::jmin (lo, hi), juce::jmax (lo, hi), x));
                break;
            }
            case ExprOp::kRand:
            {
                // 第 166 轮：rand(f, s)。参数是任意表达式（通常是常数）：
                //   f = 每秒跳几次（0.01–1000，块粒度量化）
                //   s = 种子（同一个种子的序列永远一样，可复现、可做"整段抖动"）
                const float seed = pop();
                const float freq = pop();
                const double now = g_macro_seconds.load (std::memory_order_relaxed);
                push (RandPercent (now, freq, seed) * 100.0f);   // 0..100（% 域）
                break;
            }
            default:
                break;
        }
    }

    const float percent = sp > 0 ? stack[sp - 1] : 0.0f;
    if (! std::isfinite (percent))
        return 0.0f;
    return juce::jlimit (0.0f, 1.0f, percent / 100.0f);
}

juce::String MacroExpressionHelp()
{
    return juce::String (u8"单位是 %；#1 代表编号 1 的宏（改名不变）；可用 + - * / ( )、"
                              u8"min / max / clamp / rand(f,s)（f=每秒跳几次，s=种子，结果 0–100）。"
                              u8"留空则用自动化 / 默认值。");
}

} // namespace august
