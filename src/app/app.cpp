#include "app/app.h"

#include <shellapi.h>
#include <windowsx.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "app/autostart.h"
#include "app/icon.h"
#include "app/power.h"
#include "app/settings.h"
#include "input/input.h"
#include "overlay/displays.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace {

constexpr wchar_t kControlClass[] = L"WinTers.Control";
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_SNOWMAN = WM_APP + 2;  // right click on the overlay, lParam = point
constexpr int kHotkeyPause = 1;

enum TimerId : UINT_PTR {
    kTimerTopmost = 1,    // periodically re-assert overlay z-order
    kTimerDisplay = 2,    // debounce display changes / resume
    kTimerRecover = 3,    // retry renderer creation after device loss
    kTimerModalTick = 4,  // keep animating while a menu/message box runs its modal loop
    kTimerAutoPause = 5,  // poll battery saver / full-screen app state
};

enum MenuId : UINT {
    kMenuPause = 100,
    kMenuLight = 110,
    kMenuSteady,
    kMenuBlizzard,
    kMenuWindCalm = 120,
    kMenuWindLeft,
    kMenuWindRight,
    kMenuWindWeak = 130,
    kMenuWindMedium,
    kMenuWindStrong,
    kMenuShovel = 140,
    kMenuWiper = 145,
    kMenuUnlimited = 146,
    kMenuEzMode = 147,
    kMenuPauseFullscreen = 150,
    kMenuGarlandOff = 170,
    kMenuGarlandMulti,
    kMenuGarlandWarm,
    kMenuGarlandBlue,
    kMenuBlinkSteady = 175,
    kMenuBlinkTwinkle,
    kMenuBlinkChase,
    kMenuAutostart = 151,
    // General snowman style: kMenuSnowman + part * 10 + variant (variant == count: random).
    kMenuSnowman = 200,
    kMenuSnowmanHint = 249,
    // One snowman: kMenuOwn + part * 10 + variant + 1 (0: as all the others).
    kMenuOwn = 300,
    kMenuOwnRandom = 350,
    kMenuOwnReset = 351,
    kMenuHelp = 160,
    kMenuAuthor = 161,
    kMenuExit = 199,
};

std::wstring Widen(const char* utf8) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<std::size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), n);
    return w;
}

// A menu item with a radio bullet when `on`.
void AppendRadio(HMENU menu, UINT id, const std::wstring& text, bool on) {
    AppendMenuW(menu, MF_STRING, id, text.c_str());
    if (on) CheckMenuRadioItem(menu, id, id, id, MF_BYCOMMAND);
}

sim::SnowmanPart PartOf(int i) { return static_cast<sim::SnowmanPart>(i); }

sim::RectF ToLocal(const RECT& r, const RECT& origin) {
    return {static_cast<float>(r.left - origin.left), static_cast<float>(r.top - origin.top),
            static_cast<float>(r.right - origin.left), static_cast<float>(r.bottom - origin.top)};
}

}  // namespace

App::~App() {
    tracker_.stop();
    renderer_.shutdown();
    overlay_.destroy();
    tray_.destroy();
    if (trayIcon_) DestroyIcon(trayIcon_);
    if (tickTimer_) CloseHandle(tickTimer_);
    if (control_) DestroyWindow(control_);
}

// ============================================================================
// Setup
// ============================================================================

bool App::createControlWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &App::ControlProc;
    wc.hInstance = instance_;
    wc.lpszClassName = kControlClass;
    if (!RegisterClassExW(&wc)) return false;
    // A real (hidden) top-level window rather than HWND_MESSAGE: it must be able
    // to become foreground for TrackPopupMenu and receive broadcast messages.
    control_ = CreateWindowExW(WS_EX_TOOLWINDOW, kControlClass, L"WinTers", WS_POPUP, 0, 0, 0, 0,
                               nullptr, nullptr, instance_, this);
    return control_ != nullptr;
}

