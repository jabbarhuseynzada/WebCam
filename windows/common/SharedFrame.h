#pragma once
// Shared-memory frame transport between PhoneCam.exe (writer) and PhoneCamSource.dll
// (reader, loaded inside the Windows Camera Frame Server service).
//
// The DLL creates the section/event (services may create Global\ objects; regular
// processes may not) with a DACL that lets any local user open them. The app retries
// OpenFileMapping until the virtual camera has started.
//
// The virtual camera always outputs exactly kFrameWidth x kFrameHeight NV12 at
// kFrameRate. The app letterboxes whatever the phone sends into that fixed format, so
// consumers never see mid-stream format changes.

#include <cstdint>

namespace shared_frame {

constexpr wchar_t kSectionName[] = L"Global\\PhoneCamFrameSection";
constexpr wchar_t kEventName[]   = L"Global\\PhoneCamFrameEvent";

constexpr uint32_t kMagic = 0x4D414350; // "PCAM"
constexpr uint32_t kVersion = 1;

constexpr uint32_t kFrameWidth = 1280;
constexpr uint32_t kFrameHeight = 720;
constexpr uint32_t kFrameRate = 30;
constexpr uint32_t kFrameBytes = kFrameWidth * kFrameHeight * 3 / 2; // NV12

#pragma pack(push, 8)
struct Header {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    // Which of the two slots holds the latest complete frame (0/1). The writer fills
    // the inactive slot, then publishes it here with an interlocked exchange.
    volatile long activeSlot;
    // Bumped after each publish; lets the reader skip copying when nothing changed.
    volatile long long frameSeq;
};
#pragma pack(pop)

constexpr uint32_t kSectionSize = sizeof(Header) + 2 * kFrameBytes;

inline uint8_t* slotData(void* base, long slot) {
    return reinterpret_cast<uint8_t*>(base) + sizeof(Header) +
           static_cast<size_t>(slot) * kFrameBytes;
}

} // namespace shared_frame
