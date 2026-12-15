#pragma once
#include <LWSUI/Control.hpp>
#include <LWSUI/Menu.hpp>
#include <LWS/Window.hpp>
#include <cstdint>
#include <expected>
namespace LWSUI
{
    namespace internal
    {
        class MenuSession;
        struct MenuSessionAccess;
        struct UIHostTestAccess;
    }  // namespace internal
    struct PopupOptions
    {
        bool allowOutsideInput = false;
        bool closeOnFocusLoss = false;
    };
    // Window must outlive host. The host owns root and popup trees; focus/capture
    // and popup owners are checked non-owning handles. Callbacks run on the UI thread.
    class UIHost
    {
      public:

        explicit UIHost(LWS::Window& window, Theme theme = {});
        ~UIHost();
        // On supported backends, draw this host directly to its window instead of presenting a CPU bitmap.
        bool SetWindowRenderTarget();
        void SetRoot(std::unique_ptr<Control> root);
        Control* Root() const { return root_.get(); }
        LWS::Window& Window() const { return window_; }
        const Theme& Style() const { return theme_; }
        void SetTheme(Theme theme)
        {
            CloseMainMenu();
            theme_ = std::move(theme);
            Invalidate(true);
        }
        void Invalidate(bool recalculateLayout = false);
        void Update();
        /// Update and render a configured window while it remains hidden.
        void RenderFrameWhileHidden();
        // Opt-in synchronous rendering on size notifications; never runs deferred application work.
        void SetRedrawOnResize(bool enabled) { redrawOnResize_ = enabled; }
        bool RedrawOnResize() const { return redrawOnResize_; }
        // Draw a thin client-side outline around a top-level window's surface.
        void SetClientFrameBorderVisible(bool visible)
        {
            if (clientFrameBorderVisible_ != visible)
            {
                clientFrameBorderVisible_ = visible;
                Invalidate();
            }
        }
        // Windows uses native window DPI, not a ratio distorted by rounded logical dimensions.
        // Arrangement and painting must use the same scale. Other backends retain paired metrics.
        std::optional<LWS::ContentScale> DrawingScale() const;
        Size MeasureText(std::string_view text, float width, bool wrap, const FontSpec& font);
        size_t HitTestText(std::string_view text, float x, const FontSpec& font);
        float MeasureCaret(std::string_view text, size_t byteOffset, const FontSpec& font);
        std::vector<TextLine> MeasureTextLines(std::string_view text, float width, const FontSpec& font);
        TextPosition HitTestText(std::string_view text, float x, float y, float width, const FontSpec& font);
        TextCaret MeasureTextCaret(std::string_view text, TextPosition position, float width, const FontSpec& font);
        const Theme& PopupStyle() const { return popupStyle_ ? *popupStyle_ : theme_; }
        void SetPopupStyle(Theme style) { popupStyle_ = std::move(style); }
        bool Route(Input input);
        // Application-defined keyboard commands, including commands over owned popups.
        // Service dialogs, context menus and captured gestures retain exclusive input.
        LWSUI::Event<void(const Input&, bool&)> OnCommandInput;
        // Key presses that menus, popups and controls did not consume.
        // A handler can set handled and must not destroy the host during dispatch.
        LWSUI::Event<void(const Input&, bool&)> OnUnhandledKeyDown;
        bool Focus(Control* control);
        void SetInvalidEditPolicy(InvalidEditPolicy policy) { invalidEditPolicy_ = policy; }
        InvalidEditPolicy GetInvalidEditPolicy() const { return invalidEditPolicy_; }
        bool IsFocused(const Control& control) const { return focus_.Get() == &control; }
        bool HasFocusWithin(const Control& control) const;
        bool HasHoverWithin(const Control& control) const;
        // Replacement can fail if the current popup rejects committed closure.
        // Allows outside controls to receive input without dismissing the overlay.
        bool OpenPopup(Control& owner, std::unique_ptr<Control> popup, Rect bounds,
                       std::function<void(EditPhase)> closed = {}, bool modal = false, PopupOptions options = {});
        void SetPopupCloseOnFocusLoss(bool value) { popupCloseOnFocusLoss_ = value; }
        void ClosePopup(EditPhase phase = EditPhase::Commit);
        bool HasPopupWithin(const Control& control) const;
        bool ShowContextMenu(Control& owner, const ContextMenuRequest&, std::vector<ContextMenuItem> items);
        /// Opens menu items in an owned LWS popup window at a parent-client logical position.
        bool ShowContextMenuPopup(Control& owner, std::vector<MenuItem> items, LWS::Point anchor);
        void CloseContextMenu();
        bool HasContextMenu() const;
        bool HasPopup() const { return popup_ != nullptr; }
        bool Finish(EditPhase phase);
        const Control* LogicalParent(const Control& control) const;
        InvalidEditPolicy DeparturePolicy(const Control& control) const;
        // Includes the subtree and its logically owned popup. Also supports detached controls.
        static std::vector<ValidationIssue> CollectValidationIssues(const Control& root);
        void ShowMessageBox(Control& owner, std::string title, std::string message,
                            std::function<void()> dismissed = {});
        struct DecisionAction
        {
            std::string caption;
            std::function<void()> selected;
        };
        // Suspends any popup and its draft until a decision is made.
        bool ShowDecisionBox(Control& owner, std::string title, std::string message,
                             std::vector<DecisionAction> actions, std::string cancelCaption,
                             std::function<void()> cancelled = {});
        // Main menu. Docked bars sit in the window and shrink the root rect; a floating bar
        // is code-positioned and overlays the root. Dropdowns are popup windows owned by the
        // session. Every entry point closes any open menu first.
        void SetMainMenu(std::unique_ptr<MenuBar> menu, MenuDock dock = MenuDock::Top);
        MenuBar* MainMenu() const { return menuBar_.get(); }
        bool HasMainMenu() const { return menuBar_ != nullptr; }
        void SetMainMenuDock(MenuDock dock);
        MenuDock MainMenuDock() const { return dock_; }
        /// Floating-bar origin, clamped to the client area; ignored for docked bars.
        void SetMainMenuPosition(float x, float y);
        void ClearMainMenu();
        bool HasOpenMenu() const;
        void CloseMainMenu();
        /// Closes this host's open menu when a mouse button is pressed on another window in the same context.
        /// The input remains unhandled so the registered window continues its normal interaction. Retain the
        /// returned connection for as long as dismissal should remain active.
        [[nodiscard]] std::expected<LWS::EventConnection, LWS::Result> RegisterMenuDismissalSurface(
            LWS::Window& surface);
        // Structural changes requested by control callbacks must be posted, including
        // Remove/Clear/SetRoot and replacing definitions of an attached SettingsView.
        // Post on a surviving ancestor, not the child being removed. The callback runs
        // before the next traversal and is discarded if its owner has detached.
        // This explicit rule avoids making every callback support synchronous destruction.
        // Host-managed popup closing is safe during dispatch: it retires the popup tree.
        void Post(ControlHandle owner, std::function<void(Control&)> callback);
        void ReportError(std::string message) { OnError.Raise(message); }
        LWSUI::Event<void(const std::string&)> OnError;

