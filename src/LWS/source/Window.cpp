#include <LWS/Window.hpp>

#include "internal/ListenerState.hpp"
#include "internal/PlatformBackend.hpp"
#include "internal/WindowBackendAccess.hpp"
#include "internal/DragPreview.hpp"

#include <LWS/source/internal/Backends.hpp>

#include <algorithm>
#include <cassert>
#include <utility>
#include <vector>

namespace
{
    bool ValidSnappingMode(LWS::WindowSnappingMode mode)
    {
        return mode == LWS::WindowSnappingMode::Disabled || mode == LWS::WindowSnappingMode::ScreenEdges ||
               mode == LWS::WindowSnappingMode::OtherWindows ||
               mode == LWS::WindowSnappingMode::ScreenEdgesAndOtherWindows;
    }

    bool ValidSnappingRole(LWS::WindowSnappingRole role)
    {
        return role == LWS::WindowSnappingRole::Independent || role == LWS::WindowSnappingRole::Leader ||
               role == LWS::WindowSnappingRole::Follower;
    }

    bool ValidSizeLimits(const LWS::ClientSizeLimits& limits)
    {
        const auto& [minimum, maximum] = limits;
        return minimum.x >= 0 && minimum.y >= 0 && maximum.x >= 0 && maximum.y >= 0 &&
               (maximum.x == 0 || minimum.x <= maximum.x) && (maximum.y == 0 || minimum.y <= maximum.y);
    }

    LWS::Result RequireFeature(const LWS::PlatformContext& platform, LWS::PlatformFeature feature)
    {
        const auto supported = platform.Supports(feature);
        if (!supported.has_value())
            return supported.error();
        return *supported ? LWS::Result::Success : LWS::Result::NotSupported;
    }
}  // namespace

namespace LWS
{
    class Window::Impl final
    {
      public:

        enum class State
        {
            PreCreate,
            Creating,
            Created,
            Destroying,
            Destroyed
        };

        std::unique_ptr<internal::IWindowBackend> backend;
        std::shared_ptr<internal::ListenerState> listeners;
        std::shared_ptr<internal::ICursorBackend> cursorBackend;
        std::optional<Cursor> cursor;
        std::optional<WindowIcon> icon;
        Window* parent{};
        Window* owner{};
        Window* Family() const { return parent ? parent : owner; }
        bool ownerModalActive{};
        size_t modalBlockers{};
        // External native parents are outside the managed family, but their owned children still obey
        // child-only operation restrictions. This records native parenting, not a second ownership mode.
        bool externalChild{};
        std::vector<Window*> children;
        State state{State::PreCreate};
        WindowConfig config;
        ClientAreaMetrics clientArea{{800, 600}, std::nullopt};
        bool configured{};
        bool cursorVisible{true};
        bool notifyingDestroy{};
        bool nativeTeardown{};
    };

    void internal::WindowBackendAccess::NativeDestroying(Window& window)
    {
        if (window.impl_->state == Window::Impl::State::Created)
        {
            window.impl_->state = Window::Impl::State::Destroying;
            window.impl_->notifyingDestroy = true;
            // Enabling the owner can synchronously dispatch native callbacks.
            window.SetOwnerModalBlocked(false);
            std::ignore = window.DispatchEvent(EventWindowDestroying{window.platform_.IsUsable()});
            window.impl_->notifyingDestroy = false;
        }
    }

    bool internal::WindowBackendAccess::HasNativeHandle(const Window& window)
    {
        window.platform_.AssertCurrentThread();
        return window.platform_.IsUsable() && !window.impl_->nativeTeardown &&
               (window.impl_->state == Window::Impl::State::Created ||
                window.impl_->state == Window::Impl::State::Destroying);
    }

    bool internal::WindowBackendAccess::CanConfigure(const Window& window)
    {
        window.platform_.AssertCurrentThread();
        return window.platform_.IsUsable() && window.impl_->state != Window::Impl::State::Destroying &&
               window.impl_->state != Window::Impl::State::Destroyed;
    }

    internal::IWindowBackend* internal::WindowBackendAccess::Get(Window& window)
    {
        return window.impl_->backend.get();
    }

    const internal::IWindowBackend* internal::WindowBackendAccess::Get(const Window& window)
    {
        return window.impl_->backend.get();
    }

    EventResponse internal::WindowBackendAccess::Dispatch(Window& window, const AnyEvent& event)
    {
        return window.DispatchEvent(event);
    }

#ifdef LWS_PLATFORM_WIN32
    Result internal::WindowBackendAccess::CreateChild(Window& window, HWND parent, const WindowConfig& config)
    {
        return window.Create(config, reinterpret_cast<Handle>(parent));
    }

    std::expected<EventConnection, Result> internal::WindowBackendAccess::ListenPlatform(
        Window& window, Win32::PlatformCallback callback)
    {
        window.platform_.AssertCurrentThread();
        if (!callback)
            return std::unexpected(Result::InvalidArgument);
        if (!CanConfigure(window) || window.impl_->listeners->IsClosed())
            return std::unexpected(Result::InvalidState);
        if (window.platform_.GetBackendId() != BackendId::Win32)
            return std::unexpected(Result::NotSupported);
        const uint64_t id = window.impl_->listeners->AddPlatform(std::move(callback));
        return EventConnection(window.impl_->listeners, id, std::this_thread::get_id());
    }

