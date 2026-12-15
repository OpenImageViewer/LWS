#include <LWS/source/Wayland/internal/WindowBackendWayland.hpp>
#include <LWS/source/Wayland/internal/CursorBackendWayland.hpp>
#include <LWS/source/internal/BitmapValidation.hpp>
#include <LWS/Window.hpp>

#ifdef LWS_PLATFORM_WAYLAND

    #include "internal/PlatformState.hpp"
    #include "internal/CaptionRenderer.hpp"
    #include "internal/WindowFrame.hpp"
    #include "internal/IconPixels.hpp"
    #include "internal/MappedShmBuffer.hpp"
    #ifdef LWS_HAS_TOPLEVEL_ICON
        #include "xdg-toplevel-icon-v1-client-protocol.h"
    #endif

    #include <algorithm>
    #include <array>
    #include <cerrno>
    #include <cstdint>
    #include <cstring>
    #include <limits>
    #include <optional>
    #include <sys/mman.h>
    #include <unistd.h>
    #include <utility>
    #include <vector>

    #include <wayland-client.h>
    #include <pointer-constraints-client-protocol.h>
    #include <relative-pointer-client-protocol.h>
    #include <xdg-shell-client-protocol.h>

namespace LWS
{
    namespace
    {
        void configurePopupPositioner(xdg_positioner* positioner, const PopupPlacement& placement, Point parentOffset)
        {
            uint32_t gravity = XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT;
            switch (placement.gravity)
            {
                case PopupGravity::DownRight:
                    gravity = XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT;
                    break;
                case PopupGravity::DownLeft:
                    gravity = XDG_POSITIONER_GRAVITY_BOTTOM_LEFT;
                    break;
                case PopupGravity::UpRight:
                    gravity = XDG_POSITIONER_GRAVITY_TOP_RIGHT;
                    break;
                case PopupGravity::UpLeft:
                    gravity = XDG_POSITIONER_GRAVITY_TOP_LEFT;
                    break;
            }

            // LWS anchors in the parent client area. xdg-positioner anchors in its surface coordinates.
            xdg_positioner_set_size(positioner, placement.size.x, placement.size.y);
            xdg_positioner_set_anchor_rect(positioner, placement.anchor.x + parentOffset.x,
                                           placement.anchor.y + parentOffset.y, 1, 1);
            xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
            xdg_positioner_set_gravity(positioner, gravity);
            xdg_positioner_set_offset(positioner, placement.offset.x, placement.offset.y);
            if (placement.adjustToScreen)
            {
                xdg_positioner_set_constraint_adjustment(positioner, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                                         XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                                         XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                                                                         XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);
            }
        }
    }  // namespace

    class WindowBackendWayland::NativeState
    {
      public:

        struct CaptionBuffer
        {
            explicit CaptionBuffer(NativeState& state) : owner(state) {}

            static void released(void* data, wl_buffer*)
            {
                auto* captionBuffer = static_cast<CaptionBuffer*>(data);
                captionBuffer->owner.releaseCaptionBuffer(captionBuffer);
            }

            NativeState& owner;
            internal::MappedShmBuffer storage;
            Size size{};
            bool busy = false;
        };

        struct PresentedBuffer
        {
            explicit PresentedBuffer(NativeState& state) : owner(state) {}
            static void released(void* data, wl_buffer*)
            {
                auto* presented = static_cast<PresentedBuffer*>(data);
                presented->owner.releasePresentedBuffer(presented);
            }

            void detach()
            {
                // A drawing lease can keep the mapping alive beyond the Wayland connection.
                if (storage.buffer)
                    wl_buffer_destroy(std::exchange(storage.buffer, nullptr));
            }

            NativeState& owner;
            internal::MappedShmBuffer storage;
            uint32_t width = 0;
            uint32_t height = 0;
            bool busy = false;
        };

        struct ToplevelConfigure
        {
            Size size{};
            bool maximized = false;
            bool fullscreen = false;
            bool resizing = false;
        };

        explicit NativeState(WindowBackendWayland& window) : owner(window) {}

        ~NativeState()
        {
            releasePointerLock();
            releaseBuffer();
            if (frameCallback != nullptr)
                wl_callback_destroy(frameCallback);
            captionBuffers.clear();
            for (auto& buffer : presentedBuffers)
                buffer->detach();
            presentedBuffers.clear();
            if (transparentBuffer != nullptr)
                wl_buffer_destroy(transparentBuffer);
            if (fractionalScale != nullptr)
                wp_fractional_scale_v1_destroy(fractionalScale);
            if (viewport != nullptr)
                wp_viewport_destroy(viewport);
            if (captionViewport != nullptr)
                wp_viewport_destroy(captionViewport);
            if (subsurface != nullptr)
                wl_subsurface_destroy(subsurface);
            if (captionSubsurface != nullptr)
                wl_subsurface_destroy(captionSubsurface);
            if (captionSurface != nullptr)
                wl_surface_destroy(captionSurface);
            releaseShellRole();
            if (surface != nullptr)
                wl_surface_destroy(surface);
        }

        wl_buffer* getTransparentBuffer()
        {
            if (transparentBuffer != nullptr)
                return transparentBuffer;

            constexpr size_t bufferSize = sizeof(uint32_t);
            const int fd = internal::createAnonymousFile();
            if (fd < 0 || ftruncate(fd, bufferSize) != 0)
            {
                if (fd >= 0)
                    close(fd);
                return nullptr;
            }
            // ftruncate zero-fills the new storage, yielding one transparent ARGB pixel.
            wl_shm_pool* pool = wl_shm_create_pool(owner.fPlatform.sharedMemory(), fd, bufferSize);
            transparentBuffer = pool != nullptr
                                    ? wl_shm_pool_create_buffer(pool, 0, 1, 1, bufferSize, WL_SHM_FORMAT_ARGB8888)
                                    : nullptr;
            if (pool != nullptr)
                wl_shm_pool_destroy(pool);
            close(fd);
            return transparentBuffer;
        }

        void releasePointerLock()
        {
            if (relativePointer != nullptr)
                zwp_relative_pointer_v1_destroy(relativePointer);
            if (lockedPointer != nullptr)
                zwp_locked_pointer_v1_destroy(lockedPointer);
            relativePointer = nullptr;
            lockedPointer = nullptr;
        }

        static void relativeMotion(void* data, zwp_relative_pointer_v1*, uint32_t, uint32_t, wl_fixed_t, wl_fixed_t,
                                   wl_fixed_t deltaX, wl_fixed_t deltaY)
        {
            static_cast<NativeState*>(data)->owner.handleRelativePointerMotion(wl_fixed_to_double(deltaX),
                                                                               wl_fixed_to_double(deltaY));
        }

        static void pointerLocked(void* data, zwp_locked_pointer_v1*)
        {
            static_cast<NativeState*>(data)->owner.handlePointerLockState(true);
        }

        static void pointerUnlocked(void* data, zwp_locked_pointer_v1*)
        {
            static_cast<NativeState*>(data)->owner.handlePointerLockState(false);
        }

        void releaseBuffer()
        {
            background.reset();
            backgroundSize = {};
            bufferReleased = true;
        }

        static void frameDone(void* data, wl_callback* callback, uint32_t)
        {
            auto& state = *static_cast<NativeState*>(data);
            if (state.frameCallback != callback)
                return;
            wl_callback_destroy(std::exchange(state.frameCallback, nullptr));
            std::ignore = state.owner.dispatchEvent(EventFramePresented{});
        }

        void releaseCaptionBuffer(CaptionBuffer* releasedBuffer)
        {
            releasedBuffer->busy = false;
            if (captionRepaintPending)
                owner.paintCaption();
        }

        bool ensureFrameCallback()
        {
            if (frameCallback == nullptr)
            {
                frameCallback = wl_surface_frame(surface);
                if (frameCallback == nullptr)
                    return false;
                static constexpr wl_callback_listener listener{.done = frameDone};
                wl_callback_add_listener(frameCallback, &listener, this);
            }
            return true;
        }