HRESULT App::rebuildDisplays() {
    renderer_.shutdown();
    overlay_.destroy();

    const DisplayLayout layout = QueryDisplayLayout();
    virtualRect_ = layout.virtualRect;
    if (!overlay_.create(instance_, virtualRect_)) {
        const DWORD err = GetLastError();
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }
    if (paused()) overlay_.setVisible(false);
    overlay_.setRightClickTarget(control_, WM_APP_SNOWMAN);

    // Simulation space = overlay client space (virtual screen shifted to 0,0).
    std::vector<sim::Monitor> monitors;
    for (const auto& d : layout.displays) {
        sim::Monitor m;
        m.bounds = ToLocal(d.bounds, virtualRect_);
        m.work = ToLocal(d.work, virtualRect_);
        m.scale = static_cast<float>(d.dpi) / 96.0f;
        monitors.push_back(m);
    }
    world_.setMonitors(std::move(monitors));
    updateWindows(true);
    placeWiper();
    if (!prewarmed_) {
        world_.prewarm();
        prewarmed_ = true;
    }

    const HRESULT hr =
        renderer_.init(overlay_.hwnd(), static_cast<UINT>(virtualRect_.right - virtualRect_.left),
                       static_cast<UINT>(virtualRect_.bottom - virtualRect_.top));
    framePending_ = true;
    return hr;
}

void App::onDeviceLost() {
    renderer_.shutdown();
    SetTimer(control_, kTimerRecover, 500, nullptr);
}

void App::applySettings() {
    settings_ = sim::sanitize(settings_);
    world_.setConfig(sim::toSnowConfig(settings_));
    world_.setGarlandConfig(sim::toGarlandConfig(settings_));
    world_.setSnowmanStyle(settings_.snowman);
}

// ============================================================================
// Frame loop
// ============================================================================

void App::updateWindows(bool force) {
    if (!tracker_.poll(tracked_, force)) return;
    windows_.clear();
    windows_.reserve(tracked_.size());
    for (const TrackedWindow& t : tracked_) {
        sim::WindowInfo w;
        w.id = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(t.hwnd));
        w.rect = ToLocal(t.rect, virtualRect_);
        w.taskbar = t.taskbar;
        windows_.push_back(w);
    }
    world_.setWindows(windows_);
}

void App::updatePointer(double elapsed) {
    const PointerSample s = SamplePointer();
    const sim::Vec2 local{static_cast<float>(s.pos.x - virtualRect_.left), static_cast<float>(s.pos.y - virtualRect_.top)};
    // The overlay takes mouse input only where there is something to grab
    // (a snowball, the wiper's pivot), while dragging it, or in sculpt mode
    // (Ctrl+Alt). Everywhere else clicks go to the windows underneath. A press
    // that started elsewhere (e.g. dragging a window over a ball) isn't stolen.
    const bool overGrabbable = s.valid && !s.primaryButton && world_.hitTest(local) != sim::HitKind::None;
    overlay_.setClickThrough(!(s.sculptKeys || world_.holdingSomething() || overGrabbable));

    sim::PointerInput p;
    p.valid = s.valid;
    if (s.valid) {
        if (haveCursor_ && elapsed > 0.001) {
            const sim::Vec2 raw{static_cast<float>((s.pos.x - lastCursor_.x) / elapsed),
                                static_cast<float>((s.pos.y - lastCursor_.y) / elapsed)};
            cursorVel_ = cursorVel_ * 0.4f + raw * 0.6f;
        }
        lastCursor_ = s.pos;
        haveCursor_ = true;
        p.pos = local;
        p.vel = cursorVel_;
        p.sculpt = s.sculptKeys;
        p.pressed = s.primaryButton;
    } else {
        haveCursor_ = false;
    }
    world_.setPointer(p);
}

