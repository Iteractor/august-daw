#include "AudioFilePreview.h"

namespace august {

namespace {

// 把文件解码进内存（上限 max_seconds）。失败时 error 里是给用户看的原因。
bool DecodeFileToBuffer (const juce::File& file, double max_seconds,
                         std::shared_ptr<PreviewBuffer>& out, juce::String& error)
{
    error.clear();

    if (! file.existsAsFile())
    {
        error = juce::String (u8"文件不存在（可能被移动或删除）");
        return false;
    }

    // 每个解码线程用自己的 format manager（只读、构造便宜，省得担心跨线程）。
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr)
    {
        error = juce::String (u8"不支持的音频格式（支持 WAV / AIFF / FLAC / MP3 / OGG）");
        return false;
    }

    const double rate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    const auto max_by_time = (juce::int64) (rate * max_seconds);
    const auto available = reader->lengthInSamples;
    const auto to_read = juce::jmin (max_by_time, available);

    if (to_read <= 0)
    {
        error = juce::String (u8"文件是空的");
        return false;
    }

    auto buffer = std::make_shared<PreviewBuffer>();
    buffer->sample_rate = rate;
    buffer->truncated = (available > max_by_time);

    // 最多双声道（试听不需要 5.1；多声道文件按前两声道混）。
    const int src_channels = juce::jmax (1, (int) reader->numChannels);
    const int channels = juce::jmin (2, src_channels);
    buffer->samples.setSize (channels, (int) to_read);
    buffer->samples.clear();

    if (! reader->read (&buffer->samples, 0, (int) to_read, 0, true, channels > 1))
    {
        error = juce::String (u8"读取失败（文件可能被其它程序占用）");
        return false;
    }

    out = std::move (buffer);
    return true;
}

//==============================================================================
// 后台解码线程（第 72 轮：60 秒素材同步解码要 ~110ms，点一下会明显卡）。
class DecodeThread final : public juce::Thread
{
public:
    using DoneFn = std::function<void (int generation, std::shared_ptr<PreviewBuffer>, juce::String)>;

    DecodeThread (juce::File file, double max_seconds, int generation, DoneFn on_done)
        : juce::Thread ("August preview decode"),
          _file (std::move (file)), _max_seconds (max_seconds),
          _generation (generation), _on_done (std::move (on_done))
    {
    }

    void run() override
    {
        std::shared_ptr<PreviewBuffer> buffer;
        juce::String error;
        const bool ok = DecodeFileToBuffer (_file, _max_seconds, buffer, error);

        if (threadShouldExit())
            return;
        if (_on_done)
            _on_done (_generation, ok ? std::move (buffer) : nullptr, error);
    }

private:
    juce::File _file;
    double _max_seconds = 60.0;
    int _generation = 0;
    DoneFn _on_done;
};

// 测试开关（见头文件说明）。
std::atomic<bool> g_sync_dispatch_for_test { false };

} // namespace

void AudioFilePreview::SetSynchronousDispatchForTest (bool on)
{
    g_sync_dispatch_for_test.store (on, std::memory_order_relaxed);
}

//==============================================================================
AudioFilePreview::AudioFilePreview()
    : _alive (std::make_shared<std::atomic<bool>> (true))
{
}

AudioFilePreview::~AudioFilePreview()
{
    _alive->store (false, std::memory_order_release);
    CancelPendingLoad();
    _playing.store (false, std::memory_order_release);
}

//==============================================================================
// 消息线程
//==============================================================================
bool AudioFilePreview::Start (const juce::File& file, juce::String& error)
{
    CancelPendingLoad();
    Stop();

    std::shared_ptr<PreviewBuffer> buffer;
    if (! DecodeFileToBuffer (file, kMaxPreviewSeconds, buffer, error))
        return false;

    {
        const juce::ScopedLock sl (_lock);
        _buffer = buffer;
        _position = 0.0;
        _truncated.store (buffer->truncated, std::memory_order_relaxed);
    }

    _current_file = file;
    _length_atomic.store ((juce::int64) buffer->samples.getNumSamples(), std::memory_order_relaxed);
    _position_atomic.store (0, std::memory_order_relaxed);
    _source_rate.store (buffer->sample_rate, std::memory_order_relaxed);

    _playing.store (true, std::memory_order_release);
    return true;
}

void AudioFilePreview::StartAsync (const juce::File& file,
                                   std::function<void (bool, juce::String)> on_done)
{
    CancelPendingLoad();
    Stop();   // 立刻停掉上一段（别让旧的接着响，同时给用户"点了就有反应"的感觉）

    const int generation = _generation.fetch_add (1) + 1;
    _loading_file = file;
    _loading.store (true, std::memory_order_release);

    const auto alive = _alive;
    _decode_thread = std::make_unique<DecodeThread> (
        file, kMaxPreviewSeconds, generation,
        [this, alive, on_done] (int g, std::shared_ptr<PreviewBuffer> buffer, juce::String error)
        {
            if (g_sync_dispatch_for_test.load (std::memory_order_relaxed))
            {
                ApplyLoaded (g, std::move (buffer), error, on_done);
                return;
            }

            juce::MessageManager::callAsync (
                [this, alive, g, buffer, error, on_done] () mutable
                {
                    if (! alive->load (std::memory_order_acquire))
                        return;   // 引擎已经销毁
                    ApplyLoaded (g, std::move (buffer), error, on_done);
                });
        });
    _decode_thread->startThread (juce::Thread::Priority::normal);
}

