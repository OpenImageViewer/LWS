#include <LWS/source/Wayland/internal/CursorBackendWayland.hpp>

#ifdef LWS_PLATFORM_WAYLAND

    #include "internal/PlatformState.hpp"
    #include "internal/WaylandCursorController.hpp"
#include "internal/MappedShmBuffer.hpp"

    #include <LWS/source/Wayland/internal/WindowBackendWayland.hpp>

    #include <algorithm>
    #include <array>
    #include <charconv>
    #include <cstdlib>
#include <cstring>
#include <endian.h>
#include <list>
#include <limits>
    #include <optional>
    #include <span>
    #include <string_view>
    #include <utility>

    #include <wayland-client.h>

    #ifdef LWS_HAS_WAYLAND_CURSOR
        #include <wayland-cursor.h>
    #endif

namespace
{
    #ifdef LWS_HAS_WAYLAND_CURSOR
    constexpr int32_t defaultCursorSize = 24;
    constexpr int32_t maxCursorSize = 256;

    int32_t cursorSize()
    {
        const char* text = std::getenv("XCURSOR_SIZE");
        int32_t size = defaultCursorSize;
        if (text != nullptr)
        {
            const std::string_view value{text};
            int32_t configuredSize = 0;
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), configuredSize);
            if (error == std::errc{} && end == value.data() + value.size() && configuredSize > 0)
                size = std::min(configuredSize, maxCursorSize);
        }
        return size;
    }

    const char* cursorTheme()
    {
        const char* theme = std::getenv("XCURSOR_THEME");
        return theme != nullptr && *theme != '\0' ? theme : nullptr;
    }

    std::span<const char* const> cursorNames(LWS::CursorShape shape)
    {
        using LWS::CursorShape;
        static constexpr std::array arrow{"left_ptr", "default"};
        static constexpr std::array hand{"pointer", "hand2"};
        static constexpr std::array text{"text", "xterm"};
        static constexpr std::array sizeNS{"ns-resize", "n-resize", "s-resize", "top_side", "bottom_side"};
        static constexpr std::array sizeEW{"ew-resize", "e-resize", "w-resize", "right_side", "left_side"};
        static constexpr std::array sizeNWSE{"nwse-resize", "nw-resize", "se-resize", "top_left_corner",
                                             "bottom_right_corner"};
        static constexpr std::array sizeNESW{"nesw-resize", "ne-resize", "sw-resize", "top_right_corner",
                                             "bottom_left_corner"};
        static constexpr std::array sizeAll{"all-resize", "move"};
        static constexpr std::array no{"not-allowed", "crossed_circle"};
        static constexpr std::array wait{"wait", "watch"};
        static constexpr std::array appStarting{"progress", "left_ptr_watch"};
        switch (shape)
        {
            case CursorShape::Arrow:
                return arrow;
            case CursorShape::Hand:
                return hand;
            case CursorShape::IBeam:
                return text;
            case CursorShape::SizeNS:
                return sizeNS;
            case CursorShape::SizeEW:
                return sizeEW;
            case CursorShape::SizeNWSE:
                return sizeNWSE;
            case CursorShape::SizeNESW:
                return sizeNESW;
            case CursorShape::SizeAll:
                return sizeAll;
            case CursorShape::No:
                return no;
            case CursorShape::Wait:
                return wait;
            case CursorShape::AppStarting:
                return appStarting;
        }
        return arrow;
    }

    #ifdef LWS_HAS_CURSOR_SHAPE
    std::optional<uint32_t> protocolCursorShape(LWS::CursorShape shape, uint32_t managerVersion)
    {
        using LWS::CursorShape;
        using Shape = wp_cursor_shape_device_v1_shape;
        switch (shape)
        {
            case CursorShape::Arrow: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
            case CursorShape::Hand: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
            case CursorShape::IBeam: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
            case CursorShape::SizeNS: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE;
            case CursorShape::SizeEW: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE;
            case CursorShape::SizeNWSE: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE;
            case CursorShape::SizeNESW: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE;
            case CursorShape::SizeAll:
                return managerVersion >= 2 ? Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_RESIZE
                                           : Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE;
            case CursorShape::No: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED;
            case CursorShape::Wait: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_WAIT;
            case CursorShape::AppStarting: return Shape::WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_PROGRESS;
        }
        return std::nullopt;
    }
    #endif

    wl_cursor* findCursor(wl_cursor_theme* theme, LWS::CursorShape shape)
    {
        if (theme != nullptr)
        {
            for (const char* name : cursorNames(shape))
            {
                if (wl_cursor* cursor = wl_cursor_theme_get_cursor(theme, name);
                    cursor != nullptr && cursor->image_count > 0)
                {
                    return cursor;
                }
            }
        }
        return nullptr;
    }
    #endif
}  // namespace

