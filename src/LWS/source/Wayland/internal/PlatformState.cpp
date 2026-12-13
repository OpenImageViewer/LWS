#ifdef LWS_PLATFORM_WAYLAND

    #include "PlatformState.hpp"

    #include <LWS/source/Wayland/internal/WindowBackendWayland.hpp>

    #include <algorithm>
    #include <cerrno>
    #include <cstring>
    #include <cstdio>
    #include <string>
    #include <poll.h>
    #include <sys/eventfd.h>
    #include <tuple>
    #include <unistd.h>
    #ifdef LWS_HAS_TOPLEVEL_ICON
        #include <xdg-toplevel-icon-v1-client-protocol.h>
    #endif

namespace LWS::internal
{
    #ifdef LWS_HAS_XDG_ACTIVATION
    struct WaylandPlatformState::ActivationRequest
    {
        WaylandPlatformState& owner;
        xdg_activation_token_v1* token{};
        wl_surface* target{};
    };
    #endif

    WaylandPlatformState::WaylandPlatformState(PlatformContext& context)
        : fContext(context), fSeatController(*this), fDataDeviceController(*this), fOutputManager(*this)
    {
    }

    WaylandPlatformState::~WaylandPlatformState()
    {
        releaseObjects();
    }

    Result WaylandPlatformState::Initialize()
    {
        if (fInitialized)
            return Result::InvalidState;

        fDisplay = wl_display_connect(nullptr);
        if (fDisplay == nullptr)
            return Result::Failure;

        fWakeDescriptor = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (fWakeDescriptor < 0)
        {
            releaseObjects();
            return Result::Failure;
        }
        fSeatController.initialize();

        fRegistry = wl_display_get_registry(fDisplay);
        static constexpr wl_registry_listener registryListener{
            .global = registryGlobal,
            .global_remove = registryGlobalRemove,
        };
        wl_registry_add_listener(fRegistry, &registryListener, this);

        const bool registryReady = wl_display_roundtrip(fDisplay) >= 0 && wl_display_roundtrip(fDisplay) >= 0;
        if (!registryReady || fCompositor == nullptr || fSharedMemory == nullptr || fShell == nullptr)
        {
            releaseObjects();
            return Result::NotSupported;
        }

        fInitialized = true;
        return Result::Success;
    }

    void WaylandPlatformState::Shutdown()
    {
        if (fInitialized)
            releaseObjects();
    }

    bool WaylandPlatformState::isInitialized() const
    {
        return fInitialized;
    }

    LoopResult WaylandPlatformState::RunMessageLoop(PlatformContext& context)
    {
        while (!PlatformContextAccess::QuitRequested(context) && fDisplay != nullptr)
            dispatchOnce(context, -1);
        return PlatformContextAccess::GetLoopResult(context);
    }

    LoopResult WaylandPlatformState::ProcessMessages(PlatformContext& context)
    {
        dispatchOnce(context, 0);
        return PlatformContextAccess::GetLoopResult(context);
    }

    Result WaylandPlatformState::Wake()
    {
        if (fWakeDescriptor < 0)
            return Result::InvalidState;
        const uint64_t value = 1;
        ssize_t written;
        do
        {
            written = write(fWakeDescriptor, &value, sizeof(value));
        } while (written < 0 && errno == EINTR);
        return written == sizeof(value) || (written < 0 && errno == EAGAIN) ? Result::Success : Result::Failure;
    }

    void WaylandPlatformState::ClearWake()
    {
        if (fWakeDescriptor >= 0)
        {
            uint64_t value{};
            while (read(fWakeDescriptor, &value, sizeof(value)) > 0)
            {
            }
        }
    }

    bool WaylandPlatformState::Supports(PlatformFeature feature) const
    {
    #ifdef LWS_HAS_XDG_ACTIVATION
        if (feature == PlatformFeature::ProgrammaticActivation)
            return fActivationManager != nullptr;
    #endif
        if (feature == PlatformFeature::ServerSideDecorations)
            return fDecorationManager != nullptr;
        if (feature == PlatformFeature::PointerLock)
            return fSeatController.pointer() != nullptr && fPointerConstraints != nullptr &&
                   fRelativePointerManager != nullptr;
        if (feature == PlatformFeature::DragAndDrop)
            return supportsDragAndDrop();
        if (feature == PlatformFeature::TextClipboard)
            return fDataDeviceController.supported();
        if (feature == PlatformFeature::FileDialog)
            return true;
        if (feature == PlatformFeature::WindowIcon)
            return fIconManager != nullptr;
        return feature == PlatformFeature::HostWindowFrame && fHasHostWindowFrame;
    }