void App::tick() {
    if (paused()) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double elapsed =
        static_cast<double>(now.QuadPart - lastTick_.QuadPart) / static_cast<double>(qpcFreq_.QuadPart);
    lastTick_ = now;
    // Clamp so a long stall (sleep, debugger, modal loop) doesn't fast-forward.
    accumulator_ += std::min(elapsed, 0.25);

    updateWindows(false);
    updatePointer(elapsed);

    while (accumulator_ >= sim::kFixedDt) {
        world_.step(sim::kFixedDt);
        accumulator_ -= sim::kFixedDt;
        framePending_ = true;
    }

    // Render at most once per simulation step, and only if the swap chain can
    // take a frame right now (otherwise try again on the next tick).
    if (framePending_ && renderer_.ready() &&
        WaitForSingleObject(renderer_.frameWaitable(), 0) == WAIT_OBJECT_0) {
        framePending_ = false;
        if (renderer_.render(world_) != Renderer::Result::Ok) onDeviceLost();
    }
    if (world_.takeWiperMoved()) {
        const sim::Vec2 pv = world_.wiper().pivot();
        settings_.wiperPlaced = true;
        settings_.wiperX = static_cast<int>(pv.x) + virtualRect_.left;
        settings_.wiperY = static_cast<int>(pv.y) + virtualRect_.top;
        SaveSettings(settings_);
    }
    scheduleNextTick();
}

void App::placeWiper() {
    POINT at{settings_.wiperX, settings_.wiperY};
    // A saved position that is no longer on any monitor falls back to the default.
    if (!settings_.wiperPlaced || !MonitorFromPoint(at, MONITOR_DEFAULTTONULL)) {
        HMONITOR primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(primary, &mi);
        const float scale = static_cast<float>(GetDpiForWindow(control_)) / 96.0f;
        // Bottom centre of the primary work area, cap fully visible above the taskbar.
        at = {(mi.rcWork.left + mi.rcWork.right) / 2, mi.rcWork.bottom - static_cast<LONG>(16.0f * scale)};
    }
    world_.placeWiper({static_cast<float>(at.x - virtualRect_.left), static_cast<float>(at.y - virtualRect_.top)});
    world_.setWiperEnabled(settings_.wiper);
}

void App::scheduleNextTick() {
    if (paused()) return;
    const double untilNext = std::max(sim::kFixedDt - accumulator_, 0.0005);
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(untilNext * 1e7);  // relative, 100 ns units
    SetWaitableTimer(tickTimer_, &due, 0, nullptr, nullptr, FALSE);
}

// ============================================================================
// Pause handling
// ============================================================================

void App::setPaused(unsigned reason, bool on) {
    const bool wasPaused = paused();
    pauseReasons_ = on ? (pauseReasons_ | reason) : (pauseReasons_ & ~reason);
    if (paused() == wasPaused) {
        updateTooltip();
        return;
    }
    if (paused()) {
        CancelWaitableTimer(tickTimer_);
        overlay_.setClickThrough(true);
        overlay_.setVisible(false);
    } else {
        overlay_.setVisible(true);
        updateWindows(true);
        QueryPerformanceCounter(&lastTick_);
        accumulator_ = 0.0;
        haveCursor_ = false;
        framePending_ = true;
        scheduleNextTick();
    }
    updateTooltip();
}

void App::checkAutoPause() {
    setPaused(kPauseBattery, IsBatterySaverActive());
    setPaused(kPauseFullscreen, settings_.pauseFullscreen && IsFullscreenAppForeground());
}

void App::updateTooltip() {
    std::wstring tip = L"WinTers — ";
    if (!paused()) {
        tip += L"идёт снег";
    } else if (pauseReasons_ & kPauseUser) {
        tip += L"пауза";
    } else if (pauseReasons_ & kPauseBattery) {
        tip += L"пауза: режим энергосбережения";
    } else if (pauseReasons_ & kPauseFullscreen) {
        tip += L"пауза: полноэкранное приложение";
    } else {
        tip += L"пауза";
    }
    tray_.setTooltip(tip.c_str());
}