namespace LWS::internal
{
    class WaylandCursorController::NativeState
    {
      public:

        struct CustomBuffer
        {
            MappedShmBuffer storage;
            bool released = false;

            static void release(void* data, wl_buffer*)
            {
                static_cast<CustomBuffer*>(data)->released = true;
            }
        };

        ~NativeState()
        {
    #ifdef LWS_HAS_CURSOR_SHAPE
            if (shapeDevice != nullptr)
                wp_cursor_shape_device_v1_destroy(shapeDevice);
    #endif
            if (surface != nullptr)
                wl_surface_destroy(surface);
    #ifdef LWS_HAS_WAYLAND_CURSOR
            if (theme != nullptr)
                wl_cursor_theme_destroy(theme);
            if (fallbackTheme != nullptr)
                wl_cursor_theme_destroy(fallbackTheme);
    #endif
        }

        void initialize(wl_compositor* compositor, wl_shm* sharedMemory, int32_t requestedScale)
        {
            if (surface == nullptr)
                surface = wl_compositor_create_surface(compositor);
            if (surface == nullptr)
                return;
    #ifdef LWS_HAS_WAYLAND_CURSOR
            if (!themeLoaded || scale != requestedScale)
            {
                if (theme != nullptr)
                    wl_cursor_theme_destroy(std::exchange(theme, nullptr));
                if (fallbackTheme != nullptr)
                    wl_cursor_theme_destroy(std::exchange(fallbackTheme, nullptr));
                fallbackThemeLoaded = false;
                scale = requestedScale;
                size = cursorSize() * scale;
                theme = wl_cursor_theme_load(cursorTheme(), size, sharedMemory);
                themeLoaded = true;
                if (wl_surface_get_version(surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
                    wl_surface_set_buffer_scale(surface, scale);
            }
    #endif
        }

    #ifdef LWS_HAS_WAYLAND_CURSOR
        wl_cursor* selectCursor(CursorShape shape, wl_shm* sharedMemory)
        {
            wl_cursor* cursor = findCursor(theme, shape);
            if (cursor == nullptr)
            {
                if (!fallbackThemeLoaded)
                {
                    fallbackTheme = wl_cursor_theme_load("Adwaita", size, sharedMemory);
                    fallbackThemeLoaded = true;
                }
                cursor = findCursor(fallbackTheme, shape);
            }
            return cursor;
        }
    #endif

        wl_surface* surface = nullptr;
        const Bitmap* activeBitmap = nullptr;
        Point activeHotspot{};
        CustomBuffer* activeCustomBuffer = nullptr;
        std::list<std::unique_ptr<CustomBuffer>> customBuffers;
    #ifdef LWS_HAS_CURSOR_SHAPE
        wp_cursor_shape_device_v1* shapeDevice = nullptr;
        wl_pointer* shapePointer = nullptr;
    #endif
    #ifdef LWS_HAS_WAYLAND_CURSOR
        wl_cursor_theme* theme = nullptr;
        wl_cursor_theme* fallbackTheme = nullptr;
        int32_t size = defaultCursorSize;
        int32_t scale = 1;
        bool themeLoaded = false;
        bool fallbackThemeLoaded = false;
    #endif
    };

    WaylandCursorController::WaylandCursorController() : fNativeState(std::make_unique<NativeState>()) {}
    WaylandCursorController::~WaylandCursorController() = default;

    void WaylandCursorController::apply(CursorShape shape, const Bitmap* bitmap, Point hotspot, bool visible,
                                        wl_pointer* pointer, uint32_t enterSerial,
                                        wl_compositor* compositor, wl_shm* sharedMemory, int32_t scale,
                                        wp_cursor_shape_manager_v1* cursorShapeManager)
    {
        if (pointer == nullptr || enterSerial == 0)
            return;
        if (!visible)
        {
            wl_pointer_set_cursor(pointer, enterSerial, nullptr, 0, 0);
            return;
        }

    #ifdef LWS_HAS_CURSOR_SHAPE
        if (bitmap == nullptr && cursorShapeManager != nullptr)
        {
            if (fNativeState->shapePointer != pointer)
            {
                if (fNativeState->shapeDevice != nullptr)
                    wp_cursor_shape_device_v1_destroy(std::exchange(fNativeState->shapeDevice, nullptr));
                fNativeState->shapePointer = pointer;
                fNativeState->shapeDevice = wp_cursor_shape_manager_v1_get_pointer(cursorShapeManager, pointer);
            }
            if (fNativeState->shapeDevice != nullptr)
                if (const auto protocolShape = protocolCursorShape(
                        shape, wl_proxy_get_version(reinterpret_cast<wl_proxy*>(cursorShapeManager)));
                    protocolShape.has_value())
                {
                    // Let the compositor render standard shapes so resize cursors match its system theme.
                    wp_cursor_shape_device_v1_set_shape(
                        fNativeState->shapeDevice, enterSerial,
                        static_cast<wp_cursor_shape_device_v1_shape>(*protocolShape));
                    return;
                }
        }
    #endif

        if (compositor == nullptr || sharedMemory == nullptr)
            return;

        fNativeState->initialize(compositor, sharedMemory, scale);
        if (fNativeState->surface == nullptr)
            return;
        if (bitmap != nullptr)
        {
            const BitmapBuffer pixels = bitmap->GetBuffer();
            if (fNativeState->activeBitmap != bitmap || fNativeState->activeHotspot != hotspot ||
                fNativeState->activeCustomBuffer == nullptr)
            {
                fNativeState->activeCustomBuffer = nullptr;
                auto buffer = std::make_unique<NativeState::CustomBuffer>();
                if (pixels.width == 0 || pixels.height == 0 ||
                    pixels.width > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
                    pixels.height > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
                    !buffer->storage.create(sharedMemory, static_cast<int32_t>(pixels.width),
                                            static_cast<int32_t>(pixels.height)))
                    return;

                const size_t rowBytes = static_cast<size_t>(pixels.width) * 4U;
                const auto* source = reinterpret_cast<const uint8_t*>(pixels.pixels.data());
                auto* destination = static_cast<uint8_t*>(buffer->storage.mapping);
                for (uint32_t y = 0; y < pixels.height; ++y)
                {
                    const uint32_t sourceY = pixels.rowOrder == BitmapRowOrder::TopDown ? y : pixels.height - 1U - y;
                    const uint8_t* sourceRow = source + static_cast<size_t>(sourceY) * pixels.rowPitch;
                    uint8_t* destinationRow = destination + static_cast<size_t>(y) * rowBytes;
                    if (pixels.format == BitmapPixelFormat::Bgra8Premultiplied && __BYTE_ORDER == __LITTLE_ENDIAN)
                        std::memcpy(destinationRow, sourceRow, rowBytes);
                    else
                    {
                        for (uint32_t x = 0; x < pixels.width; ++x)
                        {
                            const uint8_t* src = sourceRow + static_cast<size_t>(x) * 4U;
                            uint8_t* dst = destinationRow + static_cast<size_t>(x) * 4U;
                            if (__BYTE_ORDER == __LITTLE_ENDIAN)
                            {
                                dst[0] = src[0];
                                dst[1] = src[1];
                                dst[2] = src[2];
                                dst[3] = src[3];
                            }
                            else
                            {
                                dst[0] = src[3];
                                dst[1] = src[2];
                                dst[2] = src[1];
                                dst[3] = src[0];
                            }
                        }
                    }
                }
                static constexpr wl_buffer_listener listener{.release = NativeState::CustomBuffer::release};
                wl_buffer_add_listener(buffer->storage.buffer, &listener, buffer.get());
                fNativeState->activeCustomBuffer = buffer.get();
                fNativeState->activeBitmap = bitmap;
                fNativeState->activeHotspot = hotspot;
                fNativeState->customBuffers.push_back(std::move(buffer));
            }

            const int32_t bufferScale = std::max(scale, 1);
            if (wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
                wl_surface_set_buffer_scale(fNativeState->surface, bufferScale);
            const auto& storage = fNativeState->activeCustomBuffer->storage;
            wl_pointer_set_cursor(pointer, enterSerial, fNativeState->surface, hotspot.x / bufferScale,
                                  hotspot.y / bufferScale);
            wl_surface_attach(fNativeState->surface, storage.buffer, 0, 0);
            if (wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
                wl_surface_damage_buffer(fNativeState->surface, 0, 0, static_cast<int32_t>(pixels.width),
                                         static_cast<int32_t>(pixels.height));
            else
                wl_surface_damage(fNativeState->surface, 0, 0,
                                  static_cast<int32_t>(pixels.width) / bufferScale + 1,
                                  static_cast<int32_t>(pixels.height) / bufferScale + 1);
            wl_surface_commit(fNativeState->surface);
            std::erase_if(fNativeState->customBuffers, [&](const auto& item)
                          { return item.get() != fNativeState->activeCustomBuffer && item->released; });
            return;
        }

        fNativeState->activeBitmap = nullptr;
        fNativeState->activeCustomBuffer = nullptr;
        std::erase_if(fNativeState->customBuffers, [](const auto& item) { return item->released; });
#ifdef LWS_HAS_WAYLAND_CURSOR
        wl_cursor* cursor = fNativeState->selectCursor(shape, sharedMemory);
        if (fNativeState->surface == nullptr || cursor == nullptr || cursor->image_count == 0)
            return;

        wl_cursor_image* image = cursor->images[0];
        if (wl_buffer* buffer = wl_cursor_image_get_buffer(image); buffer != nullptr)
        {
            wl_pointer_set_cursor(pointer, enterSerial, fNativeState->surface,
                                  static_cast<int32_t>(image->hotspot_x) / scale,
                                  static_cast<int32_t>(image->hotspot_y) / scale);
            wl_surface_attach(fNativeState->surface, buffer, 0, 0);
            wl_surface_damage(fNativeState->surface, 0, 0, static_cast<int32_t>(image->width),
                              static_cast<int32_t>(image->height));
            wl_surface_commit(fNativeState->surface);
        }
    #endif
    }

    void WaylandCursorController::reset()
    {
        fNativeState = std::make_unique<NativeState>();
    }
}  // namespace LWS::internal

namespace LWS
{
    CursorBackendWayland::CursorBackendWayland() = default;
    CursorBackendWayland::~CursorBackendWayland() = default;

    void CursorBackendWayland::setVisible(bool visible)
    {
        if (fVisible != visible)
        {
            fVisible = visible;
            apply();
        }
    }

    void CursorBackendWayland::setCursorShape(CursorShape shape)
    {
        if (fShape != shape || fCustomBitmap != nullptr)
        {
            fShape = shape;
            fCustomBitmap.reset();
            apply();
        }
    }

    Result CursorBackendWayland::setCustomCursor(const Bitmap& bitmap, Point hotspot)
    {
        try
        {
            fCustomBitmap = std::make_shared<Bitmap>(bitmap.GetBuffer());
            fHotspot = hotspot;
        }
        catch (...)
        {
            return Result::InvalidArgument;
        }
        apply();
        return Result::Success;
    }

    void CursorBackendWayland::attach(WindowBackendWayland& owner)
    {
        fOwners.insert(&owner);
    }

    void CursorBackendWayland::detach(WindowBackendWayland& owner)
    {
        fOwners.erase(&owner);
    }

    void CursorBackendWayland::apply()
    {
        for (WindowBackendWayland* owner : fOwners)
            owner->applyCursor(fShape, fVisible);
    }
}  // namespace LWS

namespace LWS::internal
{
    std::unique_ptr<ICursorBackend> createDefaultCursorBackend()
    {
        return std::make_unique<CursorBackendWayland>();
    }
}  // namespace LWS::internal

#endif