    bool internal::WindowBackendAccess::DispatchPlatform(Window& window, const Win32::PlatformEvent& event,
                                                         LRESULT& result)
    {
        const DispatchScope ownerDispatch(window);
        const PlatformContextAccess::DispatchScope contextDispatch(window.platform_);
        if (!window.IsCreated())
            return false;
        return window.impl_->listeners->DispatchPlatform(event, result);
    }
#endif

    EventResponse internal::IWindowBackend::dispatchEvent(const AnyEvent& event)
    {
        return internal::WindowBackendAccess::Dispatch(owner(), event);
    }

    Window::Window(PlatformContext& platform) : platform_(platform), impl_(std::make_unique<Impl>())
    {
        platform_.AssertCurrentThread();
        assert(platform_.IsUsable());
        impl_->listeners = std::make_shared<internal::ListenerState>(platform_);
        impl_->backend = internal::PlatformContextAccess::CreateWindowBackend(platform_, *this);
        assert(impl_->backend != nullptr);
        platform_.RegisterWindow();
    }

    Window::~Window()
    {
        platform_.AssertCurrentThread();
#ifndef NDEBUG
        assert(dispatchDepth_ == 0 && "Cannot delete a Window involved in active dispatch");
#endif
        assert(CanDestroy() && "Cannot delete a Window during conflicting family cleanup");
        std::ignore = Destroy();
        platform_.UnregisterWindow();
    }

    Result Window::Create(const WindowConfig& config)
    {
        return Create(config, 0);
    }

    Result Window::Create(const WindowConfig& config, Handle externalParent)
    {
        platform_.AssertCurrentThread();
        if (!platform_.IsUsable() || impl_->state != Impl::State::PreCreate)
            return Result::InvalidState;
        if ((externalParent != 0 && (config.parent != nullptr || config.owner != nullptr)) ||
            (config.owner != nullptr && (config.parent != nullptr || config.popupPlacement.has_value())) ||
            (config.modal && config.owner == nullptr))
            return Result::InvalidArgument;
        if (!ValidSnappingMode(config.snappingMode) || !ValidSnappingRole(config.snappingRole))
            return Result::InvalidArgument;
        if ((config.snappingMode != WindowSnappingMode::Disabled ||
             config.snappingRole != WindowSnappingRole::Independent) &&
            (platform_.GetBackendId() != BackendId::Win32 || config.parent != nullptr || externalParent != 0))
            return Result::NotSupported;
        if (config.clientSize.x <= 0 || config.clientSize.y <= 0 || !ValidSizeLimits(config.clientSizeLimits) ||
            (config.showState != WindowShowState::Restored && config.showState != WindowShowState::Maximized &&
             config.showState != WindowShowState::Minimized))
        {
            return Result::InvalidArgument;
        }
        if (auto* family = config.parent ? config.parent : config.owner)
        {
            if (family == this || &family->platform_ != &platform_)
                return Result::InvalidArgument;
            if (!family->IsCreated())
                return Result::InvalidState;
        }
        if (config.owner && (config.owner->IsChild() || config.owner->IsPopup()))
            return Result::InvalidArgument;
        if (config.popupPlacement.has_value())
        {
            const PopupPlacement& popup = *config.popupPlacement;
            if (config.parent == nullptr || config.position.has_value() || config.styles != WindowStyle::NoStyle ||
                config.showState != WindowShowState::Restored || popup.size.x <= 0 || popup.size.y <= 0 ||
                config.alwaysOnTop || config.transparent || config.dragAndDropEnabled ||
                config.clientSizeLimits != ClientSizeLimits{})
            {
                return Result::InvalidArgument;
            }
        }
        if ((config.alwaysOnTop && !platform_.Supports(PlatformFeature::AlwaysOnTop).value_or(false)) ||
            (platform_.GetBackendId() == BackendId::Wayland && config.showState == WindowShowState::Minimized))
            return Result::NotSupported;

        impl_->state = Impl::State::Creating;
        impl_->backend->setParent(config.parent != nullptr ? config.parent->impl_->backend.get() : nullptr);
        const internal::NativeWindowConfig nativeConfig{
            .position = config.position.value_or(Point{100, 100}),
            .size = static_cast<Size>(config.popupPlacement.has_value() ? config.popupPlacement->size
                                                                        : config.clientSize),
            .title = config.title,
            .styles = config.styles.get(),
            .displayState = config.showState,
            .visible = config.visible && !config.modal,
            .eraseBackground = config.eraseBackground,
            .alwaysOnTop = config.alwaysOnTop,
            .transparent = config.transparent,
            .minSize = static_cast<Size>(config.clientSizeLimits.minimum),
            .maxSize = static_cast<Size>(config.clientSizeLimits.maximum),
            .popup = config.popupPlacement,
            .snappingMode = config.snappingMode,
            .snappingRole = config.snappingRole,
            .externalParent = externalParent,
            .owner = config.owner != nullptr ? config.owner->impl_->backend.get() : nullptr,
        };
        impl_->externalChild = externalParent != 0;
        impl_->backend->setBackgroundColor(config.backgroundColor);
        Result result = Result::Success;
        if (impl_->icon.has_value())
            result = impl_->backend->setWindowIcon(impl_->icon->bitmap_);
        if (result == Result::Success && config.dragAndDropEnabled)
            result = impl_->backend->enableDragAndDrop(true);
        if (result == Result::Success && impl_->cursor.has_value())
            result = SetMouseCursor(*impl_->cursor);
        if (result == Result::Success)
            result = impl_->backend->create(nativeConfig);

        if (result != Result::Success)
        {
            impl_->backend->destroy();
            impl_->backend->setParent(nullptr);
            impl_->state = Impl::State::PreCreate;
            impl_->externalChild = false;
            return result;
        }

        impl_->config = config;
        impl_->parent = config.parent;
        impl_->owner = config.owner;
        if (auto* family = impl_->Family())
            family->impl_->children.push_back(this);
        const Size clientSize = impl_->backend->getClientSize();
        const Size framebufferSize = impl_->backend->getFramebufferSize();
        impl_->clientArea = {{clientSize.x, clientSize.y}, PixelSize{framebufferSize.x, framebufferSize.y}};
        impl_->configured = impl_->backend->isConfigured();
        impl_->state = Impl::State::Created;
        return config.visible && config.modal ? SetVisible(true) : Result::Success;
    }