// ============================================================================
// Tray menu
// ============================================================================

void App::showHelp() {
    SetTimer(control_, kTimerModalTick, 15, nullptr);
    MessageBoxW(nullptr,
                L"Снег падает и копится на верхних краях окон, на панели задач и внизу экрана.\n\n"
                L"• Смахнуть снег — проведите курсором по сугробу. Снежки курсор не задевает: их можно только взять мышкой.\n\n"
                L"• Снежный ком — зажмите Ctrl + левый Alt и ведите курсор вдоль сугроба: снег сгребается "
                L"в шарик, который катится перед курсором и растёт. Можно и нажать на сугроб с Ctrl + Alt "
                L"и катить снежок мышкой.\n\n"
                L"• Снеговик — наведите курсор на шарик (появится рука), возьмите и поставьте на другой или вплотную рядом: "
                L"шары слипаются, лепить можно сколько угодно шаров. Три шара от большого к маленькому — и снеговик получит шапку, нос и глаза. "
                L"За нижний шар можно унести весь снеговик.\n\n"
                L"• «Снеговики» в меню — во что одевать снеговиков: головной убор, нос, лицо, костюм (или случайно). "
                L"Правый клик по снеговику — одеть только его.\n\n"
                L"• Круглый снеговик — поставьте два маленьких шара рядом, а сверху большой, чтобы он касался обоих.\n\n"
                L"• Шар, брошенный или упавший с высоты, разбивается.\n\n"
                L"• «Снегопад → Без ограничений» — сугробы растут хоть до верха экрана. «EZ-режим» — снег лежит только на окнах.\n\n"
                L"• «Гирлянды» в меню развешивают огоньки по верхним краям окон.\n\n"
                L"• Дворник (в меню) смахивает снег. Его ось можно перетащить мышкой.\n\n"
                L"• Ctrl + Alt + S — пауза / продолжить.\n\n"
                L"• «Лопата» в меню убирает весь снег.\n\n"
                L"• «Пауза в полноэкранных приложениях» — снег прячется, пока перед вами полноэкранная игра или видео, и возвращается, когда вы из них выходите.\n\n"
                L"Автор: ypklementev.ru",
                L"WinTers — как пользоваться", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    KillTimer(control_, kTimerModalTick);
}

void App::showTrayMenu(POINT at) {
    HMENU menu = CreatePopupMenu();
    HMENU snow = CreatePopupMenu();
    HMENU wind = CreatePopupMenu();
    HMENU lights = CreatePopupMenu();
    HMENU snowmen = CreatePopupMenu();

    std::wstring title = L"WinTers";
    if (pauseReasons_ & kPauseBattery) title += L" — пауза (энергосбережение)";
    else if (pauseReasons_ & kPauseFullscreen) title += L" — пауза (полноэкранное приложение)";
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, title.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    std::wstring pauseText = (pauseReasons_ & kPauseUser) ? L"Продолжить" : L"Пауза";
    pauseText += hotkeyOk_ ? L"\tCtrl+Alt+S" : L"";
    AppendMenuW(menu, MF_STRING, kMenuPause, pauseText.c_str());

    AppendMenuW(snow, MF_STRING, kMenuLight, L"Лёгкий");
    AppendMenuW(snow, MF_STRING, kMenuSteady, L"Ровный");
    AppendMenuW(snow, MF_STRING, kMenuBlizzard, L"Метель");
    CheckMenuRadioItem(snow, kMenuLight, kMenuBlizzard, kMenuLight + static_cast<UINT>(settings_.intensity),
                       MF_BYCOMMAND);
    AppendMenuW(snow, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(snow, MF_STRING | (settings_.unlimited ? MF_CHECKED : 0u), kMenuUnlimited,
                L"Без ограничений (сугробы до верха экрана)");
    AppendMenuW(snow, MF_STRING | (settings_.ezMode ? MF_CHECKED : 0u), kMenuEzMode,
                L"EZ-режим (снег только на окнах)");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(snow), L"Снегопад");

    AppendMenuW(wind, MF_STRING, kMenuWindCalm, L"Штиль");
    AppendMenuW(wind, MF_STRING, kMenuWindLeft, L"Влево");
    AppendMenuW(wind, MF_STRING, kMenuWindRight, L"Вправо");
    AppendMenuW(wind, MF_SEPARATOR, 0, nullptr);
    const UINT strengthFlags = settings_.windDirection == sim::WindDirection::Calm ? MF_GRAYED : 0u;
    AppendMenuW(wind, MF_STRING | strengthFlags, kMenuWindWeak, L"Слабый");
    AppendMenuW(wind, MF_STRING | strengthFlags, kMenuWindMedium, L"Средний");
    AppendMenuW(wind, MF_STRING | strengthFlags, kMenuWindStrong, L"Сильный");
    CheckMenuRadioItem(wind, kMenuWindCalm, kMenuWindRight,
                       kMenuWindCalm + static_cast<UINT>(settings_.windDirection), MF_BYCOMMAND);
    CheckMenuRadioItem(wind, kMenuWindWeak, kMenuWindStrong,
                       kMenuWindWeak + static_cast<UINT>(settings_.windStrength - 1), MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(wind), L"Ветер");

    AppendMenuW(lights, MF_STRING, kMenuGarlandOff, L"Выключены");
    AppendMenuW(lights, MF_STRING, kMenuGarlandMulti, L"Разноцветные");
    AppendMenuW(lights, MF_STRING, kMenuGarlandWarm, L"Тёплые");
    AppendMenuW(lights, MF_STRING, kMenuGarlandBlue, L"Голубые");
    AppendMenuW(lights, MF_SEPARATOR, 0, nullptr);
    const UINT blinkFlags = settings_.garland == sim::GarlandColors::Off ? MF_GRAYED : 0u;
    AppendMenuW(lights, MF_STRING | blinkFlags, kMenuBlinkSteady, L"Ровный свет");
    AppendMenuW(lights, MF_STRING | blinkFlags, kMenuBlinkTwinkle, L"Мерцание");
    AppendMenuW(lights, MF_STRING | blinkFlags, kMenuBlinkChase, L"Бегущие огни");
    CheckMenuRadioItem(lights, kMenuGarlandOff, kMenuGarlandBlue,
                       kMenuGarlandOff + static_cast<UINT>(settings_.garland), MF_BYCOMMAND);
    CheckMenuRadioItem(lights, kMenuBlinkSteady, kMenuBlinkChase,
                       kMenuBlinkSteady + static_cast<UINT>(settings_.garlandBlink), MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(lights), L"Гирлянды");

    for (int p = 0; p < sim::kSnowmanParts; ++p) {
        HMENU sub = CreatePopupMenu();
        const int n = sim::variantCount(PartOf(p));
        const UINT base = kMenuSnowman + static_cast<UINT>(p) * 10;
        for (int v = 0; v <= n; ++v) {
            if (v == n) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
            AppendRadio(sub, base + static_cast<UINT>(v), Widen(sim::variantName(PartOf(p), v)),
                        settings_.snowman.part[static_cast<std::size_t>(p)] == v);
        }
        AppendMenuW(snowmen, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), Widen(sim::partName(PartOf(p))).c_str());
    }
    AppendMenuW(snowmen, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(snowmen, MF_STRING | MF_GRAYED, kMenuSnowmanHint, L"Правый клик по снеговику — одеть только его");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(snowmen), L"Снеговики");

    AppendMenuW(menu, MF_STRING | (settings_.wiper ? MF_CHECKED : 0u), kMenuWiper, L"Дворник");
    AppendMenuW(menu, MF_STRING, kMenuShovel, L"Лопата: убрать весь снег");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (settings_.pauseFullscreen ? MF_CHECKED : 0u), kMenuPauseFullscreen,
                L"Пауза в полноэкранных приложениях");
    UINT autostartFlags = MF_STRING;
    const wchar_t* autostartText = L"Запускать вместе с Windows";
    switch (GetAutostartState()) {
        case AutostartState::Enabled:
            autostartFlags |= MF_CHECKED;
            break;
        case AutostartState::Disabled:
            break;
        case AutostartState::DisabledByUser:
            autostartFlags |= MF_GRAYED;
            autostartText = L"Запуск с Windows выключен в Параметрах (Приложения → Автозагрузка)";
            break;
        case AutostartState::DisabledByPolicy:
            autostartFlags |= MF_GRAYED;
            autostartText = L"Запуск с Windows запрещён администратором";
            break;
        case AutostartState::EnabledByPolicy:
            autostartFlags |= MF_GRAYED | MF_CHECKED;
            autostartText = L"Запускать вместе с Windows (задано администратором)";
            break;
        case AutostartState::Unavailable:
            autostartFlags |= MF_GRAYED;
            autostartText = L"Запуск с Windows недоступен";
            break;
    }
    AppendMenuW(menu, autostartFlags, kMenuAutostart, autostartText);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuHelp, L"Как пользоваться…");
    AppendMenuW(menu, MF_STRING, kMenuAuthor, L"Автор: ypklementev.ru");
    AppendMenuW(menu, MF_STRING, kMenuExit, L"Выход");

    // Required so the menu closes when the user clicks elsewhere.
    SetForegroundWindow(control_);
    const UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y,
                                      control_, nullptr);
    PostMessageW(control_, WM_NULL, 0, 0);
    DestroyMenu(menu);  // also destroys the submenus

    bool settingsChanged = true;
    switch (cmd) {
        case kMenuPause:
            setPaused(kPauseUser, !(pauseReasons_ & kPauseUser));
            settingsChanged = false;
            break;
        case kMenuLight:
        case kMenuSteady:
        case kMenuBlizzard:
            settings_.intensity = static_cast<sim::Intensity>(cmd - kMenuLight);
            break;
        case kMenuWindCalm:
        case kMenuWindLeft:
        case kMenuWindRight:
            settings_.windDirection = static_cast<sim::WindDirection>(cmd - kMenuWindCalm);
            break;
        case kMenuWindWeak:
        case kMenuWindMedium:
        case kMenuWindStrong:
            settings_.windStrength = static_cast<int>(cmd - kMenuWindWeak) + 1;
            break;
        case kMenuShovel:
            world_.clear();
            framePending_ = true;
            settingsChanged = false;
            break;
        case kMenuUnlimited:
            settings_.unlimited = !settings_.unlimited;
            break;
        case kMenuEzMode:
            settings_.ezMode = !settings_.ezMode;
            break;
        case kMenuGarlandOff:
        case kMenuGarlandMulti:
        case kMenuGarlandWarm:
        case kMenuGarlandBlue:
            settings_.garland = static_cast<sim::GarlandColors>(cmd - kMenuGarlandOff);
            break;
        case kMenuBlinkSteady:
        case kMenuBlinkTwinkle:
        case kMenuBlinkChase:
            settings_.garlandBlink = static_cast<sim::GarlandBlink>(cmd - kMenuBlinkSteady);
            break;
        case kMenuWiper:
            settings_.wiper = !settings_.wiper;
            placeWiper();
            break;
        case kMenuPauseFullscreen:
            settings_.pauseFullscreen = !settings_.pauseFullscreen;
            checkAutoPause();
            break;
        case kMenuAutostart:
            SetAutostart(GetAutostartState() != AutostartState::Enabled);
            settingsChanged = false;
            break;
        case kMenuAuthor:
            ShellExecuteW(nullptr, L"open", L"https://ypklementev.ru", nullptr, nullptr, SW_SHOWNORMAL);
            settingsChanged = false;
            break;
        case kMenuHelp:
            showHelp();
            settingsChanged = false;
            break;
        case kMenuExit:
            DestroyWindow(control_);
            return;
        default:
            if (cmd >= kMenuSnowman && cmd < kMenuSnowman + sim::kSnowmanParts * 10) {
                const int p = static_cast<int>(cmd - kMenuSnowman) / 10;
                const int v = static_cast<int>(cmd - kMenuSnowman) % 10;
                settings_.snowman.part[static_cast<std::size_t>(p)] = v;
                break;
            }
            settingsChanged = false;
            break;
    }
    if (settingsChanged) {
        applySettings();
        SaveSettings(settings_);
    }
}

