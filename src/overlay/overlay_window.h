// Transparent, click-through, always-on-top window covering the whole virtual
// screen. Content comes from DirectComposition (no redirection bitmap).
#pragma once

#include <windows.h>

class OverlayWindow {
public:
    OverlayWindow() = default;
    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;
    ~OverlayWindow() { destroy(); }

    bool create(HINSTANCE instance, const RECT& virtualRect);
    void destroy();

    HWND hwnd() const { return hwnd_; }
    const RECT& rect() const { return rect_; }

    // When false, the overlay receives mouse input (sculpt mode).
    void setClickThrough(bool on);
    bool clickThrough() const { return clickThrough_; }

    // Hidden while paused (e.g. a full-screen game is running).
    void setVisible(bool visible);
    bool visible() const { return visible_; }

    // Topmost windows can be pushed down by other topmost ones (e.g. the taskbar).
    void reassertTopmost();

    // A right click on the overlay (it only gets one while not click-through,
    // i.e. over a snowball) is posted to `target` as `msg` with the client
    // point in lParam (= simulation coordinates).
    void setRightClickTarget(HWND target, UINT msg) {
        clickTarget_ = target;
        clickMsg_ = msg;
    }

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

    HWND hwnd_ = nullptr;
    RECT rect_{};
    bool clickThrough_ = true;
    bool visible_ = false;
    HWND clickTarget_ = nullptr;
    UINT clickMsg_ = 0;
};
