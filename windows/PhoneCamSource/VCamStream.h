#pragma once
// The virtual camera's single video stream: NV12 1280x720 @ 30 fps.
// Frames come from the shared-memory section written by PhoneCam.exe; black is served
// while the app is not running / not connected.

#include "VCamCommon.h"
#include "../common/SharedFrame.h"

#include <mutex>

class VCamSource;

class VCamStream
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          Microsoft::WRL::ChainInterfaces<IMFMediaStream2, IMFMediaStream, IMFMediaEventGenerator>> {
public:
    VCamStream() { DllAddRefObject(); }
    ~VCamStream() override { DllReleaseObject(); }

    HRESULT Initialize(VCamSource* parent, DWORD streamId);

    // IMFMediaEventGenerator
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override;
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override;
    IFACEMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override;
    IFACEMETHODIMP QueueEvent(MediaEventType type, REFGUID extendedType, HRESULT status,
                              const PROPVARIANT* value) override;

    // IMFMediaStream
    IFACEMETHODIMP GetMediaSource(IMFMediaSource** mediaSource) override;
    IFACEMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** streamDescriptor) override;
    IFACEMETHODIMP RequestSample(IUnknown* token) override;

    // IMFMediaStream2
    IFACEMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
    IFACEMETHODIMP GetStreamState(MF_STREAM_STATE* state) override;

    // Called by VCamSource
    HRESULT Start(IMFMediaType* mediaType); // sends MEStreamStarted
    HRESULT Stop(bool sendEvent);
    HRESULT Shutdown();
    HRESULT SetSampleAllocator(IMFVideoSampleAllocator* allocator);
    DWORD Id() const { return streamId_; }
    IMFAttributes* Attributes() const { return attributes_.Get(); }

private:
    HRESULT checkShutdown() const { return shutdown_ ? MF_E_SHUTDOWN : S_OK; }
    HRESULT startInternal(bool sendEvent);
    HRESULT ensureSharedMemory();
    void fillFrame(uint8_t* dst, LONG pitch);

    std::mutex lock_;
    Microsoft::WRL::ComPtr<IMFMediaSource> parent_;
    Microsoft::WRL::ComPtr<IMFMediaEventQueue> eventQueue_;
    Microsoft::WRL::ComPtr<IMFAttributes> attributes_;
    Microsoft::WRL::ComPtr<IMFStreamDescriptor> streamDescriptor_;
    Microsoft::WRL::ComPtr<IMFMediaType> mediaType_;
    Microsoft::WRL::ComPtr<IMFVideoSampleAllocator> sampleAllocator_;

    HANDLE section_ = nullptr;
    void* view_ = nullptr;

    bool shutdown_ = false;
    MF_STREAM_STATE streamState_ = MF_STREAM_STATE_STOPPED;
    DWORD streamId_ = 0;
};
