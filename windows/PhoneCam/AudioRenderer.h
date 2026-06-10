#pragma once
// Renders the phone's PCM stream to a WASAPI output device — normally "CABLE Input"
// (VB-Audio Virtual Cable), whose paired "CABLE Output" apps select as a microphone.
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class AudioRenderer {
public:
    ~AudioRenderer();

    // Finds a render device whose name contains deviceMatch (case-insensitive) and starts
    // the render thread. Returns false (with a console message) if no such device exists.
    bool init(const std::wstring& deviceMatch = L"CABLE Input");

    // Thread-safe. PCM must be S16LE mono 48 kHz, as sent by the phone.
    void submit(const uint8_t* pcm, size_t bytes);

    // 0..1 RMS of the most recent chunk — for a UI level meter. Decays to 0 when idle.
    float level() const { return level_.load(std::memory_order_relaxed); }

    void stop();

private:
    void renderLoop();
    size_t pull(uint8_t* dst, size_t bytes); // returns bytes actually copied

    Microsoft::WRL::ComPtr<IAudioClient> client_;
    Microsoft::WRL::ComPtr<IAudioRenderClient> renderClient_;
    HANDLE event_ = nullptr;
    uint32_t bufferFrames_ = 0;
    std::thread thread_;
    std::atomic<bool> running_{ false };

    std::mutex mutex_;
    std::deque<uint8_t> queue_;
    std::atomic<float> level_{ 0.0f };

    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kBytesPerFrame = 2; // mono S16
    // Latency bound: if the network briefly stalls and then bursts, don't let the
    // backlog grow — drop the oldest audio past this point.
    static constexpr size_t kMaxQueueBytes = kSampleRate * kBytesPerFrame / 2; // 500 ms
};
