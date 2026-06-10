#pragma once
// Wire protocol v1 — see docs/PROTOCOL.md. All integers little-endian (native on x64).
#include <cstdint>

namespace protocol {

constexpr uint16_t kVersion = 1;
constexpr uint16_t kDefaultPort = 5959;
constexpr uint8_t kMagic[4] = { 'P', 'C', 'A', 'M' };
constexpr uint32_t kMaxPayload = 16 * 1024 * 1024;

enum PacketType : uint8_t {
    StreamConfig = 0x01,
    VideoCsd     = 0x02,
    VideoFrame   = 0x03,
    AudioFrame   = 0x04,
    Keepalive    = 0x05,
    Control      = 0x06,
};

enum PacketFlags : uint8_t {
    Keyframe = 0x01,
    Mirror   = 0x02, // VIDEO_FRAME: flip horizontally for display
};

#pragma pack(push, 1)
struct PacketHeader {
    uint8_t  type;
    uint8_t  flags;
    uint16_t rotationDegrees; // VIDEO_FRAME: clockwise rotation for upright display
    uint32_t payloadSize;
    uint64_t ptsMicros;
};
#pragma pack(pop)
static_assert(sizeof(PacketHeader) == 16);

#pragma pack(push, 1)
struct Handshake {
    uint8_t  magic[4];
    uint16_t version;
    uint16_t reserved;
};
#pragma pack(pop)
static_assert(sizeof(Handshake) == 8);

} // namespace protocol
