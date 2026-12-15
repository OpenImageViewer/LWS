#pragma once
#include <LWSUI/Canvas.hpp>
#include <LWSUI/Theme.hpp>
#include <LWSUI/Event.hpp>
#include <LWS/KeyCode.hpp>
#include <LWS/MouseButton.hpp>
#include <LWS/CursorShape.hpp>
#include <optional>
#include <functional>
namespace LWSUI
{
    struct Rect
    {
        float x = 0, y = 0, width = 0, height = 0;
        bool Contains(float px, float py) const { return px >= x && py >= y && px < x + width && py < y + height; }
    };
    enum class Orientation
    {
        Vertical,
        Horizontal
    };
    enum class InvalidEditPolicy
    {
        BlockOnLeave,
        DiscardOnLeave,
        KeepInvalid
    };
    enum class EditPhase
    {
        Preview,
        Commit,
        Cancel
    };
    enum class InputKind
    {
        Move,
        Down,
        Up,
        Wheel,
        KeyDown,
        KeyUp,
        Text,
        Focus,
        Blur,
        Cancel
    };
    struct Input
    {
        InputKind kind;
        float x = 0, y = 0, wheel = 0;
        LWS::KeyCode key = LWS::KeyCode::Unknown;
        std::string text;
        bool control = false, shift = false, repeat = false, alt = false;
        LWS::MouseButton button = LWS::MouseButton::Left;
        unsigned clickCount = 1;
    };
    class UIHost;
    class Container;
    class Control;
    // Handles do not own controls. Detach invalidates all existing handles.
    class ControlHandle
    {
      public:

        Control* Get() const
        {
            auto p = lifetime_.lock();
            return p ? p->control : nullptr;
        }
        explicit operator bool() const { return Get() != nullptr; }

      private:

        friend class Control;
        struct Lifetime
        {
            Control* control;
        };
        std::weak_ptr<Lifetime> lifetime_;
    };
    struct ValidationIssue
    {
        ControlHandle control;
        std::string message;
        InvalidEditPolicy policy = InvalidEditPolicy::KeepInvalid;
    };
    struct ContextMenuRequest
    {
        ControlHandle target;
        float x = 0, y = 0;
        bool keyboard = false;
    };
    struct ContextMenuItem
    {
        std::string label, shortcut;
        std::function<void(Control&)> action;
        bool enabled = true;
        std::optional<bool> checked;
        bool separator = false;
        static ContextMenuItem Separator()
        {
            ContextMenuItem item;
            item.separator = true;
            return item;
        }
    };
    using ContextMenuProvider = std::function<std::vector<ContextMenuItem>(Control&, const ContextMenuRequest&)>;
    // UI-thread confined. All sizes and input positions are logical pixels at 96 DPI.
    // Render never changes values or layout. Setters invalidate the next host update.
    // Callbacks may edit values, but must use UIHost::Post for structural tree changes;
    // they must not synchronously destroy controls or the host during dispatch.
    class Control
    {
      public:

