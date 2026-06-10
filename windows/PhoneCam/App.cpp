// PhoneCam desktop app — windowed UI, dark theme.
// Preview + connect/disconnect + camera/mic/torch toggles + quality + zoom + audio meter.

#include "PreviewWindow.h"
#include "Protocol.h"
#include "Session.h"
#include "VirtualCamera.h"

#include <mfapi.h>

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <memory>
#include <string>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' \
name='Microsoft.Windows.Common-Controls' version='6.0.0.0' \
processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr UINT_PTR kTimerId = 1;
constexpr int IDC_HOST = 101;
constexpr int IDC_CONNECT = 102;
constexpr int IDC_FLIP = 103;
constexpr int IDC_CAM = 104;
constexpr int IDC_MIC = 105;
constexpr int IDC_TORCH = 107;
constexpr int IDC_Q0 = 110; // .. IDC_Q0 + count-1

struct QualityPreset { const wchar_t* label; int height; int bitrate; };
constexpr QualityPreset kQualityPresets[] = {
    { L"480p",  480,  2'000'000 },
    { L"720p",  720,  4'000'000 },
    { L"1080p", 1080, 8'000'000 },
};
constexpr int kQualityCount = static_cast<int>(std::size(kQualityPresets));
constexpr int kDefaultQuality = 1; // 720p

// ---------- palette ----------

constexpr COLORREF kPanel = RGB(26, 28, 33);
constexpr COLORREF kField = RGB(42, 45, 53);
constexpr COLORREF kFieldHover = RGB(56, 60, 70);
constexpr COLORREF kAccent = RGB(56, 124, 255);
constexpr COLORREF kGreen = RGB(43, 145, 75);
constexpr COLORREF kRed = RGB(202, 66, 66);
constexpr COLORREF kAmber = RGB(235, 180, 50);
constexpr COLORREF kText = RGB(235, 237, 240);
constexpr COLORREF kTextDim = RGB(150, 155, 165);
constexpr COLORREF kTextDisabled = RGB(92, 96, 105);

COLORREF shift(COLORREF c, int delta) {
    auto ch = [&](int v) { return static_cast<BYTE>(std::clamp(v + delta, 0, 255)); };
    return RGB(ch(GetRValue(c)), ch(GetGValue(c)), ch(GetBValue(c)));
}

void fillRoundRect(HDC dc, const RECT& rc, COLORREF color, int radius) {
    HBRUSH brush = CreateSolidBrush(color);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

// ---------- hover tracking for owner-drawn buttons ----------

constexpr wchar_t kHoverProp[] = L"PhoneCamHover";

bool isHovered(HWND hwnd) { return GetPropW(hwnd, kHoverProp) != nullptr; }

LRESULT CALLBACK hoverSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                               UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!isHovered(hwnd)) {
            SetPropW(hwnd, kHoverProp, reinterpret_cast<HANDLE>(1));
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        break;
    case WM_MOUSELEAVE:
        RemovePropW(hwnd, kHoverProp);
        InvalidateRect(hwnd, nullptr, TRUE);
        break;
    case WM_NCDESTROY:
        RemovePropW(hwnd, kHoverProp);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

std::atomic<float> g_audioLevel{ 0.0f };

// ---------- config (remember last phone IP) ----------

std::wstring configPath() {
    PWSTR appData = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
        path = std::wstring(appData) + L"\\PhoneCam";
        CreateDirectoryW(path.c_str(), nullptr);
        path += L"\\config.txt";
    }
    CoTaskMemFree(appData);
    return path;
}

std::string loadLastHost() {
    std::ifstream file(configPath());
    std::string host;
    if (file) std::getline(file, host);
    return host;
}

void saveLastHost(const std::string& host) {
    std::ofstream file(configPath(), std::ios::trunc);
    if (file) file << host;
}

// ---------- audio level meter (tiny custom control) ----------

