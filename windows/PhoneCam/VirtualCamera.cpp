#include "VirtualCamera.h"

#include <windows.h>

namespace {

// Must match the activator CLSID registered by PhoneCamSource.dll.
constexpr wchar_t kSourceClsid[] = L"{A3F5B8E2-6C41-4D9A-9E2F-1D8C0B7A5F3E}";

void scaleNv12Letterbox(const uint8_t* srcY, const uint8_t* srcUv, uint32_t srcW, uint32_t srcH,
                        int32_t srcStride, uint8_t* dst, uint32_t dstW, uint32_t dstH) {
    // Black background (Y=16, UV=128), image centered preserving aspect ratio.
    memset(dst, 16, static_cast<size_t>(dstW) * dstH);
    memset(dst + static_cast<size_t>(dstW) * dstH, 128, static_cast<size_t>(dstW) * dstH / 2);

    uint32_t outW = dstW, outH = dstH;
    if (static_cast<uint64_t>(dstW) * srcH > static_cast<uint64_t>(dstH) * srcW)
        outW = static_cast<uint32_t>(static_cast<uint64_t>(dstH) * srcW / srcH) & ~1u;
    else
        outH = static_cast<uint32_t>(static_cast<uint64_t>(dstW) * srcH / srcW) & ~1u;
    if (outW == 0 || outH == 0) return;
    const uint32_t offX = ((dstW - outW) / 2) & ~1u;
    const uint32_t offY = ((dstH - outH) / 2) & ~1u;

    // Nearest-neighbor: fast and fine for a webcam path.
    for (uint32_t y = 0; y < outH; ++y) {
        const uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * srcH / outH);
        const uint8_t* srcRow = srcY + static_cast<size_t>(sy) * srcStride;
        uint8_t* dstRow = dst + static_cast<size_t>(y + offY) * dstW + offX;
        for (uint32_t x = 0; x < outW; ++x)
            dstRow[x] = srcRow[static_cast<uint64_t>(x) * srcW / outW];
    }

    uint8_t* dstUv = dst + static_cast<size_t>(dstW) * dstH;
    for (uint32_t y = 0; y < outH / 2; ++y) {
        const uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * (srcH / 2) / (outH / 2));
        const uint8_t* srcRow = srcUv + static_cast<size_t>(sy) * srcStride;
        uint8_t* dstRow = dstUv + static_cast<size_t>(y + offY / 2) * dstW + offX;
        for (uint32_t x = 0; x < outW / 2; ++x) {
            const uint32_t sx = static_cast<uint32_t>(static_cast<uint64_t>(x) * (srcW / 2) / (outW / 2));
            dstRow[x * 2] = srcRow[sx * 2];
            dstRow[x * 2 + 1] = srcRow[sx * 2 + 1];
        }
    }
}

} // namespace

VirtualCamera::~VirtualCamera() {
    stop();
}

HRESULT VirtualCamera::start() {
    if (vcam_) return S_OK;
    HRESULT hr = MFCreateVirtualCamera(
        MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
        MFVirtualCameraAccess_CurrentUser, L"PhoneCam", kSourceClsid, nullptr, 0, &vcam_);
    if (FAILED(hr)) return hr;
    hr = vcam_->Start(nullptr);
    if (FAILED(hr)) {
        vcam_.Reset();
        return hr;
    }
    return S_OK;
}

void VirtualCamera::stop() {
    if (vcam_) {
        vcam_->Stop();
        vcam_->Remove();
        vcam_.Reset();
    }
    std::lock_guard<std::mutex> guard(lock_);
    if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
    if (section_) { CloseHandle(section_); section_ = nullptr; }
}

bool VirtualCamera::ensureMapping() {
    if (view_) return true;
    // The DLL (running in the Frame Server service) creates the section once the camera
    // starts; opening can fail briefly before that.
    section_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shared_frame::kSectionName);
    if (!section_) return false;
    view_ = MapViewOfFile(section_, FILE_MAP_ALL_ACCESS, 0, 0, shared_frame::kSectionSize);
    if (!view_) {
        CloseHandle(section_);
        section_ = nullptr;
        return false;
    }
    return true;
}

void VirtualCamera::writeFrame(const uint8_t* y, const uint8_t* uv, uint32_t width,
                               uint32_t height, int32_t stride) {
    if (!vcam_) return;
    std::lock_guard<std::mutex> guard(lock_);
    if (!ensureMapping()) return;

    auto* header = static_cast<shared_frame::Header*>(view_);
    if (header->magic != shared_frame::kMagic) return; // DLL hasn't initialized it yet

    const long writeSlot = header->activeSlot ^ 1;
    scaleNv12Letterbox(y, uv, width, height, stride, shared_frame::slotData(view_, writeSlot),
                       shared_frame::kFrameWidth, shared_frame::kFrameHeight);
    InterlockedExchange(&header->activeSlot, writeSlot);
    InterlockedIncrement64(&header->frameSeq);
}