void App::showSnowmanMenu(sim::Vec2 at) {
    const std::uint32_t head = world_.snowmanAt(at);
    sim::SnowmanOverride own;
    if (head == 0 || !world_.snowmanOverride(head, &own)) return;

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Этот снеговик");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (int p = 0; p < sim::kSnowmanParts; ++p) {
        HMENU sub = CreatePopupMenu();
        const int n = sim::variantCount(PartOf(p));
        const UINT base = kMenuOwn + static_cast<UINT>(p) * 10;
        AppendRadio(sub, base, L"Как у всех", own[PartOf(p)] < 0);
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        for (int v = 0; v < n; ++v) {
            AppendRadio(sub, base + static_cast<UINT>(v) + 1, Widen(sim::variantName(PartOf(p), v)),
                        own[PartOf(p)] == v);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), Widen(sim::partName(PartOf(p))).c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuOwnRandom, L"Случайный наряд");
    AppendMenuW(menu, MF_STRING | (own.empty() ? MF_GRAYED : 0u), kMenuOwnReset, L"Одеть как всех");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(control_);
    const UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, control_,
                                      nullptr);
    PostMessageW(control_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    // The snowman may have been knocked apart while the menu was open: then
    // these do nothing.
    if (cmd == kMenuOwnRandom) {
        world_.randomizeSnowman(head);
    } else if (cmd == kMenuOwnReset) {
        world_.setSnowmanOverride(head, {});
    } else if (cmd >= kMenuOwn && cmd < kMenuOwn + sim::kSnowmanParts * 10) {
        const int p = static_cast<int>(cmd - kMenuOwn) / 10;
        world_.setSnowmanPart(head, PartOf(p), static_cast<int>(cmd - kMenuOwn) % 10 - 1);
    }
    framePending_ = true;
}

