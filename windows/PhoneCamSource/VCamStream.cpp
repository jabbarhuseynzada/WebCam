#include "VCamStream.h"
#include "VCamSource.h"

#include <mfvirtualcamera.h>
#include <sddl.h>

using Microsoft::WRL::ComPtr;

namespace {

// Frame server runs as a service; the writer app runs as the logged-in user.
// Grant Everyone generic access so the user-mode app can open the section/event.
// (The data is uncompressed video frames — nothing sensitive crosses this boundary.)
HANDLE createSharedSection() {
    SECURITY_ATTRIBUTES sa{ sizeof(sa) };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;WD)(A;;GA;;;AC)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr))
        return nullptr;
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                        shared_frame::kSectionSize, shared_frame::kSectionName);
    LocalFree(sa.lpSecurityDescriptor);
    return section;
}

} // namespace

HRESULT VCamStream::Initialize(VCamSource* parent, DWORD streamId) {
    std::lock_guard<std::mutex> guard(lock_);
    parent_ = parent;
    streamId_ = streamId;

    ComPtr<IMFMediaType> type;
    RETURN_IF_FAILED_H(MFCreateMediaType(&type));
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, shared_frame::kFrameWidth,
                       shared_frame::kFrameHeight);
    MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, shared_frame::kFrameRate, 1);
    MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    type->SetUINT32(MF_MT_AVG_BITRATE,
                    shared_frame::kFrameBytes * 8 * shared_frame::kFrameRate);
    mediaType_ = type;

    RETURN_IF_FAILED_H(MFCreateAttributes(&attributes_, 4));
    attributes_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
    attributes_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, streamId_);
    attributes_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
    attributes_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,
                           MFFrameSourceTypes_Color);

    RETURN_IF_FAILED_H(MFCreateEventQueue(&eventQueue_));

    IMFMediaType* types[] = { type.Get() };
    RETURN_IF_FAILED_H(MFCreateStreamDescriptor(streamId_, 1, types, &streamDescriptor_));

    ComPtr<IMFMediaTypeHandler> handler;
    RETURN_IF_FAILED_H(streamDescriptor_->GetMediaTypeHandler(&handler));
    RETURN_IF_FAILED_H(handler->SetCurrentMediaType(type.Get()));

    ComPtr<IMFAttributes> descriptorAttributes;
    if (SUCCEEDED(streamDescriptor_.As(&descriptorAttributes))) {
        descriptorAttributes->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
        descriptorAttributes->SetUINT32(MF_DEVICESTREAM_STREAM_ID, streamId_);
        descriptorAttributes->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
        descriptorAttributes->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,
                                        MFFrameSourceTypes_Color);
    }
    return S_OK;
}

// ---- IMFMediaEventGenerator ----

IFACEMETHODIMP VCamStream::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->BeginGetEvent(callback, state);
}

IFACEMETHODIMP VCamStream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->EndGetEvent(result, event);
}

IFACEMETHODIMP VCamStream::GetEvent(DWORD flags, IMFMediaEvent** event) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> guard(lock_);
        RETURN_IF_FAILED_H(checkShutdown());
        queue = eventQueue_;
    }
    return queue->GetEvent(flags, event);
}

IFACEMETHODIMP VCamStream::QueueEvent(MediaEventType type, REFGUID extendedType,
                                      HRESULT status, const PROPVARIANT* value) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->QueueEventParamVar(type, extendedType, status, value);
}

// ---- IMFMediaStream ----

IFACEMETHODIMP VCamStream::GetMediaSource(IMFMediaSource** mediaSource) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!mediaSource) return E_POINTER;
    *mediaSource = nullptr;
    RETURN_IF_FAILED_H(checkShutdown());
    return parent_.CopyTo(mediaSource);
}

IFACEMETHODIMP VCamStream::GetStreamDescriptor(IMFStreamDescriptor** streamDescriptor) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!streamDescriptor) return E_POINTER;
    *streamDescriptor = nullptr;
    RETURN_IF_FAILED_H(checkShutdown());
    if (!streamDescriptor_) return E_UNEXPECTED;
    return streamDescriptor_.CopyTo(streamDescriptor);
}

IFACEMETHODIMP VCamStream::RequestSample(IUnknown* token) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (streamState_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
    if (!sampleAllocator_) return MF_E_INVALIDREQUEST;

    ComPtr<IMFSample> sample;
    RETURN_IF_FAILED_H(sampleAllocator_->AllocateSample(&sample));

    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED_H(sample->GetBufferByIndex(0, &buffer));

    ComPtr<IMF2DBuffer2> buffer2d;
    if (SUCCEEDED(buffer.As(&buffer2d))) {
        BYTE* scanline0 = nullptr;
        LONG pitch = 0;
        BYTE* bufferStart = nullptr;
        DWORD bufferLength = 0;
        RETURN_IF_FAILED_H(buffer2d->Lock2DSize(MF2DBuffer_LockFlags_Write, &scanline0,
                                                &pitch, &bufferStart, &bufferLength));
        fillFrame(scanline0, pitch);
        buffer2d->Unlock2D();
    } else {
        BYTE* data = nullptr;
        DWORD maxLength = 0;
        RETURN_IF_FAILED_H(buffer->Lock(&data, &maxLength, nullptr));
        if (maxLength >= shared_frame::kFrameBytes)
            fillFrame(data, shared_frame::kFrameWidth);
        buffer->Unlock();
        buffer->SetCurrentLength(shared_frame::kFrameBytes);
    }

    sample->SetSampleTime(MFGetSystemTime());
    sample->SetSampleDuration(10'000'000 / shared_frame::kFrameRate);
    if (token) sample->SetUnknown(MFSampleExtension_Token, token);

    return eventQueue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
}

// ---- IMFMediaStream2 ----

