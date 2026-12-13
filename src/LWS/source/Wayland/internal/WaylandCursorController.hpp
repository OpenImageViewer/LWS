#pragma once

#ifdef LWS_PLATFORM_WAYLAND

    #include <LWS/source/internal/Backends.hpp>

    #include <cstdint>
    #include <memory>

struct wl_compositor;
struct wl_pointer;
struct wl_shm;
struct wp_cursor_shape_manager_v1;

namespace LWS::internal
{
    class WaylandCursorController
    {
      public:

        WaylandCursorController();
        ~WaylandCursorController();

        void apply(CursorShape shape, const Bitmap* bitmap, Point hotspot, bool visible, wl_pointer* pointer,
                   uint32_t enterSerial,
                   wl_compositor* compositor, wl_shm* sharedMemory, int32_t scale,
                   wp_cursor_shape_manager_v1* cursorShapeManager);
        void reset();

      private:

        class NativeState;
        std::unique_ptr<NativeState> fNativeState;
    };
}  // namespace LWS::internal

#endif