    Result WaylandPlatformState::requestActivation(wl_surface* target)
    {
    #ifdef LWS_HAS_XDG_ACTIVATION
        if (fActivationManager == nullptr)
            return Result::NotSupported;
        wl_seat* seat = fSeatController.seat();
        const uint32_t serial = fSeatController.inputSerial();
        wl_surface* source = fSeatController.inputSurface();
        if (target == nullptr || findWindow(target) == nullptr || seat == nullptr || serial == 0 || source == nullptr ||
            findWindow(source) == nullptr)
            return Result::InvalidState;

        xdg_activation_token_v1* token = xdg_activation_v1_get_activation_token(fActivationManager);
        if (token == nullptr)
            return Result::Failure;
        auto request = std::make_unique<ActivationRequest>(ActivationRequest{*this, token, target});
        ActivationRequest* requestData = request.get();
        fActivationRequests.push_back(std::move(request));
        static constexpr xdg_activation_token_v1_listener listener{.done = activationTokenDone};
        xdg_activation_token_v1_add_listener(token, &listener, requestData);
        xdg_activation_token_v1_set_serial(token, serial, seat);
        xdg_activation_token_v1_set_surface(token, source);
        xdg_activation_token_v1_commit(token);
        return Result::Success;
    #else
        static_cast<void>(target);
        return Result::NotSupported;
    #endif
    }

    Result WaylandPlatformState::requestActivation(wl_surface* target, std::string_view activationToken)
    {
    #ifdef LWS_HAS_XDG_ACTIVATION
        if (fActivationManager == nullptr)
            return Result::NotSupported;
        if (activationToken.empty() || target == nullptr || findWindow(target) == nullptr)
            return Result::InvalidArgument;
        const std::string token(activationToken);
        xdg_activation_v1_activate(fActivationManager, token.c_str(), target);
        return Result::Success;
    #else
        static_cast<void>(target);
        static_cast<void>(activationToken);
        return Result::NotSupported;
    #endif
    }

    #ifdef LWS_HAS_XDG_ACTIVATION
    void WaylandPlatformState::activationTokenDone(void* data, xdg_activation_token_v1* token,
                                                   const char* activationToken)
    {
        auto& request = *static_cast<ActivationRequest*>(data);
        WaylandPlatformState& owner = request.owner;
        if (request.target != nullptr && owner.fActivationManager != nullptr &&
            owner.findWindow(request.target) != nullptr)
            xdg_activation_v1_activate(owner.fActivationManager, activationToken, request.target);
        xdg_activation_token_v1_destroy(token);
        std::erase_if(owner.fActivationRequests, [&request](const auto& pending) { return pending.get() == &request; });
    }
    #endif

    bool WaylandPlatformState::IsKeyPressed(KeyCode key) const
    {
        return fSeatController.isKeyPressed(key);
    }
    bool WaylandPlatformState::IsKeyToggled(KeyCode key) const
    {
        return fSeatController.isKeyToggled(key);
    }
    Point WaylandPlatformState::GetMousePosition() const
    {
        return fSeatController.pointerPosition();
    }
    Result WaylandPlatformState::MoveMouse(Point)
    {
        return Result::NotSupported;
    }

    Result WaylandPlatformState::RefreshMonitors()
    {
        if (wl_display_roundtrip(fDisplay) < 0)
            PlatformContextAccess::Fail(fContext, wl_display_get_error(fDisplay), "wl_display_roundtrip");
        return fContext.IsUsable() ? Result::Success : Result::Failure;
    }

    std::expected<std::vector<MonitorDesc>, Result> WaylandPlatformState::GetMonitors(bool allowRefresh)
    {
        if (allowRefresh)
        {
            const auto result = RefreshMonitors();
            if (result != Result::Success)
                return std::unexpected(result);
        }
        return fOutputManager.monitors();
    }

    MonitorDesc WaylandPlatformState::GetMonitorInfo(uintptr_t handle, bool allowRefresh)
    {
        if (allowRefresh)
            std::ignore = RefreshMonitors();
        return fOutputManager.monitorInfo(handle);
    }

    MonitorDesc WaylandPlatformState::GetPrimaryMonitor(bool allowRefresh)
    {
        if (allowRefresh)
            std::ignore = RefreshMonitors();
        return fOutputManager.primaryMonitor();
    }

