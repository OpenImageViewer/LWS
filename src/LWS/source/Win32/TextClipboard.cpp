#ifdef LWS_PLATFORM_WIN32
    #include <LWS/TextClipboard.hpp>
    #include <windows.h>
    #include <LWS/Win32/WindowExtensions.hpp>
    #include <climits>
    #include "internal/ClipboardMemory.hpp"
    #include "../internal/ClipboardDelivery.hpp"
namespace LWS
{
    ClipboardResult SetClipboardText(Window& owner, std::string_view text)
    {
        if (!owner.IsCreated() || !owner.GetPlatformContext().IsUsable())
            return ClipboardResult::UnknownError;
        if (text.size() > INT_MAX || text.find('\0') != std::string_view::npos)
            return ClipboardResult::UnknownError;
        int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
        if (!text.empty() && !size)
            return ClipboardResult::UnknownError;
        std::wstring wide(size, L'\0');
        if (size && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), wide.data(),
                                        size) != size)
            return ClipboardResult::UnknownError;
        // Publish Unicode directly: the native clipboard synthesizes CF_TEXT when
        // requested, without routing UTF-8 through a locale-dependent conversion.
        Clipboard clipboard(owner.GetPlatformContext());
        return clipboard.SetClipboardData(owner, CF_UNICODETEXT, reinterpret_cast<const std::byte*>(wide.c_str()),
                                          (wide.size() + 1) * sizeof(wchar_t));
    }
    static ClipboardResult ReadClipboardText(HWND owner, std::string& text)
    {
        internal::ClipboardSession session(owner);
        if (!session)
            return ClipboardResult::AccessDenied;
        const auto data = GetClipboardData(CF_UNICODETEXT);
        if (!data)
            return ClipboardResult::UnknownError;
        auto lock = internal::GlobalMemory::LockBorrowed(data);
        if (!lock)
            return ClipboardResult::UnknownError;
        const auto* wide = static_cast<const wchar_t*>(lock.data());
        const size_t capacity = GlobalSize(data) / sizeof(wchar_t);
        const size_t length = wcsnlen(wide, capacity);
        if (length == capacity || length > INT_MAX)
            return ClipboardResult::UnknownError;
        if (length == 0)
            return ClipboardResult::Success;
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, int(length), nullptr, 0, nullptr,
                                             nullptr);
        if (!size)
            return ClipboardResult::UnknownError;
        text.resize(size);
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, int(length), text.data(), size, nullptr,
                                nullptr) != size)
        {
            text.clear();
            return ClipboardResult::UnknownError;
        }
        return ClipboardResult::Success;
    }

    void RequestClipboardText(Window& owner, ClipboardTextCallback callback)
    {
        if (!callback)
            return;
        const internal::ClipboardDelivery deliver(owner);
        const auto handle = Win32::GetHwnd(owner);
        if (!handle)
            return deliver(callback, ClipboardResult::UnknownError, {});
        std::string text;
        const auto result = ReadClipboardText(*handle, text);
        // Delayed clipboard rendering may synchronously destroy the requesting window.
        if (owner.IsCreated() && owner.GetPlatformContext().IsUsable())
            deliver(callback, result, std::move(text));
    }
}  // namespace LWS
#endif
