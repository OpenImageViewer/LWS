#ifdef LWS_PLATFORM_WIN32
    #define WIN32_LEAN_AND_MEAN
    #include <Windows.h>
    #include <Ole2.h>

    #include <LWS/Platform.hpp>
    #include <LWS/Win32/Platform.hpp>
    #include "internal/PlatformBackendWin32.hpp"
    #include "internal/WindowBackendWin32.hpp"
    #include "internal/PlatformState.hpp"

    #include <mutex>
    #include <thread>
    #include <system_error>

namespace
{
    struct PlatformThreadState
    {
        ~PlatformThreadState() { releaseOleReference(); }

        void releaseOleReference()
        {
            if (ownsOleReference)
                OleUninitialize();
            ownsOleReference = false;
            oleInitialized = false;
        }

        uint32_t initCount = 0;
        bool ownsOleReference = false;
        bool oleInitialized = false;
    };

    thread_local PlatformThreadState g_platformThreadState;
    std::mutex g_processMutex;
    bool g_processBootstrapped = false;
    LWS::Win32::DpiPolicy g_dpiPolicy{};

    bool isPerMonitorV2()
    {
        using GetThreadDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI*)();
        using AreDpiAwarenessContextsEqualFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT, DPI_AWARENESS_CONTEXT);
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        const auto getThreadDpiAwarenessContext = reinterpret_cast<GetThreadDpiAwarenessContextFn>(
            user32 != nullptr ? GetProcAddress(user32, "GetThreadDpiAwarenessContext") : nullptr);
        const auto areDpiAwarenessContextsEqual = reinterpret_cast<AreDpiAwarenessContextsEqualFn>(
            user32 != nullptr ? GetProcAddress(user32, "AreDpiAwarenessContextsEqual") : nullptr);
        if (areDpiAwarenessContextsEqual == nullptr)
            return false;

        if (getThreadDpiAwarenessContext == nullptr)
            return false;

        // A fresh thread inherits the process default. Queries on the bootstrap caller can instead
        // report its thread override, including GetDpiAwarenessContextForProcess for the current process.
        bool processIsPerMonitorV2 = false;
        try
        {
            std::thread probe(
                [&]
                {
                    processIsPerMonitorV2 = areDpiAwarenessContextsEqual(getThreadDpiAwarenessContext(),
                                                                         DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) !=
                                            FALSE;
                });
            probe.join();
        }
        catch (const std::system_error&)
        {
            return false;
        }
        return processIsPerMonitorV2;
    }

    bool configureProcessDpiAwareness()
    {
        using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        const auto setProcessDpiAwarenessContext = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            user32 != nullptr ? GetProcAddress(user32, "SetProcessDpiAwarenessContext") : nullptr);
        if (setProcessDpiAwarenessContext != nullptr)
        {
            if (setProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE)
                return true;
            if (GetLastError() != ERROR_INVALID_PARAMETER)
                return false;
        }

        // Legacy Windows either lacks this API or does not recognize the per-monitor-v2 context.
        return SetProcessDPIAware() != FALSE || IsProcessDPIAware() != FALSE;
    }

    int virtualKeyFromKeyCode(LWS::KeyCode key)
    {
        switch (key)
        {
            case LWS::KeyCode::A:
                return 'A';
            case LWS::KeyCode::B:
                return 'B';
            case LWS::KeyCode::C:
                return 'C';
            case LWS::KeyCode::D:
                return 'D';
            case LWS::KeyCode::E:
                return 'E';
            case LWS::KeyCode::F:
                return 'F';
            case LWS::KeyCode::G:
                return 'G';
            case LWS::KeyCode::H:
                return 'H';
            case LWS::KeyCode::I:
                return 'I';
            case LWS::KeyCode::J:
                return 'J';
            case LWS::KeyCode::K:
                return 'K';
            case LWS::KeyCode::L:
                return 'L';
            case LWS::KeyCode::M:
                return 'M';
            case LWS::KeyCode::N:
                return 'N';
            case LWS::KeyCode::O:
                return 'O';
            case LWS::KeyCode::P:
                return 'P';
            case LWS::KeyCode::Q:
                return 'Q';
            case LWS::KeyCode::R:
                return 'R';
            case LWS::KeyCode::S:
                return 'S';
            case LWS::KeyCode::T:
                return 'T';
            case LWS::KeyCode::U:
                return 'U';
            case LWS::KeyCode::V:
                return 'V';
            case LWS::KeyCode::W:
                return 'W';
            case LWS::KeyCode::X:
                return 'X';
            case LWS::KeyCode::Y:
                return 'Y';
            case LWS::KeyCode::Z:
                return 'Z';
            case LWS::KeyCode::Digit0:
                return '0';
            case LWS::KeyCode::Digit1:
                return '1';
            case LWS::KeyCode::Digit2:
                return '2';
            case LWS::KeyCode::Digit3:
                return '3';
            case LWS::KeyCode::Digit4:
                return '4';
            case LWS::KeyCode::Digit5:
                return '5';
            case LWS::KeyCode::Digit6:
                return '6';
            case LWS::KeyCode::Digit7:
                return '7';
            case LWS::KeyCode::Digit8:
                return '8';
            case LWS::KeyCode::Digit9:
                return '9';
            case LWS::KeyCode::F1:
                return VK_F1;
            case LWS::KeyCode::F2:
                return VK_F2;
            case LWS::KeyCode::F3:
                return VK_F3;
            case LWS::KeyCode::F4:
                return VK_F4;
            case LWS::KeyCode::F5:
                return VK_F5;
            case LWS::KeyCode::F6:
                return VK_F6;
            case LWS::KeyCode::F7:
                return VK_F7;
            case LWS::KeyCode::F8:
                return VK_F8;
            case LWS::KeyCode::F9:
                return VK_F9;
            case LWS::KeyCode::F10:
                return VK_F10;
            case LWS::KeyCode::F11:
                return VK_F11;
            case LWS::KeyCode::F12:
                return VK_F12;
            case LWS::KeyCode::Left:
                return VK_LEFT;
            case LWS::KeyCode::Right:
                return VK_RIGHT;
            case LWS::KeyCode::Up:
                return VK_UP;
            case LWS::KeyCode::Down:
                return VK_DOWN;
            case LWS::KeyCode::Home:
                return VK_HOME;
            case LWS::KeyCode::End:
                return VK_END;
            case LWS::KeyCode::PageUp:
                return VK_PRIOR;
            case LWS::KeyCode::PageDown:
                return VK_NEXT;
            case LWS::KeyCode::Insert:
                return VK_INSERT;
            case LWS::KeyCode::Delete:
                return VK_DELETE;
            case LWS::KeyCode::Enter:
                return VK_RETURN;
            case LWS::KeyCode::Escape:
                return VK_ESCAPE;
            case LWS::KeyCode::Tab:
                return VK_TAB;
            case LWS::KeyCode::Backspace:
                return VK_BACK;
            case LWS::KeyCode::Space:
                return VK_SPACE;
            case LWS::KeyCode::Shift:
                return VK_SHIFT;
            case LWS::KeyCode::Control:
                return VK_CONTROL;
            case LWS::KeyCode::Alt:
                return VK_MENU;
            case LWS::KeyCode::Win:
                return VK_LWIN;
            case LWS::KeyCode::LShift:
                return VK_LSHIFT;
            case LWS::KeyCode::RShift:
                return VK_RSHIFT;
            case LWS::KeyCode::LControl:
                return VK_LCONTROL;
            case LWS::KeyCode::RControl:
                return VK_RCONTROL;
            case LWS::KeyCode::LAlt:
                return VK_LMENU;
            case LWS::KeyCode::RAlt:
                return VK_RMENU;
            case LWS::KeyCode::CapsLock:
                return VK_CAPITAL;
            case LWS::KeyCode::NumLock:
                return VK_NUMLOCK;
            case LWS::KeyCode::ScrollLock:
                return VK_SCROLL;
            case LWS::KeyCode::Numpad0:
                return VK_NUMPAD0;
            case LWS::KeyCode::Numpad1:
                return VK_NUMPAD1;
            case LWS::KeyCode::Numpad2:
                return VK_NUMPAD2;
            case LWS::KeyCode::Numpad3:
                return VK_NUMPAD3;
            case LWS::KeyCode::Numpad4:
                return VK_NUMPAD4;
            case LWS::KeyCode::Numpad5:
                return VK_NUMPAD5;
            case LWS::KeyCode::Numpad6:
                return VK_NUMPAD6;
            case LWS::KeyCode::Numpad7:
                return VK_NUMPAD7;
            case LWS::KeyCode::Numpad8:
                return VK_NUMPAD8;
            case LWS::KeyCode::Numpad9:
                return VK_NUMPAD9;
            case LWS::KeyCode::NumpadAdd:
                return VK_ADD;
            case LWS::KeyCode::NumpadSubtract:
                return VK_SUBTRACT;
            case LWS::KeyCode::NumpadMultiply:
                return VK_MULTIPLY;
            case LWS::KeyCode::NumpadDivide:
                return VK_DIVIDE;
            case LWS::KeyCode::NumpadDecimal:
                return VK_DECIMAL;
            case LWS::KeyCode::NumpadEnter:
                return VK_RETURN;
            case LWS::KeyCode::Comma:
                return VK_OEM_COMMA;
            case LWS::KeyCode::Period:
                return VK_OEM_PERIOD;
            case LWS::KeyCode::Slash:
                return VK_OEM_2;
            case LWS::KeyCode::Semicolon:
                return VK_OEM_1;
            case LWS::KeyCode::Quote:
                return VK_OEM_7;
            case LWS::KeyCode::LeftBracket:
                return VK_OEM_4;
            case LWS::KeyCode::RightBracket:
                return VK_OEM_6;
            case LWS::KeyCode::Backslash:
                return VK_OEM_5;
            case LWS::KeyCode::Minus:
                return VK_OEM_MINUS;
            case LWS::KeyCode::Equals:
                return VK_OEM_PLUS;
            case LWS::KeyCode::Tilde:
                return VK_OEM_3;
            case LWS::KeyCode::PrintScreen:
                return VK_SNAPSHOT;
            case LWS::KeyCode::Pause:
                return VK_PAUSE;
            case LWS::KeyCode::LButton:
                return VK_LBUTTON;
            case LWS::KeyCode::RButton:
                return VK_RBUTTON;
            case LWS::KeyCode::MButton:
                return VK_MBUTTON;
            default:
                return 0;
        }
    }

    LWS::Rect rectFromWin32(const RECT& rect)
    {
        return {{rect.left, rect.top}, {rect.right, rect.bottom}};
    }

    LWS::MonitorDesc monitorDescFromWin32(const LWS::internal::MonitorDesc& desc)
    {
        return {
            .handle = reinterpret_cast<uintptr_t>(desc.handle),
            .deviceName = desc.displayInfo.DeviceName,
            .monitorRect = rectFromWin32(desc.monitorInfo.rcMonitor),
            .workRect = rectFromWin32(desc.monitorInfo.rcWork),
            .contentScale = {static_cast<double>(desc.dpiX) / 96.0, static_cast<double>(desc.dpiY) / 96.0},
            .pixelSize = {desc.monitorInfo.rcMonitor.right - desc.monitorInfo.rcMonitor.left,
                          desc.monitorInfo.rcMonitor.bottom - desc.monitorInfo.rcMonitor.top},
            .displayFrequency = desc.displaySettings.dmDisplayFrequency,
            .primary = (desc.monitorInfo.dwFlags & MONITORINFOF_PRIMARY) != 0,
        };
    }
}  // namespace