        Control();
        virtual ~Control();
        Control(const Control&) = delete;
        Control& operator=(const Control&) = delete;
        Size Measure(Size available);
        Size MeasureContent(Size available);
        // Unset uses the theme radius; zero gives square corners. This affects painting,
        // not child clipping or rectangular input targets.
        void SetCornerRadius(std::optional<float> radius);
        float CornerRadius() const { return cornerRadius_.value_or(Style().cornerRadius); }
        // Optional maximum dimensions in logical pixels; nullopt removes a limit.
        // Limits apply to measurement and arrangement, retaining the assigned origin.
        // Values must be finite and nonnegative. Changes invalidate layout.
        void SetMaxWidth(std::optional<float> width);
        void SetMaxHeight(std::optional<float> height);
        std::optional<float> MaxWidth() const { return maxWidth_; }
        std::optional<float> MaxHeight() const { return maxHeight_; }
        void Arrange(Rect bounds);
        void Render(Canvas& canvas);
        bool Dispatch(const Input& input);
        bool PreviewInput(const Input& input)
        {
            return Visible() && Enabled() && (input.kind != InputKind::Down || hitTestVisible) && OnPreviewInput(input);
        }
        virtual Control* HitTest(float x, float y);
        bool hitTestVisible = true;
        std::optional<LWS::CursorShape> cursor;
        void SetTooltip(std::string text)
        {
            tooltip_ = std::move(text);
            Invalidate();
        }
        const std::string& Tooltip() const { return tooltip_; }
        const Rect& Bounds() const { return bounds_; }
        Size DesiredSize() const { return desired_; }
        ControlHandle Handle() const;
        UIHost* Host() const { return host_; }
        Container* Parent() const { return parent_; }
        const Theme& Style() const;
        // Section styles inherit through the control tree; popup roots receive their
        // own style from the host. No settings IDs or JSON enter reusable controls.
        void SetStyle(Theme style)
        {
            style_ = std::move(style);
            Invalidate(true);
        }
        enum class FontRole
        {
            Normal,
            Small,
            Heading,
            Title,
            Glyph
        };
        FontRole fontRole = FontRole::Normal;
        virtual const FontSpec& Font() const;
        void SetHighlightPattern(std::string pattern)
        {
            highlightPattern_ = std::move(pattern);
            Invalidate();
        }
        std::string_view HighlightPattern() const;
        std::vector<TextSpan> HighlightSpans(std::string_view text) const;
        void DrawText(Canvas&, std::string_view, float x, float y, float width, float height, LLUtils::Color,
                      bool wrap = false, bool highlight = true,
                      TextDirection direction = TextDirection::Auto) const;
        bool Visible() const { return visible_; }
        bool Enabled() const { return enabled_; }
        bool Hovered() const { return hovered_; }
        // Filtering can preserve drafts when the containing form owns their transactions.
        void SetVisible(bool value, bool cancelEdit = true);
        void SetEnabled(bool value);
        void SetForeground(std::optional<LLUtils::Color> color)
        {
            if (foreground_ == color)
                return;
            foreground_ = color;
            Invalidate();
        }
        LLUtils::Color Foreground() const;
        void Invalidate(bool recalculateLayout = false);
        // Action controls such as Cancel may discard the previous focused draft.
        // Form actions inspect drafts before deciding whether to finish them.
        bool preserveEditOnFocus = false;
        // Explicit opt-in for actions outside an active popup. Normal input routing still applies.
        bool allowDuringPopup = false;
        EditPhase focusLossPhase = EditPhase::Commit;
        virtual bool Focusable() const { return false; }
        virtual bool Finish(EditPhase) { return true; }
        virtual std::string ValidationError() const { return {}; }
        // The nearest override wins. An empty policy inherits from the host or parent.
        void SetInvalidEditPolicy(std::optional<InvalidEditPolicy> policy) { invalidEditPolicy_ = policy; }
        std::optional<InvalidEditPolicy> GetInvalidEditPolicy() const { return invalidEditPolicy_; }
        // Composite editors can validate a transaction before focus leaves their subtree.
        virtual bool PrepareFocusLoss(Control*, EditPhase) { return true; }
        LWSUI::Event<void()> OnHover, OnLeave;
        // Replaces the default provider. An empty result suppresses ancestor menus.
        void SetContextMenuProvider(ContextMenuProvider provider) { contextMenuProvider_ = std::move(provider); }

      protected:

        virtual Size OnMeasure(Size available);
        virtual Size OnMeasureContent(Size available) { return OnMeasure(available); }
        virtual void OnArrange() {}
        virtual void OnRender(Canvas&) {}
        virtual bool OnInput(const Input&) { return false; }
        virtual bool OnPreviewInput(const Input&) { return false; }
        virtual void OnPointerLeave() {}
        virtual void OnAttach() {}
        virtual void OnDetach() {}
        // Changes when this subtree explicitly invalidates intrinsic layout.
        uint64_t LayoutRevision() const { return layoutRevision_; }
        void Capture();
        void ReleaseCapture();

      private:

        friend class Container;
        friend class UIHost;
        void Attach(UIHost* host, Container* parent);
        Size ConstrainSize(Size size) const;
        Size MeasureCore(Size available, bool content);
        ContextMenuProvider contextMenuProvider_;
        std::string tooltip_;
        std::optional<InvalidEditPolicy> invalidEditPolicy_;
        Rect bounds_;
        Size desired_;
        uint64_t layoutRevision_ = 0;
        std::optional<Size> measureRequest_;
        struct AllocationHint
        {
            float requestedWidth, arrangedWidth;
            bool content;
            uint64_t generation;
        };
        std::optional<AllocationHint> allocationHint_;
        float measuredWidth_ = 0;
        bool measuredContent_ = false;
        std::optional<float> cornerRadius_;
        std::optional<float> maxWidth_, maxHeight_;
        bool visible_ = true, enabled_ = true, hovered_ = false;
        std::optional<LLUtils::Color> foreground_;
        std::optional<Theme> style_;
        std::optional<std::string> highlightPattern_;
        UIHost* host_ = nullptr;
        Container* parent_ = nullptr;
        std::shared_ptr<ControlHandle::Lifetime> lifetime_;
    };
    class Container : public Control
    {
      public:

        Control& Add(std::unique_ptr<Control> child);
        template <class T, class... Args>
        T& Emplace(Args&&... args)
        {
            auto child = std::make_unique<T>(std::forward<Args>(args)...);
            auto& reference = *child;
            Add(std::move(child));
            return reference;
        }
        std::unique_ptr<Control> Remove(Control& child);
        void Clear();
        const auto& Children() const { return children_; }
        bool hitTestBackground = true;
        Control* HitTest(float x, float y) override;
        bool Finish(EditPhase phase) override;

      protected:

        void OnRender(Canvas&) override;
        bool OnPreviewInput(const Input&) override;

      private:

        friend class Control;
        std::unique_ptr<Control> RemoveAt(size_t index);
        std::vector<std::unique_ptr<Control>> children_;
    };
}  // namespace LWSUI
