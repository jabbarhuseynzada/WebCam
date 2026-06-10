# PhoneCam wire protocol — v1

Single TCP connection, phone is the **server** (default port **5959**), desktop is the
**client**. All integers are **little-endian**. One client at a time; a new connection
replaces the old one.

Over USB the same protocol is used after `adb forward tcp:5959 tcp:5959`, with the desktop
connecting to `127.0.0.1:5959`.

## Discovery

The phone advertises an mDNS/DNS-SD service while streaming is enabled:

- Service type: `_phonecam._tcp.`
- Service name: device model (e.g. `Pixel 8`)
- Port: the TCP listen port

## Handshake

1. Client → server, immediately after connect (8 bytes):

   | bytes | field |
   |---|---|
   | 4 | magic `PCAM` (0x50 0x43 0x41 0x4D) |
   | 2 | protocol version, u16 = `1` |
   | 2 | reserved, 0 |

2. Server → client: a `STREAM_CONFIG` packet (see below), then media packets begin.
   The server requests an H.264 keyframe on every new connection, so the client can
   start decoding within a moment.

A server that receives a bad magic or unsupported version closes the connection.

## Packet framing

Every subsequent message in either direction:

```
┌────────┬────────┬──────────┬──────────────┬──────────────┬──────────────┐
│ u8     │ u8     │ u16      │ u32          │ u64          │ payload      │
│ type   │ flags  │ rotation │ payload size │ pts (µs)     │ (size bytes) │
└────────┴────────┴──────────┴──────────────┴──────────────┴──────────────┘
                16-byte header
```

`rotation` is used on `VIDEO_FRAME` packets only: clockwise degrees (0/90/180/270) the
receiver must rotate the decoded frame for upright display, reflecting how the phone is
held. 0 elsewhere.

`pts` is presentation timestamp in microseconds from a monotonic clock shared by audio
and video (i.e. the same epoch within a session).

### Packet types

| type | name | direction | payload |
|---|---|---|---|
| 0x01 | `STREAM_CONFIG` | phone → desktop | UTF-8 JSON, see below |
| 0x02 | `VIDEO_CSD` | phone → desktop | H.264 SPS+PPS, Annex-B (`00 00 00 01` start codes) |
| 0x03 | `VIDEO_FRAME` | phone → desktop | one H.264 access unit, Annex-B |
| 0x04 | `AUDIO_FRAME` | phone → desktop | raw PCM, S16LE, interleaved |
| 0x05 | `KEEPALIVE` | both | empty; sent every 2 s when idle |
| 0x06 | `CONTROL` | desktop → phone | UTF-8 JSON command, see below |

### Flags

| bit | meaning |
|---|---|
| 0 | `KEYFRAME` — set on `VIDEO_FRAME` packets containing an IDR frame |

### `STREAM_CONFIG` JSON

```json
{
  "videoWidth": 1280,
  "videoHeight": 720,
  "videoFps": 30,
  "videoCodec": "h264",
  "audioSampleRate": 48000,
  "audioChannels": 1,
  "audioFormat": "s16le",
  "deviceName": "Pixel 8"
}
```

Sent once after handshake, and again if the format changes mid-session (e.g. camera
switch causes a resolution change). After a new `STREAM_CONFIG`, a `VIDEO_CSD` packet and
a keyframe follow before any other video.

### `CONTROL` JSON

Desktop → phone commands:

```json
{ "cmd": "requestKeyframe" }
{ "cmd": "switchCamera" }
{ "cmd": "setVideo", "on": false }
{ "cmd": "setAudio", "on": false }
{ "cmd": "setZoom", "ratio": 2.5 }
{ "cmd": "setTorch", "on": true }
{ "cmd": "setQuality", "height": 1080, "bitrate": 8000000 }
```

`setQuality` restarts the capture path at the new target resolution/bitrate; a new
`STREAM_CONFIG` + `VIDEO_CSD` + keyframe follow automatically.

Phone → desktop events:

```json
{ "event": "state", "video": true, "audio": false,
  "zoom": 1.0, "zoomMax": 8.0, "torch": false }
```

The state event is sent on every client connect and whenever the camera/mic enable
state changes (from either side), so both UIs stay in sync. While video is off the
phone sends no `VIDEO_FRAME` packets; re-enabling forces a keyframe first. Same for
audio and `AUDIO_FRAME`.

Unknown commands and events are ignored (forward compatibility).

## Behavior notes

- **Video backpressure**: if the server's send queue exceeds its limit, non-keyframe video
  packets are dropped (audio is never dropped). After dropping, the server requests a
  keyframe from the encoder before resuming video.
- **Keepalive/timeout**: either side may close after 10 s of silence; `KEEPALIVE` packets
  prevent this during pauses.
- **Byte order**: little-endian everywhere (both endpoints are LE in practice; avoids
  needless swapping).
