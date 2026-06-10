# PhoneCam architecture

## Decisions and why

| Decision | Choice | Why |
|---|---|---|
| Transport | TCP over WiFi first; USB via `adb forward` second | One protocol serves both. Bluetooth was ruled out: ~2 Mbps real-world ceiling can't carry usable video. |
| Who is server | Phone listens, desktop connects | Matches `adb forward` (desktop→phone direction) so USB needs zero protocol changes. |
| Video codec | H.264 via `MediaCodec` (hardware) | Universally hardware-accelerated on both ends; Media Foundation ships an H.264 decoder MFT on every Windows install. |
| Audio codec | Raw PCM S16LE 48 kHz mono | ~94 KB/s is trivial over WiFi/USB; skipping an audio codec removes a whole class of sync/latency bugs. Revisit (Opus) only if bandwidth ever matters. |
| Virtual camera | Windows 11 MF Virtual Camera API (`MFCreateVirtualCamera`) | User's choice: native, no OBS dependency. Requires Win11 22H2+. |
| Virtual microphone | VB-Audio Cable + WASAPI render | Windows has **no user-mode virtual mic API**; the alternative is a signed kernel audio driver. VB-Cable is the pragmatic standard. |
| Android capture | CameraX `Preview` (UI) + `ImageAnalysis` (YUV → encoder) | Two `Preview` use cases can't be bound at once; `ImageAnalysis` gives YUV frames we copy into the codec's flexible-YUV input image. |

## Android app (`android/`)

```
MainActivity ── UI: PreviewView, start/stop, camera switch, shows IP:port
     │ starts/stops
StreamingService (foreground service: camera + microphone types)
     ├── CameraPipeline     CameraX ImageAnalysis → VideoEncoder
     ├── VideoEncoder       MediaCodec H.264, flexible YUV input, CSD + AU output
     ├── AudioCapture       AudioRecord 48 kHz mono S16LE, 20 ms chunks
     ├── StreamServer       ServerSocket :5959 — handshake, framing, send queue,
     │                      keyframe-on-connect, drop-policy, CONTROL handling
     └── NsdAdvertiser      registers _phonecam._tcp.
```

Key behaviors:
- Encoder is configured with `COLOR_FormatYUV420Flexible`; frames are copied plane-by-plane
  honoring row/pixel strides (`ImageProxy` → `MediaCodec.getInputImage`).
- On client connect: send `STREAM_CONFIG`, cached `VIDEO_CSD`, then force a sync frame
  (`PARAMETER_KEY_REQUEST_SYNC_FRAME`).
- Send queue per connection, bounded; when full, drop non-keyframe video and re-request a
  sync frame. Audio always queued.
- pts for both audio and video derive from `System.nanoTime()/1000` (same epoch).

## Windows app (`windows/`)

Two processes at steady state — this split is forced by the OS:

```
PhoneCam.exe (the app the user runs)
     ├── TcpClient + Depacketizer     parse PROTOCOL.md framing
     ├── H264Decoder                  MF H.264 decoder MFT → NV12
     ├── PreviewWindow                phase 1: paint decoded frames (sanity check)
     ├── FrameRingBuffer (writer)     shared-memory ring + events  ──┐
     └── AudioRenderer                phase 3: WASAPI → VB-Cable     │ IPC
                                                                     │
svchost (Windows Camera Frame Server)                                │
     └── PhoneCamSource.dll           IMFMediaSource reading ring ──┘
         registered COM media source; activated by MFCreateVirtualCamera
```

Why two processes: the MF virtual camera's media source runs inside the **Windows Camera
Frame Server service**, not in our app. Frames must cross process boundaries — a
shared-memory ring buffer (NV12 frames + sequence numbers + a "new frame" event) is the
standard approach. The media source serves black frames until the ring has data, so the
camera keeps working even when the phone disconnects.

Phase 1 ships only `PhoneCam.exe` with the preview window — it validates network,
depacketizing, decode, and A/V timestamps before any COM/service complexity enters.

## USB transport (phase 4)

`PhoneCam.exe` shells out to `adb` (bundled or from PATH):
1. `adb devices` → pick device
2. `adb forward tcp:5959 tcp:5959`
3. connect to `127.0.0.1:5959` — everything else identical to WiFi.

## Known constraints

- Virtual camera requires Windows 11 22H2+; on older Windows the preview window still works
  but no virtual camera (detect at runtime via `MFCreateVirtualCamera` availability).
- Phone must keep the app foregrounded or rely on the foreground service; OEM battery
  killers (Xiaomi/Huawei) may still kill it — document for users.
- One desktop client at a time (by design, keeps the server trivial).
