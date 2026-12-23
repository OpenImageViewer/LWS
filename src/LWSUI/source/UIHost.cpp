#include <LWSUI/internal/ControlTree.hpp>
#include <LWSUI/internal/ClientFrameBorder.hpp>
#include <LWSUI/UIHost.hpp>
#include <LWSUI/Primitives.hpp>
#include <LWSUI/Containers.hpp>
#include "ContextMenu.hpp"
#include "MenuHost.hpp"
#include <LWS/Platform.hpp>
#include <LWS/Cursor.hpp>
#include <algorithm>
#ifdef LWS_HAS_WAYLAND_BACKEND
    #include <LWS/Wayland/WindowExtensions.hpp>
#endif
#ifdef LWS_HAS_WIN32_BACKEND
    #include <LWS/Win32/WindowExtensions.hpp>
#endif
#ifdef _WIN32
    #include <windows.h>
#endif
namespace LWSUI
{
    namespace
    {
        bool Available(Control* control)
        {
            if (!control)
                return false;
            for (; control; control = control->Parent())
                if (!control->Visible() || !control->Enabled())
                    return false;
            return true;
        }
    }  // namespace
    LWS::string_type NativeText(std::string_view text)
    {
#ifdef _WIN32
        int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
        std::wstring result(size, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), size);
        return result;
#else
        return std::string(text);
#endif
    }
    UIHost::UIHost(LWS::Window& window, Theme theme) : window_(window), theme_(theme)
    {
        auto listener = window.Listen(
            [this](const auto& e) { return Event(e) ? LWS::EventResponse::Handled : LWS::EventResponse::Unhandled; });
        if (!listener)
            throw std::runtime_error("Cannot register UI window listener");
        listener_ = std::move(*listener);
#ifdef LWS_HAS_WAYLAND_BACKEND
        // Let the Wayland canvas render into the same shared memory buffer that is presented.
        canvas_.SetWindowTarget(window_);
#endif
#ifdef LWS_HAS_WIN32_BACKEND
        auto hitTestListener = LWS::Win32::Listen(
            window_,
            [this](const LWS::Win32::PlatformEvent& event) -> std::optional<LRESULT>
            {
                const auto* hitTest = std::get_if<LWS::Win32::NonClientHitTestEvent>(&event);
                if (hitTest && menuBar_)
                {
                    const float x = float(hitTest->position.x);
                    const float y = float(hitTest->position.y);
                    if (menuBar_->WindowButtonEnabled(internal::MenuWindowAction::Maximize) &&
                        menuBar_->HitWindowButton(x, y) == internal::MenuWindowAction::Maximize)
                        return HTMAXBUTTON;
                }
                return std::nullopt;
            });
        if (!hitTestListener)
            throw std::runtime_error("Cannot register Win32 caption hit-test listener");
        win32HitTestListener_ = std::move(*hitTestListener);
#endif
    }
    bool UIHost::SetWindowRenderTarget()
    {
        const bool enabled = canvas_.SetWindowTarget(window_);
        if (enabled)
            Invalidate(true);
        return enabled;
    }
    UIHost::~UIHost()
    {
        *lifetime_ = nullptr;
        listener_ = {};
#ifdef LWS_HAS_WIN32_BACKEND
        win32HitTestListener_ = {};
#endif
        CloseMainMenu();
        menuSession_.reset();
        CloseContextMenu();
        if (dialogKind_ == DialogKind::Decision)
            ClosePopup(EditPhase::Cancel);
        popupClosed_ = {};
        popupOwner_ = {};
        if (popup_)
            popup_->Attach(nullptr, nullptr);
        if (root_)
            root_->Attach(nullptr, nullptr);
        for (auto& item : retired_)
            item->Attach(nullptr, nullptr);
    }
    void UIHost::SetRoot(std::unique_ptr<Control> root)
    {
        CloseMainMenu();
        const bool decision = dialogKind_ == DialogKind::Decision;
        ClosePopup(EditPhase::Cancel);
        if (decision)
            ClosePopup(EditPhase::Cancel);
        if (root_)
        {
            root_->Finish(EditPhase::Cancel);
            root_->Attach(nullptr, nullptr);
        }
        root_ = std::move(root);
        if (root_)
            root_->Attach(this, nullptr);
        Invalidate(true);
    }
    void UIHost::SetMainMenu(std::unique_ptr<MenuBar> menu, MenuDock dock)
    {
        CloseMainMenu();
        CloseContextMenu();
        if (menuBar_)
            menuBar_->Attach(nullptr, nullptr);
        menuBar_ = std::move(menu);
        if (menuBar_ && !menuSession_)
            menuSession_ = std::make_unique<internal::MenuSession>(*this);
        dock_ = dock;
        if (menuBar_)
        {
            menuBar_->Attach(this, nullptr);
            menuBar_->stretch = dock_ != MenuDock::Floating;
            menuBar_->floating = dock_ == MenuDock::Floating;
        }
        Invalidate(true);
    }
    void UIHost::SetMainMenuDock(MenuDock dock)
    {
        if (dock_ == dock)
            return;
        CloseMainMenu();
        dock_ = dock;
        if (menuBar_)
        {
            menuBar_->stretch = dock_ != MenuDock::Floating;
            menuBar_->floating = dock_ == MenuDock::Floating;
        }
        Invalidate(true);
    }
    void UIHost::SetMainMenuPosition(float x, float y)
    {
        floatingX_ = x;
        floatingY_ = y;
        if (dock_ == MenuDock::Floating)
        {
            CloseMainMenu();
            Invalidate(true);
        }
    }
    void UIHost::ClearMainMenu()
    {
        CloseMainMenu();
        if (menuBar_)
            menuBar_->Attach(nullptr, nullptr);
        menuBar_.reset();
        Invalidate(true);
    }
    bool UIHost::HasOpenMenu() const
    {
        return menuSession_ && (menuSession_->Active() || menuSession_->HasLevels());
    }
    void UIHost::CloseMainMenu()
    {
        if (menuSession_)
            menuSession_->Close();
    }
    std::expected<LWS::EventConnection, LWS::Result> UIHost::RegisterMenuDismissalSurface(LWS::Window& surface)
    {
        if (&surface.GetPlatformContext() != &window_.GetPlatformContext())
            return std::unexpected(LWS::Result::InvalidArgument);
        return surface.ListenBeforeUserCallbacks(
            [weak = std::weak_ptr(lifetime_)](const LWS::AnyEvent& event)
            {
                if (const auto* button = std::get_if<LWS::EventMouseButton>(&event); button && button->pressed)
                    if (const auto lifetime = weak.lock(); lifetime && *lifetime && (*lifetime)->HasOpenMenu())
                        (*lifetime)->CloseMainMenu();
                return LWS::EventResponse::Unhandled;
            });
    }
    Theme UIHost::MenuPanelStyle() const
    {
        auto style = PopupStyle();
        if (!popupStyle_)
            style.background = theme_.popupSurface;
        return style;
    }
    void UIHost::Post(ControlHandle owner, std::function<void(Control&)> callback)
    {
        deferred_.push_back({std::move(owner), std::move(callback)});
        ScheduleUpdate();
    }
    void UIHost::Invalidate(bool recalculateLayout)
    {
        Invalidate(recalculateLayout, true);
    }
    void UIHost::Invalidate(bool recalculateLayout, bool scheduleUpdate)
    {
        paintDirty_ = true;
        layoutDirty_ |= recalculateLayout;
        // Explicit layout changes also invalidate width corrections made earlier in this update.
        if (recalculateLayout)
            ++layoutGeneration_;
        if (scheduleUpdate)
            ScheduleUpdate();
    }
    void UIHost::ScheduleUpdate()
    {
        if (!*lifetime_ || updatePending_ || updating_ || !window_.IsCreated() || !window_.IsVisible())
            return;
        updatePending_ = true;
        const auto result = window_.GetPlatformContext().PostTask(
            [weak = std::weak_ptr(lifetime_)]
            {
                if (auto lifetime = weak.lock(); lifetime && *lifetime)
                {
                    auto& host = **lifetime;
                    host.updatePending_ = false;
                    host.Update();
                }
            });
        if (result != LWS::Result::Success)
        {
            updatePending_ = false;
            ReportError("Cannot schedule UI update");
        }
    }
    std::optional<LWS::ContentScale> UIHost::DrawingScale() const
    {
#ifdef LWS_HAS_WIN32_BACKEND
        if (const auto dpi = LWS::Win32::GetDpi(window_); dpi)
            return LWS::ContentScale{double(*dpi) / 96.0, double(*dpi) / 96.0};
#endif
        return window_.GetClientAreaMetrics().Scale();
    }
    Size UIHost::MeasureText(std::string_view text, float width, bool wrap, const FontSpec& font)
    {
        const auto measured = canvas_.MeasureText(text, width, font, wrap);
        return {wrap ? width : measured.width, measured.height};
    }
    size_t UIHost::HitTestText(std::string_view text, float x, const FontSpec& font)
    {
        return canvas_.HitTestText(text, x, font);
    }
    float UIHost::MeasureCaret(std::string_view text, size_t byteOffset, const FontSpec& font)
    {
        return canvas_.Caret(text, byteOffset, font);
    }
    std::vector<TextLine> UIHost::MeasureTextLines(std::string_view text, float width, const FontSpec& font)
    {
        return canvas_.TextLines(text, width, font);
    }
    TextPosition UIHost::HitTestText(std::string_view text, float x, float y, float width, const FontSpec& font)
    {
        return canvas_.HitTestText(text, x, y, width, font);
    }
    TextCaret UIHost::MeasureTextCaret(std::string_view text, TextPosition position, float width, const FontSpec& font)
    {
        return canvas_.CaretBounds(text, position, width, font);
    }
    void UIHost::Update()
    {
        UpdateCore(true);
    }
    void UIHost::RenderFrameWhileHidden()
    {
        UpdateCore(true, true);
    }
    bool UIHost::IsResizePaintDeferred() const
    {
#ifdef LWS_HAS_WAYLAND_BACKEND
        return redrawOnResize_ && (resizeFrameUpdatePosted_ || LWS::Wayland::HasPendingFrame(window_));
#else
        return false;
#endif
    }
    void UIHost::UpdateCore(bool processDeferred, bool allowHidden)
    {
        if (updating_ || !window_.IsCreated() || (!allowHidden && !window_.IsVisible()))
            return;
        updating_ = true;
        // Corrections survive reconciliation passes, but expire on explicit layout changes
        // and between updates so new content and layout policies are measured afresh.
        ++layoutGeneration_;
        try
        {
            if (processDeferred)
            {
                retired_.clear();
                auto work = std::move(deferred_);
                deferred_.clear();
                for (auto& [owner, callback] : work)
                    if (auto* control = owner.Get())
                        callback(*control);
                if (contextMenu_ && !ContextMenuOwnerValid())
                    CloseContextMenu();
                if (popup_ && !popupOwner_)
                    ClosePopup(EditPhase::Cancel);
            }
            // A layout callback can resize again. Finish with current dimensions without recursion;
            // bound pathological resize-on-every-layout callbacks and leave remaining work queued.
            for (unsigned pass = 0; pass < 4; ++pass)
            {
                resizePending_ = false;
                if (!RenderFrame(allowHidden))
                {
                    updating_ = false;
                    return;
                }
                // Settle measure/arrange corrections before presenting, in either redraw mode.
                if (!resizePending_)
                    break;
            }
            if (processDeferred && menuSession_)
                menuSession_->Update();
        }
        catch (const std::exception& e)
        {
            updating_ = false;
            ReportError(e.what());
            return;
        }
        updating_ = false;
        // The frame callback will schedule the next paint. Deferred control work can still run.
        if (!deferred_.empty() || ((paintDirty_ || layoutDirty_) && !IsResizePaintDeferred()))
            ScheduleUpdate();
    }
    bool UIHost::RenderFrame(bool allowHidden)
    {
        if (!window_.IsCreated() || (!allowHidden && !window_.IsVisible()))
            return false;
        if (!paintDirty_ && !layoutDirty_)
            return true;
        // Queued invalidations share the resize frame gate. Once a paint is waiting, the
        // frame handler resumes it after listeners have had a chance to commit their children.
        if (IsResizePaintDeferred())
            return true;
        const auto metrics = window_.GetClientAreaMetrics();
        const auto scale = DrawingScale();
        if (!scale || !metrics.pixels || metrics.pixels->x <= 0 || metrics.pixels->y <= 0)
            return false;
        // Keep the DPI transform fixed during resizing. Fractional layout extents account for
        // leftover framebuffer pixels instead of stretching every control and glyph run.
        const Size size{float(metrics.pixels->x / scale->x), float(metrics.pixels->y / scale->y)};
        if (layoutDirty_)
        {
            layoutDirty_ = false;
            LayoutMainMenu(float(size.width), float(size.height));
            if (root_)
            {
                root_->Measure({rootBounds_.width, rootBounds_.height});
                root_->Arrange(rootBounds_);
            }
            if (popup_)
            {
                popup_->Measure({popupBounds_.width, popupBounds_.height});
                popup_->Arrange(popupBounds_);
            }
            if (contextMenu_)
            {
                contextMenu_->Measure({contextMenuBounds_.width, contextMenuBounds_.height});
                contextMenu_->Arrange(contextMenuBounds_);
            }
        }
        const auto current = [&]
        {
            if (!window_.IsCreated() || (!allowHidden && !window_.IsVisible()))
                return false;
            if (window_.GetClientAreaMetrics() == metrics && DrawingScale() == scale && !layoutDirty_)
                return true;
            layoutDirty_ = paintDirty_ = resizePending_ = true;
            return false;
        };
        if (!current())
            return resizePending_;
        paintDirty_ = false;
        canvas_.Begin(metrics.pixels->x, metrics.pixels->y, *scale);
        canvas_.Fill(0, 0, float(size.width), float(size.height), theme_.background);
        if (root_)
            root_->Render(canvas_);
        if (menuBar_)
            menuBar_->Render(canvas_);
        if (popup_)
        {
            if (popupModal_)
                canvas_.Fill(0, 0, float(size.width), float(size.height), popup_->Style().modalOverlay);
            canvas_.Fill(popupBounds_.x, popupBounds_.y, popupBounds_.width, popupBounds_.height,
                         popup_->Style().background);
            popup_->Render(canvas_);
        }
        if (contextMenu_)
            contextMenu_->Render(canvas_);
        RenderTooltip(canvas_);
        if (clientFrameBorderVisible_ && !window_.GetParent() && window_.GetWindowMode() == LWS::WindowMode::Windowed &&
            window_.GetReportedShowState() == LWS::WindowShowState::Restored)
        {
            internal::DrawClientFrameBorder(canvas_, float(size.width), float(size.height), theme_.borderWidth,
                                            theme_.line);
        }
        const auto bitmap = canvas_.End();
        if (!current())
            return resizePending_;
        if (canvas_.LastFrameUsedWindowTarget())
        {
            if (!canvas_.LastFrameSucceeded())
                Invalidate();
            return true;
        }
        const auto result = window_.PresentBitmap(bitmap);
        if (result == LWS::Result::InvalidState)
        {
            // Native readiness/paint events retry unconfigured surfaces; never spin in a resize loop.
            paintDirty_ = true;
            return false;
        }
        if (result != LWS::Result::Success)
            ReportError("Cannot present UI bitmap");
        return true;
    }
    void UIHost::LayoutMainMenu(float width, float height)
    {
        rootBounds_ = {0, 0, width, height};
        barBounds_ = {};
        if (!menuBar_)
            return;
        const bool horizontal = menuBar_->orientation == Orientation::Horizontal;
        const Size measured = menuBar_->Measure({width, height});
        const float thickness = std::max(0.f, horizontal ? measured.height : measured.width);
        const float span = std::max(0.f, horizontal ? measured.width : measured.height);
        switch (dock_)
        {
            case MenuDock::Top:
                barBounds_ = {0, 0, span, thickness};
                rootBounds_ = {0, thickness, width, std::max(0.f, height - thickness)};
                break;
            case MenuDock::Bottom:
                barBounds_ = {0, std::max(0.f, height - thickness), span, thickness};
                rootBounds_ = {0, 0, width, std::max(0.f, height - thickness)};
                break;
            case MenuDock::Left:
                barBounds_ = {0, 0, thickness, span};
                rootBounds_ = {thickness, 0, std::max(0.f, width - thickness), height};
                break;
            case MenuDock::Right:
                barBounds_ = {std::max(0.f, width - thickness), 0, thickness, span};
                rootBounds_ = {0, 0, std::max(0.f, width - thickness), height};
                break;
            default:
                barBounds_ = {std::clamp(floatingX_, 0.f, std::max(0.f, width - measured.width)),
                              std::clamp(floatingY_, 0.f, std::max(0.f, height - measured.height)), measured.width,
                              measured.height};
                break;
        }
        menuBar_->Arrange(barBounds_);
    }
    bool UIHost::HasFocusWithin(const Control& control) const
    {
        return internal::IsWithin(focus_.Get(), &control);
    }
    bool UIHost::HasPopupWithin(const Control& control) const
    {
        return internal::IsWithin(popupOwner_.Get(), &control);
    }
    bool UIHost::HasHoverWithin(const Control& control) const
    {
        return internal::IsWithin(pointerHover_.Get(), &control);
    }
    bool UIHost::InPopup(Control* c) const
    {
        return internal::IsWithin(c, popup_.get());
    }
    const Control* UIHost::LogicalParent(const Control& control) const
    {
        if (control.Parent())
            return control.Parent();
        return &control == popup_.get() ? popupOwner_.Get() : nullptr;
    }
    InvalidEditPolicy UIHost::DeparturePolicy(const Control& control) const
    {
        for (auto* current = &control; current; current = LogicalParent(*current))
            if (auto policy = current->GetInvalidEditPolicy())
                return *policy;
        return invalidEditPolicy_;
    }
    std::vector<ValidationIssue> UIHost::CollectValidationIssues(const Control& root)
    {
        std::vector<ValidationIssue> issues;
        auto* host = root.Host();
        auto collect = [&](auto&& self, const Control& control) -> void
        {
            if (auto error = control.ValidationError(); !error.empty())
            {
                auto policy = host ? host->DeparturePolicy(control) : InvalidEditPolicy::KeepInvalid;
                if (!host)
                    for (auto* current = &control; current; current = current->Parent())
                        if (auto override = current->GetInvalidEditPolicy())
                        {
                            policy = *override;
                            break;
                        }
                issues.push_back({control.Handle(), std::move(error), policy});
            }
            if (const auto* group = dynamic_cast<const Container*>(&control))
                for (const auto& child : group->Children())
                    self(self, *child);
        };
        collect(collect, root);
        if (host && host->popup_)
            for (const auto* owner = host->popupOwner_.Get(); owner; owner = host->LogicalParent(*owner))
                if (owner == &root)
                {
                    collect(collect, *host->popup_);
                    break;
                }
        return issues;
    }
    void UIHost::ShowBlockedDepartureFeedback(Control& control)
    {
        blockedDepartureField_ = {};
        for (const auto& issue : CollectValidationIssues(control))
            if (auto* text = dynamic_cast<TextBox*>(issue.control.Get()))
            {
                blockedDepartureField_ = issue.control;
                text->ShowBlockedDepartureFeedback();
                return;
            }
    }
    bool UIHost::FinishDeparture(Control& control, EditPhase phase)
    {
        const auto handle = control.Handle();
        const auto policy = DeparturePolicy(control);
        if (control.Finish(phase))
            return true;
        if (phase == EditPhase::Commit && policy == InvalidEditPolicy::KeepInvalid)
            return true;
        auto* live = handle.Get();
        if (live && phase == EditPhase::Commit && policy == InvalidEditPolicy::BlockOnLeave)
        {
            ShowBlockedDepartureFeedback(*live);
        }
        return phase == EditPhase::Commit && policy == InvalidEditPolicy::DiscardOnLeave && live &&
               live->Finish(EditPhase::Cancel);
    }
    bool UIHost::PrepareDeparture(Control* next, EditPhase phase)
    {
        auto* old = focus_.Get();
        if (!old)
            return true;
        const auto previous = old->Handle();
        // Popup focus stays within its owner's logical editing scope.
        auto* logicalNext = InPopup(next) ? popupOwner_.Get() : next;
        for (auto* ancestor = old; ancestor;)
        {
            const auto handle = ancestor->Handle();
            const auto parent = ancestor->Parent() ? ancestor->Parent()->Handle() : ControlHandle{};
            if (!ancestor->PrepareFocusLoss(logicalNext, phase))
            {
                auto* live = handle.Get();
                const auto policy = DeparturePolicy(*old);
                if (phase != EditPhase::Commit || policy == InvalidEditPolicy::BlockOnLeave)
                {
                    if (live && phase == EditPhase::Commit)
                    {
                        ShowBlockedDepartureFeedback(*live);
                    }
                    return false;
                }
                if (policy == InvalidEditPolicy::DiscardOnLeave &&
                    (!live || !live->PrepareFocusLoss(logicalNext, EditPhase::Cancel)))
                    return false;
            }
            ancestor = parent.Get();
        }
        old = previous.Get();
        return !old || FinishDeparture(*old, phase);
    }
    bool UIHost::Focus(Control* c)
    {
        if (c && (c->Host() != this || !Available(c)))
            return false;
        const auto requested = c ? c->Handle() : ControlHandle{};
        if (popup_ && popupCloseOnFocusLoss_ && !internal::IsWithin(c, popupOwner_.Get()) && !InPopup(c))
            ClosePopup(EditPhase::Cancel);
        if (requested)
        {
            c = requested.Get();
            if (!c || c->Host() != this || !Available(c))
                return false;
        }
        if (c == focus_.Get())
            return true;
        const auto nextHandle = c ? c->Handle() : ControlHandle{};
        const auto previous = focus_;
        CloseContextMenu();
        if ((!c || !c->preserveEditOnFocus) && !PrepareDeparture(c, c ? c->focusLossPhase : EditPhase::Commit))
            return false;
        blockedDepartureField_ = {};
        for (auto* current = previous.Get(); current;)
        {
            const auto parent = current->Parent() ? current->Parent()->Handle() : ControlHandle{};
            current->Dispatch({InputKind::Blur});
            current = parent.Get();
        }
        if (c && (!nextHandle || nextHandle.Get()->Host() != this || !Available(nextHandle.Get())))
            return false;
        c = nextHandle.Get();
        focus_ = nextHandle;
        if (c)
        {
            c->Dispatch({InputKind::Focus});
            Hover(c);
        }
        Invalidate();
        return true;
    }
    void UIHost::Capture(Control* c)
    {
        capture_ = c->Handle();
        UpdateCursor();
#ifdef LWS_HAS_WIN32_BACKEND
        (void) LWS::Win32::SetMouseCapture(window_, true);
#endif
        // Wayland supplies an implicit grab during button drags.
    }
    void UIHost::ReleaseCapture(Control* c)
    {
        if (capture_.Get() != c)
            return;
        capture_ = {};
        UpdateCursor();
#ifdef LWS_HAS_WIN32_BACKEND
        (void) LWS::Win32::SetMouseCapture(window_, false);
#endif
    }
    void UIHost::Detached(Control& c)
    {
        if (pointerHover_.Get() == &c)
        {
            pointerHover_ = {};
            UpdateCursor();
        }
        if (contextMenuOwner_.Get() == &c || (menuSession_ && menuSession_->OwnsContextMenu(c)))
            CloseContextMenu();
        if (popupOwner_.Get() == &c)
            ClosePopup(EditPhase::Cancel);
        ReleaseCapture(&c);
        if (focus_.Get() == &c)
            focus_ = {};
        if (hover_.Get() == &c)
            hover_ = {};
    }
    bool UIHost::OpenPopup(Control& owner, std::unique_ptr<Control> popup, Rect bounds,
                           std::function<void(EditPhase)> closed, bool modal, PopupOptions options)
    {
        if (!popup || owner.Host() != this)
            return false;
        const auto ownerHandle = owner.Handle();
        ClosePopup();
        if (popup_ || !ownerHandle || owner.Host() != this)
            return false;
        if (auto* captured = capture_.Get())
        {
            captured->Dispatch({InputKind::Cancel});
            ReleaseCapture(captured);
        }
        // Cancel is another callback boundary: it may retire the owner or open a popup.
        if (popup_ || capture_ || !ownerHandle || owner.Host() != this)
            return false;
        CloseMainMenu();
        popupModal_ = modal;
        popupOwner_ = owner.Handle();
        popup_ = std::move(popup);
        auto popupTheme = PopupStyle();
        if (!popupStyle_)
            popupTheme.background = theme_.popupSurface;
        popup_->SetStyle(std::move(popupTheme));
        popup_->SetHighlightPattern(std::string(owner.HighlightPattern()));
        popup_->Attach(this, nullptr);
        popupClosed_ = std::move(closed);
        popupAllowsOutsideInput_ = options.allowOutsideInput;
        popupCloseOnFocusLoss_ = options.closeOnFocusLoss;
        auto size = window_.GetClientAreaMetrics().logical;
        float w = float(size.x), h = float(size.y);
        bounds.width = std::min(bounds.width, w);
        bounds.height = std::min(bounds.height, h);
        bounds.x = std::clamp(bounds.x, 0.f, std::max(0.f, w - bounds.width));
        bounds.y = std::clamp(bounds.y, 0.f, std::max(0.f, h - bounds.height));
        popupBounds_ = bounds;
        Invalidate(true);
        return true;
    }
    void UIHost::ShowMessageBox(Control& owner, std::string title, std::string message, std::function<void()> dismissed)
    {
        // Informational messages leave invalid popup edits in place with inline feedback.
        if (popup_ && !CollectValidationIssues(*popup_).empty())
        {
            ShowBlockedDepartureFeedback(*popup_);
            if (blockedDepartureField_)
                Focus(blockedDepartureField_.Get());
            return;
        }
        ShowDialog(owner, std::move(title), std::move(message), {}, "OK", std::move(dismissed),
                   DialogKind::Information);
    }
    bool UIHost::ShowDecisionBox(Control& owner, std::string title, std::string message,
                                 std::vector<DecisionAction> actions, std::string cancelCaption,
                                 std::function<void()> cancelled)
    {
        return ShowDialog(owner, std::move(title), std::move(message), std::move(actions), std::move(cancelCaption),
                          std::move(cancelled), DialogKind::Decision);
    }
    bool UIHost::ShowDialog(Control& owner, std::string title, std::string message, std::vector<DecisionAction> actions,
                            std::string cancelCaption, std::function<void()> cancelled, DialogKind kind)
    {
        if (owner.Host() != this || dialogKind_)
            return false;
        if (kind == DialogKind::Information)
        {
            ClosePopup();
            if (popup_)
                return false;
        }
        struct Suspended
        {
            std::unique_ptr<Control> popup;
            ControlHandle owner, focus;
            Rect bounds;
            std::function<void(EditPhase)> closed;
            bool modal = false;
            bool allowOutsideInput = false;
            bool closeOnFocusLoss = false;
            std::function<void()> selected;
        };
        auto state = std::make_shared<Suspended>();
        class MessageDialog final : public Panel
        {
          public:

            Button* cancel = nullptr;
            std::vector<LWSUI::Event<void()>::Connection> clicks;
            MessageDialog(std::string title, std::string message, std::vector<DecisionAction> actions,
                          std::string cancelCaption, std::shared_ptr<Suspended> state, DialogKind kind)
                : kind_(kind)
            {
                padding = {16, 16, 16, 16};
                border = {1, 1, 1, 1};
                auto layout = std::make_unique<DockPanel>();
                layout->gap = 12;
                auto heading = std::make_unique<Label>(std::move(title));
                heading->fontRole = FontRole::Heading;
                if (kind == DialogKind::Decision)
                {
                    auto titleRow = std::make_unique<DockPanel>();
                    auto close = std::make_unique<Button>("X");
                    close->sizeToContent = true;
                    clicks.push_back(close->OnClick.Connect([this] { Host()->ClosePopup(EditPhase::Cancel); }));
                    titleRow->AddDocked(std::move(close), Dock::Right);
                    titleRow->AddDocked(std::move(heading), Dock::Fill);
                    layout->AddDocked(std::move(titleRow), Dock::Top);
                }
                else
                    layout->AddDocked(std::move(heading), Dock::Top);
                auto buttons = std::make_unique<StackPanel>();
                for (auto& action : actions)
                {
                    auto& button = buttons->Emplace<Button>(std::move(action.caption));
                    clicks.push_back(button.OnClick.Connect(
                        [this, state, selected = std::move(action.selected)]
                        {
                            state->selected = selected;
                            Host()->ClosePopup(EditPhase::Cancel);
                        }));
                }
                cancel = &buttons->Emplace<Button>(std::move(cancelCaption));
                clicks.push_back(cancel->OnClick.Connect([this] { Host()->ClosePopup(EditPhase::Cancel); }));
                layout->AddDocked(std::move(buttons), Dock::Bottom);
                auto scroll = std::make_unique<ScrollView>();
                auto body = std::make_unique<Label>(std::move(message));
                body->wrap = true;
                scroll->SetContent(std::move(body));
                layout->AddDocked(std::move(scroll), Dock::Fill);
                SetContent(std::move(layout));
            }

          protected:

            bool OnPreviewInput(const Input& input) override
            {
                if (kind_ == DialogKind::Information && input.kind == InputKind::KeyDown &&
                    input.key == LWS::KeyCode::Enter)
                {
                    Host()->ClosePopup(EditPhase::Cancel);
                    return true;
                }
                return Panel::OnPreviewInput(input);
            }

          private:

            DialogKind kind_;
        };
        auto dialog = std::make_unique<MessageDialog>(std::move(title), std::move(message), std::move(actions),
                                                      std::move(cancelCaption), state, kind);
        auto* cancel = dialog->cancel;
        state->popup = std::move(popup_);
        state->owner = popupOwner_;
        state->focus = focus_;
        if (kind == DialogKind::Information && focus_)
            focus_.Get()->Dispatch({InputKind::Blur});
        state->bounds = popupBounds_;
        state->closed = std::move(popupClosed_);
        state->modal = popupModal_;
        state->allowOutsideInput = popupAllowsOutsideInput_;
        state->closeOnFocusLoss = popupCloseOnFocusLoss_;
        popupOwner_ = {};
        focus_ = {};
        const auto restore = [this, state, kind]
        {
            dialogKind_.reset();
            popup_ = std::move(state->popup);
            popupOwner_ = state->owner;
            popupBounds_ = state->bounds;
            popupClosed_ = std::move(state->closed);
            popupModal_ = state->modal;
            popupAllowsOutsideInput_ = state->allowOutsideInput;
            popupCloseOnFocusLoss_ = state->closeOnFocusLoss;
            focus_ = kind == DialogKind::Information ? ControlHandle{} : state->focus;
            if (auto* control = focus_.Get())
                control->Dispatch({InputKind::Focus});
            Invalidate(true);
        };
        const auto size = window_.GetClientAreaMetrics().logical;
        const float width = std::min(kind == DialogKind::Decision ? 560.f : 520.f, float(size.x));
        const float height = std::min(kind == DialogKind::Decision ? 420.f : 320.f, float(size.y));
        const auto handle = owner.Handle();
        if (!OpenPopup(
                owner, std::move(dialog), {(size.x - width) / 2, (size.y - height) / 2, width, height},
                [this, state, restore, handle, kind, cancelled = std::move(cancelled)](EditPhase)
                {
                    restore();
                    auto callback = state->selected ? std::move(state->selected) : cancelled;
                    if (kind == DialogKind::Information)
                    {
                        focus_ = {};
                        if (callback)
                            callback();
                        if (!focus_ && state->focus)
                            Focus(state->focus.Get());
                    }
                    else if (callback)
                        Post(handle, [callback = std::move(callback)](Control&) { callback(); });
                },
                true))
        {
            restore();
            return false;
        }
        dialogKind_ = kind;
        Focus(cancel);
        return true;
    }
    void UIHost::ClosePopup(EditPhase phase)
    {
        CloseContextMenu();
        if (!popup_)
            return;
        if (!popup_->Finish(phase))
            return;
        auto owner = popupOwner_;
        auto closed = std::move(popupClosed_);
        popup_->Attach(nullptr, nullptr);
        retired_.push_back(std::move(popup_));
        popupOwner_ = {};
        popupAllowsOutsideInput_ = false;
        popupCloseOnFocusLoss_ = false;
        if (owner)
        {
            Focus(owner.Get());
            if (closed)
                closed(phase);
        }
        Invalidate(true);
    }
    bool UIHost::Finish(EditPhase phase)
    {
        ClosePopup(phase);
        if (popup_)
            return false;
        return (!menuBar_ || menuBar_->Finish(phase)) && (!root_ || root_->Finish(phase));
    }
    void UIHost::Hover(Control* c)
    {
        if (pointerHover_.Get() != c)
        {
            if (auto* previous = pointerHover_.Get())
            {
                previous->hovered_ = false;
                previous->Invalidate();
                for (auto* ancestor = previous; ancestor; ancestor = ancestor->Parent())
                {
                    if (!internal::IsWithin(c, ancestor))
                    {
                        ancestor->OnPointerLeave();
                        ancestor->OnLeave.Raise();
                    }
                }
            }
            pointerHover_ = c ? c->Handle() : ControlHandle{};
            if (c)
            {
                c->hovered_ = true;
                c->Invalidate();
            }
        }
        UpdateCursor();
        if (popup_)
            c = popupOwner_.Get();
        if (c == hover_.Get())
            return;
        hover_ = c ? c->Handle() : ControlHandle{};
        std::vector<Control*> ancestors;
        for (; c; c = c->Parent())
            ancestors.push_back(c);
        for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it)
            (*it)->OnHover.Raise();
    }
    void UIHost::UpdateCursor()
    {
        auto* target = capture_ ? capture_.Get() : pointerHover_.Get();
        while (target && !target->cursor)
            target = target->Parent();
        if (!target && !cursorApplied_)
            return;
        const auto shape = target ? *target->cursor : LWS::CursorShape::Arrow;
        if (!cursorApplied_ || shape != cursorShape_)
            if (window_.IsCreated())
                std::ignore = window_.SetMouseCursor(LWS::Cursor::FromShape(shape));
        cursorShape_ = shape;
        cursorApplied_ = target != nullptr;
    }
    void UIHost::RenderTooltip(Canvas& canvas)
    {
        auto* feedback = dynamic_cast<TextBox*>(blockedDepartureField_.Get());
        if (!feedback || feedback->InputFeedback().empty())
            feedback = dynamic_cast<TextBox*>(focus_.Get());
        if (auto* text = feedback;
            text && !text->InputFeedback().empty() && !contextMenu_ && !HasOpenMenu() && !capture_)
        {
            const auto size = window_.GetClientAreaMetrics().logical;
            const auto b = text->Bounds();
            const auto& style = PopupStyle();
            const float p = style.padding;
            const auto message = text->InputFeedback();
            const float width = std::min(float(size.x),
                                         std::min(420.f, canvas.Measure(message, style.smallFont) + 2 * p));
            const float height = canvas.TextHeight(message, std::max(1.f, width - 2 * p), style.smallFont, true) +
                                 2 * p;
            const float x = std::clamp(b.x, 0.f, std::max(0.f, float(size.x) - width));
            const float y = b.y + b.height + height <= size.y ? b.y + b.height : std::max(0.f, b.y - height);
            canvas.Fill(x, y, width, height, style.background);
            canvas.Fill(x, y, 3.f, height, style.error);
            canvas.Text(message, x + p, y + p, std::max(1.f, width - 2 * p), height - 2 * p, style.foreground,
                        style.smallFont, true);
            return;
        }
        if (popup_ || contextMenu_ || HasOpenMenu() || capture_)
            return;
        auto* owner = pointerHover_.Get();
        while (owner && owner->Tooltip().empty())
            owner = owner->Parent();
        if (!Available(owner))
            return;
        const auto size = window_.GetClientAreaMetrics().logical;
        const auto b = owner->Bounds();
        const auto& style = PopupStyle();
        const float p = style.padding;
        const float width = std::min(float(size.x), canvas.Measure(owner->Tooltip(), style.smallFont) + 2 * p);
        const float height = canvas.TextHeight(owner->Tooltip(), std::max(1.f, width - 2 * p), style.smallFont, false) +
                             2 * p;
        const float x = std::clamp(b.x, 0.f, std::max(0.f, float(size.x) - width));
        const float y = b.y + b.height + height <= size.y ? b.y + b.height : std::max(0.f, b.y - height);
        canvas.Fill(x, y, width, height, style.background);
        canvas.CenteredText(owner->Tooltip(), x + p, y, std::max(0.f, width - 2 * p), height, style.foreground,
                            style.smallFont);
    }
    bool UIHost::ContextMenuOwnerValid() const
    {
        auto* owner = contextMenuOwner_.Get();
        return Available(owner) && owner->Host() == this && (!popup_ || InPopup(owner));
    }
    bool UIHost::ShowContextMenu(Control& owner, const ContextMenuRequest& request, std::vector<ContextMenuItem> items)
    {
        CloseContextMenu();
        if (!Available(&owner) || owner.Host() != this || (popup_ && !InPopup(&owner)) || capture_)
            return false;
        std::vector<ContextMenuItem> normalized;
        for (auto& item : items)
        {
            if (item.separator && (normalized.empty() || normalized.back().separator))
                continue;
            normalized.push_back(std::move(item));
        }
        if (!normalized.empty() && normalized.back().separator)
            normalized.pop_back();
        if (normalized.empty())
            return false;
        CloseMainMenu();
        const auto handle = owner.Handle();
        auto menu = std::make_unique<internal::ContextMenu>(
            std::move(normalized),
            [this, handle](std::function<void(Control&)> action)
            {
                CloseContextMenu();
                Post(handle,
                     [action = std::move(action)](Control& control)
                     {
                         if (Available(&control))
                             action(control);
                     });
            },
            request.keyboard);
        auto style = PopupStyle();
        if (!popupStyle_)
            style.background = theme_.popupSurface;
        menu->SetStyle(style);
        menu->SetHighlightPattern("");
        menu->Attach(this, nullptr);
        const auto size = window_.GetClientAreaMetrics().logical;
        const float width = std::min(float(size.x), menu->NaturalWidth(*this));
        const float maxHeight = std::min(
            float(size.y), std::max(1.f, style.menuMaxRows) *
                               std::max(style.menuRowHeight,
                                        MeasureText("Mg", width, false, style.font).height + 2 * style.menuPadding));
        if (width <= 0 || maxHeight <= 0)
        {
            menu->Attach(nullptr, nullptr);
            return false;
        }
        const auto measured = menu->Measure({width, maxHeight});
        contextMenuBounds_ = {std::clamp(request.x, 0.f, std::max(0.f, float(size.x) - width)),
                              std::clamp(request.y, 0.f, std::max(0.f, float(size.y) - measured.height)), width,
                              measured.height};
        menu->Arrange(contextMenuBounds_);
        contextMenuOwner_ = handle;
        contextMenu_ = std::move(menu);
        Invalidate();
        return true;
    }

    bool UIHost::ShowContextMenuPopup(Control& owner, std::vector<MenuItem> items, LWS::Point anchor)
    {
        if (!Available(&owner) || owner.Host() != this || (popup_ && !InPopup(&owner)) || capture_ || items.empty())
            return false;
        CloseContextMenu();
        CloseMainMenu();
        if (!menuSession_)
            menuSession_ = std::make_unique<internal::MenuSession>(*this);
        return menuSession_->OpenContextMenu(owner, std::move(items), anchor);
    }
    void UIHost::CloseContextMenu()
    {
        if (contextMenu_)
        {
            contextMenu_->Dispatch({InputKind::Cancel});
            contextMenu_->Finish(EditPhase::Cancel);
            contextMenuOwner_ = {};
            contextMenu_->Attach(nullptr, nullptr);
            retired_.push_back(std::move(contextMenu_));
            Invalidate();
        }
        if (menuSession_ && menuSession_->HasContextMenu())
            menuSession_->Close();
    }
    bool UIHost::HasContextMenu() const
    {
        return contextMenu_ != nullptr || (menuSession_ && menuSession_->HasContextMenu());
    }
    bool UIHost::RequestContextMenu(Input input, bool keyboard)
    {
        if (capture_)
            return true;
        auto* tree = popup_ ? popup_.get() : root_.get();
        auto* target = keyboard ? focus_.Get()
                       : menuBar_ && !popup_ && menuBar_->HitContent(input.x, input.y)
                           ? menuBar_->HitContent(input.x, input.y)
                       : tree ? tree->HitTest(input.x, input.y)
                              : nullptr;
        if (!Available(target) || (popup_ && !InPopup(target)))
            return false;
        auto* owner = target;
        while (owner && !owner->contextMenuProvider_)
            owner = owner->Parent();
        if (!owner)
            return false;
        auto* focus = target;
        while (focus && !focus->Focusable())
            focus = focus->Parent();
        if (focus && !Focus(focus))
            return true;
        if (keyboard)
        {
            const auto b = target->Bounds();
            input.x = b.x;
            input.y = b.y + b.height;
        }
        ContextMenuRequest request{target->Handle(), input.x, input.y, keyboard};
        // Copy the provider so replacing it from its own callback is safe.
        auto provider = owner->contextMenuProvider_;
        ShowContextMenu(*owner, request, provider(*owner, request));
        return true;
    }
    bool UIHost::RouteContextMenu(const Input& input)
    {
        if (!ContextMenuOwnerValid())
        {
            CloseContextMenu();
            return true;
        }
        if (input.kind == InputKind::Cancel ||
            (input.kind == InputKind::KeyDown && (input.key == LWS::KeyCode::Escape || input.key == LWS::KeyCode::Tab)))
        {
            CloseContextMenu();
            return true;
        }
        const bool pointer = input.kind == InputKind::Move || input.kind == InputKind::Down ||
                             input.kind == InputKind::Up || input.kind == InputKind::Wheel;
        if (input.kind == InputKind::Down && !contextMenuBounds_.Contains(input.x, input.y))
        {
            suppressPointerRelease_ = true;
            CloseContextMenu();
            return true;
        }
        if ((input.kind == InputKind::Down || input.kind == InputKind::Up) && input.button != LWS::MouseButton::Left)
            return true;
        auto* target = pointer ? capture_.Get() : contextMenu_.get();
        if (!target)
            target = contextMenu_->HitTest(input.x, input.y);
        if (!target)
            target = contextMenu_.get();
        for (auto* control = target; control;)
        {
            const auto parent = control->Parent() ? control->Parent()->Handle() : ControlHandle{};
            if (control->Dispatch(input))
                break;
            control = parent.Get();
        }
        return true;
    }
    Control* UIHost::HitInput(float x, float y) const
    {
        if (popup_)
            if (auto* hit = popup_->HitTest(x, y))
                return hit;
        const bool outsidePopup = popup_ && popupAllowsOutsideInput_ && !popupBounds_.Contains(x, y);
        auto* hit = menuBar_ ? menuBar_->HitContent(x, y) : nullptr;
        if (!hit && root_)
            hit = root_->HitTest(x, y);
        if (!hit && menuBar_ && menuBar_->Bounds().Contains(x, y))
            hit = menuBar_.get();
        return hit && Available(hit) && (!popup_ || hit->allowDuringPopup || outsidePopup) ? hit : nullptr;
    }
    bool UIHost::Route(Input input)
    {
        if (input.kind == InputKind::Up && suppressPointerRelease_)
        {
            suppressPointerRelease_ = false;
            return true;
        }
        if (input.kind == InputKind::Down)
            suppressPointerRelease_ = false;
        if (input.kind == InputKind::KeyDown && !dialogKind_ && !contextMenu_ && !capture_)
        {
            bool handled = false;
            OnCommandInput.Raise(input, handled);
            if (handled)
                return true;
        }
        if (input.kind == InputKind::Down && !capture_ && !contextMenu_)
        {
            auto* target = HitInput(input.x, input.y);
            if (popup_ && !popupBounds_.Contains(input.x, input.y) && (!target || !target->preserveEditOnFocus))
            {
                const auto issues = CollectValidationIssues(*popup_);
                const bool discard = !issues.empty() &&
                                     std::all_of(issues.begin(), issues.end(), [](const auto& issue)
                                                 { return issue.policy == InvalidEditPolicy::DiscardOnLeave; });
                if (discard)
                {
                    ClosePopup(EditPhase::Cancel);
                    if (popup_)
                        return true;
                }
            }
            {
                auto* hit = HitInput(input.x, input.y);
                // Caption actions keep focus in the editor. The form close guard decides dismissal.
                if (hit && hit != menuBar_.get() && !hit->Focusable() && focus_ &&
                    !internal::IsWithin(hit, focus_.Get()))
                    if (!PrepareDeparture(hit, hit->focusLossPhase))
                        return true;
            }
        }
        // A captured gesture and an active overlay own input until completed. The menu's own
        // tracking and caption-button capture belong to its session; other capture uses normal routing.
        if (!popup_ && !contextMenu_ && (!capture_ || capture_.Get() == menuBar_.get()) && menuSession_ &&
            menuSession_->OnInput(input))
            return true;
        if (contextMenu_)
            return RouteContextMenu(input);
        if ((input.kind == InputKind::Down || input.kind == InputKind::Up) && input.button != LWS::MouseButton::Left)
        {
            if (input.button == LWS::MouseButton::Right)
                return input.kind == InputKind::Down || RequestContextMenu(input, false);
            return false;
        }
        if (input.kind == InputKind::KeyDown && input.key == LWS::KeyCode::F10 && input.shift && !input.control &&
            !input.alt)
            return input.repeat || RequestContextMenu(input, true);
        auto* preview = popup_ ? popup_.get() : root_.get();
        if (!popup_ && menuBar_ && menuBar_->Visible() && menuBar_->Enabled() && menuBar_->ContentActive() &&
            menuBar_->Content()->PreviewInput(input))
            return true;
        if (preview && preview->PreviewInput(input))
            return true;
        bool pointer = input.kind == InputKind::Down || input.kind == InputKind::Up || input.kind == InputKind::Move ||
                       input.kind == InputKind::Wheel;
        if (input.kind == InputKind::Cancel)
        {
            if (auto* c = capture_.Get())
            {
                c->Dispatch(input);
                ReleaseCapture(c);
            }
            return Finish(EditPhase::Cancel);
        }
        if (input.kind == InputKind::KeyDown && input.key == LWS::KeyCode::Escape && popup_)
        {
            ClosePopup(EditPhase::Cancel);
            return true;
        }
        Control* target = nullptr;
        if (pointer)
        {
            target = capture_.Get();
            if (target && popup_ && !InPopup(target) && !target->allowDuringPopup)
                target = nullptr;
            if (!target)
                target = HitInput(input.x, input.y);
            Hover(target);
            if (input.kind == InputKind::Down)
            {
                if (popup_ && !target)
                {
                    if (!popupModal_ && !popupAllowsOutsideInput_)
                        ClosePopup();
                    return true;
                }
                auto* focus = target;
                while (focus && !focus->Focusable())
                    focus = focus->Parent();
                if ((!focus || !focus->preserveEditOnFocus) && !Focus(focus))
                    return true;
            }
        }
        else
        {
            target = focus_.Get();
            // Logical focus can survive disabling a control; unavailable ancestry cannot receive input.
            if (target && (target->Host() != this || !Available(target)))
                target = nullptr;
            if (popup_ && !InPopup(target) && !popupAllowsOutsideInput_)
                target = popup_.get();
            if (input.kind == InputKind::KeyDown && input.key == LWS::KeyCode::Tab)
            {
                // Composite widgets may define a local tab sequence before the default traversal.
                for (auto* control = target; control; control = control->Parent())
                    if (control->Dispatch(input))
                        return true;
                std::vector<Control*> choices;
                auto collect = [&](auto&& self, Control* c) -> void
                {
                    if (!c || !c->Visible() || !c->Enabled())
                        return;
                    if (menuBar_ && menuBar_->InContent(c) && (c->Bounds().width <= 0 || c->Bounds().height <= 0))
                        return;
                    if (c->Focusable())
                        choices.push_back(c);
                    if (auto* group = dynamic_cast<Container*>(c))
                        for (auto& child : group->Children())
                            self(self, child.get());
                };
                if (!popup_ && menuBar_ && menuBar_->Visible() && menuBar_->Enabled() && menuBar_->ContentActive())
                    collect(collect, menuBar_->Content());
                collect(collect, popup_ ? popup_.get() : root_.get());
                if (!choices.empty())
                {
                    auto it = std::find(choices.begin(), choices.end(), target);
                    int index = it == choices.end() ? -1 : int(it - choices.begin());
                    index = (index + (input.shift ? int(choices.size()) - 1 : 1)) % int(choices.size());
                    Focus(choices[index]);
                }
                return true;
            }
        }
        for (auto* c = target; c;)
        {
            auto parent = c->Parent() ? c->Parent()->Handle() : ControlHandle{};
            if (c->Dispatch(input))
                return true;
            c = parent.Get();
        }
        if (input.kind == InputKind::KeyDown && !popup_ && !capture_)
        {
            bool handled = false;
            OnUnhandledKeyDown.Raise(input, handled);
            if (handled)
                return true;
        }
        return popup_ != nullptr || (pointer && menuBar_ && menuBar_->ContentOccupied(input.x, input.y));
    }
    bool UIHost::Event(const LWS::AnyEvent& event)
    {
        if (std::holds_alternative<LWS::EventWindowDestroying>(event))
        {
#ifdef LWS_HAS_WAYLAND_BACKEND
            resizeFrameUpdatePosted_ = false;
#endif
            CloseMainMenu();
            Finish(EditPhase::Cancel);
            deferred_.clear();
            capture_ = {};
            focus_ = {};
            return false;
        }
        if (const auto input = internal::InputFromEvent(event, window_.GetPlatformContext()))
            return Route(*input);
#ifdef LWS_HAS_WAYLAND_BACKEND
        if (std::holds_alternative<LWS::EventFramePresented>(event))
        {
            if (redrawOnResize_ && !resizeFrameUpdatePosted_ && (paintDirty_ || layoutDirty_))
            {
                // Run after all window listeners have consumed this frame event. The canvas
                // child can then commit its frame before the host commits the parent,
                // presenting both together under synchronized subsurface mode.
                resizeFrameUpdatePosted_ = true;
                const auto result = window_.GetPlatformContext().PostTask(
                    [weak = std::weak_ptr(lifetime_)]
                    {
                        if (auto lifetime = weak.lock(); lifetime && *lifetime)
                        {
                            auto& host = **lifetime;
                            host.resizeFrameUpdatePosted_ = false;
                            host.UpdateCore(false);
                        }
                    });
                if (result != LWS::Result::Success)
                {
                    resizeFrameUpdatePosted_ = false;
                    UpdateCore(false);
                }
            }
            return false;
        }
#endif
        if (std::holds_alternative<LWS::EventClientAreaSizeChanged>(event))
        {
            CloseMainMenu();
            ClosePopup(EditPhase::Cancel);
            Invalidate(true, !redrawOnResize_);
            if (redrawOnResize_)
            {
                UpdateCore(false);
                if ((paintDirty_ || layoutDirty_) && !IsResizePaintDeferred())
                    ScheduleUpdate();
            }
            return false;
        }
        // Dropdowns are anchored to the owner's client geometry but never follow it, so a move would
        // strand them on screen; a caption drag reports no client input, only the move itself.
        if (std::holds_alternative<LWS::EventMove>(event))
        {
            CloseMainMenu();
            return false;
        }
        if (std::holds_alternative<LWS::EventShowStateChanged>(event))
        {
            CloseMainMenu();
            Invalidate();
            return false;
        }
        if (std::holds_alternative<LWS::EventPaint>(event))
        {
            Invalidate(false, !IsResizePaintDeferred());
            return false;
        }
        if (std::holds_alternative<LWS::EventMouseCaptureLost>(event))
        {
            if (auto* captured = capture_.Get())
            {
                capture_ = {};
                captured->Dispatch({InputKind::Cancel});
                if (captured == menuBar_.get() && menuSession_)
                    menuSession_->CaptureLost();
            }
            return false;
        }
        if (std::holds_alternative<LWS::EventFocusGained>(event))
        {
            if (auto* focused = focus_.Get())
                focused->Dispatch({InputKind::Focus});
            Invalidate();
            return false;
        }
        if (std::holds_alternative<LWS::EventFocusLost>(event))
        {
            if (popup_ && popupCloseOnFocusLoss_)
                ClosePopup(EditPhase::Cancel);
            const bool deferContextMenuDismissal = menuSession_ && menuSession_->HasContextMenu() &&
                                                   window_.GetPlatformContext().GetBackendId() ==
                                                       LWS::BackendId::Wayland;
            if (menuSession_)
                menuSession_->FocusLost();
            if (!deferContextMenuDismissal)
                CloseContextMenu();
            if (auto* captured = capture_.Get())
            {
                captured->Dispatch({InputKind::Cancel});
                ReleaseCapture(captured);
            }
            for (auto* current = focus_.Get(); current; current = current->Parent())
                current->Dispatch({InputKind::Blur});
            return false;
        }
        if (std::holds_alternative<LWS::EventMouseLeave>(event))
        {
            if (menuSession_)
                menuSession_->LeaveBar();
            Hover(nullptr);
            return false;
        }
        return false;
    }
}  // namespace LWSUI
