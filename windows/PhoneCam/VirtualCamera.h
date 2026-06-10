#pragma once
// Owns the Windows virtual camera (MFCreateVirtualCamera) and writes decoded frames,
// letterboxed to the fixed 1280x720 NV12 format, into the shared-memory section that
// PhoneCamSource.dll (in the Frame Server service) reads.

#include "../common/SharedFrame.h"

#include <mfvirtualcamera.h>
#include <wrl/client.h>
#include <cstdint>
#include <mutex>
#include <string>

class VirtualCamera {
public:
    ~VirtualCamera();

    // Registers the camera with the system and starts it. On failure returns the HRESULT
    // (e.g. REGDB_E_CLASSNOTREG when PhoneCamSource.dll isn't regsvr32'd).
    HRESULT start();
    void stop();
    bool active() const { return vcam_ != nullptr; }

    // Thread-safe. Letterboxes an NV12 frame of any size into the shared section.
    // Y and UV planes may be non-contiguous (decoder coded-height padding).
    void writeFrame(const uint8_t* y, const uint8_t* uv, uint32_t width, uint32_t height,
                    int32_t stride);

private:
    bool ensureMapping();

    Microsoft::WRL::ComPtr<IMFVirtualCamera> vcam_;
    std::mutex lock_;
    HANDLE section_ = nullptr;
    void* view_ = nullptr;
};