LRESULT CALLBACK meterProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(kField);
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        // sqrt for a perceptually friendlier scale
        const float level = std::min(1.0f, g_audioLevel.load(std::memory_order_relaxed));
        const int w = static_cast<int>(rc.right * std::sqrt(level));
        if (w > 0) {
            RECT bar{ 0, 0, w, rc.bottom };
            HBRUSH brush =
                CreateSolidBrush(level > 0.7f ? RGB(225, 85, 85) : RGB(80, 200, 120));
            FillRect(dc, &bar, brush);
            DeleteObject(brush);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------- main window ----------

class App {
public:
    void create() {
        const HINSTANCE inst = GetModuleHandleW(nullptr);
        panelBrush_ = CreateSolidBrush(kPanel);
        fieldBrush_ = CreateSolidBrush(kField);

        WNDCLASSW wc{};
        wc.lpfnWndProc = App::wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = L"PhoneCamMain";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr; // painted in WM_PAINT / WM_ERASEBKGND
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); // app icon from PhoneCam.rc
        RegisterClassW(&wc);

        WNDCLASSW mc{};
        mc.lpfnWndProc = meterProc;
        mc.hInstance = inst;
        mc.lpszClassName = L"PhoneCamMeter";
        RegisterClassW(&mc);

        WNDCLASSW zc{};
        zc.lpfnWndProc = App::zoomProc;
        zc.hInstance = inst;
        zc.lpszClassName = L"PhoneCamZoom";
        zc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&zc);

        hwnd_ = CreateWindowW(L"PhoneCamMain", L"PhoneCam",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, 1100, 760,
                              nullptr, nullptr, inst, this);

        const BOOL darkTitle = TRUE; // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE
        DwmSetWindowAttribute(hwnd_, 20, &darkTitle, sizeof(darkTitle));

        const UINT dpi = GetDpiForWindow(hwnd_);
        scale_ = dpi / 96.0f;

        auto makeFont = [&](int size, int weight, const wchar_t* face) {
            return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
        };
        font_ = makeFont(15, FW_NORMAL, L"Segoe UI");
        fontBold_ = makeFont(15, FW_SEMIBOLD, L"Segoe UI");
        fontSmall_ = makeFont(13, FW_NORMAL, L"Segoe UI");
        fontIcon_ = makeFont(17, FW_NORMAL, L"Segoe MDL2 Assets");

        preview_.create(hwnd_);

        vcam_ = std::make_unique<VirtualCamera>();
        const HRESULT vcamHr = vcam_->start();
        if (vcamHr == REGDB_E_CLASSNOTREG)
            vcamStatus_ = L"virtual cam: not registered (run install-vcam.cmd as admin)";
        else if (FAILED(vcamHr))
            vcamStatus_ = L"virtual cam: failed";
        else
            vcamStatus_ = L"virtual cam: ON";

        session_ = std::make_unique<Session>(
            [this](const uint8_t* y, const uint8_t* uv, uint32_t w, uint32_t h,
                   int32_t stride) {
                preview_.submitFrame(y, uv, w, h, stride);
                vcam_->writeFrame(y, uv, w, h, stride);
            });

        const std::string last = loadLastHost();
        hostEdit_ = createControl(L"EDIT", last.empty() ? L"192.168.1.76" : widen(last).c_str(),
                                  ES_AUTOHSCROLL, IDC_HOST);
        SendMessageW(hostEdit_, EM_SETCUEBANNER, FALSE,
                     reinterpret_cast<LPARAM>(L"Phone IP"));
        connectButton_ = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_CONNECT);
        flipButton_ = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_FLIP);
        camButton_ = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_CAM);
        micButton_ = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_MIC);
        torchButton_ = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_TORCH);
        for (int i = 0; i < kQualityCount; ++i)
            qualityButtons_[i] = createControl(L"BUTTON", L"", BS_OWNERDRAW, IDC_Q0 + i);

        for (HWND b : { connectButton_, flipButton_, camButton_, micButton_, torchButton_,
                        qualityButtons_[0], qualityButtons_[1], qualityButtons_[2] })
            SetWindowSubclass(b, hoverSubclass, 1, 0);

        zoomSlider_ = CreateWindowW(L"PhoneCamZoom", L"", WS_CHILD | WS_VISIBLE,
                                    0, 0, 10, 10, hwnd_, nullptr, inst, this);
        meter_ = CreateWindowW(L"PhoneCamMeter", L"", WS_CHILD | WS_VISIBLE,
                               0, 0, 10, 10, hwnd_, nullptr, inst, nullptr);
        status_ = createControl(L"STATIC", L"Not connected", SS_LEFT, 0);
        SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(fontSmall_), TRUE);

        tooltip_ = CreateWindowExW(0, TOOLTIPS_CLASSW, nullptr,
                                   WS_POPUP | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
                                   CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, inst, nullptr);
        addTooltip(flipButton_, L"Switch camera");
        addTooltip(camButton_, L"Camera on/off");
        addTooltip(micButton_, L"Microphone on/off");
        addTooltip(torchButton_, L"Torch (flashlight)");
        addTooltip(zoomSlider_, L"Zoom");
        addTooltip(meter_, L"Mic level");

        updateControlStates();
        layout();
        ShowWindow(hwnd_, SW_SHOW);
        SetTimer(hwnd_, kTimerId, 100, nullptr);
    }

    int run() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
                GetFocus() == hostEdit_ && !session_->wantsConnection()) {
                onConnectClicked();
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return static_cast<int>(msg.wParam);
    }