namespace LWS::Win32
{
    Result BootstrapProcess(const ProcessConfig& config)
    {
        const std::scoped_lock lock(g_processMutex);
        if (g_processBootstrapped)
            return config.dpiPolicy == g_dpiPolicy ? Result::Success : Result::InvalidState;

        if (config.dpiPolicy == DpiPolicy::ConfigurePerMonitorV2 && !isPerMonitorV2() &&
            !configureProcessDpiAwareness())
            return Result::Failure;
        if (config.dpiPolicy == DpiPolicy::AdoptExistingPerMonitorV2 && !isPerMonitorV2())
            return Result::Failure;

        g_dpiPolicy = config.dpiPolicy;
        g_processBootstrapped = true;
        return Result::Success;
    }
}  // namespace LWS::Win32

namespace LWS::internal
{
    bool isOleInitializedForCurrentThread()
    {
        return g_platformThreadState.initCount != 0 && g_platformThreadState.oleInitialized;
    }
}  // namespace LWS::internal

namespace LWS::internal::platform_backend
{
    Result init()
    {
        if (g_platformThreadState.initCount != 0)
        {
            ++g_platformThreadState.initCount;
            return Result::Success;
        }

        {
            const std::scoped_lock lock(g_processMutex);
            if (!g_processBootstrapped)
                return Result::PlatformNotInitialized;
        }

        const HRESULT oleResult = OleInitialize(nullptr);
        if (oleResult == S_OK || oleResult == S_FALSE)
        {
            g_platformThreadState.ownsOleReference = true;
            g_platformThreadState.oleInitialized = true;
        }
        else if (oleResult != RPC_E_CHANGED_MODE)
        {
            return Result::Failure;
        }

        g_platformThreadState.initCount = 1;
        return Result::Success;
    }