    Rect WaylandPlatformState::GetBoundingMonitorArea() const
    {
        return fOutputManager.boundingMonitorArea();
    }

    std::unique_ptr<IWindowBackend> WaylandPlatformState::CreateWindowBackend(Window& owner)
    {
        return std::make_unique<WindowBackendWayland>(owner, *this);
    }

    void WaylandPlatformState::registerTimer(int descriptor, std::function<void()> callback)
    {
        fTimers.emplace(descriptor, std::make_shared<std::function<void()>>(std::move(callback)));
    }

    void WaylandPlatformState::unregisterTimer(int descriptor)
    {
        fTimers.erase(descriptor);
    }

    void WaylandPlatformState::registerWindow(wl_surface* surface, WindowBackendWayland& window,
                                              WaylandSurfaceRole role)
    {
        fWindows.emplace(surface, WaylandWindowRegistration{&window, role});
    }

    void WaylandPlatformState::unregisterWindow(wl_surface* surface)
    {
    #ifdef LWS_HAS_XDG_ACTIVATION
        for (auto& request : fActivationRequests)
            if (request->target == surface)
                request->target = nullptr;
    #endif
        if (WindowBackendWayland* window = findWindow(surface); window != nullptr)
        {
            fSeatController.windowRemoved(*window);
            fDataDeviceController.windowRemoved(*window);
        }
        fWindows.erase(surface);
    }

    const WaylandWindowRegistration* WaylandPlatformState::findWindowRegistration(wl_surface* surface) const
    {
        const auto it = fWindows.find(surface);
        return it != fWindows.end() ? &it->second : nullptr;
    }

    WindowBackendWayland* WaylandPlatformState::findWindow(wl_surface* surface) const
    {
        const WaylandWindowRegistration* registration = findWindowRegistration(surface);
        return registration != nullptr ? registration->window : nullptr;
    }

    void WaylandPlatformState::applyCursor(WindowBackendWayland& window, CursorShape shape, const Bitmap* bitmap,
                                           Point hotspot, bool visible)
    {
        fSeatController.applyCursor(window, shape, bitmap, hotspot, visible);
    }

    void WaylandPlatformState::outputChanged(wl_output* output, bool removed)
    {
        std::vector<wl_surface*> surfaces;
        for (const auto& [surface, registration] : fWindows)
        {
            if (registration.role == WaylandSurfaceRole::Content)
                surfaces.push_back(surface);
        }
        for (wl_surface* surface : surfaces)
        {
            if (WindowBackendWayland* window = findWindow(surface); window != nullptr)
            {
                window->handleOutputChange(output, removed);
                window->handleMonitorConfigurationChanged();
            }
        }
    }

