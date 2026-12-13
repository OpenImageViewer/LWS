#pragma once
#include <LWS/source/internal/Backends.hpp>

#include <memory>
#include <unordered_set>

namespace LWS
{
    class WindowBackendWayland;

    /// Wayland implementation of ICursorBackend.
    /// Protocol mapping:
    ///   setVisible()       → wl_pointer.set_cursor(null) to hide; restore named cursor to show
    ///   setCursorShape()   → wl_cursor_theme_load + wl_cursor_image + wl_pointer.set_cursor
    ///   setCustomCursor()  → wl_shm buffer with compositor-release lifetime tracking
    class CursorBackendWayland : public internal::ICursorBackend
    {
      public:

        CursorBackendWayland();
        ~CursorBackendWayland() override;

        void setVisible(bool visible) override;
        void setCursorShape(CursorShape shape) override;
        [[nodiscard]] Result setCustomCursor(const Bitmap& bmp, Point hotspot) override;
        BackendId backend() const override { return BackendId::Wayland; }

      private:

        friend class WindowBackendWayland;

        void attach(WindowBackendWayland& owner);
        void detach(WindowBackendWayland& owner);
        void apply();

        std::unordered_set<WindowBackendWayland*> fOwners;
        std::shared_ptr<const Bitmap> fCustomBitmap;
        Point fHotspot{};
        bool fVisible = true;
        CursorShape fShape = CursorShape::Arrow;
    };
}  // namespace LWS