void AudioFilePreview::Stop()
{
    CancelPendingLoad();
    _playing.store (false, std::memory_order_release);

    // 音频线程可能正在 Render 里读缓冲：换掉 shared_ptr 要持锁（它也在锁内读）。
    {
        const juce::ScopedLock sl (_lock);
        _buffer.reset();
        _position = 0.0;
    }

    _position_atomic.store (0, std::memory_order_relaxed);
    _length_atomic.store (0, std::memory_order_relaxed);
    _current_file = juce::File();
}

void AudioFilePreview::CancelPendingLoad()
{
    // 作废在途结果：即使线程已经解码完，回调里的代际检查也会把它丢掉。
    _generation.fetch_add (1);

    if (_decode_thread != nullptr)
    {
        _decode_thread->signalThreadShouldExit();
        // 不 join：解码可能在慢盘上卡几十毫秒，等它等于把点击卡住。
        _retired_decode_threads.push_back (std::move (_decode_thread));
    }

    _loading.store (false, std::memory_order_release);
    _loading_file = juce::File();

    ReapRetiredDecodeThreads();
}

void AudioFilePreview::ReapRetiredDecodeThreads()
{
    for (auto it = _retired_decode_threads.begin(); it != _retired_decode_threads.end();)
    {
        auto* thread = it->get();
        if (thread == nullptr || ! thread->isThreadRunning())
            it = _retired_decode_threads.erase (it);
        else
            ++it;
    }
}

void AudioFilePreview::ApplyLoaded (int generation, std::shared_ptr<PreviewBuffer> buffer,
                                    juce::String error,
                                    std::function<void (bool, juce::String)> on_done)
{
    // 过期（用户又点了别的文件 / 已经 Stop）：什么都不做。
    if (generation != _generation.load (std::memory_order_acquire))
        return;

    if (_decode_thread != nullptr)
    {
        _decode_thread->signalThreadShouldExit();
        _retired_decode_threads.push_back (std::move (_decode_thread));
    }
    ReapRetiredDecodeThreads();

    const auto file = _loading_file;
    _loading.store (false, std::memory_order_release);
    _loading_file = juce::File();

    if (buffer == nullptr)
    {
        if (on_done)
            on_done (false, error);
        return;
    }

    {
        const juce::ScopedLock sl (_lock);
        _buffer = buffer;
        _position = 0.0;
        _truncated.store (buffer->truncated, std::memory_order_relaxed);
    }

    _current_file = file;
    _length_atomic.store ((juce::int64) buffer->samples.getNumSamples(), std::memory_order_relaxed);
    _position_atomic.store (0, std::memory_order_relaxed);
    _source_rate.store (buffer->sample_rate, std::memory_order_relaxed);
    _playing.store (true, std::memory_order_release);

    if (on_done)
        on_done (true, {});
}

double AudioFilePreview::GetPositionSeconds() const noexcept
{
    const auto rate = _source_rate.load (std::memory_order_relaxed);
    if (rate <= 0.0)
        return 0.0;
    return (double) _position_atomic.load (std::memory_order_relaxed) / rate;
}

double AudioFilePreview::GetLengthSeconds() const noexcept
{
    const auto rate = _source_rate.load (std::memory_order_relaxed);
    if (rate <= 0.0)
        return 0.0;
    return (double) _length_atomic.load (std::memory_order_relaxed) / rate;
}

//==============================================================================
// 音频线程
//==============================================================================
void AudioFilePreview::Prepare (double device_sample_rate, int) noexcept
{
    if (device_sample_rate > 0.0)
        _device_rate.store (device_sample_rate, std::memory_order_relaxed);
}

void AudioFilePreview::ReleaseResources() noexcept
{
    // 设备关了就别再"播放中"了，否则重开设备会从旧位置继续发声。
    _playing.store (false, std::memory_order_release);
}

void AudioFilePreview::Render (float* const* output_channel_data, int num_output_channels,
                               int num_samples) noexcept
{
    if (! _playing.load (std::memory_order_acquire))
        return;
    if (output_channel_data == nullptr || num_output_channels <= 0 || num_samples <= 0)
        return;

    const juce::CriticalSection::ScopedLockType sl (_lock);
    const auto* buffer = _buffer.get();
    if (buffer == nullptr)
    {
        _playing.store (false, std::memory_order_release);
        return;
    }

    const auto& samples = buffer->samples;
    const int src_length = samples.getNumSamples();
    const int src_channels = samples.getNumChannels();
    if (src_length <= 1 || src_channels <= 0)
    {
        _playing.store (false, std::memory_order_release);
        return;
    }

    const double src_rate = buffer->sample_rate > 0.0 ? buffer->sample_rate : 44100.0;
    const double dst_rate = _device_rate.load (std::memory_order_relaxed);
    const double ratio = (dst_rate > 0.0) ? src_rate / dst_rate : 1.0;

    bool finished = false;
    for (int i = 0; i < num_samples; ++i)
    {
        const double pos = _position + (double) i * ratio;
        if (pos >= (double) (src_length - 1))
        {
            finished = true;
            break;
        }

        const auto index = (int) pos;
        const auto frac = (float) (pos - (double) index);

        for (int c = 0; c < num_output_channels; ++c)
        {
            auto* out = output_channel_data[c];
            if (out == nullptr)
                continue;
            const int src_c = juce::jmin (c, src_channels - 1);
            const auto* in = samples.getReadPointer (src_c);
            // 线性插值：预览够用，且不引入额外延迟状态。
            const float value = in[index] + frac * (in[index + 1] - in[index]);
            out[i] += value * kPreviewGain;
        }
    }

    if (finished)
    {
        _position = (double) (src_length - 1);
        _playing.store (false, std::memory_order_release);   // 播完自动停
    }
    else
    {
        _position += (double) num_samples * ratio;
    }

    _position_atomic.store ((juce::int64) _position, std::memory_order_relaxed);
}

} // namespace august