    void WaylandPlatformState::registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface,
                                              uint32_t version)
    {
        auto& state = *static_cast<WaylandPlatformState*>(data);
        if (std::strcmp(interface, wl_compositor_interface.name) == 0)
        {
            state.fCompositor = static_cast<wl_compositor*>(
                wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 6U)));
        }
        else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0)
        {
            state.fSubcompositor = static_cast<wl_subcompositor*>(
                wl_registry_bind(registry, name, &wl_subcompositor_interface, std::min(version, 1U)));
        }
        else if (std::strcmp(interface, wl_shm_interface.name) == 0)
        {
            state.fSharedMemory = static_cast<wl_shm*>(
                wl_registry_bind(registry, name, &wl_shm_interface, std::min(version, 1U)));
        }
        else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0)
        {
            state.fShell = static_cast<xdg_wm_base*>(
                wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 6U)));
            static constexpr xdg_wm_base_listener shellListener{.ping = shellPing};
            xdg_wm_base_add_listener(state.fShell, &shellListener, &state);
        }
        else if (std::strcmp(interface, zxdg_decoration_manager_v1_interface.name) == 0)
        {
            state.fDecorationManager = static_cast<zxdg_decoration_manager_v1*>(
                wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, std::min(version, 1U)));
        }
        else if (std::strcmp(interface, zwp_pointer_constraints_v1_interface.name) == 0)
        {
            state.fPointerConstraints = static_cast<zwp_pointer_constraints_v1*>(
                wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1));
        }
        else if (std::strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0)
        {
            state.fRelativePointerManager = static_cast<zwp_relative_pointer_manager_v1*>(
                wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
        }
        else if (std::strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0)
        {
            state.fFractionalScaleManager = static_cast<wp_fractional_scale_manager_v1*>(
                wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1));
        }
        else if (std::strcmp(interface, zxdg_output_manager_v1_interface.name) == 0)
        {
            state.fOutputManager.bindManager(registry, name, version);
        }
        else if (std::strcmp(interface, wp_viewporter_interface.name) == 0)
        {
            state.fViewporter = static_cast<wp_viewporter*>(
                wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
        }
    #ifdef LWS_HAS_CURSOR_SHAPE
        else if (std::strcmp(interface, wp_cursor_shape_manager_v1_interface.name) == 0)
        {
            state.fCursorShapeManager = static_cast<wp_cursor_shape_manager_v1*>(
                wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, std::min(version, 2U)));
        }
    #endif
        else if (std::strcmp(interface, wl_data_device_manager_interface.name) == 0)
        {
            state.fDataDeviceController.bindManager(registry, name, version);
        }
    #ifdef LWS_HAS_TOPLEVEL_ICON
        else if (std::strcmp(interface, xdg_toplevel_icon_manager_v1_interface.name) == 0)
        {
            state.fIconManager = static_cast<xdg_toplevel_icon_manager_v1*>(
                wl_registry_bind(registry, name, &xdg_toplevel_icon_manager_v1_interface, 1));
            static const xdg_toplevel_icon_manager_v1_listener listener{
                [](void* data, xdg_toplevel_icon_manager_v1*, int32_t size)
                {
                    auto& sizes = static_cast<WaylandPlatformState*>(data)->fIconSizes;
                    if (size > 0 && size <= 256 && std::ranges::find(sizes, size) == sizes.end())
                        sizes.push_back(size);
                },
                [](void*, xdg_toplevel_icon_manager_v1*) {}};
            xdg_toplevel_icon_manager_v1_add_listener(state.fIconManager, &listener, &state);
        }
    #endif
    #ifdef LWS_HAS_XDG_ACTIVATION
        else if (std::strcmp(interface, xdg_activation_v1_interface.name) == 0)
        {
            state.fActivationManager = static_cast<xdg_activation_v1*>(
                wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1));
            state.fActivationGlobalName = name;
        }
    #endif
        else if (std::strcmp(interface, "weston_rdprail_shell") == 0)
        {
            state.fHasHostWindowFrame = true;
        }
        else if (std::strcmp(interface, wl_seat_interface.name) == 0)
        {
            state.fSeatGlobals.push_back({name, version});
            if (state.fSelectedSeatName == 0)
                state.selectSeat(name, version);
            else if (!state.fAdditionalSeatReported)
            {
                std::fputs("LWS: additional Wayland seats are ignored\n", stderr);
                state.fAdditionalSeatReported = true;
            }
        }
        else if (std::strcmp(interface, wl_output_interface.name) == 0)
        {
            state.fOutputManager.bindOutput(registry, name, version);
        }
    }

    void WaylandPlatformState::registryGlobalRemove(void* data, wl_registry*, uint32_t name)
    {
        auto& state = *static_cast<WaylandPlatformState*>(data);
        state.fOutputManager.removeGlobal(name);
    #ifdef LWS_HAS_XDG_ACTIVATION
        if (name == state.fActivationGlobalName)
        {
            if (state.fActivationManager != nullptr)
                xdg_activation_v1_destroy(state.fActivationManager);
            state.fActivationManager = nullptr;
            state.fActivationGlobalName = 0;
        }
    #endif
        const auto seat = std::ranges::find(state.fSeatGlobals, name, &SeatGlobal::name);
        if (seat == state.fSeatGlobals.end())
            return;
        const bool selected = name == state.fSelectedSeatName;
        state.fSeatGlobals.erase(seat);
        if (selected)
        {
            state.fDataDeviceController.setSeat(nullptr);
            state.fSeatController.reset();
            state.fSelectedSeatName = 0;
            if (!state.fSeatGlobals.empty())
            {
                state.fSeatController.initialize();
                state.selectSeat(state.fSeatGlobals.front().name, state.fSeatGlobals.front().version);
            }
        }
    }

    void WaylandPlatformState::selectSeat(uint32_t name, uint32_t version)
    {
        fSeatController.bindSeat(fRegistry, name, version);
        fSelectedSeatName = name;
        fDataDeviceController.setSeat(fSeatController.seat());
    }

    void WaylandPlatformState::shellPing(void*, xdg_wm_base* shell, uint32_t serial)
    {
        xdg_wm_base_pong(shell, serial);
    }

    void WaylandPlatformState::dispatchOnce(PlatformContext& context, int timeoutMilliseconds)
    {
        if (!context.IsUsable())
            return;
        if (fDisplay == nullptr)
        {
            PlatformContextAccess::Fail(context, ENOTCONN, "Wayland display");
            return;
        }
        const auto fail = [&](const char* operation)
        {
            const int displayError = wl_display_get_error(fDisplay);
            PlatformContextAccess::Fail(context, displayError != 0 ? displayError : errno, operation);
        };

        int result = wl_display_dispatch_pending(fDisplay);
        while (context.IsUsable() && result >= 0 && wl_display_prepare_read(fDisplay) != 0)
            result = wl_display_dispatch_pending(fDisplay);
        if (!context.IsUsable())
            return;
        if (result < 0)
        {
            fail("wl_display_dispatch_pending");
            return;
        }

        struct PreparedRead
        {
            wl_display* display;
            ~PreparedRead()
            {
                if (display)
                    wl_display_cancel_read(display);
            }
        } prepared{fDisplay};
        // Descriptor snapshots allocate; cancellation must also happen if allocation throws.
        const int flushResult = wl_display_flush(fDisplay);
        if (flushResult < 0 && errno != EAGAIN)
        {
            fail("wl_display_flush");
            return;
        }

        constexpr size_t DisplayDescriptor = 0;
        constexpr size_t WakeDescriptor = 1;
        constexpr size_t KeyRepeatDescriptor = 2;
        constexpr size_t DropDescriptor = 3;
        std::vector<pollfd> descriptors{
            {.fd = wl_display_get_fd(fDisplay),
             .events = static_cast<short>(POLLIN | (flushResult < 0 ? POLLOUT : 0)),
             .revents = 0},
            {.fd = fWakeDescriptor, .events = POLLIN, .revents = 0},
            {.fd = fSeatController.pollDescriptor(), .events = POLLIN, .revents = 0},
            {.fd = fDataDeviceController.pollDescriptor(), .events = POLLIN, .revents = 0},
        };
        fDataDeviceController.appendPollDescriptors(descriptors);
        const size_t timerOffset = descriptors.size();
        std::vector<std::pair<int, std::shared_ptr<std::function<void()>>>> timers(fTimers.begin(), fTimers.end());
        for (const auto& [descriptor, callback] : timers)
            descriptors.push_back({.fd = descriptor, .events = POLLIN, .revents = 0});
        // Native callbacks may have queued transfers. Wait for their readiness or actual deadline.
        fDataDeviceController.clipboard().appendPollDescriptors(descriptors, timeoutMilliseconds);
        const int pollResult = poll(descriptors.data(), descriptors.size(), timeoutMilliseconds);
        const int pollError = errno;
        // Every successful prepare_read is paired before callbacks or early failure returns.
        prepared.display = nullptr;
        if (pollResult > 0 && (descriptors[DisplayDescriptor].revents & POLLIN) != 0)
        {
            if (wl_display_read_events(fDisplay) < 0)
                fail("wl_display_read_events");
        }
        else
            wl_display_cancel_read(fDisplay);

        if (pollResult < 0 && pollError != EINTR)
            PlatformContextAccess::Fail(context, pollError, "poll");
        if (pollResult > 0 && (descriptors[DisplayDescriptor].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
            PlatformContextAccess::Fail(context, wl_display_get_error(fDisplay), "Wayland display disconnected");
        if (pollResult > 0 && (descriptors[WakeDescriptor].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
            PlatformContextAccess::Fail(context, EBADF, "Wayland wake descriptor");
        if (!context.IsUsable())
            return;
        if (pollResult > 0 && (descriptors[DisplayDescriptor].revents & POLLOUT) != 0 &&
            wl_display_flush(fDisplay) < 0 && errno != EAGAIN)
        {
            fail("wl_display_flush");
            return;
        }
        if (pollResult > 0 && (descriptors[WakeDescriptor].revents & POLLIN) != 0)
            PlatformContextAccess::DrainTasks(context);
        for (size_t index = 0;
             index < timers.size() && context.IsUsable() && !PlatformContextAccess::QuitRequested(context); ++index)
        {
            const auto& [descriptor, callback] = timers[index];
            const auto current = fTimers.find(descriptor);
            if (current == fTimers.end() || current->second != callback)
                continue;
            const short events = descriptors[timerOffset + index].revents;
            if ((events & (POLLERR | POLLHUP | POLLNVAL)) != 0)
            {
                PlatformContextAccess::Fail(context, EBADF, "Wayland timer descriptor");
                break;
            }
            if ((events & POLLIN) == 0)
                continue;
            uint64_t expirations{};
            ssize_t count;
            do
            {
                count = read(descriptor, &expirations, sizeof(expirations));
            } while (count < 0 && errno == EINTR);
            // Nested message dispatch may already have consumed this expiration. Coalesce
            // accumulated expirations into one callback, as the old posted-task path did.
            if (count == sizeof(expirations))
                (*callback)();
            else if (count < 0 && errno != EAGAIN)
                PlatformContextAccess::Fail(context, errno, "read timerfd");
        }
        if (context.IsUsable() && pollResult > 0 && (descriptors[KeyRepeatDescriptor].revents & POLLIN) != 0)
            fSeatController.dispatchKeyRepeats();
        if (context.IsUsable() && pollResult > 0)
            fDataDeviceController.processEvents(descriptors[DropDescriptor].revents);
        if (context.IsUsable() && !PlatformContextAccess::QuitRequested(context) &&
            wl_display_dispatch_pending(fDisplay) < 0)
            fail("wl_display_dispatch_pending");
        if (context.IsUsable())
            fDataDeviceController.clipboard().process();
    }

    void WaylandPlatformState::releaseObjects()
    {
        fDataDeviceController.reset();
        fSeatController.reset();
        fOutputManager.reset();
        fWindows.clear();
    #ifdef LWS_HAS_XDG_ACTIVATION
        for (const auto& request : fActivationRequests)
            xdg_activation_token_v1_destroy(request->token);
        fActivationRequests.clear();
        if (fActivationManager != nullptr)
            xdg_activation_v1_destroy(fActivationManager);
        fActivationManager = nullptr;
        fActivationGlobalName = 0;
    #endif
    #ifdef LWS_HAS_CURSOR_SHAPE
        if (fCursorShapeManager)
            wp_cursor_shape_manager_v1_destroy(fCursorShapeManager);
    #endif
        fCursorShapeManager = nullptr;
    #ifdef LWS_HAS_TOPLEVEL_ICON
        if (fIconManager)
            xdg_toplevel_icon_manager_v1_destroy(fIconManager);
    #endif
        fIconManager = nullptr;
        fIconSizes.clear();
        if (fShell != nullptr)
            xdg_wm_base_destroy(fShell);
        if (fDecorationManager != nullptr)
            zxdg_decoration_manager_v1_destroy(fDecorationManager);
        if (fRelativePointerManager != nullptr)
            zwp_relative_pointer_manager_v1_destroy(fRelativePointerManager);
        if (fPointerConstraints != nullptr)
            zwp_pointer_constraints_v1_destroy(fPointerConstraints);
        if (fFractionalScaleManager != nullptr)
            wp_fractional_scale_manager_v1_destroy(fFractionalScaleManager);
        if (fViewporter != nullptr)
            wp_viewporter_destroy(fViewporter);
        if (fSharedMemory != nullptr)
            wl_shm_destroy(fSharedMemory);
        if (fSubcompositor != nullptr)
            wl_subcompositor_destroy(fSubcompositor);
        if (fCompositor != nullptr)
            wl_compositor_destroy(fCompositor);
        if (fRegistry != nullptr)
            wl_registry_destroy(fRegistry);
        if (fDisplay != nullptr)
            wl_display_disconnect(fDisplay);
        if (fWakeDescriptor >= 0)
            close(fWakeDescriptor);
        fShell = nullptr;
        fDecorationManager = nullptr;
        fRelativePointerManager = nullptr;
        fPointerConstraints = nullptr;
        fFractionalScaleManager = nullptr;
        fViewporter = nullptr;
        fSharedMemory = nullptr;
        fSubcompositor = nullptr;
        fCompositor = nullptr;
        fRegistry = nullptr;
        fDisplay = nullptr;
        fWakeDescriptor = -1;
        fHasHostWindowFrame = false;
        fSeatGlobals.clear();
        fSelectedSeatName = 0;
        fAdditionalSeatReported = false;
        fInitialized = false;
    }
}  // namespace LWS::internal

#endif