// ============================================================================
// Control window
// ============================================================================

LRESULT CALLBACK App::ControlProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handleControl(hwnd, msg, wp, lp);
}

LRESULT App::handleControl(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        tray_.recreate();  // Explorer restarted
        return 0;
    }

    switch (msg) {
        case WM_APP_TRAY:
            switch (LOWORD(lp)) {
                case WM_CONTEXTMENU:
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    showTrayMenu({GET_X_LPARAM(wp), GET_Y_LPARAM(wp)});
                    break;
                default:
                    break;
            }
            return 0;

        case WM_APP_SNOWMAN:
            if (!paused()) showSnowmanMenu({static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))});
            return 0;

        case WM_HOTKEY:
            if (wp == kHotkeyPause) setPaused(kPauseUser, !(pauseReasons_ & kPauseUser));
            return 0;

        case WM_SETTINGCHANGE:
            if (wp != SPI_SETWORKAREA) break;  // taskbar moved / resized
            [[fallthrough]];
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            SetTimer(hwnd, kTimerDisplay, 400, nullptr);
            return 0;

        case WM_WTSSESSION_CHANGE:
            switch (wp) {
                case WTS_SESSION_LOCK:
                    setPaused(kPauseLocked, true);
                    break;
                case WTS_SESSION_UNLOCK:
                case WTS_CONSOLE_CONNECT:
                case WTS_REMOTE_CONNECT:
                    setPaused(kPauseLocked, false);
                    // The desktop switch may have cost us the D3D device.
                    SetTimer(hwnd, kTimerDisplay, 800, nullptr);
                    break;
                default:
                    break;
            }
            return 0;

        case WM_POWERBROADCAST:
            switch (wp) {
                case PBT_APMSUSPEND:
                    setPaused(kPauseSuspended, true);
                    break;
                case PBT_APMRESUMEAUTOMATIC:
                case PBT_APMRESUMESUSPEND:
                    setPaused(kPauseSuspended, false);
                    SetTimer(hwnd, kTimerDisplay, 1000, nullptr);
                    break;
                case PBT_APMPOWERSTATUSCHANGE:
                    checkAutoPause();
                    break;
                default:
                    break;
            }
            return TRUE;

        case WM_ENTERMENULOOP:
            SetTimer(hwnd, kTimerModalTick, 15, nullptr);
            return 0;
        case WM_EXITMENULOOP:
            KillTimer(hwnd, kTimerModalTick);
            return 0;

        case WM_TIMER:
            switch (wp) {
                case kTimerTopmost:
                    overlay_.reassertTopmost();
                    break;
                case kTimerDisplay:
                    KillTimer(hwnd, kTimerDisplay);
                    if (FAILED(rebuildDisplays())) onDeviceLost();
                    break;
                case kTimerRecover:
                    KillTimer(hwnd, kTimerRecover);
                    if (FAILED(rebuildDisplays())) SetTimer(hwnd, kTimerRecover, 2000, nullptr);
                    break;
                case kTimerModalTick:
                    tick();
                    break;
                case kTimerAutoPause:
                    checkAutoPause();
                    break;
                default:
                    break;
            }
            return 0;

        case WM_DESTROY:
            if (hotkeyOk_) UnregisterPauseHotkey(hwnd, kHotkeyPause);
            WTSUnRegisterSessionNotification(hwnd);
            tray_.destroy();
            control_ = nullptr;
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// Entry
// ============================================================================

