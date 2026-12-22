#pragma once
#include <LWS/Clipboard.hpp>
#include <LWS/Window.hpp>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
namespace LWS
{
    using ClipboardTextCallback = std::function<void(ClipboardResult, std::string)>;
#ifdef LWS_PLATFORM_WAYLAND
    using ClipboardMimeDataCallback = std::function<void(ClipboardResult, std::string, std::vector<std::byte>)>;
#endif
    // UI-thread only; UTF-8 on every platform. The callback may run immediately.
    // Text cannot contain embedded NUL; malformed UTF-8 or NUL-containing text is rejected with UnknownError.
    // A pending read is cancelled when its owner window is destroyed.
    // Callbacks follow the context exception policy and Window dispatch lifetime contract.
    // Wayland reads require client keyboard focus; writes require an input serial.
    ClipboardResult SetClipboardText(Window& owner, std::string_view text);
    void RequestClipboardText(Window& owner, ClipboardTextCallback callback);
#ifdef LWS_PLATFORM_WAYLAND
    // Reads the first offered MIME type in preference order. The payload is limited by available memory.
    // Like text reads, the callback may run immediately and pending reads are cancelled with the owner.
    void RequestClipboardMimeData(Window& owner, std::vector<std::string> preferredMimeTypes,
                                  ClipboardMimeDataCallback callback);
#endif
}  // namespace LWS