    void shutdown()
    {
        if (g_platformThreadState.initCount == 0)
        {
            return;
        }

        --g_platformThreadState.initCount;
        if (g_platformThreadState.initCount == 0)
        {
            g_platformThreadState.releaseOleReference();
        }
    }

}  // namespace LWS::internal::platform_backend

namespace LWS::internal
{
    bool Win32PlatformBackendCommon::Supports(PlatformFeature feature) const
    {
        switch (feature)
        {
            case PlatformFeature::AbsoluteWindowPosition:
            case PlatformFeature::GlobalPointerPosition:
            case PlatformFeature::PointerWarp:
            case PlatformFeature::ProgrammaticActivation:
            case PlatformFeature::AlwaysOnTop:
            case PlatformFeature::MultiMonitorFullscreen:
            case PlatformFeature::WindowIcon:
            case PlatformFeature::Clipboard:
            case PlatformFeature::TextClipboard:
            case PlatformFeature::NotificationIcon:
            case PlatformFeature::NotificationIconGeometry:
            case PlatformFeature::ServerSideDecorations:
            case PlatformFeature::HostWindowFrame:
                return true;
            case PlatformFeature::DragAndDrop:
            case PlatformFeature::FileDialog:
                return internal::isOleInitializedForCurrentThread();
            case PlatformFeature::PointerLock:
                return false;
        }
        return false;
    }