IFACEMETHODIMP VCamStream::SetStreamState(MF_STREAM_STATE state) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (streamState_ == state) return S_OK;
    switch (state) {
    case MF_STREAM_STATE_PAUSED:
        if (streamState_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALID_STATE_TRANSITION;
        streamState_ = MF_STREAM_STATE_PAUSED;
        return S_OK;
    case MF_STREAM_STATE_RUNNING:
        return startInternal(false);
    case MF_STREAM_STATE_STOPPED:
        streamState_ = MF_STREAM_STATE_STOPPED;
        return S_OK;
    default:
        return MF_E_INVALID_STATE_TRANSITION;
    }
}

IFACEMETHODIMP VCamStream::GetStreamState(MF_STREAM_STATE* state) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (!state) return E_POINTER;
    *state = streamState_;
    return S_OK;
}

// ---- source-facing methods ----

HRESULT VCamStream::Start(IMFMediaType* mediaType) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (mediaType) mediaType_ = mediaType;
    RETURN_IF_FAILED_H(startInternal(true));
    return S_OK;
}

HRESULT VCamStream::startInternal(bool sendEvent) {
    if (!sampleAllocator_) {
        // Frame server normally provides one via IMFSampleAllocatorControl; create our
        // own as a fallback so the stream still works without it.
        RETURN_IF_FAILED_H(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&sampleAllocator_)));
        RETURN_IF_FAILED_H(sampleAllocator_->InitializeSampleAllocator(10, mediaType_.Get()));
    }
    ensureSharedMemory();
    if (sendEvent)
        RETURN_IF_FAILED_H(
            eventQueue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr));
    streamState_ = MF_STREAM_STATE_RUNNING;
    return S_OK;
}

HRESULT VCamStream::Stop(bool sendEvent) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    streamState_ = MF_STREAM_STATE_STOPPED;
    if (sendEvent)
        RETURN_IF_FAILED_H(
            eventQueue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr));
    return S_OK;
}

HRESULT VCamStream::Shutdown() {
    std::lock_guard<std::mutex> guard(lock_);
    shutdown_ = true;
    parent_.Reset();
    if (eventQueue_) {
        eventQueue_->Shutdown();
        eventQueue_.Reset();
    }
    attributes_.Reset();
    streamDescriptor_.Reset();
    sampleAllocator_.Reset();
    if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
    if (section_) { CloseHandle(section_); section_ = nullptr; }
    streamState_ = MF_STREAM_STATE_STOPPED;
    return S_OK;
}

HRESULT VCamStream::SetSampleAllocator(IMFVideoSampleAllocator* allocator) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (streamState_ == MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
    sampleAllocator_ = allocator;
    if (sampleAllocator_)
        RETURN_IF_FAILED_H(sampleAllocator_->InitializeSampleAllocator(10, mediaType_.Get()));
    return S_OK;
}

// ---- shared memory ----

HRESULT VCamStream::ensureSharedMemory() {
    if (view_) return S_OK;
    section_ = createSharedSection(); // opens the existing section if already created
    if (!section_) return HRESULT_FROM_WIN32(GetLastError());
    view_ = MapViewOfFile(section_, FILE_MAP_ALL_ACCESS, 0, 0, shared_frame::kSectionSize);
    if (!view_) {
        CloseHandle(section_);
        section_ = nullptr;
        return HRESULT_FROM_WIN32(GetLastError());
    }
    auto* header = static_cast<shared_frame::Header*>(view_);
    if (header->magic != shared_frame::kMagic) {
        // Fresh section (zero-initialized): publish the layout for the writer app.
        header->width = shared_frame::kFrameWidth;
        header->height = shared_frame::kFrameHeight;
        header->activeSlot = 0;
        header->frameSeq = 0;
        header->version = shared_frame::kVersion;
        MemoryBarrier();
        header->magic = shared_frame::kMagic;
        // Both slots start zeroed = green-tinted NV12; write proper black (Y=16, UV=128).
        for (long slot = 0; slot < 2; ++slot) {
            uint8_t* data = shared_frame::slotData(view_, slot);
            memset(data, 16, static_cast<size_t>(shared_frame::kFrameWidth) * shared_frame::kFrameHeight);
            memset(data + static_cast<size_t>(shared_frame::kFrameWidth) * shared_frame::kFrameHeight,
                   128, static_cast<size_t>(shared_frame::kFrameWidth) * shared_frame::kFrameHeight / 2);
        }
    }
    return S_OK;
}

void VCamStream::fillFrame(uint8_t* dst, LONG pitch) {
    const uint32_t width = shared_frame::kFrameWidth;
    const uint32_t height = shared_frame::kFrameHeight;

    if (!view_) {
        // No shared memory — serve black.
        for (uint32_t y = 0; y < height; ++y)
            memset(dst + static_cast<size_t>(y) * pitch, 16, width);
        uint8_t* uv = dst + static_cast<size_t>(pitch) * height;
        for (uint32_t y = 0; y < height / 2; ++y)
            memset(uv + static_cast<size_t>(y) * pitch, 128, width);
        return;
    }

    auto* header = static_cast<shared_frame::Header*>(view_);
    const long slot = header->activeSlot;
    const uint8_t* src = shared_frame::slotData(view_, slot);

    for (uint32_t y = 0; y < height; ++y)
        memcpy(dst + static_cast<size_t>(y) * pitch, src + static_cast<size_t>(y) * width, width);
    const uint8_t* srcUv = src + static_cast<size_t>(width) * height;
    uint8_t* dstUv = dst + static_cast<size_t>(pitch) * height;
    for (uint32_t y = 0; y < height / 2; ++y)
        memcpy(dstUv + static_cast<size_t>(y) * pitch, srcUv + static_cast<size_t>(y) * width, width);
}
