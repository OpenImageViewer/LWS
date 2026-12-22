#pragma once
#include "WindowBackendAccess.hpp"
#include <LWS/TextClipboard.hpp>
#include <utility>

namespace LWS::internal
{
    // Delayed rendering on Windows can reenter the owner even before delivery.
    struct ClipboardDelivery
    {
        explicit ClipboardDelivery(Window& owner)
            : context(owner.GetPlatformContext()), windowScope(owner), contextScope(context)
        {
        }

        void operator()(ClipboardTextCallback& callback, ClipboardResult result, std::string text) const noexcept
        {
            if (!callback)
                return;
            try
            {
                callback(result, std::move(text));
            }
            catch (...)
            {
                PlatformContextAccess::ReportUnhandledException(context, std::current_exception());
            }
        }

#ifdef LWS_PLATFORM_WAYLAND
        void operator()(ClipboardMimeDataCallback& callback, ClipboardResult result, std::string mimeType,
                        std::vector<std::byte> data) const noexcept
        {
            if (!callback)
                return;
            try
            {
                callback(result, std::move(mimeType), std::move(data));
            }
            catch (...)
            {
                PlatformContextAccess::ReportUnhandledException(context, std::current_exception());
            }
        }
#endif

      private:

        PlatformContext& context;
        WindowBackendAccess::DispatchScope windowScope;
        PlatformContextAccess::DispatchScope contextScope;
    };
}  // namespace LWS::internal