    bool Win32PlatformBackendCommon::IsKeyPressed(KeyCode key) const
    {
        if (key == KeyCode::Shift)
        {
            return IsKeyPressed(KeyCode::LShift) || IsKeyPressed(KeyCode::RShift);
        }
        if (key == KeyCode::Control)
        {
            return IsKeyPressed(KeyCode::LControl) || IsKeyPressed(KeyCode::RControl);
        }
        if (key == KeyCode::Alt)
        {
            return IsKeyPressed(KeyCode::LAlt) || IsKeyPressed(KeyCode::RAlt);
        }

        int virtualKey = virtualKeyFromKeyCode(key);
        return virtualKey != 0 && (GetKeyState(virtualKey) & 0x8000) != 0;
    }

    bool Win32PlatformBackendCommon::IsKeyToggled(KeyCode key) const
    {
        int virtualKey = virtualKeyFromKeyCode(key);
        return virtualKey != 0 && (GetKeyState(virtualKey) & 0x0001) != 0;
    }

    Point Win32PlatformBackendCommon::GetMousePosition() const
    {
        POINT point{};
        GetCursorPos(&point);
        return {point.x, point.y};
    }

    Result Win32PlatformBackendCommon::MoveMouse(Point delta)
    {
        POINT point{};
        GetCursorPos(&point);
        SetCursorPos(point.x + delta.x, point.y + delta.y);
        return Result::Success;
    }

    Result Win32PlatformBackendCommon::RefreshMonitors()
    {
        monitors_.refresh();
        return Result::Success;
    }

    std::expected<std::vector<LWS::MonitorDesc>, Result> Win32PlatformBackendCommon::GetMonitors(bool allowRefresh)
    {
        const auto& monitors = monitors_.getMonitors(allowRefresh);
        std::vector<LWS::MonitorDesc> result;
        result.reserve(monitors.size());
        for (const auto& [handle, monitor] : monitors)
            result.push_back(monitorDescFromWin32(monitor));
        return result;
    }

    LWS::MonitorDesc Win32PlatformBackendCommon::GetMonitorInfo(uintptr_t monitorHandle, bool allowRefresh)
    {
        return monitorDescFromWin32(monitors_.getMonitorInfo(reinterpret_cast<HMONITOR>(monitorHandle), allowRefresh));
    }

    LWS::MonitorDesc Win32PlatformBackendCommon::GetPrimaryMonitor(bool allowRefresh)
    {
        return monitorDescFromWin32(monitors_.getPrimaryMonitor(allowRefresh));
    }

    Rect Win32PlatformBackendCommon::GetBoundingMonitorArea() const
    {
        return rectFromWin32(monitors_.getBoundingMonitorArea());
    }
    std::unique_ptr<IWindowBackend> Win32PlatformBackendCommon::CreateWindowBackend(Window& owner)
    {
        return std::make_unique<WindowBackendWin32>(owner, monitors_);
    }
}  // namespace LWS::internal
#endif
