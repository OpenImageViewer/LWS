#pragma once

#include <LWS/Bitmap.hpp>
#include <LWS/Cursor.hpp>
#include <LWS/Event.hpp>
#include <LWS/Platform.hpp>
#include <LWS/Result.hpp>
#include <LWS/WindowIcon.hpp>
#include <LWS/WindowTypes.hpp>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace LWS::internal
{
    class WindowBackendAccess;
}

namespace LWS
{
    /// A stable-address window permanently bound to one active PlatformContext.
    ///
    /// Failed Create() attempts may retry. After the first successful native lifetime ends, the object is terminal and
    /// another native lifetime requires another Window. The borrowed context must outlive this complete C++ object.
    ///
    /// @par Thread safety
    /// Every operation requires the bound context thread. Debug builds assert affinity; wrong-thread release use is
    /// undefined. The C++ object must survive all active native/event dispatch, including nested dispatch.
    /// Destroy() may run from a callback; deleting the executing C++ object may not.
    /// Every Window owns its native resource. External hosting creates an owned child rather than wrapping
    /// a foreign window with partial capabilities and special teardown rules. Native/toolkit adapters supply
    /// the parenting boundary without imposing borrowed-window policy on ordinary Win32 or Wayland windows.
    /// Typed native handles are borrowed from Create() until native teardown begins, including orderly cleanup
    /// notification. Backend failure invalidates access immediately. Clients must not destroy the native window directly.
    class Window final
    {
      public:

        explicit Window(PlatformContext& platform);
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;
        Window(Window&&) = delete;
        Window& operator=(Window&&) = delete;

        [[nodiscard]] Result Create(const WindowConfig& config = {});
        [[nodiscard]] Result Destroy();
        [[nodiscard]] bool IsCreated() const;
        /// True when Create() was called with an engaged WindowConfig::popupPlacement.
        [[nodiscard]] bool IsPopup() const;
        /// True for a created managed or externally hosted child window, excluding popups.
        [[nodiscard]] bool IsChild() const;

        [[nodiscard]] PlatformContext& GetPlatformContext();
        [[nodiscard]] const PlatformContext& GetPlatformContext() const;

        [[nodiscard]] Result SetTitle(const string_type& title);
        [[nodiscard]] string_type GetTitle() const;
        [[nodiscard]] Result SetVisible(bool visible);
        [[nodiscard]] bool IsVisible() const;

        /// Returns the last published client-area size in both logical units and pixels.
        /// The client area excludes title bars, borders, and other window decorations.
        ///
        /// `logical` is the stable layout size the application aims to preserve when
        /// display scaling changes. It describes the space used for UI layout and
        /// requested window sizes, independently of how many pixels draw that space.
        /// On Win32, these are 96-DPI units; on Wayland, they are surface coordinates.
        ///
        /// For example, preserving a width of 600 logical units means:
        /// - At 100% scaling: 600 pixels.
        /// - At 150% scaling: 900 pixels.
        /// - At 200% scaling: 1200 pixels.
        /// The logical width stays 600 while the pixel width changes.
        /// Resizing, native window constraints, or rounding can still change the
        /// reported logical size; it is not a fixed measurement in inches or millimetres.
        ///
        /// `pixels`, when present, is the exact client-area size needed for rendering.
        /// On Win32, it comes from native client dimensions. On Wayland, each logical
        /// dimension is multiplied by the surface scale and rounded upward.
        ///
        /// When pixels are available, both sizes describe the same backend update.
        /// Size listeners observe the published pair before running; show-state listeners
        /// can run before that publication and still observe the previous pair.
        /// Nested dispatch can publish a newer pair before an outer listener resumes.
        /// Scale() returns pixels per logical unit on each axis, including rounding;
        /// it returns nullopt if pixels are absent or either logical dimension is zero.
        /// Use `logical` for UI layout and `pixels` for rendering dimensions.
        ///
        /// When native metrics are unavailable, logical size comes from the backend
        /// while created or the stored configuration otherwise, and pixels is nullopt.
        /// This includes initial Wayland configuration, remapping, and native teardown
        /// or backend failure. Pixels can remain available during orderly cleanup.
        [[nodiscard]] ClientAreaMetrics GetClientAreaMetrics() const;

