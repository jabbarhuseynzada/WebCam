<p align="center">
  <img src="assets/camera.png" width="140" alt="PhoneCam logo">
</p>

<h1 align="center">PhoneCam</h1>

<p align="center">
  Use your Android phone as a <b>webcam and microphone</b> for Windows — over WiFi or USB.<br>
  Native Windows 11 virtual camera. No OBS, no drivers, no cloud.
</p>

---

## Features

- **Real virtual camera** — shows up as "PhoneCam" in Discord, Zoom, Teams, OBS, browsers… (Windows 11 Media Foundation Virtual Camera API)
- **Microphone too** — phone audio goes to a [VB-Cable](https://vb-audio.com/Cable/) device; pick *CABLE Output* as your mic in any app
- **WiFi or USB** — same network, USB tethering, or `adb forward`
- **Remote control from the desktop** — switch camera, zoom slider, torch, mute cam/mic, quality presets (480p / 720p / 1080p)
- **Phone controls** — mirror toggle, picture-in-picture mini window, notification-bar buttons; camera hardware fully released when turned off
- **Low latency** — H.264 hardware encode/decode, ~100 ms glass-to-glass on a decent network

## Requirements

| | |
|---|---|
| Desktop | Windows 11 22H2 or newer (the virtual camera API needs it) |
| Phone | Android 8.0+ (Android 10+ recommended) |
| Microphone (optional) | [VB-Cable](https://vb-audio.com/Cable/) — free, one-time install |

## Install

Both ready-to-install files are in the [`installer/`](installer/) folder:

**Windows:** run [`installer/PhoneCam-Setup-1.0.0.exe`](installer/PhoneCam-Setup-1.0.0.exe). It installs the app and registers the virtual camera. For the microphone, also install [VB-Cable](https://vb-audio.com/Cable/) and reboot once.

**Android:** install [`installer/PhoneCam.apk`](installer/PhoneCam.apk) on the phone and grant camera + microphone permissions.

## Use

1. Open PhoneCam on the phone and tap **Start**. The phone shows its IP address (e.g. `192.168.1.76:5959`).
2. Open PhoneCam on the desktop, type that IP, click **Connect**.
3. In Discord/Zoom/anything: select **PhoneCam** as camera and **CABLE Output** as microphone.

### USB instead of WiFi

Either of these works:

- **USB tethering**: plug in the phone, enable *Settings → Hotspot & tethering → USB tethering*, then connect to the IP the phone shows.
- **adb forward** (needs [platform-tools](https://developer.android.com/tools/releases/platform-tools) and USB debugging):
  ```
  adb forward tcp:5959 tcp:5959
  ```
  then connect to `127.0.0.1`.

## Build from source

**Windows app** (Visual Studio 2022+ with C++ desktop workload):

```powershell
MSBuild windows\PhoneCam.sln /p:Configuration=Release /p:Platform=x64
```

Outputs `windows\bin\Release\PhoneCam.exe` + `PhoneCamSource.dll`. For a dev setup without the installer, register the virtual camera DLL once: right-click `windows\install-vcam.cmd` → run as administrator.

**Installer** ([Inno Setup 6](https://jrsoftware.org/isinfo.php)):

```powershell
ISCC.exe installer\PhoneCam.iss   # → installer\PhoneCam-Setup-x.x.x.exe
```

**Android app** (Android Studio, or just the CLI):

```powershell
cd android
.\gradlew.bat assembleDebug                # → app\build\outputs\apk\debug\app-debug.apk
```

## How it works

```
┌─────────────────────┐         WiFi (TCP)          ┌──────────────────────────────┐
│  Android app        │  ───────────────────────►   │  Windows app                 │
│  (Kotlin)           │      or USB via adb         │  (C++ / Media Foundation)    │
│                     │      port-forwarding        │                              │
│  CameraX capture    │                             │  TCP client + depacketizer   │
│  MediaCodec H.264   │   framed packets:           │  MF H.264 decoder            │
│  AudioRecord PCM    │   video / audio / control   │  ┌─ MF Virtual Camera ───►   │ → Zoom, Teams, OBS…
│  TCP server :5959   │                             │  └─ WASAPI → VB-Cable ──►    │ → any app's mic input
└─────────────────────┘                             └──────────────────────────────┘
```

The phone is the TCP server (port 5959); the desktop connects, decodes, and feeds a
Media Foundation virtual camera (a COM media source running inside the Windows Frame
Server, fed over shared memory). Audio is rendered to VB-Cable since Windows has no
user-mode virtual microphone API. Control messages (zoom, torch, quality, mute) flow
both ways and keep the two UIs in sync.

| Path | What |
|---|---|
| `android/` | Phone app — CameraX → MediaCodec H.264 → TCP server |
| `windows/PhoneCam/` | Desktop app — decoder, preview, WASAPI, virtual-camera writer |
| `windows/PhoneCamSource/` | Virtual camera COM DLL (runs in the Frame Server service) |
| `installer/` | Ready-to-install setup exe + APK, Inno Setup script, icon tooling |
| `docs/PROTOCOL.md` | Wire protocol specification |
| `docs/ARCHITECTURE.md` | Design decisions and component breakdown |

## License

[MIT](LICENSE)
