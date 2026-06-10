#include "Session.h"

#include "Protocol.h"

#include <chrono>
#include <vector>

namespace {

// The phone's JSON is flat and machine-generated, so targeted key probing is enough.
bool jsonBool(const std::string& json, const std::string& key, bool fallback) {
    const std::string probe = "\"" + key + "\":";
    const size_t pos = json.find(probe);
    if (pos == std::string::npos) return fallback;
    return json.compare(pos + probe.size(), 4, "true") == 0;
}

double jsonDouble(const std::string& json, const std::string& key, double fallback) {
    const std::string probe = "\"" + key + "\":";
    const size_t pos = json.find(probe);
    if (pos == std::string::npos) return fallback;
    return strtod(json.c_str() + pos + probe.size(), nullptr);
}

std::string jsonString(const std::string& json, const std::string& key) {
    const std::string probe = "\"" + key + "\":\"";
    const size_t pos = json.find(probe);
    if (pos == std::string::npos) return {};
    const size_t start = pos + probe.size();
    const size_t end = json.find('"', start);
    return end == std::string::npos ? std::string{} : json.substr(start, end - start);
}

} // namespace

Session::Session(FrameCallback onFrame) : onFrame_(std::move(onFrame)) {
    audioOk_ = audio_.init();
}

Session::~Session() {
    disconnect();
    audio_.stop();
}

void Session::connect(const std::string& host, uint16_t port) {
    disconnect();
    wantConnect_ = true;
    thread_ = std::thread([this, host, port] { run(host, port); });
}

void Session::disconnect() {
    wantConnect_ = false;
    {
        std::lock_guard<std::mutex> lock(clientMutex_);
        if (client_) client_->close(); // unblocks the recv in run()
    }
    if (thread_.joinable()) thread_.join();
}

std::string Session::deviceName() const {
    std::lock_guard<std::mutex> lock(nameMutex_);
    return deviceName_;
}

void Session::sendControl(const std::string& json) {
    std::lock_guard<std::mutex> lock(clientMutex_);
    if (!client_) return;
    protocol::PacketHeader header{};
    header.type = protocol::Control;
    header.payloadSize = static_cast<uint32_t>(json.size());
    std::vector<uint8_t> buf(sizeof(header) + json.size());
    memcpy(buf.data(), &header, sizeof(header));
    memcpy(buf.data() + sizeof(header), json.data(), json.size());
    try {
        client_->sendAll(buf.data(), buf.size());
    } catch (...) {
        // The reader thread notices the dead socket and reconnects.
    }
}

void Session::deliverFrame(const uint8_t* src, const uint8_t* srcUv, uint32_t w, uint32_t h,
                           int32_t stride) {
    const int rotation = rotation_;
    const bool mirror = mirror_;
    if (rotation == 0 && !mirror) {
        onFrame_(src, srcUv, w, h, stride);
        return;
    }

    const uint32_t dstW = (rotation == 90 || rotation == 270) ? h : w;
    const uint32_t dstH = (rotation == 90 || rotation == 270) ? w : h;
    rotateBuffer_.resize(static_cast<size_t>(dstW) * dstH * 3 / 2);
    uint8_t* dst = rotateBuffer_.data();

    uint8_t* dstUv = dst + static_cast<size_t>(dstW) * dstH;

    // Maps an upright destination coordinate back to the source; the mirror is a
    // horizontal flip of the final upright image, so it applies to x first.
    auto mapSrc = [&](uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      uint32_t srcW, uint32_t srcH, uint32_t& sx, uint32_t& sy) {
        if (mirror) x = width - 1 - x;
        switch (rotation) {
        case 90:  sx = y;            sy = srcH - 1 - x; break;
        case 180: sx = srcW - 1 - x; sy = srcH - 1 - y; break;
        case 270: sx = srcW - 1 - y; sy = x;            break;
        default:  sx = x;            sy = y;            break;
        }
        (void)height;
    };

    for (uint32_t y = 0; y < dstH; ++y) {
        for (uint32_t x = 0; x < dstW; ++x) {
            uint32_t sx, sy;
            mapSrc(x, y, dstW, dstH, w, h, sx, sy);
            dst[static_cast<size_t>(y) * dstW + x] = src[static_cast<size_t>(sy) * stride + sx];
        }
    }
    const uint32_t uvW = w / 2, uvH = h / 2;
    const uint32_t dstUvW = dstW / 2, dstUvH = dstH / 2;
    for (uint32_t y = 0; y < dstUvH; ++y) {
        for (uint32_t x = 0; x < dstUvW; ++x) {
            uint32_t sx, sy;
            mapSrc(x, y, dstUvW, dstUvH, uvW, uvH, sx, sy);
            const uint8_t* sp = srcUv + static_cast<size_t>(sy) * stride + sx * 2;
            uint8_t* dp = dstUv + (static_cast<size_t>(y) * dstUvW + x) * 2;
            dp[0] = sp[0];
            dp[1] = sp[1];
        }
    }
    onFrame_(dst, dstUv, dstW, dstH, static_cast<int32_t>(dstW));
}

