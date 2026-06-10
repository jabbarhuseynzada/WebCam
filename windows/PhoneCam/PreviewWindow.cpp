#include "PreviewWindow.h"

#include <algorithm>

namespace {
constexpr wchar_t kClassName[] = L"PhoneCamPreview";

inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }
} // namespace

void PreviewWindow::create(HWND parent) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&wc);

    hwnd_ = CreateWindowW(kClassName, L"", WS_CHILD | WS_VISIBLE,
                          0, 0, 100, 100, parent, nullptr, wc.hInstance, this);
}

void PreviewWindow::setBounds(int x, int y, int width, int height) {
    if (hwnd_) MoveWindow(hwnd_, x, y, width, height, TRUE);
}

void PreviewWindow::clear() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bgra_.clear();
        frameWidth_ = 0;
        frameHeight_ = 0;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::submitFrame(const uint8_t* yPlane, const uint8_t* uvPlane, uint32_t width,
                                uint32_t height, int32_t stride) {
    if (!hwnd_) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bgra_.resize(static_cast<size_t>(width) * height * 4);
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* yRow = yPlane + static_cast<size_t>(y) * stride;
            const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * stride;
            uint8_t* dst = bgra_.data() + static_cast<size_t>(y) * width * 4;
            for (uint32_t x = 0; x < width; ++x) {
                int yv = yRow[x] - 16;
                int u = uvRow[(x / 2) * 2] - 128;
                int v = uvRow[(x / 2) * 2 + 1] - 128;
                int c = 298 * yv;
                dst[x * 4 + 0] = clamp8((c + 516 * u + 128) >> 8);            // B
                dst[x * 4 + 1] = clamp8((c - 100 * u - 208 * v + 128) >> 8);  // G
                dst[x * 4 + 2] = clamp8((c + 409 * v + 128) >> 8);            // R
                dst[x * 4 + 3] = 255;
            }
        }
        frameWidth_ = width;
        frameHeight_ = height;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

LRESULT CALLBACK PreviewWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    auto* self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        if (self) self->paint(dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1; // painted fully in WM_PAINT; avoids flicker
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void PreviewWindow::paint(HDC dc) {
    std::lock_guard<std::mutex> lock(mutex_);
    RECT rect{};
    GetClientRect(hwnd_, &rect);
    const int cw = rect.right, ch = rect.bottom;
    if (bgra_.empty() || frameWidth_ == 0) {
        FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return;
    }

    // Letterbox to preserve aspect ratio.
    int dw = cw, dh = ch;
    if (static_cast<int64_t>(cw) * frameHeight_ > static_cast<int64_t>(ch) * frameWidth_)
        dw = static_cast<int>(static_cast<int64_t>(ch) * frameWidth_ / frameHeight_);
    else
        dh = static_cast<int>(static_cast<int64_t>(cw) * frameHeight_ / frameWidth_);
    const int dx = (cw - dw) / 2, dy = (ch - dh) / 2;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = static_cast<LONG>(frameWidth_);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(frameHeight_); // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, dx, dy, dw, dh, 0, 0, frameWidth_, frameHeight_,
                  bgra_.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);

    // Black bars around the letterboxed image.
    RECT bar;
    if (dx > 0) {
        bar = { 0, 0, dx, ch }; FillRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        bar = { dx + dw, 0, cw, ch }; FillRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
    if (dy > 0) {
        bar = { 0, 0, cw, dy }; FillRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        bar = { 0, dy + dh, cw, ch }; FillRect(dc, &bar, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
}
