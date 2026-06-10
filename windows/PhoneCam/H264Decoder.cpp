#include "H264Decoder.h"

#include <mferror.h>
#include <wmcodecdsp.h>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace {

void throwIfFailed(HRESULT hr, const char* what) {
    if (FAILED(hr))
        throw std::runtime_error(std::string(what) + " (hr=0x" + std::to_string(static_cast<unsigned long>(hr)) + ")");
}

} // namespace

H264Decoder::~H264Decoder() {
    decoder_.Reset();
    if (mfStarted_) MFShutdown();
}

void H264Decoder::init(uint32_t width, uint32_t height, FrameCallback callback) {
    callback_ = std::move(callback);

    throwIfFailed(MFStartup(MF_VERSION), "MFStartup");
    mfStarted_ = true;

    throwIfFailed(
        CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&decoder_)),
        "create H.264 decoder MFT");

    // Lower internal buffering — this is a live stream.
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(decoder_->GetAttributes(&attrs)) && attrs)
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);

    ComPtr<IMFMediaType> inputType;
    throwIfFailed(MFCreateMediaType(&inputType), "MFCreateMediaType");
    inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    MFSetAttributeSize(inputType.Get(), MF_MT_FRAME_SIZE, width, height);
    throwIfFailed(decoder_->SetInputType(0, inputType.Get(), 0), "SetInputType");

    negotiateOutputType();

    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
}

void H264Decoder::negotiateOutputType() {
    ComPtr<IMFMediaType> outputType;
    for (DWORD i = 0; SUCCEEDED(decoder_->GetOutputAvailableType(0, i, &outputType)); ++i) {
        GUID subtype{};
        outputType->GetGUID(MF_MT_SUBTYPE, &subtype);
        if (subtype == MFVideoFormat_NV12) {
            throwIfFailed(decoder_->SetOutputType(0, outputType.Get(), 0), "SetOutputType");
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE, &w, &h);
            width_ = w;
            height_ = h;
            codedHeight_ = h;
            apertureX_ = apertureY_ = 0;
            // H.264 codes 16-aligned dimensions (1080 → 1088); the aperture marks the
            // visible region. Without honoring it the padding rows show up as a green
            // stripe on one edge.
            MFVideoArea area{};
            if (SUCCEEDED(outputType->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                              reinterpret_cast<UINT8*>(&area), sizeof(area),
                                              nullptr)) &&
                area.Area.cx > 0 && area.Area.cy > 0) {
                apertureX_ = static_cast<uint32_t>(area.OffsetX.value) & ~1u;
                apertureY_ = static_cast<uint32_t>(area.OffsetY.value) & ~1u;
                width_ = static_cast<uint32_t>(area.Area.cx);
                height_ = static_cast<uint32_t>(area.Area.cy);
            }
            UINT32 stride = 0;
            if (SUCCEEDED(outputType->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && stride != 0)
                stride_ = static_cast<int32_t>(stride);
            else
                stride_ = static_cast<int32_t>(w);
            MFT_OUTPUT_STREAM_INFO info{};
            throwIfFailed(decoder_->GetOutputStreamInfo(0, &info), "GetOutputStreamInfo");
            outputBufferSize_ = info.cbSize ? info.cbSize : width_ * height_ * 3 / 2;
            return;
        }
        outputType.Reset();
    }
    throw std::runtime_error("decoder offers no NV12 output");
}

void H264Decoder::decode(const uint8_t* data, size_t size, uint64_t ptsMicros) {
    ComPtr<IMFMediaBuffer> buffer;
    throwIfFailed(MFCreateMemoryBuffer(static_cast<DWORD>(size), &buffer), "MFCreateMemoryBuffer");
    {
        BYTE* dst = nullptr;
        throwIfFailed(buffer->Lock(&dst, nullptr, nullptr), "buffer Lock");
        memcpy(dst, data, size);
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(size));
    }

    ComPtr<IMFSample> sample;
    throwIfFailed(MFCreateSample(&sample), "MFCreateSample");
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(ptsMicros) * 10); // µs → 100ns

    HRESULT hr = decoder_->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        drainOutputs();
        hr = decoder_->ProcessInput(0, sample.Get(), 0);
    }
    throwIfFailed(hr, "ProcessInput");

    drainOutputs();
}

void H264Decoder::drainOutputs() {
    for (;;) {
        ComPtr<IMFMediaBuffer> outBuffer;
        throwIfFailed(MFCreateMemoryBuffer(outputBufferSize_, &outBuffer), "create output buffer");
        ComPtr<IMFSample> outSample;
        throwIfFailed(MFCreateSample(&outSample), "create output sample");
        outSample->AddBuffer(outBuffer.Get());

        MFT_OUTPUT_DATA_BUFFER out{};
        out.pSample = outSample.Get();
        DWORD status = 0;
        HRESULT hr = decoder_->ProcessOutput(0, 1, &out, &status);
        if (out.pEvents) out.pEvents->Release();

        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            return;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            negotiateOutputType(); // picks up new size/stride/buffer requirements
            continue;
        }
        throwIfFailed(hr, "ProcessOutput");

        LONGLONG sampleTime = 0;
        outSample->GetSampleTime(&sampleTime);

        ComPtr<IMFMediaBuffer> contiguous;
        if (SUCCEEDED(outSample->ConvertToContiguousBuffer(&contiguous))) {
            BYTE* src = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(contiguous->Lock(&src, nullptr, &len))) {
                const uint8_t* y =
                    src + static_cast<size_t>(apertureY_) * stride_ + apertureX_;
                const uint8_t* uv = src + static_cast<size_t>(stride_) * codedHeight_ +
                                    static_cast<size_t>(apertureY_ / 2) * stride_ + apertureX_;
                callback_(y, uv, width_, height_, stride_,
                          static_cast<uint64_t>(sampleTime / 10));
                contiguous->Unlock();
            }
        }
    }
}
