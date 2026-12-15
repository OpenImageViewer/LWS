#pragma once

#ifdef LWS_PLATFORM_WAYLAND

    #include <LWS/Platform.hpp>

    #include "../../internal/PlatformBackend.hpp"

    #include "WaylandDataDeviceController.hpp"
    #include "WaylandOutputManager.hpp"
    #include "WaylandSeatController.hpp"
    #include "WindowFrame.hpp"

    #include <cstdint>
    #include <string_view>
    #include <unordered_map>
    #include <vector>

    #include <wayland-client.h>
    #include <xdg-decoration-client-protocol.h>
    #include <xdg-shell-client-protocol.h>
    #include <pointer-constraints-client-protocol.h>
    #include <relative-pointer-client-protocol.h>
    #include <fractional-scale-v1-client-protocol.h>
    #include <viewporter-client-protocol.h>
    #ifdef LWS_HAS_CURSOR_SHAPE
        #include <cursor-shape-v1-client-protocol.h>
    #endif
    #ifdef LWS_HAS_XDG_ACTIVATION
        #include <xdg-activation-v1-client-protocol.h>
    #endif

namespace LWS
{
    class WindowBackendWayland;
}
struct xdg_toplevel_icon_manager_v1;
struct wp_cursor_shape_manager_v1;
struct xdg_activation_v1;

namespace LWS::internal
{
    struct WaylandWindowRegistration
    {
        WindowBackendWayland* window = nullptr;
        WaylandSurfaceRole role = WaylandSurfaceRole::Content;
    };

    class WaylandPlatformState final : public PlatformBackend
    {
      public:

        explicit WaylandPlatformState(PlatformContext& context);
        ~WaylandPlatformState() override;

        Result Initialize() override;
        void Shutdown() override;
        [[nodiscard]] bool isInitialized() const;
        LoopResult RunMessageLoop(PlatformContext& context) override;
        [[nodiscard]] LoopResult ProcessMessages(PlatformContext& context) override;
        [[nodiscard]] Result Wake() override;
        void ClearWake() override;
        [[nodiscard]] bool Supports(PlatformFeature feature) const override;
        [[nodiscard]] Result requestActivation(wl_surface* target);
        [[nodiscard]] Result requestActivation(wl_surface* target, std::string_view activationToken);
        [[nodiscard]] bool IsKeyPressed(KeyCode key) const override;
        [[nodiscard]] bool IsKeyToggled(KeyCode key) const override;
        [[nodiscard]] Point GetMousePosition() const override;
        [[nodiscard]] Result MoveMouse(Point delta) override;
        [[nodiscard]] Result RefreshMonitors() override;
        [[nodiscard]] std::expected<std::vector<MonitorDesc>, Result> GetMonitors(bool allowRefresh) override;
        [[nodiscard]] MonitorDesc GetMonitorInfo(uintptr_t handle, bool allowRefresh) override;
        [[nodiscard]] MonitorDesc GetPrimaryMonitor(bool allowRefresh) override;
        [[nodiscard]] Rect GetBoundingMonitorArea() const override;
        [[nodiscard]] std::unique_ptr<IWindowBackend> CreateWindowBackend(Window& owner) override;

        void registerTimer(int descriptor, std::function<void()> callback);
        void unregisterTimer(int descriptor);

        void registerWindow(wl_surface* surface, WindowBackendWayland& window,
                            WaylandSurfaceRole role = WaylandSurfaceRole::Content);
        void unregisterWindow(wl_surface* surface);
        [[nodiscard]] const WaylandWindowRegistration* findWindowRegistration(wl_surface* surface) const;
        [[nodiscard]] WindowBackendWayland* findWindow(wl_surface* surface) const;
        void applyCursor(WindowBackendWayland& window, CursorShape shape, const Bitmap* bitmap, Point hotspot,
                         bool visible);
        void outputChanged(wl_output* output, bool removed);