        void submitBitmap(PresentedBuffer& presented)
        {
            ensureFrameCallback();
            presented.busy = true;
            wl_surface_attach(surface, presented.storage.buffer, 0, 0);
            if (wl_surface_get_version(surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
                wl_surface_damage_buffer(surface, 0, 0, presented.width, presented.height);
            else
                wl_surface_damage(surface, 0, 0, owner.fSize.x, owner.fSize.y);
            wl_surface_commit(surface);
        }

        void releasePresentedBuffer(PresentedBuffer* releasedBuffer)
        {
            releasedBuffer->busy = false;
            if (pendingBitmap != nullptr)
                owner.presentPendingBitmap();
        }

        void retireUnusedBitmapBuffers(uint32_t width, uint32_t height)
        {
            std::erase_if(presentedBuffers, [&](const auto& buffer)
            {
                if (buffer->busy || buffer.get() == pendingBitmap ||
                    (buffer->width == width && buffer->height == height))
                    return false;
                buffer->detach();
                return true;
            });
        }

        bool createToplevelRole()
        {
            auto& platform = owner.fPlatform;
            shellSurface = xdg_wm_base_get_xdg_surface(platform.shell(), surface);
            toplevel = shellSurface ? xdg_surface_get_toplevel(shellSurface) : nullptr;
            if (!shellSurface || !toplevel)
                return false;
            static constexpr xdg_surface_listener surfaceListener{.configure = surfaceConfigure};
            static constexpr xdg_toplevel_listener toplevelListener{
                .configure = toplevelConfigure,
                .close = toplevelClose,
                .configure_bounds = toplevelConfigureBounds,
                .wm_capabilities = toplevelWmCapabilities,
            };
            xdg_surface_add_listener(shellSurface, &surfaceListener, this);
            xdg_toplevel_add_listener(toplevel, &toplevelListener, this);
            if (owner.fOwnerBackend != nullptr && owner.fOwnerBackend->fNativeState != nullptr)
                xdg_toplevel_set_parent(toplevel, owner.fOwnerBackend->fNativeState->toplevel);
            if (platform.decorationManager())
            {
                decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(platform.decorationManager(), toplevel);
                if (!decoration)
                    return false;
                decorationMode = internal::WaylandDecorationMode::Pending;
                static constexpr zxdg_toplevel_decoration_v1_listener decorationListener{
                    .configure = decorationConfigure};
                zxdg_toplevel_decoration_v1_add_listener(decoration, &decorationListener, this);
                const bool wantsCaption = (std::to_underlying(owner.fWindowStyles) &
                                           std::to_underlying(WindowStyle::Caption)) != 0;
                zxdg_toplevel_decoration_v1_set_mode(decoration, wantsCaption
                                                                     ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE
                                                                     : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
            }
            return true;
        }

        void releaseShellRole()
        {
            if (decoration)
                zxdg_toplevel_decoration_v1_destroy(decoration);
            if (toplevel)
                xdg_toplevel_destroy(toplevel);
            if (popup)
                xdg_popup_destroy(popup);
            if (shellSurface)
                xdg_surface_destroy(shellSurface);
            popup = nullptr;
            pendingPopupConfigure.reset();
            decoration = nullptr;
            toplevel = nullptr;
            shellSurface = nullptr;
            pendingToplevelConfigure.reset();
            configured = false;
            sizeMetricsPublished = false;
            owner.fIconApplied = false;
        }

        bool createPopupRole(const PopupPlacement& placement, xdg_surface* parent)
        {
            auto& platform = owner.fPlatform;
            if (parent == nullptr)
                return false;
            shellSurface = xdg_wm_base_get_xdg_surface(platform.shell(), surface);
            if (shellSurface == nullptr)
                return false;
            xdg_positioner* positioner = xdg_wm_base_create_positioner(platform.shell());
            if (positioner == nullptr)
                return false;

            const Point parentOffset = owner.fParentBackend != nullptr ? owner.fParentBackend->contentOffset()
                                                                       : Point{};
            configurePopupPositioner(positioner, placement, parentOffset);
            popup = xdg_surface_get_popup(shellSurface, parent, positioner);
            xdg_positioner_destroy(positioner);
            if (popup == nullptr)
                return false;

            static constexpr xdg_surface_listener surfaceListener{.configure = surfaceConfigure};
            static constexpr xdg_popup_listener popupListener{
                .configure = popupConfigure,
                .popup_done = popupDone,
                .repositioned = popupRepositioned,
            };
            xdg_surface_add_listener(shellSurface, &surfaceListener, this);
            xdg_popup_add_listener(popup, &popupListener, this);
            return true;
        }

        static void popupConfigure(void* data, xdg_popup*, int32_t, int32_t, int32_t width, int32_t height)
        {
            auto& state = *static_cast<NativeState*>(data);
            if (width > 0 && height > 0)
                state.pendingPopupConfigure = Size{width, height};
        }

        static void popupDone(void* data, xdg_popup*) { static_cast<NativeState*>(data)->owner.handlePopupDismissed(); }

        static void popupRepositioned(void*, xdg_popup*, uint32_t) {}

        static void surfaceConfigure(void* data, xdg_surface* surface, uint32_t serial)
        {
            auto& state = *static_cast<NativeState*>(data);
            WindowBackendWayland& owner = state.owner;
            const bool wasConfigured = state.configured;
            const Size previousSize = owner.fSize;
            const Size previousFramebuffer = owner.getFramebufferSize();
            const WindowShowState previousDisplayState = owner.fDisplayState;
            const bool previousFullscreen = owner.fFullScreen;
            xdg_surface_ack_configure(surface, serial);
            state.configured = true;
            if (state.pendingToplevelConfigure.has_value())
            {
                const ToplevelConfigure configure = *state.pendingToplevelConfigure;
                state.pendingToplevelConfigure.reset();
                owner.handleToplevelConfigure(configure.size, configure.maximized, configure.fullscreen,
                                              configure.resizing);
            }
            else if (state.pendingPopupConfigure.has_value())
            {
                const Size size = *state.pendingPopupConfigure;
                state.pendingPopupConfigure.reset();
                const bool resized = size != owner.fSize;
                owner.setSize(size);
                if (!resized)
                {
                    // The compositor echoed the requested popup size. Mirror the toplevel path so the first
                    // configure still publishes metrics and marks the client window configured.
                    const Size framebuffer = owner.getFramebufferSize();
                    state.sizeMetricsPublished = true;
                    std::ignore = owner.dispatchEvent(
                        EventClientAreaSizeChanged{{{size.x, size.y}, PixelSize{framebuffer.x, framebuffer.y}}});
                }
            }
            if (owner.fNativeState == nullptr)
                return;
            const bool surfaceChanged = !wasConfigured || previousSize != owner.fSize ||
                                        previousFramebuffer != owner.getFramebufferSize() ||
                                        previousDisplayState != owner.fDisplayState ||
                                        previousFullscreen != owner.fFullScreen;
            if (surfaceChanged && owner.fEraseBackground)
                owner.paintBackground();
            else if (surfaceChanged && previousSize == owner.fSize &&
                     previousFramebuffer == owner.getFramebufferSize())
                owner.dispatchEvent(EventPaint{});
            if (surfaceChanged && owner.fNativeState != nullptr)
                owner.paintCaption();
        }

        static void toplevelConfigure(void* data, xdg_toplevel*, int32_t width, int32_t height, wl_array* states)
        {
            auto& state = *static_cast<NativeState*>(data);

            bool maximized = false;
            bool fullscreen = false;
            bool resizing = false;
            const auto* item = static_cast<const uint32_t*>(states->data);
            const auto* end = item + states->size / sizeof(uint32_t);
            for (; item != end; ++item)
            {
                maximized |= *item == XDG_TOPLEVEL_STATE_MAXIMIZED;
                fullscreen |= *item == XDG_TOPLEVEL_STATE_FULLSCREEN;
                resizing |= *item == XDG_TOPLEVEL_STATE_RESIZING;
            }
            state.pendingToplevelConfigure = ToplevelConfigure{
                .size = {width, height},
                .maximized = maximized,
                .fullscreen = fullscreen,
                .resizing = resizing,
            };
        }

        static void toplevelClose(void* data, xdg_toplevel*)
        {
            auto& owner = static_cast<NativeState*>(data)->owner;
            if (owner.dispatchEvent(EventCloseRequested{}) == EventResponse::Unhandled)
            {
                std::ignore = owner.owner().Destroy();
            }
        }

        static void toplevelConfigureBounds(void*, xdg_toplevel*, int32_t, int32_t) {}
        static void toplevelWmCapabilities(void*, xdg_toplevel*, wl_array*) {}
        static void decorationConfigure(void* data, zxdg_toplevel_decoration_v1*, uint32_t mode)
        {
            auto& state = *static_cast<NativeState*>(data);
            state.decorationMode = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE
                                       ? internal::WaylandDecorationMode::ServerSide
                                       : internal::WaylandDecorationMode::ClientSide;
            WindowBackendWayland& owner = state.owner;
            owner.updateWindowGeometry();
            owner.paintBackground();
            owner.paintCaption();
            owner.updateChildInputRegions();
        }

        static void bufferRelease(void* data, wl_buffer*)
        {
            auto& state = *static_cast<NativeState*>(data);
            state.bufferReleased = true;
            if (state.repaintPending)
            {
                state.repaintPending = false;
                state.owner.paintBackground();
            }
        }

        static void surfaceEnter(void* data, wl_surface*, wl_output* output)
        {
            auto& state = *static_cast<NativeState*>(data);
            if (std::ranges::find(state.outputs, output) == state.outputs.end())
                state.outputs.push_back(output);
            state.owner.updateContentScale();
            state.owner.handleMonitorConfigurationChanged();
        }

        static void surfaceLeave(void* data, wl_surface*, wl_output* output)
        {
            auto& state = *static_cast<NativeState*>(data);
            std::erase(state.outputs, output);
            state.owner.updateContentScale();
            state.owner.handleMonitorConfigurationChanged();
        }

        static void preferredBufferScale(void* data, wl_surface*, int32_t scale)
        {
            auto& state = *static_cast<NativeState*>(data);
            state.preferredBufferScaleValue = std::max(scale, 1);
            state.owner.updateContentScale();
        }

        static void preferredBufferTransform(void*, wl_surface*, uint32_t) {}

        static void preferredScale(void* data, wp_fractional_scale_v1*, uint32_t scale)
        {
            static_cast<NativeState*>(data)->owner.setContentScale(static_cast<double>(scale) / 120.0);
        }

        WindowBackendWayland& owner;
        wl_surface* surface = nullptr;
        xdg_surface* shellSurface = nullptr;
        xdg_toplevel* toplevel = nullptr;
        xdg_popup* popup = nullptr;
        wl_subsurface* subsurface = nullptr;
        wl_surface* captionSurface = nullptr;
        wl_subsurface* captionSubsurface = nullptr;
        zxdg_toplevel_decoration_v1* decoration = nullptr;
        zwp_locked_pointer_v1* lockedPointer = nullptr;
        zwp_relative_pointer_v1* relativePointer = nullptr;
        internal::WaylandDecorationMode decorationMode = internal::WaylandDecorationMode::None;
        internal::MappedShmBuffer background;
        bool configured = false;
        bool interactiveResize = false;
        bool sizeMetricsPublished = false;
        bool bufferReleased = true;
        Size backgroundSize{};
        bool repaintPending = false;
        bool captionRepaintPending = false;
        // Borrows one idle entry in presentedBuffers; it has not been submitted to the compositor.
        PresentedBuffer* pendingBitmap = nullptr;
        PresentedBuffer* renderingBuffer = nullptr;
        std::optional<ToplevelConfigure> pendingToplevelConfigure;
        std::optional<Size> pendingPopupConfigure;
        std::vector<std::unique_ptr<CaptionBuffer>> captionBuffers;
        std::vector<std::shared_ptr<PresentedBuffer>> presentedBuffers;
        std::optional<CursorShape> frameCursorShape;
        std::optional<Rect> inputRect;
        int32_t captionWidth = 0;
        std::vector<wl_output*> outputs;
        double scale = 1.0;
        std::optional<int32_t> preferredBufferScaleValue;
        wp_fractional_scale_v1* fractionalScale = nullptr;
        wp_viewport* viewport = nullptr;
        wp_viewport* captionViewport = nullptr;
        wl_buffer* transparentBuffer = nullptr;
        wl_callback* frameCallback = nullptr;
    };

    WindowBackendWayland::WindowBackendWayland(Window& owner, internal::WaylandPlatformState& platform)
        : internal::IWindowBackend(owner), fPlatform(platform)
    {
    }

    WindowBackendWayland::~WindowBackendWayland()
    {
        destroy();
        if (auto* cursor = dynamic_cast<CursorBackendWayland*>(fCursor.get()); cursor != nullptr)
            cursor->detach(*this);
    }

    Result WindowBackendWayland::create(const internal::NativeWindowConfig& config)
    {
        if (fNativeState != nullptr)
        {
            return Result::AlreadyCreated;
        }

        auto& platform = fPlatform;
        if (!platform.isInitialized())
        {
            return Result::PlatformNotInitialized;
        }
        fOwnerBackend = dynamic_cast<WindowBackendWayland*>(config.owner);
        fTitle = config.title;
        fWindowStyles = config.styles;
        fPosition = config.position;
        fSize = config.size;
        fMinSize = config.minSize;
        fMaxSize = config.maxSize;
        fPopupPlacement = config.popup;
        fVisible = isPopup() ? false : config.visible;
        fAlwaysOnTop = config.alwaysOnTop;
        fTransparent = config.transparent;
        fEraseBackground = config.eraseBackground;
        fDisplayState = config.displayState;
        // A maximized startup still carries the saved windowed size in its config.
        if (fDisplayState == WindowShowState::Maximized)
            fRestoredClientSize = fSize;

        if (isPopup())
        {
            // An xdg_popup anchors to a parent xdg_surface role; subsurface children have none.
            if (fParentBackend == nullptr || fParentBackend->fNativeState == nullptr)
                return Result::InvalidState;
            if (fParentBackend->isChildWindow())
                return Result::NotSupported;
        }

        auto native = std::make_unique<NativeState>(*this);
        native->surface = wl_compositor_create_surface(platform.compositor());
        if (native->surface == nullptr)
        {
            return Result::Failure;
        }
        static constexpr wl_surface_listener surfaceListener{
            .enter = NativeState::surfaceEnter,
            .leave = NativeState::surfaceLeave,
            .preferred_buffer_scale = NativeState::preferredBufferScale,
            .preferred_buffer_transform = NativeState::preferredBufferTransform,
        };
        wl_surface_add_listener(native->surface, &surfaceListener, native.get());
        if (platform.fractionalScaleManager() != nullptr && platform.viewporter() != nullptr)
        {
            native->fractionalScale = wp_fractional_scale_manager_v1_get_fractional_scale(
                platform.fractionalScaleManager(), native->surface);
            native->viewport = wp_viewporter_get_viewport(platform.viewporter(), native->surface);
            if (native->fractionalScale == nullptr || native->viewport == nullptr)
                return Result::Failure;
            static constexpr wp_fractional_scale_v1_listener fractionalListener{
                .preferred_scale = NativeState::preferredScale,
            };
            wp_fractional_scale_v1_add_listener(native->fractionalScale, &fractionalListener, native.get());
        }

        if (isChildWindow())
        {
            const Result result = createSubsurface(*native);
            if (result != Result::Success)
                return result;
        }
        else if (!isPopup())
        {
            if (!native->createToplevelRole())
                return Result::Failure;

            if (captionMode() == internal::WaylandCaptionMode::Detached)
            {
                native->captionSurface = wl_compositor_create_surface(platform.compositor());
                if (native->captionSurface != nullptr && platform.viewporter() != nullptr)
                {
                    native->captionViewport = wp_viewporter_get_viewport(platform.viewporter(), native->captionSurface);
                    if (native->captionViewport == nullptr)
                        return Result::Failure;
                }
                native->captionSubsurface = native->captionSurface != nullptr
                                                ? wl_subcompositor_get_subsurface(platform.subcompositor(),
                                                                                  native->captionSurface,
                                                                                  native->surface)
                                                : nullptr;
                if (native->captionSurface == nullptr || native->captionSubsurface == nullptr)
                    return Result::Failure;
                wl_subsurface_set_position(native->captionSubsurface, 0, -internal::waylandCaptionHeight);
                wl_subsurface_set_desync(native->captionSubsurface);
            }
        }

        fNativeState = std::move(native);
        platform.registerWindow(fNativeState->surface, *this);
        if (fNativeState->captionSurface != nullptr)
            platform.registerWindow(fNativeState->captionSurface, *this, internal::WaylandSurfaceRole::Caption);

        if (fNativeState->decoration)
            setWindowStyles(fWindowStyles);

        if (fWindowIcon && !isPopup())
        {
            const auto result = applyWindowIcon(fWindowIcon.get());
            if (result != Result::Success)
            {
                destroy();
                return result;
            }
        }

        if (isChildWindow())
        {
            updateSubsurfacePosition();
            updateSubsurfaceInputRegion();
            if (fVisible)
            {
                if (fEraseBackground)
                    paintBackground();
                else
                    dispatchEvent(EventPaint{});
            }
            else
            {
                wl_surface_commit(fNativeState->surface);
            }
            wl_surface_commit(fParentBackend->fNativeState->surface);
        }
        else if (!isPopup())
        {
            setTitle(fTitle);
            if (!fAppId.empty())
                setAppId(fAppId);
            setMinMaxSize(fMinSize, fMaxSize);
            setDisplayState(fDisplayState);
            wl_surface_commit(fNativeState->surface);
        }
        // Popups create their role and map on the first show().
        if (isPopup() && config.visible)
            show();
        return Result::Success;
    }

    void WindowBackendWayland::destroy()
    {
        fFrameResizeActive = false;
        setChildrenSynchronized(false);
        fModalInputDepth = 0;
        fIconApplied = false;
        fWindowIcon.reset();
        if (fParentBackend != nullptr)
        {
            std::erase(fParentBackend->fChildBackends, this);
            fParentBackend = nullptr;
        }
        for (WindowBackendWayland* child : fChildBackends)
            child->fParentBackend = nullptr;
        fChildBackends.clear();

        if (fNativeState == nullptr)
        {
            return;
        }

        std::ignore = setPointerLocked(false);
        auto native = std::move(fNativeState);
        if (native->captionSurface != nullptr)
            fPlatform.unregisterWindow(native->captionSurface);
        fPlatform.unregisterWindow(native->surface);
        fVisible = false;
        native.reset();
        dispatchEvent(EventWindowDestroyed{});
    }

    void WindowBackendWayland::show()
    {
        if (fNativeState != nullptr && !fVisible)
        {
            if (isPopup())
            {
                if (fNativeState->popup == nullptr)
                {
                    xdg_surface* parentSurface = fParentBackend != nullptr && fParentBackend->fNativeState != nullptr
                                                     ? fParentBackend->fNativeState->shellSurface
                                                     : nullptr;
                    if (parentSurface == nullptr || !fNativeState->createPopupRole(*fPopupPlacement, parentSurface))
                    {
                        fNativeState->releaseShellRole();
                        internal::PlatformContextAccess::Fail(fPlatform.context(), ENOMEM, "xdg popup creation");
                        return;
                    }
                }
                fVisible = true;
                updateWindowGeometry();
                // The empty commit maps the popup and starts its configure handshake; the grab follows so the
                // compositor dismisses the popup on outside interaction.
                wl_surface_commit(fNativeState->surface);
                grabPopup();
                return;
            }
            if (!isChildWindow() && !fNativeState->toplevel)
            {
                if (fPlatform.hasHostWindowFrame())
                {
                    // WSLg rapid remaps can remain unconfigured without a server roundtrip.
                    // Use a private queue so this synchronization cannot run application callbacks.
                    std::unique_ptr<wl_event_queue, decltype(&wl_event_queue_destroy)> queue(
                        wl_display_create_queue(fPlatform.display()), wl_event_queue_destroy);
                    if (!queue || wl_display_roundtrip_queue(fPlatform.display(), queue.get()) < 0)
                    {
                        const int error = queue ? wl_display_get_error(fPlatform.display()) : ENOMEM;
                        queue.reset();
                        internal::PlatformContextAccess::Fail(fPlatform.context(), error ? error : EIO,
                                                              "Wayland host-frame remap synchronization");
                        return;
                    }
                }
                if (!fNativeState->createToplevelRole())
                {
                    fNativeState->releaseShellRole();
                    internal::PlatformContextAccess::Fail(fPlatform.context(), ENOMEM, "xdg toplevel remap");
                    return;
                }
                if (fNativeState->decoration)
                    setWindowStyles(fWindowStyles);
            }
            fVisible = true;
            if (isChildWindow())
            {
                if (fNativeState->viewport == nullptr &&
                    wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
                    wl_surface_set_buffer_scale(fNativeState->surface,
                                                std::max(1, static_cast<int32_t>(std::lround(fNativeState->scale))));
                fNativeState->inputRect.reset();
                updateSubsurfacePosition();
                updateSubsurfaceInputRegion();
                wl_surface_commit(fParentBackend->fNativeState->surface);
            }
            else if (!fNativeState->configured)
            {
                // Unmapping discards the xdg_toplevel attributes. Restore the role
                // state before the initial empty commit requests a new configure.
                setTitle(fTitle);
                if (!fAppId.empty())
                    setAppId(fAppId);
                setMinMaxSize(fMinSize, fMaxSize);
                setFullScreenState(fFullScreenState);
                setDisplayState(fDisplayState);
                if (fWindowIcon)
                    std::ignore = applyWindowIcon(fWindowIcon.get());
            }
            updateWindowGeometry();
            if (fNativeState->configured)
            {
                if (fEraseBackground)
                    paintBackground();
                else
                    dispatchEvent(EventPaint{});
                paintCaption();
            }
            else
            {
                wl_surface_commit(fNativeState->surface);
            }
        }
    }

    void WindowBackendWayland::hide()
    {
        fClientClicks.Reset();
        fCaptionClicks.Reset();
        if (fNativeState != nullptr && fVisible)
        {
            fVisible = false;
            fNativeState->pendingBitmap = nullptr;
            if (auto* callback = std::exchange(fNativeState->frameCallback, nullptr))
                wl_callback_destroy(callback);
            if (isPopup())
            {
                // Releasing the role unmaps the popup outright. A null-buffer commit would instead leave a
                // compositor popup_done in flight, and a direct show() would race that dismissal.
                fNativeState->releaseShellRole();
                return;
            }
            const bool hostFramedChild = fNativeState->subsurface != nullptr && fPlatform.hasHostWindowFrame();
            // WSLg keeps the last host buffer visible after a null-buffer commit. Keep the borrowed wl_surface
            // stable, but replace its visible content and input with one transparent pixel until show().
            wl_buffer* transparent = hostFramedChild ? fNativeState->getTransparentBuffer() : nullptr;
            if (transparent != nullptr && fNativeState->viewport != nullptr)
                wp_viewport_set_destination(fNativeState->viewport, 1, 1);
            else if (transparent != nullptr &&
                     wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
                wl_surface_set_buffer_scale(fNativeState->surface, 1);
            wl_surface_attach(fNativeState->surface, transparent, 0, 0);
            if (transparent != nullptr)
                wl_surface_damage(fNativeState->surface, 0, 0, 1, 1);
            if (!hostFramedChild)
                wl_surface_commit(fNativeState->surface);
            if (fNativeState->captionSurface != nullptr)
            {
                wl_surface_attach(fNativeState->captionSurface, nullptr, 0, 0);
                wl_surface_commit(fNativeState->captionSurface);
            }
            if (hostFramedChild)
            {
                fNativeState->inputRect.reset();
                updateSubsurfaceInputRegion();
                wl_surface_commit(fParentBackend->fNativeState->surface);
            }
            if (!isChildWindow() && !isPopup())
            {
                // Recreate only the private xdg role on show. This starts a fresh configure
                // handshake on compositors which do not reconfigure an existing unmapped role.
                // The borrowed wl_surface and its renderer/buffer resources remain stable.
                fNativeState->releaseShellRole();
                endResizeSynchronization();
            }
        }
    }

    bool WindowBackendWayland::isConfigured() const
    {
        return fNativeState != nullptr && fNativeState->configured;
    }

    bool WindowBackendWayland::getVisible() const
    {
        return fVisible;
    }

    void WindowBackendWayland::setDisplayState(WindowShowState state)
    {
        if (state == WindowShowState::Maximized && fDisplayState == WindowShowState::Restored && !fFullScreen &&
            !fRestoredClientSize.has_value())
        {
            fRestoredClientSize = fSize;
        }
        fDisplayState = state;
        updateChildInputRegions();
        if (fNativeState == nullptr || fNativeState->toplevel == nullptr)
        {
            return;
        }

        switch (state)
        {
            case WindowShowState::Minimized:
                xdg_toplevel_set_minimized(fNativeState->toplevel);
                break;
            case WindowShowState::Maximized:
                xdg_toplevel_set_maximized(fNativeState->toplevel);
                break;
            case WindowShowState::Restored:
                xdg_toplevel_unset_maximized(fNativeState->toplevel);
                break;
        }
    }

    void WindowBackendWayland::maximize()
    {
        // Send the complete desired state; a previous compositor configure can still be in flight.
        setFullScreenState(internal::FullScreenState::Windowed);
        setDisplayState(WindowShowState::Maximized);
    }

    WindowShowState WindowBackendWayland::getDisplayState() const
    {
        return fDisplayState;
    }

    void WindowBackendWayland::setTitle(const LWS::string_type& title)
    {
        const bool titleChanged = title != fTitle;
        fTitle = title;
        if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
        {
            xdg_toplevel_set_title(fNativeState->toplevel, fTitle.c_str());
        }
        if (titleChanged)
            paintCaption();
    }

    LWS::string_type WindowBackendWayland::getTitle() const
    {
        return fTitle;
    }
    Result WindowBackendWayland::setWindowIcon(std::shared_ptr<const Bitmap> icon, bool reuseResource)
    {
        if (icon && reuseResource && fWindowIcon && fIconApplied)
            return Result::Success;
        const auto result = applyWindowIcon(icon.get());
        if (result == Result::Success)
            fWindowIcon = std::move(icon);
        return result;
    }
    Result WindowBackendWayland::applyWindowIcon(const Bitmap* bitmap)
    {
    #ifdef LWS_HAS_TOPLEVEL_ICON
        auto& platform = fPlatform;
        if (!platform.iconManager())
            return Result::NotSupported;
        if (!bitmap && !fIconApplied)
            return Result::Success;
        // Retain pre-create and hidden top-level updates until a role exists again.
        if (!fNativeState || (!isChildWindow() && !fNativeState->toplevel))
            return Result::Success;
        if (!fNativeState->toplevel)
            return Result::NotSupported;
        if (!bitmap)
        {
            xdg_toplevel_icon_manager_v1_set_icon(platform.iconManager(), fNativeState->toplevel, nullptr);
            wl_surface_commit(fNativeState->surface);
            fIconApplied = false;
            return Result::Success;
        }
        using Buffer = internal::MappedShmBuffer;
        try
        {
            // Buffers are immutable and never receive release events for icons.
            std::vector<std::unique_ptr<Buffer>> buffers;
            using Icon = std::unique_ptr<xdg_toplevel_icon_v1, decltype(&xdg_toplevel_icon_v1_destroy)>;
            Icon icon(xdg_toplevel_icon_manager_v1_create_icon(platform.iconManager()), xdg_toplevel_icon_v1_destroy);
            if (!icon)
                return Result::Failure;
            auto sizes = platform.iconSizes();
            if (sizes.empty())
                sizes = {32, 64, 128};
            for (int size : sizes)
            {
                auto buffer = std::make_unique<Buffer>();
                if (!buffer->create(platform.sharedMemory(), size, size))
                    return Result::Failure;
                internal::ScaleIcon(*bitmap, size, {static_cast<std::byte*>(buffer->mapping), buffer->mappingSize});
                buffers.push_back(std::move(buffer));
                xdg_toplevel_icon_v1_add_buffer(icon.get(), buffers.back()->buffer, 1);
            }
            xdg_toplevel_icon_manager_v1_set_icon(platform.iconManager(), fNativeState->toplevel, icon.get());
            wl_surface_commit(fNativeState->surface);
            fIconApplied = true;
            // Declaration order destroys the icon before its referenced buffers.
            return Result::Success;
        }
        catch (const std::exception&)
        {
            return Result::Failure;
        }
    #else
        return Result::NotSupported;
    #endif
    }
    void WindowBackendWayland::setPosition(Point position)
    {
        if (isChildWindow())
        {
            fPosition = position;
            updateSubsurfacePosition();
            updateSubsurfaceInputRegion();
        }
    }
    Point WindowBackendWayland::getPosition() const
    {
        return isChildWindow() ? fPosition : Point{};
    }

    void WindowBackendWayland::setSize(Size size)
    {
        if (size.x > 0 && size.y > 0 && size != fSize)
        {
            fSize = size;
            if (fPopupPlacement.has_value())
                fPopupPlacement->size = {size.x, size.y};
            if (fNativeState != nullptr)
                fNativeState->pendingBitmap = nullptr;
            updateWindowGeometry();
            const bool geometryOnlyChildCommit = isChildWindow() && !fEraseBackground &&
                                                 fNativeState != nullptr && fNativeState->surface != nullptr;
            // Stage viewport size and input region, then commit the child once. A synchronized
            // subsurface applies both changes on the next parent commit, even when it reuses its buffer.
            updateSubsurfaceInputRegion(!geometryOnlyChildCommit);
            if (geometryOnlyChildCommit)
                wl_surface_commit(fNativeState->surface);
            paintBackground();
            paintCaption();
            if (fNativeState != nullptr && fNativeState->configured)
            {
                const Size framebuffer = getFramebufferSize();
                fNativeState->sizeMetricsPublished = true;
                std::ignore = dispatchEvent(
                    EventClientAreaSizeChanged{{{fSize.x, fSize.y}, PixelSize{framebuffer.x, framebuffer.y}}});
            }
            updateChildInputRegions();
        }
    }

    Size WindowBackendWayland::getClientSize() const
    {
        return fSize;
    }
    Size WindowBackendWayland::getFramebufferSize() const
    {
        const double scale = fNativeState != nullptr ? fNativeState->scale : 1.0;
        const double width = std::ceil(fSize.x * scale);
        const double height = std::ceil(fSize.y * scale);
        if (width > std::numeric_limits<int32_t>::max() || height > std::numeric_limits<int32_t>::max())
            return {};
        return {static_cast<int32_t>(width), static_cast<int32_t>(height)};
    }
    void WindowBackendWayland::setPlacement(const internal::NativeWindowPlacement& placement)
    {
        const bool positionChanged = isChildWindow() && placement.position != fPosition;
        const bool sizeChanged = placement.size.x > 0 && placement.size.y > 0 && placement.size != fSize;
        if (positionChanged)
        {
            fPosition = placement.position;
            updateSubsurfacePosition();
        }
        setSize(placement.size);
        if (positionChanged && !sizeChanged)
            updateSubsurfaceInputRegion();
    }

    void WindowBackendWayland::setMinMaxSize(Size minSize, Size maxSize)
    {
        fMinSize = minSize;
        fMaxSize = maxSize;
        if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
        {
            xdg_toplevel_set_min_size(fNativeState->toplevel, std::max(minSize.x, 0), std::max(minSize.y, 0));
            xdg_toplevel_set_max_size(fNativeState->toplevel, std::max(maxSize.x, 0), std::max(maxSize.y, 0));
        }
    }

    Size WindowBackendWayland::getMinSize() const
    {
        return fMinSize;
    }
    Size WindowBackendWayland::getMaxSize() const
    {
        return fMaxSize;
    }

    void WindowBackendWayland::setWindowStyles(WindowStyle styles)
    {
        fWindowStyles = styles;
        updateChildInputRegions();
        if (fNativeState != nullptr && fNativeState->decoration != nullptr)
        {
            const bool wantsCaption = (std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::Caption)) !=
                                      0;
            if (wantsCaption)
            {
                zxdg_toplevel_decoration_v1_set_mode(fNativeState->decoration,
                                                     ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
            }
            else
            {
                zxdg_toplevel_decoration_v1_set_mode(fNativeState->decoration,
                                                     ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
            }
        }
        updateWindowGeometry();
        paintBackground();
        paintCaption();
    }

    WindowStyle WindowBackendWayland::getWindowStyles() const
    {
        return fWindowStyles;
    }
    Result WindowBackendWayland::requestActivation()
    {
        if (fNativeState == nullptr || fNativeState->toplevel == nullptr)
            return Result::InvalidState;
        return fPlatform.requestActivation(fNativeState->surface);
    }
    Result WindowBackendWayland::requestActivation(std::string_view activationToken)
    {
        if (activationToken.empty())
            return requestActivation();
        if (fNativeState == nullptr || fNativeState->toplevel == nullptr)
            return Result::InvalidState;
        return fPlatform.requestActivation(fNativeState->surface, activationToken);
    }
    bool WindowBackendWayland::isInFocus() const
    {
        return fFocused;
    }
    void WindowBackendWayland::setAlwaysOnTop(bool onTop)
    {
        fAlwaysOnTop = onTop;
    }
    bool WindowBackendWayland::getAlwaysOnTop() const
    {
        return fAlwaysOnTop;
    }

    void WindowBackendWayland::setTransparent(bool transparent)
    {
        if (fTransparent != transparent)
        {
            fTransparent = transparent;
            paintBackground();
        }
    }

    bool WindowBackendWayland::getTransparent() const
    {
        return fTransparent;
    }

    void WindowBackendWayland::setBackgroundColor(LLUtils::Color color)
    {
        fBackgroundColor = color;
        paintBackground();
    }

    void WindowBackendWayland::setEraseBackground(bool erase)
    {
        fEraseBackground = erase;
    }
    bool WindowBackendWayland::getEraseBackground() const
    {
        return fEraseBackground;
    }

    void WindowBackendWayland::handleToplevelConfigure(Size size, bool maximized, bool fullscreen, bool resizing)
    {
        const Size previousSize = fSize;
        updateContentScale();
        if (fNativeState == nullptr)
            return;
        const WindowShowState displayState = maximized ? WindowShowState::Maximized : WindowShowState::Restored;
        const bool displayStateChanged = displayState != fDisplayState;
        const bool constrained = fullscreen || maximized;
        if (constrained && !fFullScreen && fDisplayState == WindowShowState::Restored &&
            !fRestoredClientSize.has_value())
        {
            fRestoredClientSize = fSize;
        }
        fDisplayState = displayState;

        fFullScreen = fullscreen;
        if (fullscreen)
            fFullScreenState = internal::FullScreenState::SingleScreen;
        else if (fFullScreenState != internal::FullScreenState::None)
            fFullScreenState = internal::FullScreenState::Windowed;
        const bool hasConfiguredSize = size.x > 0 && size.y > 0;
        if (!constrained && fRestoredClientSize.has_value() && !hasConfiguredSize)
        {
            // xdg-shell allows the compositor to omit restored dimensions. Keep the last windowed client size so the
            // constrained buffer size does not become the client's fallback.
            fSize = *fRestoredClientSize;
        }
        else if (hasConfiguredSize)
        {
            const bool captionVisible = showsClientSideDecorations() || showsDetachedCaption();
            fSize = {size.x, size.y - (captionVisible ? internal::waylandCaptionHeight : 0)};
            fSize.y = std::max(fSize.y, 1);
        }
        if (!constrained)
            fRestoredClientSize.reset();

        updateWindowGeometry();
        // xdg-shell can pause or end a drag without changing the size.
        const bool wasResizing = fNativeState->interactiveResize;
        if (resizing && !wasResizing)
        {
            fNativeState->interactiveResize = true;
            setChildrenSynchronized(true);
            std::ignore = dispatchEvent(EventResizeStarted{});
            if (fNativeState == nullptr)
                return;
        }
        if (displayStateChanged)
            std::ignore = dispatchEvent(EventShowStateChanged{displayState});
        if (fNativeState != nullptr && fNativeState->configured &&
            (!fNativeState->sizeMetricsPublished || fSize != previousSize))
        {
            const Size framebuffer = getFramebufferSize();
            fNativeState->sizeMetricsPublished = true;
            std::ignore = dispatchEvent(
                EventClientAreaSizeChanged{{{fSize.x, fSize.y}, PixelSize{framebuffer.x, framebuffer.y}}});
        }
        updateChildInputRegions();
        if (!resizing && wasResizing)
            endResizeSynchronization();
    }

    void WindowBackendWayland::setFullScreenState(internal::FullScreenState state)
    {
        const bool fullscreen = state != internal::FullScreenState::None &&
                                state != internal::FullScreenState::Windowed;
        if (fullscreen && !fFullScreen && !fRestoredClientSize.has_value())
            fRestoredClientSize = fSize;
        fFullScreenState = state;
        fFullScreen = fullscreen;
        updateChildInputRegions();
        updateWindowGeometry();
        if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
        {
            if (fFullScreen)
            {
                xdg_toplevel_set_fullscreen(fNativeState->toplevel, nullptr);
                paintBackground();
                paintCaption();
            }
            else
            {
                xdg_toplevel_unset_fullscreen(fNativeState->toplevel);
            }
        }
    }

    internal::FullScreenState WindowBackendWayland::getFullScreenState() const
    {
        return fFullScreenState;
    }

    bool WindowBackendWayland::isMouseInClientRect() const
    {
        return fMouseInside;
    }
    Point WindowBackendWayland::getMousePosition() const
    {
        return fMousePosition;
    }
    Result WindowBackendWayland::beginWindowDrag(WindowDragOperation operation)
    {
        if (operation != WindowDragOperation::Move && operation != WindowDragOperation::ResizeNearest)
            return Result::NotSupported;
        if (fNativeState == nullptr || fNativeState->toplevel == nullptr)
            return Result::InvalidState;
        auto& platform = fPlatform;
        if (platform.seat() == nullptr || platform.pointerButtonSerial() == 0)
            return Result::InvalidState;
        if (operation == WindowDragOperation::Move)
        {
            platform.beginCompositorInteractiveGrab();
            xdg_toplevel_move(fNativeState->toplevel, platform.seat(), platform.pointerButtonSerial());
        }
        else
        {
            if (!fMouseInside)
                return Result::InvalidState;
            if (!canResize())
                return Result::NotSupported;

            const std::array corners{Point{0, 0}, Point{fSize.x, 0}, fSize, Point{0, fSize.y}};
            constexpr std::array edges{internal::WaylandResizeEdge::TopLeft, internal::WaylandResizeEdge::TopRight,
                                       internal::WaylandResizeEdge::BottomRight,
                                       internal::WaylandResizeEdge::BottomLeft};
            const auto distanceSquared = [&](Point corner)
            {
                const int64_t dx = static_cast<int64_t>(fMousePosition.x) - corner.x;
                const int64_t dy = static_cast<int64_t>(fMousePosition.y) - corner.y;
                return dx * dx + dy * dy;
            };
            size_t nearest = 0;
            for (size_t index = 1; index < corners.size(); ++index)
            {
                if (distanceSquared(corners[index]) < distanceSquared(corners[nearest]))
                    nearest = index;
            }
            platform.beginCompositorInteractiveGrab();
            xdg_toplevel_resize(fNativeState->toplevel, platform.seat(), platform.pointerButtonSerial(),
                                static_cast<xdg_toplevel_resize_edge>(std::to_underlying(edges[nearest])));
        }
        return Result::Success;
    }
    Result WindowBackendWayland::setPointerLocked(bool locked)
    {
        if (fNativeState == nullptr)
            return Result::NotCreated;
        if (locked == fPointerLockRequested)
            return Result::Success;

        auto& platform = fPlatform;
        if (locked && (platform.pointer() == nullptr || platform.pointerConstraints() == nullptr ||
                       platform.relativePointerManager() == nullptr))
            return Result::NotSupported;

        const bool wasActive = fPointerLockActive;
        fPointerLockRequested = locked;
        fPointerLockActive = false;
        fRelativeRemainderX = 0.0;
        fRelativeRemainderY = 0.0;
        fNativeState->releasePointerLock();
        if (locked)
        {
            // KWin activates pointer constraints on the toplevel surface. Keep relative motion
            // and the lock lifetime on the canvas that received the pan gesture.
            const auto* lockTarget = this;
            while (lockTarget->isChildWindow() && lockTarget->fParentBackend->fNativeState != nullptr)
                lockTarget = lockTarget->fParentBackend;
            fNativeState->lockedPointer = zwp_pointer_constraints_v1_lock_pointer(
                platform.pointerConstraints(), lockTarget->fNativeState->surface, platform.pointer(), nullptr,
                ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
            fNativeState->relativePointer = zwp_relative_pointer_manager_v1_get_relative_pointer(
                platform.relativePointerManager(), platform.pointer());
            if (fNativeState->lockedPointer == nullptr || fNativeState->relativePointer == nullptr)
            {
                fNativeState->releasePointerLock();
                fPointerLockRequested = false;
                return Result::Failure;
            }
            static constexpr zwp_locked_pointer_v1_listener lockListener{
                .locked = NativeState::pointerLocked,
                .unlocked = NativeState::pointerUnlocked,
            };
            static constexpr zwp_relative_pointer_v1_listener relativeListener{
                .relative_motion = NativeState::relativeMotion,
            };
            zwp_locked_pointer_v1_add_listener(fNativeState->lockedPointer, &lockListener, fNativeState.get());
            zwp_relative_pointer_v1_add_listener(fNativeState->relativePointer, &relativeListener, fNativeState.get());
        }
        else if (wasActive)
        {
            applyClientCursor();
        }
        return Result::Success;
    }
    void WindowBackendWayland::setCursor(std::shared_ptr<internal::ICursorBackend> cursor)
    {
        if (auto* previous = dynamic_cast<CursorBackendWayland*>(fCursor.get()); previous != nullptr)
            previous->detach(*this);
        fCursor = std::move(cursor);
        if (auto* current = dynamic_cast<CursorBackendWayland*>(fCursor.get()); current != nullptr)
            current->attach(*this);
        if (fNativeState != nullptr && fNativeState->frameCursorShape.has_value())
            fPlatform.applyCursor(*this, *fNativeState->frameCursorShape, nullptr, {}, true);
        else
            applyClientCursor();
    }

    uintptr_t WindowBackendWayland::getCurrentMonitorHandle() const
    {
        if (fNativeState != nullptr && !fNativeState->outputs.empty())
            return reinterpret_cast<uintptr_t>(fNativeState->outputs.back());
        return fPlatform.GetPrimaryMonitor(false).handle;
    }

    void WindowBackendWayland::setParent(internal::IWindowBackend* parent)
    {
        if (fParentBackend != nullptr)
            std::erase(fParentBackend->fChildBackends, this);
        fParentBackend = dynamic_cast<WindowBackendWayland*>(parent);
        if (fParentBackend != nullptr)
            fParentBackend->fChildBackends.push_back(this);
        if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
        {
            xdg_toplevel_set_parent(fNativeState->toplevel,
                                    fParentBackend != nullptr && fParentBackend->fNativeState != nullptr
                                        ? fParentBackend->fNativeState->toplevel
                                        : nullptr);
        }
        updateSubsurfacePosition();
        updateSubsurfaceInputRegion();
    }

    Result WindowBackendWayland::enableDragAndDrop(bool enable)
    {
        auto& platform = fPlatform;
        if (!platform.isInitialized())
            return Result::PlatformNotInitialized;
        if (enable && !platform.supportsDragAndDrop())
            return Result::NotSupported;
        fDragAndDropEnabled = enable;
        return Result::Success;
    }

    Result WindowBackendWayland::beginFileDrag(const std::filesystem::path& path, const internal::DragPreview* preview)
    {
        if (fNativeState == nullptr)
            return Result::NotCreated;
        return fPlatform.dataDevice().beginFileDrag(*this, path, preview);
    }

    Result WindowBackendWayland::repositionPopup(const PopupPlacement& placement)
    {
        if (!isPopup() || fNativeState == nullptr)
            return Result::InvalidState;
        if (fNativeState->popup == nullptr)
        {
            fPopupPlacement = placement;
            return Result::Success;
        }
        if (xdg_popup_get_version(fNativeState->popup) < XDG_POPUP_REPOSITION_SINCE_VERSION)
            return Result::NotSupported;

        std::unique_ptr<xdg_positioner, decltype(&xdg_positioner_destroy)> positioner(
            xdg_wm_base_create_positioner(fPlatform.shell()), xdg_positioner_destroy);
        if (!positioner)
            return Result::Failure;
        const Point parentOffset = fParentBackend != nullptr ? fParentBackend->contentOffset() : Point{};
        configurePopupPositioner(positioner.get(), placement, parentOffset);
        if (++fPopupRepositionToken == 0)
            ++fPopupRepositionToken;
        xdg_popup_reposition(fNativeState->popup, positioner.get(), fPopupRepositionToken);
        fPopupPlacement = placement;
        return Result::Success;
    }

    std::expected<BitmapBufferLease, Result> WindowBackendWayland::acquireBitmapBuffer(Size pixelSize)
    {
        if (fNativeState == nullptr)
            return std::unexpected(Result::NotCreated);
        if (!fVisible || !fNativeState->configured)
            return std::unexpected(Result::InvalidState);
        const Size framebuffer = getFramebufferSize();
        if (pixelSize != framebuffer)
            return std::unexpected(Result::InvalidArgument);
        if (pixelSize.x <= 0 || pixelSize.y <= 0 ||
            static_cast<uint64_t>(pixelSize.x) * static_cast<uint64_t>(pixelSize.y) * 4U >
                static_cast<uint64_t>(std::numeric_limits<int32_t>::max()))
            return std::unexpected(Result::Failure);

        auto& buffers = fNativeState->presentedBuffers;
        fNativeState->renderingBuffer = nullptr;
        fNativeState->retireUnusedBitmapBuffers(pixelSize.x, pixelSize.y);
        auto available = std::ranges::find_if(
            buffers, [&](const auto& buffer)
            {
                return !buffer->busy && buffer.get() != fNativeState->pendingBitmap &&
                       buffer->width == static_cast<uint32_t>(pixelSize.x) &&
                       buffer->height == static_cast<uint32_t>(pixelSize.y);
            });
        std::shared_ptr<NativeState::PresentedBuffer> selected;
        if (available != buffers.end())
            selected = *available;
        else
        {
            auto buffer = std::make_shared<NativeState::PresentedBuffer>(*fNativeState);
            if (!buffer->storage.create(fPlatform.sharedMemory(), pixelSize.x, pixelSize.y))
                return std::unexpected(Result::Failure);
            buffer->width = static_cast<uint32_t>(pixelSize.x);
            buffer->height = static_cast<uint32_t>(pixelSize.y);
            static constexpr wl_buffer_listener bufferListener{.release = NativeState::PresentedBuffer::released};
            wl_buffer_add_listener(buffer->storage.buffer, &bufferListener, buffer.get());
            selected = buffer;
            buffers.push_back(std::move(buffer));
        }
        fNativeState->renderingBuffer = selected.get();
        auto* pixels = static_cast<std::byte*>(selected->storage.mapping);
        const auto size = selected->storage.mappingSize;
        return BitmapBufferLease{std::shared_ptr<std::byte>(std::move(selected), pixels), size};
    }

    Result WindowBackendWayland::requestFrame()
    {
        if (!fNativeState || !fVisible || !fNativeState->configured)
            return Result::InvalidState;
        if (fNativeState->frameCallback != nullptr)
            return Result::Success;
        if (!fNativeState->ensureFrameCallback())
            return Result::Failure;
        wl_surface_commit(fNativeState->surface);
        return Result::Success;
    }

    bool WindowBackendWayland::hasPendingFrame() const
    {
        return fNativeState != nullptr && fNativeState->frameCallback != nullptr;
    }

    Result WindowBackendWayland::presentBitmap(const BitmapBuffer& bitmap)
    {
        if (fNativeState == nullptr)
            return Result::NotCreated;
        if (!fVisible || !fNativeState->configured)
            return Result::InvalidState;
        const Size framebuffer = getFramebufferSize();
        if (framebuffer.x <= 0 || framebuffer.y <= 0 || framebuffer.x > std::numeric_limits<int32_t>::max() / 4)
            return Result::Failure;
        const auto layout = internal::validateBitmapBuffer(bitmap);
        const size_t tightPitch = static_cast<size_t>(framebuffer.x) * 4U;
        if (!layout.has_value() || bitmap.format != BitmapPixelFormat::Bgra8Premultiplied ||
            bitmap.rowOrder != BitmapRowOrder::TopDown || bitmap.width != static_cast<uint32_t>(framebuffer.x) ||
            bitmap.height != static_cast<uint32_t>(framebuffer.y) || layout->rowPitch != tightPitch)
        {
            return Result::Failure;
        }

        const size_t bufferSize = tightPitch * bitmap.height;
        auto& presentedBuffers = fNativeState->presentedBuffers;
        fNativeState->pendingBitmap = nullptr;
        NativeState::PresentedBuffer* presented = std::exchange(fNativeState->renderingBuffer, nullptr);
        const bool directBuffer = presented != nullptr && !presented->busy &&
                                  presented->width == bitmap.width && presented->height == bitmap.height &&
                                  presented->storage.mapping == bitmap.pixels.data();
        if (!directBuffer)
        {
            presented = nullptr;
            fNativeState->retireUnusedBitmapBuffers(bitmap.width, bitmap.height);
            const auto available = std::ranges::find_if(
                presentedBuffers, [&](const auto& buffer)
                {
                    return !buffer->busy && buffer.get() != fNativeState->pendingBitmap &&
                           buffer->width == bitmap.width && buffer->height == bitmap.height;
                });
            if (available != presentedBuffers.end())
                presented = available->get();
            else
            {
                auto newPresented = std::make_shared<NativeState::PresentedBuffer>(*fNativeState);
                if (!newPresented->storage.create(fPlatform.sharedMemory(), framebuffer.x, framebuffer.y))
                    return Result::Failure;
                newPresented->width = bitmap.width;
                newPresented->height = bitmap.height;
                static constexpr wl_buffer_listener bufferListener{.release = NativeState::PresentedBuffer::released};
                wl_buffer_add_listener(newPresented->storage.buffer, &bufferListener, newPresented.get());
                presented = newPresented.get();
                presentedBuffers.push_back(std::move(newPresented));
            }
        }

        // CanvasWayland can draw directly into this compositor-owned shared memory. Other callers
        // keep the copying path and may reuse their source pixels as soon as this call returns.
        if (!directBuffer)
            std::memcpy(presented->storage.mapping, bitmap.pixels.data(), bufferSize);
        // Up to three busy buffers plus one idle pending buffer; repeated paints reuse that idle entry.
        constexpr int maxSubmittedBuffers = 3;
        const auto submitted = std::ranges::count_if(presentedBuffers, [](const auto& buffer) { return buffer->busy; });
        if (submitted >= maxSubmittedBuffers)
            fNativeState->pendingBitmap = presented;
        else
            fNativeState->submitBitmap(*presented);
        return Result::Success;
    }

    void WindowBackendWayland::presentPendingBitmap()
    {
        auto* pending = std::exchange(fNativeState->pendingBitmap, nullptr);
        const Size framebuffer = getFramebufferSize();
        if (!fVisible || !fNativeState->configured || framebuffer.x <= 0 || framebuffer.y <= 0 ||
            pending->width != static_cast<uint32_t>(framebuffer.x) ||
            pending->height != static_cast<uint32_t>(framebuffer.y))
        {
            return;
        }
        fNativeState->submitBitmap(*pending);
    }

    Handle WindowBackendWayland::getHandle() const
    {
        return reinterpret_cast<Handle>(surface());
    }

    void* WindowBackendWayland::surface() const
    {
        return fNativeState != nullptr ? fNativeState->surface : nullptr;
    }

    void WindowBackendWayland::handlePointerEnter(Point position, internal::WaylandSurfaceRole surfaceRole)
    {
        const internal::WaylandFrameHit hit = frameHit(position, surfaceRole);
        fMouseInside = hit.action == internal::WaylandFrameAction::Client;
        fMousePosition = position - contentOffset();
        if (hit.action == internal::WaylandFrameAction::Client)
            applyClientCursor();
        else
            applyFrameCursor(hit);
    }

    void WindowBackendWayland::handlePointerLeave()
    {
        // Button release can already report a leave outside the surface; emit it only once.
        const bool wasInside = std::exchange(fMouseInside, false);
        fFrameResizeActive = false;
        if (fNativeState != nullptr)
            fNativeState->frameCursorShape.reset();
        const bool captured = std::exchange(fClientPointerButtons, 0) != 0;
        auto* platform = &fPlatform;
        auto* nativeSurface = static_cast<wl_surface*>(surface());
        if (captured)
            std::ignore = dispatchEvent(EventMouseCaptureLost{});
        // Capture-loss callbacks may destroy the backend or establish new pointer focus.
        if (auto* window = platform->findWindow(nativeSurface); wasInside && window && !window->fMouseInside)
            window->dispatchEvent(EventMouseLeave{});
    }

    void WindowBackendWayland::handlePointerCaptureLost()
    {
        if (std::exchange(fClientPointerButtons, 0) != 0)
            dispatchEvent(EventMouseCaptureLost{});
    }

    void WindowBackendWayland::handlePointerMotion(Point position, Point delta,
                                                   internal::WaylandSurfaceRole surfaceRole)
    {
        if (fPointerLockActive)
            return;
        fMousePosition = position;
        const internal::WaylandFrameHit hit = frameHit(position, surfaceRole);
        applyFrameCursor(hit);
        if (hit.action != internal::WaylandFrameAction::Client && !fClientPointerButtons)
        {
            if (std::exchange(fMouseInside, false))
                dispatchEvent(EventMouseLeave{});
            return;
        }
        fMouseInside = hit.action == internal::WaylandFrameAction::Client;
        position -= contentOffset();
        fMousePosition = position;
        dispatchEvent(EventMouseMove{position, delta});
    }

    std::optional<Point> WindowBackendWayland::pointerOffsetTo(const WindowBackendWayland& target,
                                                               internal::WaylandSurfaceRole from,
                                                               internal::WaylandSurfaceRole to) const
    {
        const auto locate = [](const WindowBackendWayland* window, internal::WaylandSurfaceRole role)
        {
            Point origin{0, role == internal::WaylandSurfaceRole::Caption ? -internal::waylandCaptionHeight : 0};
            while (window->isChildWindow())
            {
                origin += window->fPosition + window->fParentBackend->contentOffset();
                window = window->fParentBackend;
            }
            return std::pair{window, origin};
        };
        const auto [sourceRoot, sourceOrigin] = locate(this, from);
        const auto [targetRoot, targetOrigin] = locate(&target, to);
        if (sourceRoot != targetRoot)
            return std::nullopt;
        return sourceOrigin - targetOrigin;
    }

    void WindowBackendWayland::handlePointerLockState(bool active)
    {
        if (fPointerLockActive == active)
            return;
        fPointerLockActive = active;
        fRelativeRemainderX = 0.0;
        fRelativeRemainderY = 0.0;
        if (fNativeState != nullptr)
        {
            if (active)
                applyCursor(CursorShape::Arrow, false);
            else
                applyClientCursor();
        }
    }

    void WindowBackendWayland::handleRelativePointerMotion(double deltaX, double deltaY)
    {
        if (!fPointerLockActive)
            return;
        fRelativeRemainderX += deltaX;
        fRelativeRemainderY += deltaY;
        const Point delta{static_cast<int32_t>(fRelativeRemainderX), static_cast<int32_t>(fRelativeRemainderY)};
        fRelativeRemainderX -= delta.x;
        fRelativeRemainderY -= delta.y;
        if (delta != Point{})
            dispatchEvent(EventMouseMove{fMousePosition, delta});
    }

    void WindowBackendWayland::handlePointerButton(MouseButton button, bool pressed, Point position,
                                                   internal::WaylandSurfaceRole surfaceRole, uint32_t time)
    {
        if (inputBlocked())
            return;
        const internal::WaylandFrameHit hit = frameHit(position, surfaceRole);
        if (!pressed && button == MouseButton::Left && std::exchange(fFrameResizeActive, false))
        {
            // The compositor may reset the cursor after interactive resize; reapply it at button release because
            // some compositors do not send another pointer-enter or motion while the pointer stays on the border.
            applyFrameCursor(hit, true);
            return;
        }
        if (hit.action != internal::WaylandFrameAction::Client && !fClientPointerButtons)
        {
            if (button == MouseButton::Left && pressed)
            {
                if (hit.action != internal::WaylandFrameAction::Move)
                    fCaptionClicks.Reset();
                switch (hit.action)
                {
                    case internal::WaylandFrameAction::Close:
                        if (dispatchEvent(EventCloseRequested{}) == EventResponse::Unhandled)
                            std::ignore = owner().Destroy();
                        break;
                    case internal::WaylandFrameAction::Move:
                    {
                        if (isCaptionDoubleClick(time, position))
                        {
                            setDisplayState(fDisplayState == WindowShowState::Maximized ? WindowShowState::Restored
                                                                                        : WindowShowState::Maximized);
                        }
                        else if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
                        {
                            auto& platform = fPlatform;
                            platform.beginCompositorInteractiveGrab();
                            xdg_toplevel_move(fNativeState->toplevel, platform.seat(), platform.pointerButtonSerial());
                        }
                        break;
                    }
                    case internal::WaylandFrameAction::Resize:
                        fFrameResizeActive = beginResize(hit.edge);
                        break;
                    case internal::WaylandFrameAction::Client:
                        break;
                }
            }
            return;
        }

        if (button == MouseButton::Left && pressed)
            fCaptionClicks.Reset();
        const uint32_t bit = uint32_t{1} << static_cast<unsigned>(button);
        if (pressed)
            fClientPointerButtons |= bit;
        else
            fClientPointerButtons &= ~bit;
        fMouseInside = hit.action == internal::WaylandFrameAction::Client;
        const bool leave = !pressed && !fClientPointerButtons && !fMouseInside;
        auto* platform = &fPlatform;
        auto* nativeSurface = static_cast<wl_surface*>(surface());
        position -= contentOffset();
        fMousePosition = position;
        const unsigned clicks = pressed ? fClientClicks.Press(button, time, position) : 1U;
        dispatchEvent(EventMouseButton{button, pressed, position, clicks});
        if (leave)
            if (auto* window = platform->findWindow(nativeSurface);
                window && !window->fMouseInside && !window->fClientPointerButtons)
                window->dispatchEvent(EventMouseLeave{});
    }

    bool WindowBackendWayland::isCaptionDoubleClick(uint32_t time, Point position)
    {
        return fCaptionClicks.Press(MouseButton::Left, time, position) == 2;
    }

    void WindowBackendWayland::handlePointerWheel(int32_t delta, Point position,
                                                  internal::WaylandSurfaceRole surfaceRole)
    {
        if (surfaceRole != internal::WaylandSurfaceRole::Content || inputBlocked() ||
            frameHit(position, surfaceRole).action != internal::WaylandFrameAction::Client)
            return;
        dispatchEvent(EventMouseWheel{delta, position - contentOffset()});
    }

    void WindowBackendWayland::handleKeyboardFocus(bool focused)
    {
        if (fFocused != focused)
        {
            fFocused = focused;
            if (!focused)
            {
                fClientPointerButtons = 0;
                fClientClicks.Reset();
                fCaptionClicks.Reset();
            }
            dispatchEvent(focused ? AnyEvent{EventFocusGained{}} : AnyEvent{EventFocusLost{}});
        }
    }

    void WindowBackendWayland::handleKey(KeyCode key, bool pressed, bool repeat)
    {
        if (key != KeyCode::Unknown)
        {
            dispatchEvent(pressed ? AnyEvent{EventKeyDown{key, repeat}} : AnyEvent{EventKeyUp{key}});
        }
    }

    void WindowBackendWayland::handleText(std::string text)
    {
        if (!text.empty())
            std::ignore = dispatchEvent(EventTextInput{std::move(text)});
    }
    EventResponse WindowBackendWayland::dispatchEvent(const AnyEvent& event)
    {
        if (inputBlocked() &&
            (std::holds_alternative<EventKeyDown>(event) || std::holds_alternative<EventKeyUp>(event) ||
             std::holds_alternative<EventTextInput>(event) || std::holds_alternative<EventMouseButton>(event) ||
             std::holds_alternative<EventMouseWheel>(event) || std::holds_alternative<EventMouseMove>(event) ||
             std::holds_alternative<EventCloseRequested>(event)))
            return EventResponse::Handled;
        return internal::IWindowBackend::dispatchEvent(event);
    }

    void WindowBackendWayland::setAppId(const std::string& appId)
    {
        fAppId = appId;
        if (fNativeState != nullptr && fNativeState->toplevel != nullptr)
            xdg_toplevel_set_app_id(fNativeState->toplevel, fAppId.c_str());
    }

    wl_display* WindowBackendWayland::display() const
    {
        return fPlatform.display();
    }

    double WindowBackendWayland::contentScale() const
    {
        return fNativeState != nullptr ? fNativeState->scale : 1.0;
    }

    WindowBackendWayland* WindowBackendWayland::dragDropTarget()
    {
        WindowBackendWayland* window = this;
        while (window != nullptr && !window->fDragAndDropEnabled)
            window = window->fParentBackend;
        return window;
    }

    void WindowBackendWayland::applyCursor(CursorShape shape, bool visible)
    {
        if (fNativeState == nullptr || !fNativeState->frameCursorShape.has_value())
        {
            const auto* cursor = dynamic_cast<CursorBackendWayland*>(fCursor.get());
            fPlatform.applyCursor(*this, shape, cursor ? cursor->fCustomBitmap.get() : nullptr,
                                  cursor ? cursor->fHotspot : Point{}, visible);
        }
    }

    void WindowBackendWayland::applyClientCursor()
    {
        if (auto* waylandCursor = dynamic_cast<CursorBackendWayland*>(fCursor.get()); waylandCursor != nullptr)
            waylandCursor->apply();
        else
            fPlatform.applyCursor(*this, CursorShape::Arrow, nullptr, {}, true);
    }

    void WindowBackendWayland::applyFrameCursor(const internal::WaylandFrameHit& hit, bool force)
    {
        if (fNativeState == nullptr)
            return;

        std::optional<CursorShape> shape;
        switch (hit.edge)
        {
            case internal::WaylandResizeEdge::Top:
            case internal::WaylandResizeEdge::Bottom:
                shape = CursorShape::SizeNS;
                break;
            case internal::WaylandResizeEdge::Left:
            case internal::WaylandResizeEdge::Right:
                shape = CursorShape::SizeEW;
                break;
            case internal::WaylandResizeEdge::TopLeft:
            case internal::WaylandResizeEdge::BottomRight:
                shape = CursorShape::SizeNWSE;
                break;
            case internal::WaylandResizeEdge::TopRight:
            case internal::WaylandResizeEdge::BottomLeft:
                shape = CursorShape::SizeNESW;
                break;
            case internal::WaylandResizeEdge::None:
                if (hit.action != internal::WaylandFrameAction::Client)
                    shape = CursorShape::Arrow;
                break;
        }

        if (shape.has_value())
        {
            if (fNativeState->frameCursorShape != shape || force)
            {
                fNativeState->frameCursorShape = shape;
                fPlatform.applyCursor(*this, *shape, nullptr, {}, true);
            }
        }
        else if (fNativeState->frameCursorShape.has_value())
        {
            fNativeState->frameCursorShape.reset();
            applyClientCursor();
        }
        else if (force)
            applyClientCursor();
    }

    bool WindowBackendWayland::beginResize(internal::WaylandResizeEdge edge)
    {
        if (edge == internal::WaylandResizeEdge::None || !canResize())
            return false;

        auto& platform = fPlatform;
        if (platform.seat() == nullptr || platform.pointerButtonSerial() == 0)
            return false;

        platform.beginCompositorInteractiveGrab();
        xdg_toplevel_resize(fNativeState->toplevel, platform.seat(), platform.pointerButtonSerial(),
                            static_cast<xdg_toplevel_resize_edge>(std::to_underlying(edge)));
        return true;
    }

    bool WindowBackendWayland::canResize() const
    {
        return fNativeState != nullptr && fNativeState->toplevel != nullptr &&
               internal::isWaylandResizeEnabled(fWindowStyles, fDisplayState, fFullScreen, isChildWindow());
    }

    Result WindowBackendWayland::createSubsurface(NativeState& nativeState)
    {
        auto& platform = fPlatform;
        if (platform.subcompositor() == nullptr)
            return Result::NotSupported;
        if (fParentBackend == nullptr || fParentBackend->fNativeState == nullptr)
            return Result::InvalidState;

        nativeState.subsurface = wl_subcompositor_get_subsurface(platform.subcompositor(), nativeState.surface,
                                                                 fParentBackend->fNativeState->surface);
        if (nativeState.subsurface == nullptr)
            return Result::Failure;
        // A new subsurface starts synchronized. Match children that already belong to this resize.
        if (!fParentBackend->fNativeState->interactiveResize)
            wl_subsurface_set_desync(nativeState.subsurface);
        nativeState.configured = true;
        return Result::Success;
    }

    Point WindowBackendWayland::contentOffset() const
    {
        return {0, showsClientSideDecorations() ? internal::waylandCaptionHeight : 0};
    }

    internal::WaylandCaptionMode WindowBackendWayland::captionMode() const
    {
        const bool captionStyle = (std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::Caption)) != 0;
        return internal::waylandCaptionMode(isChildWindow(), fPlatform.hasHostWindowFrame(), decorationMode(),
                                            captionStyle);
    }

    internal::WaylandDecorationMode WindowBackendWayland::decorationMode() const
    {
        if (fNativeState != nullptr && fNativeState->decoration != nullptr)
            return fNativeState->decorationMode;
        return fPlatform.decorationManager() == nullptr ? internal::WaylandDecorationMode::None
                                                        : internal::WaylandDecorationMode::Pending;
    }

    internal::WaylandFrameHit WindowBackendWayland::frameHit(Point position,
                                                             internal::WaylandSurfaceRole surfaceRole) const
    {
        const auto decoration = decorationMode();
        const bool captionStyle = (std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::Caption)) != 0;
        const auto caption = internal::waylandCaptionMode(isChildWindow(), fPlatform.hasHostWindowFrame(), decoration,
                                                          captionStyle);
        const bool clientDecorations = !fFullScreen && caption == internal::WaylandCaptionMode::ClientSide;
        const bool detachedCaption = !fFullScreen && caption == internal::WaylandCaptionMode::Detached;
        const bool onCaption = surfaceRole == internal::WaylandSurfaceRole::Caption;
        if (onCaption && !detachedCaption)
            return {};

        const Size surfaceSize = onCaption ? Size{fNativeState->captionWidth, internal::waylandCaptionHeight}
                                           : Size{fSize.x,
                                                  fSize.y + (clientDecorations ? internal::waylandCaptionHeight : 0)};
        const bool closeButton = (std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::CloseButton)) !=
                                 0;
        return internal::waylandFrameHit(position, surfaceSize,
                                         {
                                             .surface = surfaceRole,
                                             .clientDecorations = clientDecorations,
                                             .detachedCaption = detachedCaption,
                                             .closeButton = closeButton,
                                             .resizeEnabled = canResize() &&
                                                              decoration != internal::WaylandDecorationMode::ServerSide,
                                         });
    }

    bool WindowBackendWayland::isChildWindow() const
    {
        return fParentBackend != nullptr && !isPopup();
    }

    void WindowBackendWayland::grabPopup()
    {
        if (fNativeState == nullptr || fNativeState->popup == nullptr)
            return;
        auto& platform = fPlatform;
        if (platform.seat() == nullptr || xdg_popup_get_version(fNativeState->popup) < XDG_POPUP_GRAB_SINCE_VERSION)
            return;
        // Only a pointer-button serial is a grab the compositor accepts; menus opened from the keyboard stay
        // application-closed instead of risking a protocol error from a rejected serial.
        const uint32_t serial = platform.pointerButtonSerial();
        if (serial == 0)
            return;
        xdg_popup_grab(fNativeState->popup, platform.seat(), serial);
    }

    void WindowBackendWayland::handlePopupDismissed()
    {
        if (fNativeState == nullptr)
            return;
        // The popup role is inert after popup_done; release it before any further surface commit.
        fNativeState->releaseShellRole();
        dispatchEvent(EventPopupDismissed{});
        destroy();
    }

    void WindowBackendWayland::updateSubsurfacePosition()
    {
        if (fNativeState != nullptr && fNativeState->subsurface != nullptr)
        {
            const Point parentOffset = fParentBackend != nullptr ? fParentBackend->contentOffset() : Point{};
            wl_subsurface_set_position(fNativeState->subsurface, fPosition.x + parentOffset.x,
                                       fPosition.y + parentOffset.y);
        }
    }

    void WindowBackendWayland::setChildrenSynchronized(bool synchronized)
    {
        if (fNativeState == nullptr)
            return;
        const auto setMode = [synchronized](wl_subsurface* surface)
        {
            if (surface == nullptr)
                return;
            if (synchronized)
                wl_subsurface_set_sync(surface);
            else
                wl_subsurface_set_desync(surface);
        };
        setMode(fNativeState->captionSubsurface);
        for (WindowBackendWayland* child : fChildBackends)
            if (child != nullptr && child->fNativeState != nullptr)
                setMode(child->fNativeState->subsurface);
    }

    void WindowBackendWayland::endResizeSynchronization()
    {
        if (fNativeState == nullptr || !std::exchange(fNativeState->interactiveResize, false))
            return;
        setChildrenSynchronized(false);
        // Apply the desynchronized mode promptly even if the UI has no pending repaint.
        if (fNativeState->surface != nullptr)
        {
            wl_surface_commit(fNativeState->surface);
            (void)wl_display_flush(fPlatform.display());
        }
        std::ignore = dispatchEvent(EventResizeEnded{});
    }

    void WindowBackendWayland::updateSubsurfaceInputRegion(bool commit)
    {
        if (fNativeState == nullptr || fNativeState->subsurface == nullptr)
            return;

        // Any resizable parent with client-managed edges needs those edge hits to reach its toplevel surface,
        // including border-only windows without a caption. Restrict only child input, never its visible area.
        const bool preserveParentResizeFrame = fParentBackend != nullptr && fParentBackend->canResize() &&
                                               fParentBackend->decorationMode() !=
                                                   internal::WaylandDecorationMode::ServerSide;
        const Size parentSize = fParentBackend != nullptr ? fParentBackend->fSize : Size{};
        const Rect inputRect = fVisible ? internal::waylandChildInputRect(fPosition, fSize, parentSize,
                                                                          preserveParentResizeFrame)
                                        : Rect{};
        const Point topLeft = inputRect.GetCorner(LLUtils::TopLeft);
        const Point bottomRight = inputRect.GetCorner(LLUtils::BottomRight);
        if (fNativeState->inputRect.has_value() && fNativeState->inputRect->GetCorner(LLUtils::TopLeft) == topLeft &&
            fNativeState->inputRect->GetCorner(LLUtils::BottomRight) == bottomRight)
        {
            return;
        }

        wl_region* region = wl_compositor_create_region(fPlatform.compositor());
        if (region == nullptr)
            return;
        if (!inputRect.IsEmpty())
            wl_region_add(region, topLeft.x, topLeft.y, inputRect.GetWidth(), inputRect.GetHeight());
        wl_surface_set_input_region(fNativeState->surface, region);
        wl_region_destroy(region);
        if (commit)
            wl_surface_commit(fNativeState->surface);
        fNativeState->inputRect = inputRect;
    }

    void WindowBackendWayland::updateChildInputRegions()
    {
        for (WindowBackendWayland* child : fChildBackends)
            child->updateSubsurfaceInputRegion();
    }

    bool WindowBackendWayland::showsClientSideDecorations() const
    {
        return !fFullScreen && captionMode() == internal::WaylandCaptionMode::ClientSide;
    }

    bool WindowBackendWayland::showsDetachedCaption() const
    {
        return !fFullScreen && captionMode() == internal::WaylandCaptionMode::Detached;
    }

    void WindowBackendWayland::updateWindowGeometry()
    {
        if (fNativeState == nullptr || fSize.x <= 0 || fSize.y <= 0)
            return;

        if (fSize.y > std::numeric_limits<int32_t>::max() - internal::waylandCaptionHeight)
            return;
        const int32_t contentCaptionHeight = showsClientSideDecorations() ? internal::waylandCaptionHeight : 0;
        if (fNativeState->viewport != nullptr)
            wp_viewport_set_destination(fNativeState->viewport, fSize.x, fSize.y + contentCaptionHeight);
        if (fNativeState->captionViewport != nullptr)
            wp_viewport_set_destination(fNativeState->captionViewport, fSize.x, internal::waylandCaptionHeight);
        if (fNativeState->shellSurface != nullptr)
        {
            const bool detachedCaptionVisible = fVisible && showsDetachedCaption();
            const int32_t captionHeight = detachedCaptionVisible ? internal::waylandCaptionHeight
                                                                 : contentCaptionHeight;
            xdg_surface_set_window_geometry(fNativeState->shellSurface, 0,
                                            detachedCaptionVisible ? -internal::waylandCaptionHeight : 0, fSize.x,
                                            fSize.y + captionHeight);
        }
    }

    void WindowBackendWayland::handleOutputChange(wl_output* output, bool removed)
    {
        if (fNativeState == nullptr || std::ranges::find(fNativeState->outputs, output) == fNativeState->outputs.end())
            return;
        if (removed)
            std::erase(fNativeState->outputs, output);
        updateContentScale();
    }

    void WindowBackendWayland::handleMonitorConfigurationChanged()
    {
        if (fNativeState != nullptr)
            std::ignore = dispatchEvent(EventMonitorConfigurationChanged{});
    }

    void WindowBackendWayland::updateContentScale()
    {
        if (fNativeState == nullptr || fNativeState->fractionalScale != nullptr ||
            wl_surface_get_version(fNativeState->surface) < WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
            return;
        int32_t scale = fNativeState->preferredBufferScaleValue.value_or(1);
        if (!fNativeState->preferredBufferScaleValue.has_value())
        {
            for (wl_output* output : fNativeState->outputs)
                scale = std::max(scale, fPlatform.outputScale(output));
        }
        setContentScale(static_cast<double>(scale));
    }

    void WindowBackendWayland::setContentScale(double scale)
    {
        if (fNativeState == nullptr || !std::isfinite(scale) || scale <= 0.0 || scale == fNativeState->scale)
            return;
        fNativeState->scale = scale;
        if (wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
        {
            const int32_t bufferScale = fNativeState->viewport != nullptr
                                            ? 1
                                            : std::max(1, static_cast<int32_t>(std::lround(scale)));
            wl_surface_set_buffer_scale(fNativeState->surface, bufferScale);
        }
        if (fNativeState->captionSurface != nullptr &&
            wl_surface_get_version(fNativeState->captionSurface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
        {
            const int32_t bufferScale = fNativeState->captionViewport != nullptr
                                            ? 1
                                            : std::max(1, static_cast<int32_t>(std::lround(scale)));
            wl_surface_set_buffer_scale(fNativeState->captionSurface, bufferScale);
        }
        updateWindowGeometry();
        if (fPointerLockActive)
            fPlatform.applyCursor(*this, CursorShape::Arrow, nullptr, {}, false);
        else if (fNativeState->frameCursorShape.has_value())
            fPlatform.applyCursor(*this, *fNativeState->frameCursorShape, nullptr, {}, true);
        else
            applyClientCursor();
        // Size events establish public readiness; keep preconfigure scale updates local.
        if (fNativeState->configured)
        {
            const Size framebuffer = getFramebufferSize();
            fNativeState->sizeMetricsPublished = true;
            std::ignore = dispatchEvent(
                EventClientAreaSizeChanged{{{fSize.x, fSize.y}, PixelSize{framebuffer.x, framebuffer.y}}});
        }
        if (fNativeState != nullptr && fVisible && fNativeState->configured)
        {
            paintBackground();
            paintCaption();
        }
    }

    void WindowBackendWayland::paintBackground()
    {
        if (fNativeState == nullptr || !fVisible || !fNativeState->configured || !fEraseBackground || fSize.x <= 0 ||
            fSize.y <= 0)
        {
            return;
        }
        if (!fNativeState->bufferReleased)
        {
            fNativeState->repaintPending = true;
            return;
        }

        constexpr size_t bytesPerPixel = 4;
        const double scale = fNativeState->scale;
        const double scaledWidth = std::ceil(fSize.x * scale);
        const double scaledHeight = std::ceil(
            (static_cast<double>(fSize.y) + (showsClientSideDecorations() ? internal::waylandCaptionHeight : 0)) *
            scale);
        if (scaledWidth > std::numeric_limits<int32_t>::max() || scaledHeight > std::numeric_limits<int32_t>::max())
            return;
        const size_t width = static_cast<size_t>(scaledWidth);
        const int32_t bufferHeight = static_cast<int32_t>(scaledHeight);
        const size_t height = static_cast<size_t>(bufferHeight);
        if (width > std::numeric_limits<size_t>::max() / bytesPerPixel / height)
        {
            return;
        }
        const size_t stride = width * bytesPerPixel;
        const size_t bufferSize = stride * height;
        if (bufferSize > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
        {
            return;
        }

        void* mapping = fNativeState->background.mapping;
        wl_buffer* buffer = fNativeState->background.buffer;
        const Size dimensions{static_cast<int32_t>(width), bufferHeight};
        if (buffer == nullptr || fNativeState->backgroundSize != dimensions)
        {
            fNativeState->releaseBuffer();
            if (!fNativeState->background.create(fPlatform.sharedMemory(), dimensions.x, dimensions.y))
                return;
            buffer = fNativeState->background.buffer;
            mapping = fNativeState->background.mapping;
            fNativeState->backgroundSize = dimensions;
            static constexpr wl_buffer_listener bufferListener{.release = NativeState::bufferRelease};
            wl_buffer_add_listener(buffer, &bufferListener, fNativeState.get());
        }

        const uint32_t alpha = fTransparent ? fBackgroundColor.A() : 0xffU;
        const uint32_t pixel = alpha << 24U | static_cast<uint32_t>(fBackgroundColor.R()) << 16U |
                               static_cast<uint32_t>(fBackgroundColor.G()) << 8U | fBackgroundColor.B();
        std::fill_n(static_cast<uint32_t*>(mapping), width * height, pixel);
        if (showsClientSideDecorations())
        {
            auto* pixels = static_cast<uint32_t*>(mapping);
            constexpr uint32_t captionColor = 0xff303030U;
            const int32_t captionHeight = static_cast<int32_t>(std::lround(internal::waylandCaptionHeight * scale));
            std::fill_n(pixels, width * captionHeight, captionColor);
            if ((std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::CloseButton)) != 0)
            {
                const int32_t closeLeft = static_cast<int32_t>(
                    std::lround(std::max(fSize.x - internal::waylandCloseButtonWidth, 0) * scale));
                internal::renderCaptionCloseButton({pixels, width * captionHeight}, static_cast<int32_t>(width),
                                                   captionHeight, closeLeft, scale);
            }
        }
        fNativeState->bufferReleased = false;
        wl_surface_attach(fNativeState->surface, buffer, 0, 0);
        if (wl_surface_get_version(fNativeState->surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
        {
            wl_surface_damage_buffer(fNativeState->surface, 0, 0, static_cast<int32_t>(width), bufferHeight);
        }
        else
        {
            wl_surface_damage(fNativeState->surface, 0, 0, fSize.x, bufferHeight);
        }
        wl_surface_commit(fNativeState->surface);
        dispatchEvent(EventPaint{});
    }

    void WindowBackendWayland::paintCaption()
    {
        if (fNativeState == nullptr || fNativeState->captionSurface == nullptr ||
            fNativeState->shellSurface == nullptr || !fNativeState->configured)
        {
            return;
        }

        const bool visible = fVisible && showsDetachedCaption() && fSize.x > 0;
        if (!visible)
        {
            fNativeState->captionRepaintPending = false;
            wl_surface_attach(fNativeState->captionSurface, nullptr, 0, 0);
            wl_surface_commit(fNativeState->captionSurface);
            fNativeState->captionWidth = 0;
            return;
        }

        constexpr size_t bytesPerPixel = 4;
        const double scale = fNativeState->scale;
        const double scaledWidth = std::ceil(fSize.x * scale);
        const double scaledHeight = std::ceil(internal::waylandCaptionHeight * scale);
        if (scaledWidth > std::numeric_limits<int32_t>::max() || scaledHeight > std::numeric_limits<int32_t>::max() ||
            scaledWidth * bytesPerPixel * scaledHeight > std::numeric_limits<int32_t>::max())
            return;
        const size_t width = static_cast<size_t>(scaledWidth);
        const int32_t captionHeight = static_cast<int32_t>(scaledHeight);
        const Size dimensions{static_cast<int32_t>(width), captionHeight};
        auto& buffers = fNativeState->captionBuffers;
        std::erase_if(buffers, [&](const auto& buffer) { return !buffer->busy && buffer->size != dimensions; });
        const auto available = std::ranges::find_if(buffers, [](const auto& buffer) { return !buffer->busy; });
        // Two compositor-owned captions are enough; coalesce further paints until either is released.
        if (available == buffers.end() && buffers.size() >= 2)
        {
            fNativeState->captionRepaintPending = true;
            return;
        }
        fNativeState->captionRepaintPending = false;
        NativeState::CaptionBuffer* caption = nullptr;
        if (available != buffers.end())
            caption = available->get();
        else
        {
            auto created = std::make_unique<NativeState::CaptionBuffer>(*fNativeState);
            if (!created->storage.create(fPlatform.sharedMemory(), dimensions.x, dimensions.y))
                return;
            created->size = dimensions;
            static constexpr wl_buffer_listener bufferListener{.release = NativeState::CaptionBuffer::released};
            wl_buffer_add_listener(created->storage.buffer, &bufferListener, created.get());
            caption = created.get();
            buffers.push_back(std::move(created));
        }
        auto* buffer = caption->storage.buffer;
        auto* mapping = caption->storage.mapping;
        auto* pixels = static_cast<uint32_t*>(mapping);
        constexpr uint32_t captionColor = 0xff303030U;
        std::fill_n(pixels, width * captionHeight, captionColor);
        const bool closeButton = (std::to_underlying(fWindowStyles) & std::to_underlying(WindowStyle::CloseButton)) !=
                                 0;
        const int32_t titleRight = static_cast<int32_t>(
            std::lround((closeButton ? std::max(fSize.x - internal::waylandCloseButtonWidth, 0) : fSize.x) * scale));
        internal::renderCaptionTitle({pixels, width * captionHeight}, static_cast<int32_t>(width), captionHeight,
                                     fTitle, titleRight, scale);
        if (closeButton)
        {
            const int32_t closeLeft = static_cast<int32_t>(
                std::lround(std::max(fSize.x - internal::waylandCloseButtonWidth, 0) * scale));
            internal::renderCaptionCloseButton({pixels, width * captionHeight}, static_cast<int32_t>(width),
                                               captionHeight, closeLeft, scale);
        }

        caption->busy = true;
        wl_surface_attach(fNativeState->captionSurface, buffer, 0, 0);
        if (wl_surface_get_version(fNativeState->captionSurface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
            wl_surface_damage_buffer(fNativeState->captionSurface, 0, 0, static_cast<int32_t>(width), captionHeight);
        else
            wl_surface_damage(fNativeState->captionSurface, 0, 0, fSize.x, internal::waylandCaptionHeight);
        wl_surface_commit(fNativeState->captionSurface);
        fNativeState->captionWidth = fSize.x;
    }
}  // namespace LWS

#endif