        /// Requests movement, resizing, or both; omitted fields remain unchanged.
        /// Does not issue a show-state request or override one made by a geometry listener.
        /// Requires a created window and at least one field. Supplied size must be positive.
        /// Explicit position on a Wayland top-level window returns NotSupported without resizing.
        /// On a popup, position restates the popup anchor and size restates the popup size. Wayland
        /// repositions a mapped popup when xdg-shell version 3 or newer is available; the compositor
        /// resolves the resulting popup geometry.
        /// Win32 submits combined geometry in one native operation. Wayland child position
        /// and content may take effect on separate parent/child commits; a child resize stages
        /// its viewport and input region together before committing the child surface.
        /// Completion is not synchronous.
        [[nodiscard]] Result RequestPlacement(const WindowPlacementRequest& request);
        /// Returns logical client size and optional position, using stored values outside creation.
        /// Win32 top-level position is the restored placement in DPI-normalized screen coordinates;
        /// child position is relative to the parent's client area; popup position is the resolved
        /// parent-relative popup origin after screen adjustment. Wayland top-level and popup
        /// position is unavailable. Position and size are not an atomic native observation.
        [[nodiscard]] WindowPlacement GetPlacement() const;
        /// Current outer bounds in native Win32 screen coordinates under the thread DPI context.
        /// Includes window decorations and matches the coordinate space of Win32 monitor rectangles.
        /// Supports managed and externally hosted children. A minimized window may be off screen.
        /// Wayland does not expose absolute screen bounds and returns NotSupported.
        [[nodiscard]] std::expected<Rect, Result> GetScreenBounds() const;
        /// Returns the monitor most recently entered by this window's surface, falling back to the primary monitor
        /// until the compositor reports an output association. Wayland cannot report absolute window bounds.
        [[nodiscard]] std::expected<MonitorDesc, Result> GetCurrentMonitorInfo() const;
        /// Sets application resize limits for a created window. Dimensions must be nonnegative;
        /// each nonzero maximum must be at least its minimum. Zero means no application limit on that axis.
        [[nodiscard]] Result SetClientSizeLimits(ClientSizeLimits limits);
        /// Returns backend limits while created, otherwise stored configuration limits, in logical units.
        [[nodiscard]] ClientSizeLimits GetClientSizeLimits() const;
        [[nodiscard]] Result Center(CenterTarget target);

        /// Requires a created top-level window. Enabled modes are unsupported on Wayland, children, and popups.
        /// Aligns visible edges within 12 logical units during dragging, including BeginWindowDrag(Move).
        /// Screen edges use monitor work areas. Window targets align only opposite edges with positive overlap.
        /// Other windows must be visible, non-minimized top-level windows.
        /// LWS targets in this context must also enable snapping to other windows, regardless of role.
        /// Dragging either a Leader or an unattached Follower can attach them in this context. Both enable other-window
        /// snapping. Leader movement carries its followers. Independent follower movement detaches it.
        /// Resizing, hiding, show-state changes, destruction, or disabling other-window snapping releases attachments.
        /// Other applications remain snap targets without attachments. Fullscreen windows do not participate.
        [[nodiscard]] Result SetSnappingMode(WindowSnappingMode mode);
        [[nodiscard]] WindowSnappingMode GetSnappingMode() const;
        /// Requires a created window. Leader and Follower roles support only Win32 top-level windows.
        /// Actual role changes release attachments and publish EventSnappingStateChanged. No-op changes do not.
        [[nodiscard]] Result SetSnappingRole(WindowSnappingRole role);
        /// Context-thread snapshot. Outside creation retains the configured role with no attachments.
        [[nodiscard]] WindowSnappingState GetSnappingState() const;
        /// Restores this window as a snapped follower of `leader`, aligning their nearest overlapping edges when they
        /// are within the normal snapping distance. Both windows must be visible, enabled, and correctly roled.
        /// Unsupported on non-Win32 backends.
        [[nodiscard]] Result RestoreSnappingAttachment(Window& leader);
        /// Idempotently detaches a follower or releases a leader's followers without changing role or mode.
        /// Requires a created window. Also cancels attachment for the current drag.
        [[nodiscard]] Result ReleaseSnappingAttachments();

        [[nodiscard]] Result SetWindowMode(WindowMode mode);
        [[nodiscard]] WindowMode GetWindowMode() const;
        /// Maximized requests a windowed, maximized top-level window, leaving fullscreen if necessary.
        /// Win32 keeps the current monitor and retains the normal client size where it fits.
        /// Child maximization and Wayland minimization return NotSupported. On Wayland, Success means
        /// the request was issued; the compositor controls the resulting state, output, and timing.
        [[nodiscard]] Result RequestShowState(WindowShowState state);
        /// Returns the last show state requested by Create() or RequestShowState().
        [[nodiscard]] WindowShowState GetRequestedShowState() const;
        /// Returns the backend's current show state. During EventWindowDestroying, returns the last reported state.
        /// Returns Restored before creation and after destruction.
        [[nodiscard]] WindowShowState GetReportedShowState() const;
        [[nodiscard]] bool IsConfigured() const;

