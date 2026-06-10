#include "VCamSource.h"

#include <mfvirtualcamera.h>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;

HRESULT VCamSource::Initialize(IMFAttributes* activateAttributes) {
    std::lock_guard<std::mutex> guard(lock_);
    if (state_ != State::Invalid) return MF_E_ALREADY_INITIALIZED;

    RETURN_IF_FAILED_H(MFCreateAttributes(&attributes_, 2));
    if (activateAttributes)
        RETURN_IF_FAILED_H(activateAttributes->CopyAllItems(attributes_.Get()));

    // Legacy sensor profile so non-profile-aware apps (most of them) can use the camera.
    ComPtr<IMFSensorProfileCollection> profiles;
    ComPtr<IMFSensorProfile> profile;
    RETURN_IF_FAILED_H(MFCreateSensorProfileCollection(&profiles));
    RETURN_IF_FAILED_H(MFCreateSensorProfile(KSCAMERAPROFILE_Legacy, 0, nullptr, &profile));
    RETURN_IF_FAILED_H(profile->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))"));
    RETURN_IF_FAILED_H(profiles->AddProfile(profile.Get()));
    RETURN_IF_FAILED_H(
        attributes_->SetUnknown(MF_DEVICEMFT_SENSORPROFILE_COLLECTION, profiles.Get()));

    RETURN_IF_FAILED_H(MFCreateEventQueue(&eventQueue_));

    stream_ = Make<VCamStream>();
    RETURN_IF_FAILED_H(stream_->Initialize(this, 0));

    ComPtr<IMFStreamDescriptor> descriptor;
    RETURN_IF_FAILED_H(stream_->GetStreamDescriptor(&descriptor));
    IMFStreamDescriptor* descriptors[] = { descriptor.Get() };
    RETURN_IF_FAILED_H(MFCreatePresentationDescriptor(1, descriptors, &presentationDescriptor_));

    state_ = State::Stopped;
    return S_OK;
}

HRESULT VCamSource::checkShutdown() const {
    if (state_ == State::Shutdown) return MF_E_SHUTDOWN;
    if (!eventQueue_ || !stream_) return E_UNEXPECTED;
    return S_OK;
}

// ---- IMFMediaEventGenerator ----

IFACEMETHODIMP VCamSource::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->BeginGetEvent(callback, state);
}

IFACEMETHODIMP VCamSource::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->EndGetEvent(result, event);
}

IFACEMETHODIMP VCamSource::GetEvent(DWORD flags, IMFMediaEvent** event) {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard<std::mutex> guard(lock_);
        RETURN_IF_FAILED_H(checkShutdown());
        queue = eventQueue_;
    }
    return queue->GetEvent(flags, event);
}

IFACEMETHODIMP VCamSource::QueueEvent(MediaEventType type, REFGUID extendedType,
                                      HRESULT status, const PROPVARIANT* value) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    return eventQueue_->QueueEventParamVar(type, extendedType, status, value);
}

// ---- IMFMediaSource ----

IFACEMETHODIMP VCamSource::CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!descriptor) return E_POINTER;
    *descriptor = nullptr;
    RETURN_IF_FAILED_H(checkShutdown());
    return presentationDescriptor_->Clone(descriptor);
}

IFACEMETHODIMP VCamSource::GetCharacteristics(DWORD* characteristics) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!characteristics) return E_POINTER;
    RETURN_IF_FAILED_H(checkShutdown());
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

IFACEMETHODIMP VCamSource::Pause() {
    return MF_E_INVALID_STATE_TRANSITION;
}

IFACEMETHODIMP VCamSource::Shutdown() {
    std::lock_guard<std::mutex> guard(lock_);
    state_ = State::Shutdown;
    attributes_.Reset();
    presentationDescriptor_.Reset();
    if (eventQueue_) {
        eventQueue_->Shutdown();
        eventQueue_.Reset();
    }
    if (stream_) {
        stream_->Shutdown();
        stream_.Reset();
    }
    return S_OK;
}