      private:

        friend class Control;
        friend class internal::MenuSession;
        friend struct internal::MenuSessionAccess;
        friend struct internal::UIHostTestAccess;
        void Capture(Control* control);
        void ReleaseCapture(Control* control);
        void Detached(Control& control);
        void ScheduleUpdate();
        void Invalidate(bool recalculateLayout, bool scheduleUpdate);
        void UpdateCore(bool processDeferred, bool allowHidden = false);
        bool RenderFrame(bool allowHidden);
        bool Event(const LWS::AnyEvent&);
        bool IsResizePaintDeferred() const;
        bool InPopup(Control* control) const;
        Control* HitInput(float x, float y) const;
        bool FinishDeparture(Control& control, EditPhase phase);
        void ShowBlockedDepartureFeedback(Control& control);
        enum class DialogKind
        {
            Information,
            Decision
        };
        bool ShowDialog(Control& owner, std::string title, std::string message, std::vector<DecisionAction> actions,
                        std::string cancelCaption, std::function<void()> cancelled, DialogKind kind);
        bool PrepareDeparture(Control* next, EditPhase phase);
        bool RequestContextMenu(Input input, bool keyboard);
        bool RouteContextMenu(const Input&);
        bool ContextMenuOwnerValid() const;
        void Hover(Control* control);
        void UpdateCursor();
        void RenderTooltip(Canvas&);
        /// Panel style: popup style, or the theme with the popup surface as background.
        Theme MenuPanelStyle() const;
        void LayoutMainMenu(float width, float height);
        LWS::Window& window_;
        Theme theme_;
        std::optional<Theme> popupStyle_;
        Canvas canvas_;
        uint64_t layoutGeneration_ = 0;
        std::unique_ptr<Control> root_, popup_, contextMenu_;
        // Retired popups survive until the next update, so a popup may close itself.
        std::vector<std::unique_ptr<Control>> retired_;
        ControlHandle focus_, capture_, popupOwner_, hover_, pointerHover_;
        std::function<void(EditPhase)> popupClosed_;
        Rect popupBounds_, contextMenuBounds_;
        ControlHandle contextMenuOwner_, blockedDepartureField_;
        InvalidEditPolicy invalidEditPolicy_ = InvalidEditPolicy::KeepInvalid;
        bool suppressPointerRelease_ = false;
        bool popupModal_ = false, popupAllowsOutsideInput_ = false, popupCloseOnFocusLoss_ = false,
             cursorApplied_ = false;
        std::optional<DialogKind> dialogKind_;
        LWS::CursorShape cursorShape_ = LWS::CursorShape::Arrow;
        std::vector<std::pair<ControlHandle, std::function<void(Control&)>>> deferred_;
        std::unique_ptr<internal::MenuSession> menuSession_;
        std::unique_ptr<MenuBar> menuBar_;
        MenuDock dock_ = MenuDock::Top;
        float floatingX_ = 0, floatingY_ = 0;
        Rect barBounds_, rootBounds_;
        bool layoutDirty_ = true, paintDirty_ = true, updating_ = false;
        bool redrawOnResize_ = false, resizePending_ = false;
#ifdef LWS_HAS_WAYLAND_BACKEND
        bool resizeFrameUpdatePosted_ = false;
#endif
        bool clientFrameBorderVisible_ = false;
        LWS::EventConnection listener_;
#ifdef LWS_HAS_WIN32_BACKEND
        LWS::EventConnection win32HitTestListener_;
#endif
        bool updatePending_ = false;
        std::shared_ptr<UIHost*> lifetime_ = std::make_shared<UIHost*>(this);
    };
    LWS::string_type NativeText(std::string_view text);
}  // namespace LWSUI