        [[nodiscard]] Result RequestActivation();
        // Shell integrations can provide an activation token for input that occurred outside this client.
        [[nodiscard]] Result RequestActivation(std::string_view activationToken);
        [[nodiscard]] bool HasKeyboardFocus() const;
        [[nodiscard]] Result SetWindowStyles(WindowStyleFlags styles);
        [[nodiscard]] WindowStyleFlags GetWindowStyles() const;
        [[nodiscard]] Result SetAlwaysOnTop(bool onTop);
        [[nodiscard]] bool IsAlwaysOnTop() const;
        [[nodiscard]] Result SetTransparent(bool transparent);
        [[nodiscard]] bool IsTransparent() const;
        [[nodiscard]] Result SetBackgroundColor(LLUtils::Color color);
        [[nodiscard]] Result SetEraseBackground(bool erase);
        [[nodiscard]] bool IsBackgroundErasureEnabled() const;
        [[nodiscard]] Result SetDragAndDropEnabled(bool enable);
        /// Starts an outgoing file drag. Preview pixels and hotspot are in bitmap pixels; omit the
        /// preview to use the platform's default drag image. Returns NotSupported if unavailable.
        [[nodiscard]] Result BeginFileDrag(const std::filesystem::path& path, const BitmapBuffer* preview = nullptr,
                                           Point hotspot = {});

        [[nodiscard]] bool IsMouseInClientRect() const;
        [[nodiscard]] Point GetMousePosition() const;
        [[nodiscard]] Result SetPointerLocked(bool locked);
        [[nodiscard]] Result BeginWindowDrag(WindowDragOperation operation);

        /// Applies a cursor while preserving visibility; select CursorShape::Arrow to reset.
        /// May be configured before Create(); a moved-from cursor is invalid.
        [[nodiscard]] Result SetMouseCursor(Cursor cursor);
        [[nodiscard]] Result SetMouseCursorVisible(bool visible);
        /// Applies a custom icon, or clears it for nullopt, retaining native resource reuse.
        /// May be configured before Create(); an engaged moved-from icon is invalid.
        [[nodiscard]] Result SetWindowIcon(std::optional<WindowIcon> icon);

        /// Reparents an owned child within the context. Backends without reparenting support return NotSupported.
        [[nodiscard]] Result Reparent(Window& parent);
        /// Returns only an LWS-managed parent. An external native parent has no Window wrapper and returns nullptr.
        [[nodiscard]] Window* GetParent() const;
        /// Borrowed owner of an owned top-level, distinct from a child/popup parent.
        [[nodiscard]] Window* GetOwner() const;
        /// Registrations made during a listener traversal become active when its outermost traversal completes.
        /// Publication precedes retired-capture destruction, which may itself reenter dispatch.
        /// Destruction notifications include pending registrations so newly attached resources can still clean up.
        [[nodiscard]] std::expected<EventConnection, Result> Listen(EventCallback callback);
        /// Registers a listener before ordinary listeners. Use for framework input handling that must run before
        /// client callbacks can consume an event. The returned connection controls the listener's lifetime.
        [[nodiscard]] std::expected<EventConnection, Result> ListenBeforeUserCallbacks(EventCallback callback);
        /// Presents pixels borrowed for this call. Wayland copies ordinary source buffers into shared memory;
        /// a buffer returned by AcquireBitmapBuffer is attached directly and must not be written again until reacquired.
        [[nodiscard]] Result PresentBitmap(const BitmapBuffer& bitmap);
        /// Acquires writable backend storage. The lease keeps the mapping alive even if the window is destroyed.
        /// The backend can reuse the buffer after the next acquisition or presentation, so stop writing at that point.
        [[nodiscard]] std::expected<BitmapBufferLease, Result> AcquireBitmapBuffer(Size pixelSize);

      private:

        friend class Timer;
        [[nodiscard]] std::expected<EventConnection, Result> Listen(EventCallback callback, bool beforeUserCallbacks);

        friend class internal::WindowBackendAccess;

        [[nodiscard]] EventResponse DispatchEvent(const AnyEvent& event);
        void SetOwnerModalBlocked(bool blocked);

        [[nodiscard]] Result Create(const WindowConfig& config, Handle externalParent);
        [[nodiscard]] bool CanDestroy() const;
#ifndef NDEBUG
        size_t dispatchDepth_{};
#endif
        PlatformContext& platform_;
        class Impl;
        std::unique_ptr<Impl> impl_;
    };
}  // namespace LWS
