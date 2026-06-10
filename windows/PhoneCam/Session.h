#pragma once
// One phone connection: network thread + decoder + audio renderer, with poll-style
// state for the UI (stats, phone cam/mic state, audio level) and control sending.
#include "AudioRenderer.h"
#include "H264Decoder.h"
#include "TcpClient.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class Session {
public:
    // Y and UV planes are passed separately — the decoder's buffer may pad the Y plane
    // to a 16-aligned coded height, so UV is not always at y + stride*height.
    using FrameCallback = std::function<void(
        const uint8_t* y, const uint8_t* uv, uint32_t width, uint32_t height, int32_t stride)>;

    explicit Session(FrameCallback onFrame);
    ~Session();

    // Starts the network thread; reconnects automatically until disconnect() is called.
    void connect(const std::string& host, uint16_t port);
    void disconnect();

    bool wantsConnection() const { return wantConnect_; }
    bool isConnected() const { return connected_; }

    // Phone-side state, kept in sync via CONTROL state events.
    bool phoneVideoOn() const { return phoneVideo_; }
    bool phoneAudioOn() const { return phoneAudio_; }

    void setVideo(bool on) { sendControl(std::string("{\"cmd\":\"setVideo\",\"on\":") + (on ? "true}" : "false}")); }
    void setAudio(bool on) { sendControl(std::string("{\"cmd\":\"setAudio\",\"on\":") + (on ? "true}" : "false}")); }
    void switchCamera() { sendControl("{\"cmd\":\"switchCamera\"}"); }
    void setTorch(bool on) { sendControl(std::string("{\"cmd\":\"setTorch\",\"on\":") + (on ? "true}" : "false}")); }
    void setZoom(double ratio);
    void setQuality(int height, int bitrate);

    double zoom() const { return zoom_; }
    double zoomMax() const { return zoomMax_; }
    bool torchOn() const { return torch_; }

    float audioLevel() const { return audio_.level(); }
    bool audioDeviceFound() const { return audioOk_; }

    // Stats over the last completed 1 s window.
    double fps() const { return fps_; }
    double videoKbps() const { return videoKbps_; }
    double audioKbps() const { return audioKbps_; }
    std::string deviceName() const;

private:
    void run(std::string host, uint16_t port);
    void handleControl(const std::string& json);
    void sendControl(const std::string& json);
    // Rotates and forwards a decoded frame to onFrame_ per rotation_.
    void deliverFrame(const uint8_t* y, const uint8_t* uv, uint32_t width, uint32_t height,
                      int32_t stride);

    FrameCallback onFrame_;
    AudioRenderer audio_;
    std::atomic<bool> audioOk_{ false };

    std::thread thread_;
    std::atomic<bool> wantConnect_{ false };
    std::atomic<bool> connected_{ false };
    std::atomic<bool> phoneVideo_{ true };
    std::atomic<bool> phoneAudio_{ true };
    std::atomic<double> fps_{ 0 };
    std::atomic<double> videoKbps_{ 0 };
    std::atomic<double> audioKbps_{ 0 };
    std::atomic<int> rotation_{ 0 };
    std::atomic<bool> mirror_{ false };
    std::atomic<double> zoom_{ 1.0 };
    std::atomic<double> zoomMax_{ 1.0 };
    std::atomic<bool> torch_{ false };
    std::vector<uint8_t> rotateBuffer_; // used on the decoder thread only

    mutable std::mutex clientMutex_;
    TcpClient* client_ = nullptr; // valid only while connected, guarded by clientMutex_

    mutable std::mutex nameMutex_;
    std::string deviceName_;
};