    bool Window::CanDestroy() const
    {
        if (impl_->state == Impl::State::Creating || impl_->state == Impl::State::Destroying)
            return false;
        for (const Window* parent = impl_->Family(); parent != nullptr; parent = parent->impl_->Family())
            if (parent->impl_->notifyingDestroy)
                return false;
        return std::ranges::all_of(impl_->children, [](const Window* child) { return child->CanDestroy(); });
    }

    Result Window::Destroy()
    {
        platform_.AssertCurrentThread();
        if (impl_->state == Impl::State::PreCreate || impl_->state == Impl::State::Destroyed)
            return Result::Success;
        if (!CanDestroy())
            return Result::InvalidState;

        const internal::WindowBackendAccess::DispatchScope ownerDispatch(*this);
        const internal::PlatformContextAccess::DispatchScope contextDispatch(platform_);
        // Notify dependents before child teardown. Native destruction uses the same transition so the
        // initial notification is published once whether cleanup starts in LWS or in the native parent.
        internal::WindowBackendAccess::NativeDestroying(*this);
        const auto children = impl_->children;
        for (Window* child : children)
        {
            if (std::ranges::find(impl_->children, child) != impl_->children.end())
                std::ignore = child->Destroy();
        }
        impl_->nativeTeardown = true;
        impl_->backend->destroy();
        if (impl_->state == Impl::State::Destroying)
            std::ignore = DispatchEvent(EventWindowDestroyed{});
        return Result::Success;
    }

    bool Window::IsCreated() const
    {
        platform_.AssertCurrentThread();
        return platform_.IsUsable() && impl_->state == Impl::State::Created;
    }

    bool Window::IsChild() const
    {
        platform_.AssertCurrentThread();
        return IsCreated() && !impl_->config.popupPlacement.has_value() &&
               (impl_->parent != nullptr || impl_->externalChild);
    }

    bool Window::IsPopup() const
    {
        platform_.AssertCurrentThread();
        return impl_->config.popupPlacement.has_value();
    }

    PlatformContext& Window::GetPlatformContext()
    {
        platform_.AssertCurrentThread();
        return platform_;
    }
    const PlatformContext& Window::GetPlatformContext() const
    {
        platform_.AssertCurrentThread();
        return platform_;
    }
    Result Window::SetTitle(const string_type& title)
    {
        if (!IsCreated())
            return Result::InvalidState;
        impl_->backend->setTitle(title);
        impl_->config.title = title;
        return Result::Success;
    }

    string_type Window::GetTitle() const
    {
        platform_.AssertCurrentThread();
        return IsCreated() ? impl_->backend->getTitle() : impl_->config.title;
    }

    void Window::SetOwnerModalBlocked(bool blocked)
    {
        if (!impl_->config.modal || impl_->owner == nullptr || impl_->ownerModalActive == blocked)
            return;
        auto& owner = *impl_->owner;
        impl_->ownerModalActive = blocked;
        if (blocked)
        {
            if (owner.impl_->modalBlockers++ == 0)
                owner.impl_->backend->setModalBlocked(true);
        }
        else
        {
            assert(owner.impl_->modalBlockers > 0);
            if (--owner.impl_->modalBlockers == 0 && owner.IsCreated())
                owner.impl_->backend->setModalBlocked(false);
        }
    }

    Result Window::SetVisible(bool visible)
    {
        if (!IsCreated())
            return Result::InvalidState;
        const bool changed = visible != impl_->backend->getVisible();
        // Native owner minimization may already hide the dialog; explicit hiding still releases modality.
        SetOwnerModalBlocked(visible);
        if (!IsCreated())
            return Result::InvalidState;
        if (!changed)
            return Result::Success;
        // Showing a surface that configured while hidden must preserve its published metrics.
        if (platform_.GetBackendId() == BackendId::Wayland && impl_->parent == nullptr &&
            (!visible || !impl_->backend->isConfigured()))
            impl_->configured = false;
        visible ? impl_->backend->show() : impl_->backend->hide();
        if (!IsCreated())
            return Result::InvalidState;
        impl_->config.visible = visible;
        if (!visible && impl_->config.modal && impl_->owner != nullptr && impl_->owner->IsCreated())
            std::ignore = impl_->owner->RequestActivation();
        return Result::Success;
    }