IFACEMETHODIMP VCamSource::Start(IMFPresentationDescriptor* descriptor,
                                 const GUID* timeFormat, const PROPVARIANT* startPosition) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (!descriptor || !startPosition) return E_INVALIDARG;
    if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    if (state_ == State::Invalid) return MF_E_INVALID_STATE_TRANSITION;

    DWORD count = 0;
    RETURN_IF_FAILED_H(descriptor->GetStreamDescriptorCount(&count));
    if (count != 1) return E_INVALIDARG;

    PROPVARIANT startTime;
    PropVariantInit(&startTime);
    startTime.vt = VT_I8;
    startTime.hVal.QuadPart = MFGetSystemTime();

    BOOL selected = FALSE;
    ComPtr<IMFStreamDescriptor> requested;
    RETURN_IF_FAILED_H(descriptor->GetStreamDescriptorByIndex(0, &selected, &requested));

    BOOL wasSelected = FALSE;
    ComPtr<IMFStreamDescriptor> local;
    RETURN_IF_FAILED_H(
        presentationDescriptor_->GetStreamDescriptorByIndex(0, &wasSelected, &local));

    if (selected) {
        RETURN_IF_FAILED_H(presentationDescriptor_->SelectStream(0));

        ComPtr<IMFMediaTypeHandler> handler;
        ComPtr<IMFMediaType> mediaType;
        RETURN_IF_FAILED_H(requested->GetMediaTypeHandler(&handler));
        RETURN_IF_FAILED_H(handler->GetCurrentMediaType(&mediaType));

        ComPtr<IUnknown> streamUnknown;
        RETURN_IF_FAILED_H(stream_.As(&streamUnknown));
        RETURN_IF_FAILED_H(eventQueue_->QueueEventParamUnk(
            wasSelected ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK,
            streamUnknown.Get()));

        RETURN_IF_FAILED_H(stream_->Start(mediaType.Get()));
    } else if (wasSelected) {
        RETURN_IF_FAILED_H(presentationDescriptor_->DeselectStream(0));
        RETURN_IF_FAILED_H(stream_->Stop(false));
    }

    const HRESULT hr =
        eventQueue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &startTime);
    PropVariantClear(&startTime);
    RETURN_IF_FAILED_H(hr);

    state_ = State::Started;
    return S_OK;
}

IFACEMETHODIMP VCamSource::Stop() {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (state_ != State::Started) return MF_E_INVALID_STATE_TRANSITION;
    state_ = State::Stopped;

    PROPVARIANT stopTime;
    PropVariantInit(&stopTime);
    stopTime.vt = VT_I8;
    stopTime.hVal.QuadPart = MFGetSystemTime();

    RETURN_IF_FAILED_H(stream_->Stop(true));
    RETURN_IF_FAILED_H(presentationDescriptor_->DeselectStream(0));

    const HRESULT hr =
        eventQueue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &stopTime);
    PropVariantClear(&stopTime);
    return hr;
}

// ---- IMFMediaSourceEx ----

IFACEMETHODIMP VCamSource::GetSourceAttributes(IMFAttributes** attributes) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!attributes) return E_POINTER;
    *attributes = nullptr;
    RETURN_IF_FAILED_H(checkShutdown());
    return attributes_.CopyTo(attributes);
}

IFACEMETHODIMP VCamSource::GetStreamAttributes(DWORD streamId, IMFAttributes** attributes) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!attributes) return E_POINTER;
    *attributes = nullptr;
    RETURN_IF_FAILED_H(checkShutdown());
    if (streamId != 0) return MF_E_NOT_FOUND;
    *attributes = stream_->Attributes();
    (*attributes)->AddRef();
    return S_OK;
}

IFACEMETHODIMP VCamSource::SetD3DManager(IUnknown*) {
    return E_NOTIMPL; // CPU memory frames; the pipeline copes
}

// ---- IMFGetService ----

IFACEMETHODIMP VCamSource::GetService(REFGUID, REFIID, LPVOID* object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    return MF_E_UNSUPPORTED_SERVICE;
}

// ---- IKsControl ----

IFACEMETHODIMP VCamSource::KsProperty(PKSPROPERTY property, ULONG propertyLength, LPVOID,
                                      ULONG, ULONG*) {
    if (!property || propertyLength < sizeof(KSPROPERTY)) return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

IFACEMETHODIMP VCamSource::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

IFACEMETHODIMP VCamSource::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

// ---- IMFSampleAllocatorControl ----

IFACEMETHODIMP VCamSource::SetDefaultAllocator(DWORD outputStreamId, IUnknown* allocator) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (outputStreamId != 0) return MF_E_NOT_FOUND;
    ComPtr<IMFVideoSampleAllocator> videoAllocator;
    RETURN_IF_FAILED_H(allocator->QueryInterface(IID_PPV_ARGS(&videoAllocator)));
    return stream_->SetSampleAllocator(videoAllocator.Get());
}

IFACEMETHODIMP VCamSource::GetAllocatorUsage(DWORD outputStreamId, DWORD* inputStreamId,
                                             MFSampleAllocatorUsage* usage) {
    std::lock_guard<std::mutex> guard(lock_);
    RETURN_IF_FAILED_H(checkShutdown());
    if (!inputStreamId || !usage) return E_POINTER;
    if (outputStreamId != 0) return MF_E_NOT_FOUND;
    *inputStreamId = 0;
    *usage = MFSampleAllocatorUsage_UsesProvidedAllocator;
    return S_OK;
}