int App::run(HINSTANCE instance) {
    instance_ = instance;
    QueryPerformanceFrequency(&qpcFreq_);

    if (!createControlWindow()) return 1;
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    settings_ = LoadSettings();
    MigrateAutostart();
    applySettings();

    const UINT dpi = GetDpiForWindow(control_);
    trayIcon_ = CreateSnowflakeIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi));
    tray_.create(control_, WM_APP_TRAY, trayIcon_, L"WinTers");

    hotkeyOk_ = RegisterPauseHotkey(control_, kHotkeyPause);
    WTSRegisterSessionNotification(control_, NOTIFY_FOR_THIS_SESSION);

    tickTimer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!tickTimer_) tickTimer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    if (!tickTimer_) return 1;

    tracker_.start();
    const HRESULT hr = rebuildDisplays();
    if (FAILED(hr)) {
        wchar_t text[200];
        swprintf_s(text, ARRAYSIZE(text),
                   L"Не удалось инициализировать Direct3D/DirectComposition.\nКод ошибки (HRESULT): 0x%08lX",
                   static_cast<unsigned long>(hr));
        MessageBoxW(nullptr, text, L"WinTers", MB_ICONERROR | MB_OK);
        return 1;
    }
    SetTimer(control_, kTimerTopmost, 2000, nullptr);
    SetTimer(control_, kTimerAutoPause, 500, nullptr);
    checkAutoPause();
    updateTooltip();

    QueryPerformanceCounter(&lastTick_);
    scheduleNextTick();

    for (;;) {
        const DWORD r = MsgWaitForMultipleObjectsEx(1, &tickTimer_, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) tick();

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}