void Session::handleControl(const std::string& json) {
    if (jsonString(json, "event") == "state") {
        phoneVideo_ = jsonBool(json, "video", true);
        phoneAudio_ = jsonBool(json, "audio", true);
        zoom_ = jsonDouble(json, "zoom", 1.0);
        zoomMax_ = jsonDouble(json, "zoomMax", 1.0);
        torch_ = jsonBool(json, "torch", false);
    }
}

void Session::setZoom(double ratio) {
    char json[96];
    snprintf(json, sizeof(json), "{\"cmd\":\"setZoom\",\"ratio\":%.2f}", ratio);
    sendControl(json);
}

void Session::setQuality(int height, int bitrate) {
    char json[96];
    snprintf(json, sizeof(json), "{\"cmd\":\"setQuality\",\"height\":%d,\"bitrate\":%d}",
             height, bitrate);
    sendControl(json);
}

void Session::run(std::string host, uint16_t port) {
    while (wantConnect_) {
        // The client outlives the try block so that client_ is always nulled (under the
        // mutex) before the object is destroyed — disconnect() may call close() anytime.
        TcpClient client;
        {
            std::lock_guard<std::mutex> lock(clientMutex_);
            client_ = &client;
        }
        try {
            client.connect(host, port);

            protocol::Handshake hs{};
            memcpy(hs.magic, protocol::kMagic, 4);
            hs.version = protocol::kVersion;
            client.sendAll(&hs, sizeof(hs));

            H264Decoder decoder;
            bool decoderReady = false;
            connected_ = true;

            uint64_t videoBytes = 0, audioBytes = 0, frames = 0;
            auto statsT0 = std::chrono::steady_clock::now();

            std::vector<uint8_t> payload;
            while (wantConnect_) {
                protocol::PacketHeader header{};
                client.recvAll(&header, sizeof(header));
                if (header.payloadSize > protocol::kMaxPayload)
                    throw std::runtime_error("bad payload size");
                payload.resize(header.payloadSize);
                if (header.payloadSize > 0)
                    client.recvAll(payload.data(), payload.size());

                switch (header.type) {
                case protocol::StreamConfig: {
                    const std::string json(payload.begin(), payload.end());
                    {
                        std::lock_guard<std::mutex> lock(nameMutex_);
                        deviceName_ = jsonString(json, "deviceName");
                    }
                    if (!decoderReady) {
                        decoder.init(1280, 720,
                            [this](const uint8_t* y, const uint8_t* uv, uint32_t w,
                                   uint32_t h, int32_t stride, uint64_t /*pts*/) {
                                deliverFrame(y, uv, w, h, stride);
                            });
                        decoderReady = true;
                    }
                    break;
                }
                case protocol::VideoCsd:
                    if (decoderReady)
                        decoder.decode(payload.data(), payload.size(), 0);
                    break;
                case protocol::VideoFrame:
                    if (decoderReady) {
                        rotation_ = header.rotationDegrees % 360;
                        mirror_ = (header.flags & protocol::Mirror) != 0;
                        decoder.decode(payload.data(), payload.size(), header.ptsMicros);
                        videoBytes += payload.size();
                        ++frames;
                    }
                    break;
                case protocol::AudioFrame:
                    audioBytes += payload.size();
                    if (audioOk_ && !payload.empty())
                        audio_.submit(payload.data(), payload.size());
                    break;
                case protocol::Control:
                    handleControl(std::string(payload.begin(), payload.end()));
                    break;
                default:
                    break;
                }

                const auto now = std::chrono::steady_clock::now();
                const auto ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - statsT0).count();
                if (ms >= 1000) {
                    fps_ = frames * 1000.0 / ms;
                    videoKbps_ = videoBytes * 8.0 / ms;
                    audioKbps_ = audioBytes * 8.0 / ms;
                    frames = 0; videoBytes = 0; audioBytes = 0;
                    statsT0 = now;
                }
            }
        } catch (const std::exception&) {
            // fall through to reconnect
        }

        {
            std::lock_guard<std::mutex> lock(clientMutex_);
            client_ = nullptr;
        }
        connected_ = false;
        fps_ = 0; videoKbps_ = 0; audioKbps_ = 0;

        if (wantConnect_)
            std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}