private:
    int px(int logical) const { return static_cast<int>(logical * scale_); }

    static std::wstring widen(const std::string& s) {
        std::wstring w(s.begin(), s.end()); // host strings are ASCII
        return w;
    }

    HWND createControl(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        HWND control = CreateWindowW(cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                                     hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        return control;
    }

    void addTooltip(HWND control, const wchar_t* text) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(control);
        ti.lpszText = const_cast<wchar_t*>(text);
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    void layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int barH = px(84);
        const int pad = px(12);
        const int rowY = rc.bottom - barH + px(10);
        const int rowH = px(36);

        preview_.setBounds(0, 0, rc.right, rc.bottom - barH);

        int x = pad;
        auto place = [&](HWND control, int width, int height = -1) {
            const int h = height < 0 ? rowH : height;
            MoveWindow(control, x, rowY + (rowH - h) / 2, width, h, TRUE);
            x += width;
        };

        // Host field: rounded backdrop painted by the parent, borderless edit inside.
        hostFieldRect_ = { x, rowY + px(3), x + px(130), rowY + rowH - px(3) };
        MoveWindow(hostEdit_, x + px(10), rowY + (rowH - px(18)) / 2, px(110), px(18), TRUE);
        x += px(130) + px(8);

        place(connectButton_, px(104));
        x += px(20);
        place(flipButton_, px(42));  x += px(6);
        place(camButton_, px(42));   x += px(6);
        place(micButton_, px(42));   x += px(6);
        place(torchButton_, px(42)); x += px(20);
        for (int i = 0; i < kQualityCount; ++i) {
            place(qualityButtons_[i], px(52), px(30));
            x += px(4);
        }
        x += px(16);
        place(zoomSlider_, px(180));
        x += px(16);
        place(meter_, px(90), px(8));
        x += pad;

        MoveWindow(status_, pad, rc.bottom - px(26),
                   std::max<int>(rc.right - pad * 2, px(50)), px(18), TRUE);
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void onConnectClicked() {
        if (session_->wantsConnection()) {
            session_->disconnect();
            preview_.clear();
            updateControlStates();
            return;
        }
        wchar_t buf[256]{};
        GetWindowTextW(hostEdit_, buf, 255);
        std::wstring whost(buf);
        std::string host(whost.begin(), whost.end());
        if (host.empty()) return;
        saveLastHost(host);
        session_->connect(host, protocol::kDefaultPort);
        updateControlStates();
    }

    void updateControlStates() {
        const bool wants = session_ && session_->wantsConnection();
        const bool connected = session_ && session_->isConnected();
        EnableWindow(hostEdit_, !wants);
        EnableWindow(flipButton_, connected);
        EnableWindow(camButton_, connected);
        EnableWindow(micButton_, connected);
        EnableWindow(torchButton_, connected);
        EnableWindow(zoomSlider_, connected);
        for (HWND b : qualityButtons_) EnableWindow(b, connected);
        for (HWND b : { connectButton_, flipButton_, camButton_, micButton_, torchButton_,
                        zoomSlider_, qualityButtons_[0], qualityButtons_[1], qualityButtons_[2] })
            InvalidateRect(b, nullptr, TRUE);
    }

    // ---------- owner-drawn buttons ----------

    void drawButton(const DRAWITEMSTRUCT* dis) {
        HDC dc = dis->hDC;
        RECT rc = dis->rcItem;
        const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        const bool hover = !disabled && isHovered(dis->hwndItem);
        const bool connected = session_ && session_->isConnected();
        const int id = static_cast<int>(dis->CtlID);

        FillRect(dc, &rc, panelBrush_);
        SetBkMode(dc, TRANSPARENT);

        if (id == IDC_CONNECT) {
            const bool wants = session_ && session_->wantsConnection();
            COLORREF bg = wants ? kRed : kGreen;
            if (pressed) bg = shift(bg, -20);
            else if (hover) bg = shift(bg, 18);
            fillRoundRect(dc, rc, bg, px(8));
            SelectObject(dc, fontBold_);
            SetTextColor(dc, RGB(255, 255, 255));
            DrawTextW(dc, wants ? L"Disconnect" : L"Connect", -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }

        if (id >= IDC_Q0 && id < IDC_Q0 + kQualityCount) {
            const int idx = id - IDC_Q0;
            const bool sel = idx == qualitySel_;
            COLORREF bg = kField;
            if (sel && !disabled) bg = pressed ? shift(kAccent, -20) : kAccent;
            else if (pressed) bg = shift(kFieldHover, -10);
            else if (hover) bg = kFieldHover;
            fillRoundRect(dc, rc, bg, px(6));
            SelectObject(dc, fontSmall_);
            SetTextColor(dc, disabled ? kTextDisabled
                                      : (sel ? RGB(255, 255, 255) : kTextDim));
            DrawTextW(dc, kQualityPresets[idx].label, -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }

        // Icon buttons (Segoe MDL2 Assets glyphs).
        const wchar_t* glyph = L"";
        bool on = false, slashWhenOff = false;
        COLORREF onBg = kAccent, onGlyph = RGB(255, 255, 255);
        switch (id) {
        case IDC_FLIP:
            glyph = L"\uE72C"; // refresh / switch
            break;
        case IDC_CAM:
            glyph = L"\uE714"; // video
            on = connected && session_->phoneVideoOn();
            slashWhenOff = true;
            break;
        case IDC_MIC:
            glyph = L"\uE720"; // microphone
            on = connected && session_->phoneAudioOn();
            slashWhenOff = true;
            break;
        case IDC_TORCH:
            glyph = L"\uE754"; // flashlight
            on = connected && session_->torchOn();
            onBg = kAmber;
            onGlyph = RGB(40, 32, 8);
            break;
        }

        COLORREF bg = kField;
        if (on && !disabled) bg = pressed ? shift(onBg, -20) : (hover ? shift(onBg, 14) : onBg);
        else if (pressed && !disabled) bg = shift(kFieldHover, -10);
        else if (hover) bg = kFieldHover;
        fillRoundRect(dc, rc, bg, px(8));

        SelectObject(dc, fontIcon_);
        SetTextColor(dc, disabled ? kTextDisabled : (on ? onGlyph : kText));
        DrawTextW(dc, glyph, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        if (!disabled && !on && slashWhenOff) {
            // Muted: red diagonal across the glyph, like the phone's own icons.
            const int cx = (rc.left + rc.right) / 2, cy = (rc.top + rc.bottom) / 2;
            HPEN pen = CreatePen(PS_SOLID, px(2), kRed);
            HGDIOBJ old = SelectObject(dc, pen);
            MoveToEx(dc, cx - px(9), cy - px(9), nullptr);
            LineTo(dc, cx + px(9), cy + px(9));
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }

    // ---------- zoom slider (custom control) ----------

    struct ZoomGeometry { int trackLeft, trackRight, centerY; };

    ZoomGeometry zoomGeometry(HWND hwnd) const {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        return { px(26), rc.right - px(44), rc.bottom / 2 };
    }

    void zoomFromMouse(HWND hwnd, int mouseX) {
        if (!IsWindowEnabled(hwnd)) return;
        const ZoomGeometry g = zoomGeometry(hwnd);
        const int span = std::max(1, g.trackRight - g.trackLeft);
        const double frac =
            std::clamp((mouseX - g.trackLeft) / static_cast<double>(span), 0.0, 1.0);
        const int pos = 10 + static_cast<int>(std::lround(frac * (zoomRangeMax_ - 10)));
        if (pos == zoomPos_) return;
        zoomPos_ = pos;
        session_->setZoom(pos / 10.0);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void paintZoom(HWND hwnd, HDC target) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HDC dc = CreateCompatibleDC(target);
        HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
        HGDIOBJ oldBmp = SelectObject(dc, bmp);

        FillRect(dc, &rc, panelBrush_);
        SetBkMode(dc, TRANSPARENT);
        const bool enabled = IsWindowEnabled(hwnd) != FALSE;
        const ZoomGeometry g = zoomGeometry(hwnd);

        // Magnifier glyph on the left.
        SelectObject(dc, fontIcon_);
        SetTextColor(dc, enabled ? kTextDim : kTextDisabled);
        RECT glyphRc{ 0, 0, px(24), rc.bottom };
        DrawTextW(dc, L"\uE71E", -1, &glyphRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Track + filled portion + thumb.
        const double frac = zoomRangeMax_ > 10
            ? std::clamp((zoomPos_ - 10) / static_cast<double>(zoomRangeMax_ - 10), 0.0, 1.0)
            : 0.0;
        const int thumbX =
            g.trackLeft + static_cast<int>(frac * (g.trackRight - g.trackLeft));
        RECT track{ g.trackLeft, g.centerY - px(2), g.trackRight, g.centerY + px(2) };
        fillRoundRect(dc, track, kField, px(4));
        if (thumbX > g.trackLeft) {
            RECT filled{ g.trackLeft, g.centerY - px(2), thumbX, g.centerY + px(2) };
            fillRoundRect(dc, filled, enabled ? kAccent : kTextDisabled, px(4));
        }
        const int r = px(7);
        HBRUSH thumb = CreateSolidBrush(enabled ? RGB(245, 246, 248) : kTextDisabled);
        HPEN noPen = CreatePen(PS_SOLID, 1, kPanel);
        HGDIOBJ oldBrush = SelectObject(dc, thumb);
        HGDIOBJ oldPen = SelectObject(dc, noPen);
        Ellipse(dc, thumbX - r, g.centerY - r, thumbX + r, g.centerY + r);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(thumb);
        DeleteObject(noPen);

        // Current value on the right.
        wchar_t text[16];
        swprintf_s(text, L"%.1f\u00D7", zoomPos_ / 10.0);
        SelectObject(dc, fontSmall_);
        SetTextColor(dc, enabled ? kTextDim : kTextDisabled);
        RECT textRc{ g.trackRight + px(6), 0, rc.right, rc.bottom };
        DrawTextW(dc, text, -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(dc);
    }

    static LRESULT CALLBACK zoomProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_CREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }
        auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            self->paintZoom(hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            self->zoomFromMouse(hwnd, GET_X_LPARAM(lp));
            return 0;
        case WM_MOUSEMOVE:
            if (GetCapture() == hwnd) self->zoomFromMouse(hwnd, GET_X_LPARAM(lp));
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    // ---------- periodic UI sync ----------

    void onTimer() {
        g_audioLevel.store(session_->isConnected() && session_->phoneAudioOn()
                               ? session_->audioLevel() : 0.0f,
                           std::memory_order_relaxed);
        InvalidateRect(meter_, nullptr, FALSE);

        const bool connected = session_->isConnected();
        if (connected != lastConnected_) {
            lastConnected_ = connected;
            if (!connected) preview_.clear();
            updateControlStates();
        }
        const bool videoOn = session_->phoneVideoOn();
        if (connected && !videoOn && lastVideoOn_) preview_.clear();
        if (videoOn != lastVideoOn_) {
            lastVideoOn_ = videoOn;
            InvalidateRect(camButton_, nullptr, TRUE);
        }
        const bool audioOn = session_->phoneAudioOn();
        if (audioOn != lastAudioOn_) {
            lastAudioOn_ = audioOn;
            InvalidateRect(micButton_, nullptr, TRUE);
        }
        const bool torchOn = session_->torchOn();
        if (torchOn != lastTorchOn_) {
            lastTorchOn_ = torchOn;
            InvalidateRect(torchButton_, nullptr, TRUE);
        }

        // Mirror the phone's zoom range/position into the slider (0.1x steps), but never
        // while the user is dragging it.
        if (connected && GetCapture() != zoomSlider_) {
            const int maxPos = std::max(11, static_cast<int>(session_->zoomMax() * 10));
            const int want =
                std::clamp(static_cast<int>(session_->zoom() * 10), 10, maxPos);
            if (maxPos != zoomRangeMax_ || std::abs(zoomPos_ - want) > 1) {
                zoomRangeMax_ = maxPos;
                zoomPos_ = want;
                InvalidateRect(zoomSlider_, nullptr, FALSE);
            }
        }

        wchar_t text[320];
        if (connected) {
            swprintf_s(text, L"%hs — %.1f fps, %.0f kbit/s video, %.0f kbit/s audio%s | %s",
                       session_->deviceName().c_str(), session_->fps(), session_->videoKbps(),
                       session_->audioKbps(),
                       session_->audioDeviceFound() ? L"" : L"  (VB-Cable missing: no mic)",
                       vcamStatus_.c_str());
        } else if (session_->wantsConnection()) {
            swprintf_s(text, L"Connecting… | %s", vcamStatus_.c_str());
        } else {
            swprintf_s(text, L"Not connected | %s", vcamStatus_.c_str());
        }
        wchar_t current[256]{};
        GetWindowTextW(status_, current, 255);
        if (wcscmp(current, text) != 0) SetWindowTextW(status_, text);
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize = { px(990), px(540) };
            return 0;
        }
        case WM_ERASEBKGND: {
            HDC dc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            FillRect(dc, &rc, panelBrush_);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd_, &ps);
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            RECT panel{ 0, rc.bottom - px(84), rc.right, rc.bottom };
            FillRect(dc, &panel, panelBrush_);
            fillRoundRect(dc, hostFieldRect_, kField, px(8));
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            drawButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
            return TRUE;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wp);
            if (reinterpret_cast<HWND>(lp) == hostEdit_) {
                SetTextColor(dc, IsWindowEnabled(hostEdit_) ? kText : kTextDim);
                SetBkColor(dc, kField);
                return reinterpret_cast<LRESULT>(fieldBrush_);
            }
            SetTextColor(dc, kTextDim);
            SetBkColor(dc, kPanel);
            return reinterpret_cast<LRESULT>(panelBrush_);
        }
        case WM_TIMER:
            if (wp == kTimerId) onTimer();
            return 0;
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            switch (id) {
            case IDC_CONNECT: onConnectClicked(); return 0;
            case IDC_FLIP: session_->switchCamera(); return 0;
            case IDC_CAM: session_->setVideo(!session_->phoneVideoOn()); return 0;
            case IDC_MIC: session_->setAudio(!session_->phoneAudioOn()); return 0;
            case IDC_TORCH: session_->setTorch(!session_->torchOn()); return 0;
            }
            if (id >= IDC_Q0 && id < IDC_Q0 + kQualityCount) {
                const int idx = id - IDC_Q0;
                if (idx != qualitySel_) {
                    qualitySel_ = idx;
                    session_->setQuality(kQualityPresets[idx].height,
                                         kQualityPresets[idx].bitrate);
                    for (HWND b : qualityButtons_) InvalidateRect(b, nullptr, TRUE);
                }
                return 0;
            }
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerId);
            session_->disconnect();
            if (vcam_) vcam_->stop();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_CREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }
        auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    HWND hwnd_ = nullptr;
    HWND hostEdit_ = nullptr;
    HWND connectButton_ = nullptr;
    HWND flipButton_ = nullptr;
    HWND camButton_ = nullptr;
    HWND micButton_ = nullptr;
    HWND torchButton_ = nullptr;
    HWND qualityButtons_[kQualityCount] = {};
    HWND zoomSlider_ = nullptr;
    HWND meter_ = nullptr;
    HWND status_ = nullptr;
    HWND tooltip_ = nullptr;
    HFONT font_ = nullptr;
    HFONT fontBold_ = nullptr;
    HFONT fontSmall_ = nullptr;
    HFONT fontIcon_ = nullptr;
    HBRUSH panelBrush_ = nullptr;
    HBRUSH fieldBrush_ = nullptr;
    RECT hostFieldRect_{};
    float scale_ = 1.0f;
    bool lastConnected_ = false;
    bool lastVideoOn_ = true;
    bool lastAudioOn_ = true;
    bool lastTorchOn_ = false;
    int qualitySel_ = kDefaultQuality;
    int zoomPos_ = 10;       // zoom * 10 (0.1x steps)
    int zoomRangeMax_ = 10;  // updated from phone state
    std::wstring vcamStatus_;

    PreviewWindow preview_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<VirtualCamera> vcam_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return 1;
    MFStartup(MF_VERSION);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    int code;
    {
        App app;
        app.create();
        code = app.run();
    }
    MFShutdown();
    CoUninitialize();
    return code;
}
