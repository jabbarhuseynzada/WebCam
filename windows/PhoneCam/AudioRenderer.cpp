#include "AudioRenderer.h"

#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

bool containsNoCase(const std::wstring& haystack, const std::wstring& needle) {
    auto it = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
    return it != haystack.end();
}

ComPtr<IMMDevice> findRenderDevice(const std::wstring& match, std::wstring& nameOut) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))))
        return nullptr;
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)))
        return nullptr;
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(devices->Item(i, &device))) continue;
        ComPtr<IPropertyStore> props;
        if (FAILED(device->OpenPropertyStore(STGM_READ, &props))) continue;
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &value)) &&
            value.vt == VT_LPWSTR) {
            std::wstring name = value.pwszVal;
            PropVariantClear(&value);
            if (containsNoCase(name, match)) {
                nameOut = name;
                return device;
            }
        } else {
            PropVariantClear(&value);
        }
    }
    return nullptr;
}

} // namespace

AudioRenderer::~AudioRenderer() {
    stop();
}

bool AudioRenderer::init(const std::wstring& deviceMatch) {
    std::wstring deviceName;
    ComPtr<IMMDevice> device = findRenderDevice(deviceMatch, deviceName);
    if (!device) {
        printf("audio: no output device matching \"%ls\" found.\n"
               "       Install VB-Audio Virtual Cable (https://vb-audio.com/Cable/) to use\n"
               "       the phone as a microphone; video works fine without it.\n",
               deviceMatch.c_str());
        return false;
    }

    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(client_.GetAddressOf())))) {
        printf("audio: IAudioClient activation failed\n");
        return false;
    }

    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = kSampleRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = kBytesPerFrame;
    fmt.nAvgBytesPerSec = kSampleRate * kBytesPerFrame;

    // AUTOCONVERTPCM lets the audio engine convert our 48 kHz mono S16 to whatever the
    // device runs at, so no manual resampling is needed.
    constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    constexpr REFERENCE_TIME bufferDuration = 2'000'000; // 200 ms
    HRESULT hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0,
                                     &fmt, nullptr);
    if (FAILED(hr)) {
        printf("audio: IAudioClient::Initialize failed (0x%08lx)\n", hr);
        return false;
    }

    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_ || FAILED(client_->SetEventHandle(event_)) ||
        FAILED(client_->GetBufferSize(&bufferFrames_)) ||
        FAILED(client_->GetService(IID_PPV_ARGS(&renderClient_)))) {
        printf("audio: WASAPI setup failed\n");
        return false;
    }

    running_ = true;
    thread_ = std::thread([this] { renderLoop(); });
    client_->Start();
    printf("audio: rendering to \"%ls\"\n", deviceName.c_str());
    return true;
}

void AudioRenderer::submit(const uint8_t* pcm, size_t bytes) {
    if (!running_) return;
    if (bytes >= 2) {
        const auto* samples = reinterpret_cast<const int16_t*>(pcm);
        const size_t count = bytes / 2;
        double sum = 0;
        for (size_t i = 0; i < count; ++i)
            sum += static_cast<double>(samples[i]) * samples[i];
        level_.store(static_cast<float>(std::sqrt(sum / count) / 32768.0),
                     std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.insert(queue_.end(), pcm, pcm + bytes);
    if (queue_.size() > kMaxQueueBytes)
        queue_.erase(queue_.begin(),
                     queue_.begin() + static_cast<ptrdiff_t>(queue_.size() - kMaxQueueBytes));
}

size_t AudioRenderer::pull(uint8_t* dst, size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t n = std::min(bytes, queue_.size());
    std::copy(queue_.begin(), queue_.begin() + static_cast<ptrdiff_t>(n), dst);
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<ptrdiff_t>(n));
    return n;
}

void AudioRenderer::renderLoop() {
    while (running_) {
        if (WaitForSingleObject(event_, 200) != WAIT_OBJECT_0) continue;
        UINT32 padding = 0;
        if (FAILED(client_->GetCurrentPadding(&padding))) continue;
        UINT32 frames = bufferFrames_ - padding;
        if (frames == 0) continue;
        BYTE* buffer = nullptr;
        if (FAILED(renderClient_->GetBuffer(frames, &buffer))) continue;
        const size_t wanted = static_cast<size_t>(frames) * kBytesPerFrame;
        const size_t got = pull(buffer, wanted);
        if (got < wanted)
            memset(buffer + got, 0, wanted - got); // underrun → pad with silence
        renderClient_->ReleaseBuffer(frames, 0);
    }
}

void AudioRenderer::stop() {
    if (!running_.exchange(false)) return;
    if (event_) SetEvent(event_);
    if (thread_.joinable()) thread_.join();
    if (client_) client_->Stop();
    if (event_) {
        CloseHandle(event_);
        event_ = nullptr;
    }
}
