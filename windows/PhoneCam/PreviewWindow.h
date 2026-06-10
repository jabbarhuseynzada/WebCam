#pragma once
// Child control that paints decoded video frames. NV12 in, GDI StretchDIBits out.
#include <windows.h>
#include <cstdint>
#include <mutex>
#include <vector>

class PreviewWindow {
public:
    void create(HWND parent);
    void setBounds(int x, int y, int width, int height);

    // Thread-safe; converts NV12 → BGRA into the back buffer and requests a repaint.
    // Y and UV planes may be non-contiguous (decoder coded-height padding).
    void submitFrame(const uint8_t* y, const uint8_t* uv, uint32_t width, uint32_t height,
                     int32_t stride);

    // Drops the current frame and shows black (e.g. after disconnect / camera off).
    void clear();

    HWND hwnd() const { return hwnd_; }

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void paint(HDC dc);

    HWND hwnd_ = nullptr;
    std::mutex mutex_;
    std::vector<uint8_t> bgra_;
    uint32_t frameWidth_ = 0;
    uint32_t frameHeight_ = 0;
};
