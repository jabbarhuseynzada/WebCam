#pragma once
// Wraps the built-in Media Foundation H.264 decoder MFT.
// Input: Annex-B access units. Output: NV12 frames via callback.
#include <mfapi.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>
#include <vector>

class H264Decoder {
public:
    // y/uv point at the visible region of an NV12 frame (stride bytes per row). The
    // planes may not be contiguous: coded heights are 16-aligned (e.g. 1080 → 1088),
    // so the UV plane can start past y + stride*height.
    using FrameCallback = std::function<void(
        const uint8_t* y, const uint8_t* uv, uint32_t width, uint32_t height,
        int32_t stride, uint64_t ptsMicros)>;

    H264Decoder() = default;
    ~H264Decoder();

    void init(uint32_t width, uint32_t height, FrameCallback callback);

    // Feeds one Annex-B unit (CSD or access unit) and drains any decoded frames.
    void decode(const uint8_t* data, size_t size, uint64_t ptsMicros);

private:
    void negotiateOutputType();
    void drainOutputs();

    Microsoft::WRL::ComPtr<IMFTransform> decoder_;
    FrameCallback callback_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t codedHeight_ = 0; // buffer layout height (16-aligned); UV plane offset
    uint32_t apertureX_ = 0;   // top-left of the visible region within the buffer
    uint32_t apertureY_ = 0;
    int32_t stride_ = 0;
    uint32_t outputBufferSize_ = 0;
    bool mfStarted_ = false;
};
