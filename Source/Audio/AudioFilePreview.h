#pragma once

//==============================================================================
// 第 71 轮（用户："给文件加上搜索和试听功能（点击一个文件自动播放）"）：
// **文件浏览器里的音频文件试听**。
//
// 设计要点（都在遵守「音频线程铁律」）：
//   · 消息线程：解码文件**整段进内存**（上限 60 秒），再原子换掉当前缓冲；
//     不在音频线程做任何 I/O / 分配。
//   · 音频线程：`Render()` 只在锁内读缓冲 + 推进位置，往主输出**叠加**（不回写、不清零）；
//     锁只在 Start/Stop 时被消息线程短暂持有。
//   · 不循环：播完自行置 `_playing=false`，界面靠轮询 `IsPlaying()` 收尾。
//   · 采样率不一致时做**线性插值**（预览够用，避免引入额外延迟/状态）。
//
// 第 72 轮（性能）：解码 60 秒立体声要 ~110ms（见 docs/第72轮-性能与易用性优化.md），
// 同步解码会让"点一下"明显顿一下 → 加 `StartAsync()`：界面立刻返回，
// 解码在后台线程，完成后回调消息线程。代际计数保证"点完 A 又点 B"时 A 的结果不会覆盖 B。
//==============================================================================

#include <JuceHeader.h>

#include <functional>
#include <vector>

namespace august {

// 解码后的整段音频（不可变；音频线程只读）。
struct PreviewBuffer
{
    juce::AudioBuffer<float> samples;
    double sample_rate = 44100.0;
    bool truncated = false;
};

class AudioFilePreview
{
public:
    AudioFilePreview();
    ~AudioFilePreview();

    // 最长只解码这么多秒（内存 = 率 × 2ch × 4B；60 秒 ≈ 23MB）。
    static constexpr double kMaxPreviewSeconds = 60.0;
    // 试听音量：比工程素材低一点，免得盖住正在播放的内容。
    static constexpr float kPreviewGain = 0.7f;

    //==========================================================================
    // 消息线程
    //==========================================================================
    // 同步解码并播放（测试 / 短文件用）。失败时 `error` 里是给用户看的原因。
    bool Start (const juce::File& file, juce::String& error);

    // 异步解码：立刻返回；完成后在**消息线程**回调（ok=false 时 error 有原因）。
    // 期间 `IsLoading()` 为 true。再次调 StartAsync / Stop 会作废上一次的结果。
    void StartAsync (const juce::File& file, std::function<void (bool, juce::String)> on_done = {});

    void Stop();
    // 只取消"正在解码"的那个（不改变已在播放的内容）。
    void CancelPendingLoad();

    bool IsPlaying() const noexcept { return _playing.load (std::memory_order_acquire); }
    bool IsLoading() const noexcept { return _loading.load (std::memory_order_acquire); }
    juce::File GetCurrentFile() const { return _current_file; }
    juce::File GetLoadingFile() const { return _loading_file; }

    // 进度（秒）：位置 / 长度。未播放时都是 0。
    double GetPositionSeconds() const noexcept;
    double GetLengthSeconds() const noexcept;

    // 文件实际被解码的时长（可能被 kMaxPreviewSeconds 截断 → UI 提示"只试听前 N 秒"）。
    bool WasTruncated() const noexcept { return _truncated.load (std::memory_order_relaxed); }

    // 测试用：console 测试没有消息循环（`callAsync` 永不派发）→ 打开后解码线程**直接**应用结果。
    // 只在单线程测试里用，生产路径永远走消息线程。
    static void SetSynchronousDispatchForTest (bool on);

    //==========================================================================
    // 音频线程（AudioEngine 调用）
    //==========================================================================
    void Prepare (double device_sample_rate, int block_size) noexcept;
    void ReleaseResources() noexcept;
    // 叠加到主输出（不清零、不写别的通道）。
    void Render (float* const* output_channel_data, int num_output_channels,
                 int num_samples) noexcept;

private:
    // 消息线程：把解码结果装上并开始播放。
    void ApplyLoaded (int generation, std::shared_ptr<PreviewBuffer> buffer, juce::String error,
                      std::function<void (bool, juce::String)> on_done);

    void ReapRetiredDecodeThreads();

    juce::AudioFormatManager _formats;

    juce::CriticalSection _lock;                 // 保护 _buffer / _position
    std::shared_ptr<const PreviewBuffer> _buffer;
    double _position = 0.0;                      // 单位：**文件**采样数

    std::atomic<bool> _playing { false };
    std::atomic<bool> _loading { false };
    std::atomic<int> _generation { 0 };
    std::atomic<juce::int64> _position_atomic { 0 };   // 让界面无锁读进度
    std::atomic<juce::int64> _length_atomic { 0 };
    std::atomic<double> _source_rate { 44100.0 };
    std::atomic<double> _device_rate { 48000.0 };
    std::atomic<bool> _truncated { false };

    juce::File _current_file;                    // 只在消息线程读写
    juce::File _loading_file;
    std::unique_ptr<juce::Thread> _decode_thread;
    std::vector<std::unique_ptr<juce::Thread>> _retired_decode_threads;
    // 解码线程的 callAsync 可能晚于析构 → 回调里先看这个标记（析构时置 false）。
    std::shared_ptr<std::atomic<bool>> _alive;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioFilePreview)
};

} // namespace august
