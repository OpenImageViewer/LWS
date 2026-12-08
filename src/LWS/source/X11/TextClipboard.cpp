#ifdef LWS_PLATFORM_X11
    #include "../internal/ClipboardDelivery.hpp"
namespace LWS
{
    ClipboardResult SetClipboardText(Window&, std::string_view)
    {
        return ClipboardResult::UnknownError;
    }
    void RequestClipboardText(Window& owner, ClipboardTextCallback callback)
    {
        internal::ClipboardDelivery{owner}(callback, ClipboardResult::UnknownError, {});
    }
}  // namespace LWS
#endif
