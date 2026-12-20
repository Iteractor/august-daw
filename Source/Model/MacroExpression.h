#pragma once

#include <JuceHeader.h>

#include <vector>

namespace august {

//==============================================================================
// 第 114 轮：宏的函数表达式。
//
// 语法（全部在 **% 域** 运算，0..100）：
//   数字        50 / 50% / 12.5
//   变量        #1 #2 ...   ← 固定编号 = 宏 id，改名不变、删除后按 0 处理
//   运算        + - * / ( ) 一元负号
//   函数        min(a,b,...)  max(a,b,...)  clamp(x,lo,hi)  rand(f,s)
// 例：50 + 0.5 * #1 - 25    /    clamp(#2 * 0.8, 0, 100)
//
// 第 166 轮（用户："给宏的表达式里添加一个可以用的随机数 rand(f,s)，其中 f 代表
// 频率，s 代表种子，那个随机数的大小始终在 0-100% 之间"）：
//   rand(f, s) = 每秒跳 f 次的**确定性**随机序列（同一 f/s 永远给同一串值）。
//   · f = 频率（Hz，0.01–1000）：值每 1/f 秒换一次，块粒度量化；
//   · s = 种子：换一个种子就是另一串随机数（同一个种子里左右声道/每次播放一致）；
//   · 结果落在 0..100（% 域），所以 `rand(8,1)` 直接就是一个 0–100% 的抖动。
//   时间源由音频线程每块写入（SetMacroExpressionSeconds），求值本身零分配。
//
// ★ 音频线程硬约束：编译（含词法/语法/依赖收集）只在消息线程做一次，
//   产物是扁平的 ExprOp 数组；求值用栈上定长 float[64]，零分配、无字符串。
//==============================================================================
struct ExprOp
{
    enum Kind
    {
        kConst, kPushMacro,
        kAdd, kSub, kMul, kDiv, kNeg,
        kMin, kMax, kClamp,
        kRand          // 第 166 轮：rand(f, s)
    };

    Kind kind = kConst;
    float value = 0.0f;       // kConst 的常数值（% 域）
    int macro_id = 0;         // kPushMacro：宏的固定编号
    int macro_index = -1;     // 编译期后填：被引用宏在拓扑序中的下标
    int argc = 0;             // kMin / kMax / kClamp 的参数个数
};

struct ExprCompileResult
{
    bool ok = false;
    juce::String error;            // 给 UI 的红字提示（含出错位置）
    std::vector<ExprOp> ops;       // 逆波兰指令
    std::vector<int> deps;         // 引用到的宏 id（去重）

    bool References (int macro_id) const noexcept;
};

// 解析表达式（消息线程调用）。空串 = ok=false 但 error 为空（表示"没有表达式"）。
ExprCompileResult CompileMacroExpression (const juce::String& text);

// 第 166 轮：音频线程每块写一次"当前时间"（秒）。rand() 用它算步进序号。
// 只写一个原子 double，无锁、无分配；不写时保持 0（rand 会一直返回第一步的值）。
void SetMacroExpressionSeconds (double seconds) noexcept;
double MacroExpressionSeconds() noexcept;

// 求值（音频线程调用）。values_01 是拓扑序里各宏的最终值（0..1），
// 只有 macro_index < 当前下标 的引用才有效；返回 0..1 的宏值。
float EvalMacroExpression (const ExprOp* ops, int count,
                           const float* values_01) noexcept;

// 给 UI 用的语法一行提示。
juce::String MacroExpressionHelp();

} // namespace august