    bool Window::IsVisible() const
    {
        platform_.AssertCurrentThread();
        return IsCreated() ? impl_->backend->getVisible() : impl_->config.visible;
    }

    ClientAreaMetrics Window::GetClientAreaMetrics() const
    {
        platform_.AssertCurrentThread();
        ClientAreaMetrics metrics = impl_->clientArea;
        if (!impl_->configured || !internal::WindowBackendAccess::HasNativeHandle(*this))
        {
            const LogicalSize configuredSize = impl_->config.popupPlacement.has_value()
                                                   ? impl_->config.popupPlacement->size
                                                   : impl_->config.clientSize;
            const Size logical = IsCreated() ? impl_->backend->getClientSize() : static_cast<Size>(configuredSize);
            metrics = {{logical.x, logical.y}, std::nullopt};
        }
        return metrics;
    }

    std::expected<MonitorDesc, Result> Window::GetCurrentMonitorInfo() const
    {
        if (!IsCreated())
            return std::unexpected(Result::InvalidState);
        return platform_.GetMonitorInfo(impl_->backend->getCurrentMonitorHandle());
    }

    Result Window::RequestPlacement(const WindowPlacementRequest& request)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if ((!request.position.has_value() && !request.clientSize.has_value()) ||
            (request.clientSize.has_value() && (request.clientSize->x <= 0 || request.clientSize->y <= 0)))
            return Result::InvalidArgument;
        const bool popup = impl_->config.popupPlacement.has_value();
        if (popup && platform_.GetBackendId() == BackendId::Wayland)
        {
            PopupPlacement placement = *impl_->config.popupPlacement;
            if (request.position.has_value())
                placement.anchor = *request.position;
            if (request.clientSize.has_value())
                placement.size = *request.clientSize;
            if (const auto result = impl_->backend->repositionPopup(placement); result != Result::Success)
                return result;
            impl_->config.popupPlacement = placement;
            return Result::Success;
        }
        if (!popup && request.position.has_value() && impl_->parent == nullptr)
            if (const auto result = RequireFeature(platform_, PlatformFeature::AbsoluteWindowPosition);
                result != Result::Success)
                return result;