        [[nodiscard]] wl_display* display() const { return fDisplay; }
        [[nodiscard]] PlatformContext& context() const { return fContext; }
        [[nodiscard]] WaylandDataDeviceController& dataDevice() { return fDataDeviceController; }
        [[nodiscard]] uint32_t inputSerial() const { return fSeatController.inputSerial(); }
        [[nodiscard]] wl_surface* inputSurface() const { return fSeatController.inputSurface(); }
        [[nodiscard]] bool hasKeyboardFocus() const { return fSeatController.hasKeyboardFocus(); }
        [[nodiscard]] xdg_toplevel_icon_manager_v1* iconManager() const { return fIconManager; }
        [[nodiscard]] const std::vector<int32_t>& iconSizes() const { return fIconSizes; }
        [[nodiscard]] wl_compositor* compositor() const { return fCompositor; }
        [[nodiscard]] wl_subcompositor* subcompositor() const { return fSubcompositor; }
        [[nodiscard]] wl_shm* sharedMemory() const { return fSharedMemory; }
        [[nodiscard]] xdg_wm_base* shell() const { return fShell; }
        [[nodiscard]] zxdg_decoration_manager_v1* decorationManager() const { return fDecorationManager; }
        [[nodiscard]] zwp_pointer_constraints_v1* pointerConstraints() const { return fPointerConstraints; }
        [[nodiscard]] zwp_relative_pointer_manager_v1* relativePointerManager() const
        {
            return fRelativePointerManager;
        }
        [[nodiscard]] wp_fractional_scale_manager_v1* fractionalScaleManager() const { return fFractionalScaleManager; }
        [[nodiscard]] wp_viewporter* viewporter() const { return fViewporter; }
        [[nodiscard]] bool hasHostWindowFrame() const { return fHasHostWindowFrame; }
        [[nodiscard]] wl_pointer* pointer() const { return fSeatController.pointer(); }
        [[nodiscard]] wp_cursor_shape_manager_v1* cursorShapeManager() const { return fCursorShapeManager; }
        [[nodiscard]] wl_seat* seat() const { return fSeatController.seat(); }
        [[nodiscard]] uint32_t pointerButtonSerial() const { return fSeatController.pointerButtonSerial(); }
        void finishPointerDrag() { fSeatController.finishPointerDrag(); }
        void beginCompositorInteractiveGrab() { fSeatController.beginCompositorInteractiveGrab(); }
        [[nodiscard]] bool supportsDragAndDrop() const { return fDataDeviceController.supported(); }
        [[nodiscard]] int32_t outputScale(wl_output* output) const { return fOutputManager.scale(output); }

      private:

        static void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface,
                                   uint32_t version);
        static void registryGlobalRemove(void* data, wl_registry* registry, uint32_t name);
        static void shellPing(void* data, xdg_wm_base* shell, uint32_t serial);
    #ifdef LWS_HAS_XDG_ACTIVATION
        struct ActivationRequest;
        static void activationTokenDone(void* data, xdg_activation_token_v1* token, const char* activationToken);
    #endif
        void releaseObjects();
        void selectSeat(uint32_t name, uint32_t version);
        void dispatchOnce(PlatformContext& context, int timeoutMilliseconds);

        PlatformContext& fContext;
        bool fInitialized = false;
        bool fHasHostWindowFrame = false;
        wl_display* fDisplay = nullptr;
        wl_registry* fRegistry = nullptr;
        wl_compositor* fCompositor = nullptr;
        wl_subcompositor* fSubcompositor = nullptr;
        wl_shm* fSharedMemory = nullptr;
        xdg_toplevel_icon_manager_v1* fIconManager = nullptr;
    #ifdef LWS_HAS_XDG_ACTIVATION
        xdg_activation_v1* fActivationManager = nullptr;
        uint32_t fActivationGlobalName{};
        std::vector<std::unique_ptr<ActivationRequest>> fActivationRequests;
    #endif
        std::vector<int32_t> fIconSizes;
        xdg_wm_base* fShell = nullptr;
        zxdg_decoration_manager_v1* fDecorationManager = nullptr;
        zwp_pointer_constraints_v1* fPointerConstraints = nullptr;
        zwp_relative_pointer_manager_v1* fRelativePointerManager = nullptr;
        wp_fractional_scale_manager_v1* fFractionalScaleManager = nullptr;
        wp_cursor_shape_manager_v1* fCursorShapeManager = nullptr;
        wp_viewporter* fViewporter = nullptr;
        int fWakeDescriptor = -1;
        // Registration identity prevents an old poll result from reaching a reused descriptor.
        std::unordered_map<int, std::shared_ptr<std::function<void()>>> fTimers;
        WaylandSeatController fSeatController;
        WaylandDataDeviceController fDataDeviceController;
        WaylandOutputManager fOutputManager;
        std::unordered_map<wl_surface*, WaylandWindowRegistration> fWindows;
        struct SeatGlobal
        {
            uint32_t name;
            uint32_t version;
        };
        std::vector<SeatGlobal> fSeatGlobals;
        uint32_t fSelectedSeatName{};
        bool fAdditionalSeatReported{};
    };
}  // namespace LWS::internal

#endif