        if (request.position.has_value() && request.clientSize.has_value())
        {
            impl_->backend->setPlacement({*request.position, static_cast<Size>(*request.clientSize)});
        }
        else if (request.position.has_value())
        {
            impl_->backend->setPosition(*request.position);
        }
        else
        {
            impl_->backend->setSize(static_cast<Size>(*request.clientSize));
        }
        if (popup)
        {
            // A popup reports placement as an anchor and size; the resolved screen position is backend-owned.
            if (request.position.has_value())
                impl_->config.popupPlacement->anchor = *request.position;
            if (request.clientSize.has_value())
                impl_->config.popupPlacement->size = *request.clientSize;
        }
        else
        {
            if (request.position.has_value())
                impl_->config.position = request.position;
            if (request.clientSize.has_value())
                impl_->config.clientSize = *request.clientSize;
        }
        return Result::Success;
    }

    std::expected<Rect, Result> Window::GetScreenBounds() const
    {
        platform_.AssertCurrentThread();
        if (!platform_.IsUsable() || !IsCreated())
            return std::unexpected(Result::InvalidState);
        return impl_->backend->getScreenBounds();
    }

    WindowPlacement Window::GetPlacement() const
    {
        platform_.AssertCurrentThread();
        std::optional<Point> position;
        const bool popup = impl_->config.popupPlacement.has_value();
        if (platform_.GetBackendId() != BackendId::Wayland || (impl_->parent != nullptr && !popup))
            position = IsCreated() ? std::optional(impl_->backend->getPosition()) : impl_->config.position;
        return {position, GetClientAreaMetrics().logical};
    }

    Result Window::SetClientSizeLimits(ClientSizeLimits limits)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (!ValidSizeLimits(limits))
            return Result::InvalidArgument;
        impl_->backend->setMinMaxSize(static_cast<Size>(limits.minimum), static_cast<Size>(limits.maximum));
        impl_->config.clientSizeLimits = limits;
        return Result::Success;
    }

    ClientSizeLimits Window::GetClientSizeLimits() const
    {
        platform_.AssertCurrentThread();
        ClientSizeLimits limits = impl_->config.clientSizeLimits;
        if (IsCreated())
        {
            const Size minimum = impl_->backend->getMinSize();
            const Size maximum = impl_->backend->getMaxSize();
            limits = {{minimum.x, minimum.y}, {maximum.x, maximum.y}};
        }
        return limits;
    }

    Result Window::Center(CenterTarget target)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (platform_.GetBackendId() == BackendId::Wayland && impl_->parent == nullptr)
            return Result::NotSupported;

        Rect area;
        if (target != CenterTarget::Parent && target != CenterTarget::CurrentMonitor &&
            target != CenterTarget::PrimaryMonitor)
            return Result::InvalidArgument;
        if (target == CenterTarget::Parent)
        {
            if (impl_->parent != nullptr)
            {
                const LogicalSize parentSize = impl_->parent->GetClientAreaMetrics().logical;
                area = {{0, 0}, {parentSize.x, parentSize.y}};
            }
            else
                return Result::InvalidState;
        }
        else
        {
            const auto monitor = target == CenterTarget::CurrentMonitor ? GetCurrentMonitorInfo()
                                                                        : platform_.GetPrimaryMonitor();
            if (!monitor.has_value())
                return monitor.error();
            area = monitor->workRect;
            if (platform_.GetBackendId() == BackendId::Win32)
            {
                const auto scalePoint = [](Point point, ContentScale scale)
                {
                    return Point{static_cast<int32_t>(std::lround(point.x / scale.x)),
                                 static_cast<int32_t>(std::lround(point.y / scale.y))};
                };
                area = {scalePoint(area.LeftTop(), monitor->contentScale),
                        scalePoint(area.RightBottom(), monitor->contentScale)};
            }
        }
        const LogicalSize size = GetClientAreaMetrics().logical;
        const Point origin = area.LeftTop();
        return RequestPlacement(
            {.position = Point{origin.x + (area.GetWidth() - size.x) / 2, origin.y + (area.GetHeight() - size.y) / 2}});
    }

    Result Window::SetSnappingMode(WindowSnappingMode mode)
    {
        if (!IsCreated())
            return Result::InvalidState;
        const internal::WindowBackendAccess::DispatchScope dispatch(*this);
        if (!ValidSnappingMode(mode))
            return Result::InvalidArgument;
        // Current Wayland limitation: xdg-shell does not report global toplevel positions or let
        // clients reposition an independent toplevel, so LWS cannot keep a follower attached.
        // TODO(wayland-snapping): When a standard or supported compositor API provides both,
        // implement Wayland leader/follower tracking and add protocol regression coverage.
        if (mode != WindowSnappingMode::Disabled &&
            (platform_.GetBackendId() != BackendId::Win32 || impl_->parent != nullptr || impl_->externalChild))
            return Result::NotSupported;
        impl_->config.snappingMode = mode;
        impl_->backend->setSnappingMode(mode);
        return Result::Success;
    }

    WindowSnappingMode Window::GetSnappingMode() const
    {
        platform_.AssertCurrentThread();
        return impl_->config.snappingMode;
    }

    Result Window::SetSnappingRole(WindowSnappingRole role)
    {
        if (!IsCreated())
            return Result::InvalidState;
        const internal::WindowBackendAccess::DispatchScope dispatch(*this);
        if (!ValidSnappingRole(role))
            return Result::InvalidArgument;
        if (role != WindowSnappingRole::Independent &&
            (platform_.GetBackendId() != BackendId::Win32 || impl_->parent != nullptr || impl_->externalChild))
            return Result::NotSupported;
        impl_->config.snappingRole = role;
        impl_->backend->setSnappingRole(role);
        return Result::Success;
    }

    WindowSnappingState Window::GetSnappingState() const
    {
        platform_.AssertCurrentThread();
        return IsCreated() ? impl_->backend->getSnappingState() : WindowSnappingState{impl_->config.snappingRole};
    }

    Result Window::RestoreSnappingAttachment(Window& leader)
    {
        if (!IsCreated() || !leader.IsCreated())
            return Result::InvalidState;
        if (this == &leader || &platform_ != &leader.platform_)
            return Result::InvalidArgument;
        if (impl_->parent != nullptr || leader.impl_->parent != nullptr || impl_->externalChild ||
            leader.impl_->externalChild || impl_->config.popupPlacement || leader.impl_->config.popupPlacement)
            return Result::NotSupported;
        if (platform_.GetBackendId() != BackendId::Win32)
            return Result::NotSupported;
        if (impl_->config.snappingRole != WindowSnappingRole::Follower ||
            leader.impl_->config.snappingRole != WindowSnappingRole::Leader)
            return Result::InvalidState;
        const auto allowsOtherWindows = [](WindowSnappingMode mode)
        { return mode == WindowSnappingMode::OtherWindows || mode == WindowSnappingMode::ScreenEdgesAndOtherWindows; };
        if (!allowsOtherWindows(impl_->config.snappingMode) || !allowsOtherWindows(leader.impl_->config.snappingMode))
            return Result::NotSupported;

        const internal::WindowBackendAccess::DispatchScope followerDispatch(*this);
        const internal::WindowBackendAccess::DispatchScope leaderDispatch(leader);
        return impl_->backend->restoreSnappingAttachment(*leader.impl_->backend);
    }

    Result Window::ReleaseSnappingAttachments()
    {
        if (!IsCreated())
            return Result::InvalidState;
        const internal::WindowBackendAccess::DispatchScope dispatch(*this);
        impl_->backend->releaseSnappingAttachments();
        return Result::Success;
    }

    Result Window::SetWindowMode(WindowMode mode)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if ((impl_->parent != nullptr || impl_->externalChild) && mode != WindowMode::Windowed)
            return Result::NotSupported;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (mode != WindowMode::Windowed && mode != WindowMode::Fullscreen && mode != WindowMode::FullscreenAllMonitors)
            return Result::InvalidArgument;
        if (mode == WindowMode::FullscreenAllMonitors)
            if (const auto result = RequireFeature(platform_, PlatformFeature::MultiMonitorFullscreen);
                result != Result::Success)
                return result;
        const auto nativeMode = mode == WindowMode::Windowed
                                    ? internal::FullScreenState::Windowed
                                    : (mode == WindowMode::Fullscreen ? internal::FullScreenState::SingleScreen
                                                                      : internal::FullScreenState::MultiScreen);
        impl_->backend->setFullScreenState(nativeMode);
        return Result::Success;
    }

    WindowMode Window::GetWindowMode() const
    {
        platform_.AssertCurrentThread();
        const auto mode = impl_->backend->getFullScreenState();
        if (mode == internal::FullScreenState::MultiScreen)
            return WindowMode::FullscreenAllMonitors;
        return mode == internal::FullScreenState::SingleScreen ? WindowMode::Fullscreen : WindowMode::Windowed;
    }

    Result Window::RequestShowState(WindowShowState state)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (state != WindowShowState::Restored && state != WindowShowState::Maximized &&
            state != WindowShowState::Minimized)
            return Result::InvalidArgument;
        if (state == WindowShowState::Minimized && platform_.GetBackendId() == BackendId::Wayland &&
            (impl_->parent != nullptr || impl_->externalChild))
            return Result::NotSupported;
        if (state == WindowShowState::Maximized && (impl_->parent != nullptr || impl_->externalChild))
            return Result::NotSupported;
        // Win32 show-state requests also reveal a hidden window; establish modality before native activation.
        if (platform_.GetBackendId() == BackendId::Win32 || IsVisible())
            SetOwnerModalBlocked(true);
        if (!IsCreated())
            return Result::InvalidState;
        impl_->config.showState = state;
        if (state == WindowShowState::Maximized)
        {
            // Request the complete target even when an earlier Wayland configure is still in flight.
            impl_->backend->maximize();
        }
        else
        {
            impl_->backend->setDisplayState(state);
        }
        return Result::Success;
    }

    WindowShowState Window::GetRequestedShowState() const
    {
        return impl_->config.showState;
    }

    WindowShowState Window::GetReportedShowState() const
    {
        const bool available = IsCreated() || (impl_->state == Impl::State::Destroying && !impl_->nativeTeardown);
        return available ? impl_->backend->getReportedDisplayState() : WindowShowState::Restored;
    }

    bool Window::IsConfigured() const
    {
        platform_.AssertCurrentThread();
        return IsCreated() && impl_->configured;
    }

    Result Window::RequestActivation()
    {
        return RequestActivation({});
    }

    Result Window::RequestActivation(std::string_view activationToken)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->modalBlockers != 0)
            for (auto* child : impl_->children)
                if (child->impl_->ownerModalActive)
                    return child->RequestActivation(activationToken);
        if (impl_->parent != nullptr || impl_->externalChild)
            return Result::NotSupported;
        if (const auto result = RequireFeature(platform_, PlatformFeature::ProgrammaticActivation);
            result != Result::Success)
            return result;
        return impl_->backend->requestActivation(activationToken);
    }

    bool Window::HasKeyboardFocus() const
    {
        return IsCreated() && impl_->backend->isInFocus();
    }

    Result Window::SetWindowStyles(WindowStyleFlags styles)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (impl_->backend->getWindowStyles() == styles.get())
            return Result::Success;
        impl_->backend->setWindowStyles(styles.get());
        impl_->config.styles = styles;
        return Result::Success;
    }

    WindowStyleFlags Window::GetWindowStyles() const
    {
        return IsCreated() ? WindowStyleFlags(impl_->backend->getWindowStyles()) : impl_->config.styles;
    }

    Result Window::SetAlwaysOnTop(bool onTop)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (const auto result = RequireFeature(platform_, PlatformFeature::AlwaysOnTop); result != Result::Success)
            return result;
        impl_->backend->setAlwaysOnTop(onTop);
        impl_->config.alwaysOnTop = onTop;
        return Result::Success;
    }

    bool Window::IsAlwaysOnTop() const
    {
        return IsCreated() ? impl_->backend->getAlwaysOnTop() : impl_->config.alwaysOnTop;
    }

    Result Window::SetTransparent(bool transparent)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        impl_->backend->setTransparent(transparent);
        impl_->config.transparent = transparent;
        return Result::Success;
    }

    bool Window::IsTransparent() const
    {
        return IsCreated() ? impl_->backend->getTransparent() : impl_->config.transparent;
    }

    Result Window::SetBackgroundColor(LLUtils::Color color)
    {
        if (!IsCreated())
            return Result::InvalidState;
        impl_->backend->setBackgroundColor(color);
        impl_->config.backgroundColor = color;
        return Result::Success;
    }

    Result Window::SetEraseBackground(bool erase)
    {
        if (!IsCreated())
            return Result::InvalidState;
        impl_->backend->setEraseBackground(erase);
        impl_->config.eraseBackground = erase;
        return Result::Success;
    }

    bool Window::IsBackgroundErasureEnabled() const
    {
        return IsCreated() ? impl_->backend->getEraseBackground() : impl_->config.eraseBackground;
    }

    Result Window::SetDragAndDropEnabled(bool enable)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        const Result result = impl_->backend->enableDragAndDrop(enable);
        if (result == Result::Success)
            impl_->config.dragAndDropEnabled = enable;
        return result;
    }

    Result Window::BeginFileDrag(const std::filesystem::path& path, const BitmapBuffer* preview, Point hotspot)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (path.empty())
            return Result::InvalidArgument;
        if (preview != nullptr)
        {
            const auto layout = internal::validateBitmapBuffer(*preview);
            if (!layout || hotspot.x < 0 || hotspot.y < 0 || static_cast<uint32_t>(hotspot.x) >= preview->width ||
                static_cast<uint32_t>(hotspot.y) >= preview->height)
                return Result::InvalidArgument;
            const internal::DragPreview validated{*preview, *layout, hotspot};
            return impl_->backend->beginFileDrag(path, &validated);
        }
        return impl_->backend->beginFileDrag(path, nullptr);
    }

    bool Window::IsMouseInClientRect() const
    {
        return IsCreated() && impl_->backend->isMouseInClientRect();
    }
    Point Window::GetMousePosition() const
    {
        return IsCreated() ? impl_->backend->getMousePosition() : Point{};
    }

    Result Window::SetPointerLocked(bool locked)
    {
        if (!IsCreated())
            return Result::InvalidState;
        return impl_->backend->setPointerLocked(locked);
    }

    Result Window::BeginWindowDrag(WindowDragOperation operation)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (impl_->parent != nullptr || impl_->externalChild)
            return Result::InvalidState;
        if (operation != WindowDragOperation::Move && operation != WindowDragOperation::ResizeNearest)
            return Result::InvalidArgument;
        return impl_->backend->beginWindowDrag(operation);
    }

    Result Window::SetMouseCursor(Cursor cursor)
    {
        if (!internal::WindowBackendAccess::CanConfigure(*this))
            return Result::InvalidState;
        if (cursor.resource_ == nullptr)
            return Result::InvalidArgument;
        const bool custom = cursor.IsCustom();
        if (impl_->state == Impl::State::PreCreate)
        {
            impl_->cursor = std::move(cursor);
            return Result::Success;
        }
        if (impl_->state == Impl::State::Created && custom && impl_->cursorBackend != nullptr &&
            impl_->cursor.has_value() && impl_->cursor->resource_ == cursor.resource_)
        {
            // Custom native cursors depend only on immutable pixels/hotspot, not window DPI. Keep applying
            // visibility/the current handle: another window may have selected a different cursor meanwhile.
            impl_->cursorBackend->setVisible(impl_->cursorVisible);
            return Result::Success;
        }
        if (impl_->cursorBackend == nullptr)
        {
            auto nativeCursor = internal::createDefaultCursorBackend();
            impl_->cursorBackend = std::shared_ptr<internal::ICursorBackend>(std::move(nativeCursor));
            impl_->backend->setCursor(impl_->cursorBackend);
        }
        const Result result = custom ? impl_->cursorBackend->setCustomCursor(cursor.BitmapData(), cursor.Hotspot())
                                     : (impl_->cursorBackend->setCursorShape(cursor.Shape()), Result::Success);
        if (result == Result::Success)
        {
            impl_->cursor = std::move(cursor);
            impl_->cursorBackend->setVisible(impl_->cursorVisible);
        }
        return result;
    }

    Result Window::SetMouseCursorVisible(bool visible)
    {
        if (!internal::WindowBackendAccess::CanConfigure(*this))
            return Result::InvalidState;
        impl_->cursorVisible = visible;
        if (!impl_->cursor.has_value())
            return SetMouseCursor(Cursor::FromShape(CursorShape::Arrow));
        if (impl_->cursorBackend != nullptr)
            impl_->cursorBackend->setVisible(visible);
        return Result::Success;
    }

    Result Window::SetWindowIcon(std::optional<WindowIcon> icon)
    {
        if (!internal::WindowBackendAccess::CanConfigure(*this))
            return Result::InvalidState;
        if (icon.has_value() && icon->bitmap_ == nullptr)
            return Result::InvalidArgument;
        if (icon.has_value() && !platform_.Supports(PlatformFeature::WindowIcon).value_or(false))
            return Result::NotSupported;
        Result result = Result::Success;
        if (impl_->state == Impl::State::PreCreate)
        {
            impl_->icon = std::move(icon);
        }
        else
        {
            if (icon.has_value())
            {
                const bool reuseResource = impl_->state == Impl::State::Created && impl_->icon.has_value() &&
                                           impl_->icon->bitmap_ == icon->bitmap_;
                result = impl_->backend->setWindowIcon(icon->bitmap_, reuseResource);
            }
            else
            {
                result = impl_->backend->setWindowIcon(nullptr);
            }
            if (result == Result::Success)
                impl_->icon = std::move(icon);
        }
        return result;
    }

    Result Window::Reparent(Window& parent)
    {
        if (!IsCreated())
            return Result::InvalidState;
        // Owned popups retain their placement/owner contract. This operation moves native child windows only.
        if (impl_->config.popupPlacement.has_value())
            return Result::NotSupported;
        if (&platform_ != &parent.platform_ || this == &parent)
            return Result::InvalidArgument;
        if (!parent.IsCreated() || (!impl_->parent && !impl_->externalChild) || !CanDestroy() || !parent.CanDestroy())
            return Result::InvalidState;
        for (Window* ancestor = &parent; ancestor; ancestor = ancestor->impl_->parent)
            if (ancestor == this)
                return Result::InvalidArgument;
        if (impl_->parent == &parent)
            return Result::Success;
        auto* previous = impl_->parent;
        parent.impl_->children.push_back(this);
        if (previous != nullptr)
            std::erase(previous->impl_->children, this);
        impl_->parent = &parent;
        const internal::WindowBackendAccess::DispatchScope dispatch(*this);
        const internal::PlatformContextAccess::DispatchScope contextDispatch(platform_);
        const auto result = impl_->backend->reparent(*parent.impl_->backend);
        if (result != Result::Success)
        {
            std::erase(parent.impl_->children, this);
            if (previous != nullptr)
                previous->impl_->children.push_back(this);
            impl_->parent = previous;
        }
        else
        {
            impl_->config.parent = &parent;
            impl_->externalChild = false;
        }
        return result;
    }

    Window* Window::GetParent() const
    {
        platform_.AssertCurrentThread();
        return impl_->parent;
    }

    std::expected<EventConnection, Result> Window::Listen(EventCallback callback)
    {
        return Listen(std::move(callback), false);
    }

    std::expected<EventConnection, Result> Window::ListenBeforeUserCallbacks(EventCallback callback)
    {
        return Listen(std::move(callback), true);
    }

    std::expected<EventConnection, Result> Window::Listen(EventCallback callback, bool beforeUserCallbacks)
    {
        platform_.AssertCurrentThread();
        if (!callback)
            return std::unexpected(Result::InvalidArgument);
        if (!internal::WindowBackendAccess::CanConfigure(*this) || impl_->listeners->IsClosed())
            return std::unexpected(Result::InvalidState);
        const uint64_t id = impl_->listeners->Add(std::move(callback), beforeUserCallbacks);
        return EventConnection(impl_->listeners, id, std::this_thread::get_id());
    }

    Result Window::PresentBitmap(const BitmapBuffer& bitmap)
    {
        if (!IsCreated())
            return Result::InvalidState;
        if (!IsConfigured())
            return Result::InvalidState;
        if (PixelSize{static_cast<int32_t>(bitmap.width), static_cast<int32_t>(bitmap.height)} !=
            impl_->clientArea.pixels)
        {
            return Result::InvalidArgument;
        }
        return impl_->backend->presentBitmap(bitmap);
    }

    std::expected<BitmapBufferLease, Result> Window::AcquireBitmapBuffer(Size pixelSize)
    {
        platform_.AssertCurrentThread();
        if (!IsCreated() || !IsConfigured())
            return std::unexpected(Result::InvalidState);
        if (pixelSize.x <= 0 || pixelSize.y <= 0 ||
            PixelSize{pixelSize.x, pixelSize.y} != impl_->clientArea.pixels)
            return std::unexpected(Result::InvalidArgument);
        return impl_->backend->acquireBitmapBuffer(pixelSize);
    }

    Window* Window::GetOwner() const
    {
        platform_.AssertCurrentThread();
        return impl_->owner;
    }

    EventResponse Window::DispatchEvent(const AnyEvent& event)
    {
        if (impl_->state == Impl::State::Creating || impl_->state == Impl::State::PreCreate ||
            impl_->state == Impl::State::Destroyed)
        {
            return EventResponse::Unhandled;
        }

        const bool lifecycle = std::holds_alternative<EventWindowDestroying>(event) ||
                               std::holds_alternative<EventWindowDestroyed>(event);
        if (!lifecycle && !IsCreated())
            return EventResponse::Unhandled;

        // Child controls share their top-level's modal input gate. Owned dialogs are separate top-levels.
        if (std::holds_alternative<EventKeyDown>(event) || std::holds_alternative<EventKeyUp>(event) ||
            std::holds_alternative<EventTextInput>(event) || std::holds_alternative<EventMouseButton>(event) ||
            std::holds_alternative<EventMouseMove>(event) || std::holds_alternative<EventMouseWheel>(event) ||
            std::holds_alternative<EventDragDropFile>(event) || std::holds_alternative<EventCloseRequested>(event))
        {
            for (const Window* window = this; window; window = window->impl_->parent)
                if (window->impl_->modalBlockers != 0)
                    return EventResponse::Handled;
        }

        if (const auto* sizeEvent = std::get_if<EventClientAreaSizeChanged>(&event); sizeEvent != nullptr)
        {
            if (impl_->configured && impl_->clientArea == sizeEvent->size)
                return EventResponse::Unhandled;
            impl_->clientArea = sizeEvent->size;
            impl_->config.clientSize = sizeEvent->size.logical;
            impl_->configured = true;
        }

        if (std::holds_alternative<EventWindowDestroyed>(event))
        {
            impl_->state = Impl::State::Destroying;
            impl_->nativeTeardown = true;
        }
        const internal::WindowBackendAccess::DispatchScope ownerDispatch(*this);
        const internal::PlatformContextAccess::DispatchScope contextDispatch(platform_);
        const EventResponse response = impl_->listeners->Dispatch(event);
        if (std::holds_alternative<EventWindowDestroyed>(event))
        {
            impl_->configured = false;
            impl_->state = Impl::State::Destroyed;
            impl_->listeners->Close();
            SetOwnerModalBlocked(false);
            if (auto* family = impl_->Family())
                std::erase(family->impl_->children, this);
            impl_->parent = nullptr;
            impl_->owner = nullptr;
            for (Window* child : impl_->children)
            {
                child->impl_->parent = nullptr;
                child->impl_->owner = nullptr;
                child->impl_->ownerModalActive = false;
            }
            impl_->children.clear();
            impl_->backend->setCursor(nullptr);
            impl_->cursorBackend.reset();
            impl_->cursor.reset();
            impl_->icon.reset();
        }
        return response;
    }
}  // namespace LWS
