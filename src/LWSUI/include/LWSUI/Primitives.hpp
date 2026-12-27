#pragma once
#include <LWSUI/Control.hpp>
#include <LWSUI/TextInput.hpp>
#include <LWSUI/internal/InputMask.hpp>
#include <LWSUI/internal/DynamicMask.hpp>
#include <cstdint>
#include <chrono>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>
namespace LWS
{
    class HighPrecisionTimer;
    class Timer;
}  // namespace LWS
namespace LWSUI
{
    enum class Alignment
    {
        Start,
        Center,
        End
    };
    enum class TextTrimming
    {
        None,
        Ellipsis
    };
    class Label : public Control
    {
      public:

        explicit Label(std::string text = {}) : text_(std::move(text)) {}
        void SetText(std::string text)
        {
            if (text_ == text)
                return;
            text_ = std::move(text);
            measurement_.reset();
            Invalidate(true);
        }
        const std::string& Text() const { return text_; }
        bool wrap = false, sizeToContent = false;
        std::string minimumText;
        Alignment verticalAlignment = Alignment::Start;
        TextTrimming trimming = TextTrimming::None;
        TextDirection textDirection = TextDirection::Auto;

      protected:

        void OnRender(Canvas&) override;
        Size OnMeasure(Size) override;
        Size OnMeasureContent(Size) override;
        void OnDetach() override { measurement_.reset(); }

      private:

        struct Measurement
        {
            FontSpec font;
            std::optional<LWS::ContentScale> scale;
            float width;
            bool wrap;
            float height;
        };
        // One native text-height result; text stays owned only by the label.
        std::optional<Measurement> measurement_;
        std::string text_;
    };
    class Button : public Control
    {
      public:

        explicit Button(std::string text = {}) : text_(std::move(text)) {}
        void SetText(std::string text)
        {
            if (text_ == text)
                return;
            text_ = std::move(text);
            Invalidate(sizeToContent);
        }
        const std::string& Text() const { return text_; }
        bool Focusable() const override { return focusable; }
        bool flat = false, sizeToContent = false, focusable = true;
        LWSUI::Event<void()> OnClick;
        LWSUI::Event<void(bool)> OnPress;
        LWSUI::Event<void(EditPhase)> OnRelease;
        bool PointerInside() const { return pointerInside_; }
        bool Finish(EditPhase phase) override;

      protected:

        Size OnMeasure(Size available) override;
        Size OnMeasureContent(Size) override;
        void RenderBackground(Canvas&) const;
        void OnRender(Canvas&) override;
        bool OnInput(const Input&) override;
        virtual void Activate() { OnClick.Raise(); }
        std::string text_;
        bool pressed_ = false, pointerInside_ = true;
    };
    enum class Glyph
    {
        ChevronUp,
        ChevronDown,
        DoubleChevronUp,
        DoubleChevronDown
    };
    class GlyphButton : public Button
    {
      public:

        explicit GlyphButton(Glyph glyph) : glyph_(glyph) { flat = true; }

      protected:

        Size OnMeasure(Size available) override;
        Size OnMeasureContent(Size available) override { return OnMeasure(available); }
        void OnRender(Canvas&) override;

      private:

        Glyph glyph_;
    };
    class Image : public Control
    {
      public:

        void SetBitmap(LWS::BitmapSharedPtr bitmap)
        {
            bitmap_ = std::move(bitmap);
            Invalidate(true);
        }
        float size = 32;

      protected:

        Size OnMeasure(Size) override { return {bitmap_ ? size : 0, bitmap_ ? size : 0}; }
        void OnRender(Canvas&) override;

      private:

        LWS::BitmapSharedPtr bitmap_;
    };
    class CheckBox : public Button
    {
      public:

        explicit CheckBox(std::string text = {}) : Button(std::move(text)) {}
        void SetValue(bool value)
        {
            value_ = value;
            Invalidate();
        }
        bool Value() const { return value_; }
        LWSUI::Event<void(bool)> OnChange;

      protected:

        void OnRender(Canvas&) override;
        void Activate() override;

      private:

        bool value_ = false;
    };
    class RadioButton : public CheckBox
    {
      public:

        using CheckBox::CheckBox;

      protected:

        void OnRender(Canvas&) override;
        Size OnMeasure(Size available) override
        {
            return {available.width, std::max(Style().radioHeight, Font().size * 1.4f + Style().padding)};
        }

        void Activate() override
        {
            if (!Value())
            {
                SetValue(true);
                OnChange.Raise(true);
            }
        }
    };
    enum class TextBoxMode
    {
        SingleLine,
        Multiline
    };
    class ScrollBar;
    class ScrollView;
    class TextBoxAutocompletePopup;
    struct TextBoxSuggestion
    {
        std::string value;
        std::string detail;
    };
    class TextBox : public Container
    {
      public:

        explicit TextBox(std::string value = {}, TextBoxMode mode = TextBoxMode::SingleLine);
        ~TextBox() override;
        TextBoxMode Mode() const { return mode_; }
        const FontSpec& Font() const override;
        void SetFontWeight(std::optional<int> weight);
        void SetMinimumFontSize(float size);
        // Multiline content can use an enclosing ScrollView instead of an internal scrollbar.
        bool sizeToContent = false;
        // Preferred multiline height; allocation remains the parent's responsibility.
        void SetVisibleLines(unsigned lines);
        void SetText(std::string value);
        bool EditText(std::string value);
        // The provider returns suggestions in display priority order; an empty provider disables autocomplete.
        // minimumCharacters counts Unicode code points and defaults to two. Backspace temporarily lowers active
        // suggestions while the input remains their prefix; Left/Right accept inline completion.
        void SetAutocompleteProvider(
            std::function<std::vector<TextBoxSuggestion>(std::string_view)> provider, size_t minimumCharacters = 2);
        void RefreshAutocomplete();
        // Enables a trailing clear button for single-line fields; throws for multiline fields.
        void SetClearButtonEnabled(bool enabled);
        void SetDoubleClickAction(std::function<bool()> action) { doubleClickAction_ = std::move(action); }
        // Read-only retains selection/copy; enabling it cancels the current draft.
        void SetReadOnly(bool value);
        void SetBorderless(bool value)
        {
            if (borderless_ != value)
            {
                borderless_ = value;
                Invalidate();
            }
        }
        void SetFocusOutline(bool enabled)
        {
            if (focusOutline_ == enabled)
                return;
            focusOutline_ = enabled;
            Invalidate();
        }
        void SetBackground(std::optional<LLUtils::Color> color)
        {
            if (background_ == color)
                return;
            background_ = color;
            Invalidate();
        }
        const std::string& Text() const { return mask_ ? value_ : text_; }
        void SetInputFilter(InputFilter filter);
        // Called during rendering with display text and UTF-8 byte offsets. Providers must not mutate controls.
        void SetTextSpanProvider(std::function<std::vector<TextSpan>(std::string_view)> provider)
        {
            textSpanProvider_ = std::move(provider);
            Invalidate();
        }
        std::expected<void, std::string> SetInputMask(std::string_view pattern);
        std::expected<void, std::string> SetInputMask(std::string_view pattern, std::string_view placeholders);
        std::expected<void, std::string> SetInputMask(const DynamicMaskDefinition& definition);
        std::string UnmaskedText() const;
        bool MaskComplete() const;
        const std::string& InputError() const { return inputError_; }
        std::string InputFeedback() const;
        void ShowBlockedDepartureFeedback();
        LWSUI::Event<void(const std::string&)> OnInputRejected;
        void SetPlaceholder(std::string text)
        {
            placeholder_ = std::move(text);
            Invalidate();
        }
        void SetValidation(std::string message)
        {
            validation_ = std::move(message);
            Invalidate();
        }
        const std::string& Validation() const { return validation_; }
        std::string ValidationError() const override
        {
            if (editing_ && !validation_.empty())
                return validation_;
            const bool requiresCompletion = dynamicMask_.has_value() || (mask_ && !Text().empty());
            return !requiresCompletion || MaskComplete() ? std::string{} : "Complete all mask fields";
        }
        bool HasInvalidDraft() const { return editing_ && !ValidationError().empty(); }
        bool HasActiveEdit() const
        {
            return editing_ || selecting_ || !inputError_.empty() ||
                   (pendingPasteGeneration_ != 0 && pendingPasteGeneration_ == pasteGeneration_);
        }
        bool Focusable() const override { return true; }
        bool Finish(EditPhase phase) override;
        // Preview may reject a draft by setting validation. Silent SetText resets the edit.
        LWSUI::Event<void(const std::string&, EditPhase)> OnEdit;

      protected:

        Size OnMeasure(Size available) override;
        void OnArrange() override;
        void OnDetach() override;
        void OnRender(Canvas&) override;
        bool OnInput(const Input&) override;

      private:

        using Container::Add;
        using Container::Clear;
        using Container::Emplace;
        using Container::Remove;
        friend class TextBoxAutocompletePopup;
        void UpdateClearButton();
        float ClearButtonWidth() const;
        void SelectAll();
        void Copy(bool cut);
        void Paste();
        std::vector<ContextMenuItem> TextMenu(const ContextMenuRequest&);
        void UpdateGeometry(bool reveal = false);
        void SetCaret(TextPosition position, bool extend);
        ScrollView* OuterScrollView() const;
        void ScrollCaretIntoView();
        TextPosition Position(float x, float y);
        size_t CaretLine() const;
        void SetScrollOffset(float offset);
        void StopSelecting();
        void SelectPointer(float x, float y);
        bool Replace(std::string text, TextEditOrigin origin = TextEditOrigin::Typing, size_t first = std::string::npos,
                     size_t last = std::string::npos, bool cut = false, bool refreshAutocomplete = true);
        void RefreshValue();
        void UpdateAutocomplete();
        void CloseAutocomplete();
        void AcceptAutocomplete(size_t index);
        void MoveAutocompleteSelection(int direction);
        bool Reject(std::string message);
        const TextBoxMode mode_;
        unsigned visibleLines_ = 4;
        ScrollBar* scrollbar_ = nullptr;
        Event<void(double, EditPhase)>::Connection scrollConnection_;
        std::unique_ptr<LWS::HighPrecisionTimer> selectionTimer_;
        Rect viewport_;
        Size geometrySize_;
        std::vector<TextLine> lines_;
        TextCaret caretBounds_;
        std::optional<float> preferredX_;
        float scrollY_ = 0, contentHeight_ = 0, geometryGutter_ = 0, pointerX_ = 0, pointerY_ = 0;
        bool caretUpstream_ = false;
        std::string text_, committed_, validation_, placeholder_, value_, inputError_;
        InputFilter filter_;
        std::function<bool()> doubleClickAction_;
        std::function<std::vector<TextBoxSuggestion>(std::string_view)> autocompleteProvider_;
        size_t autocompleteMinimumCharacters_ = 2;
        std::vector<std::string> autocompleteDemotedSuggestions_;
        std::vector<std::string> autocompletePriorityOrder_;
        std::vector<TextBoxSuggestion> autocompleteSuggestions_;
        TextBoxAutocompletePopup* autocompletePopup_{};
        std::string autocompleteCompletion_;
        std::optional<int> fontWeight_;
        float minimumFontSize_ = 0;
        mutable FontSpec inheritedFont_, effectiveFont_;
        mutable bool fontResolved_ = false;
        std::optional<LLUtils::Color> background_;
        std::function<std::vector<TextSpan>(std::string_view)> textSpanProvider_;
        bool blockedDepartureFeedback_ = false;
        bool dynamicExplicit_ = false, committedDynamicExplicit_ = false;
        std::optional<internal::InputMask> mask_;
        std::optional<internal::DynamicMask> dynamicMask_;
        Button* clearButton_ = nullptr;
        Event<void()>::Connection clearButtonConnection_;
        size_t caret_ = 0, anchor_ = 0;
        uint64_t pasteGeneration_ = 0, pendingPasteGeneration_ = 0;
        float scroll_ = 0;
        bool editing_ = false, selecting_ = false, readOnly_ = false, borderless_ = false, focusOutline_ = false,
             clearButtonEnabled_ = false;
        // Host text metrics are refreshed on text/font changes, independently of paint.
        // Multiline geometry also depends on viewport dimensions and the scrollbar gutter.
        bool geometryDirty_ = true, caretScrollPending_ = false;
        FontSpec geometryFont_;
        float textWidth_ = 0, caretX_ = 0;
        size_t geometryCaret_ = std::string::npos;
    };
    // Spring-centered rate control. OnEdit reports cumulative adjustment units
    // during a hold, including one immediate unit on first activation. Consumers
    // apply their own value mapping and snapping.
    class Thumbwheel : public Control
    {
      public:

        Thumbwheel();
        ~Thumbwheel() override;
        // Finite positive adjustment units/second, with minimum <= maximum.
        void SetSpeedRange(double minimum, double maximum);
        // Curve factor in [0.1, 2]: 1 is standard; lower values accelerate more gently.
        void SetAcceleration(double factor);
        // Fraction of center-to-edge travel in [0, .25] that produces no adjustment.
        void SetDeadZone(double fraction);
        // Pointer-to-wheel movement multiplier in [.1, 4].
        void SetDragSensitivity(double multiplier);
        // Held-Shift rate multiplier in [.01, 1]. Discrete keys/wheel remain one unit.
        void SetFineModeMultiplier(double multiplier);
        bool Focusable() const override { return true; }
        bool Finish(EditPhase phase) override;
        Event<void(double, EditPhase)> OnEdit;

      protected:

        Size OnMeasure(Size available) override;
        void OnRender(Canvas&) override;
        bool OnInput(const Input&) override;
        void OnDetach() override;

      private:

        friend struct ThumbwheelTestAccess;
        void Tick();
        void Advance(double seconds);
        void UpdateInteraction();
        double Rate() const;
        float Travel() const;
        bool dragging_ = false, fine_ = false, activated_ = false;
        float lastX_ = 0;
        double displacement_ = 0, position_ = 0;
        double minimumSpeed_ = 2, maximumSpeed_ = 8000, accelerationExponent_ = 3;
        double deadZone_ = .05, dragSensitivity_ = 1, fineModeMultiplier_ = .1;
        std::chrono::steady_clock::time_point lastTick_;
        std::unique_ptr<LWS::Timer> timer_;
    };

    enum class SliderValueMode
    {
        Hidden,
        ReadOnly,
        Editable
    };
    template <class T>
    struct NumericSpec;
    template <class T>
    class SliderValue;
    namespace internal
    {
        struct SliderValueBinding
        {
            virtual ~SliderValueBinding() = default;
            virtual void SetNormalized(double) = 0;
            virtual void Begin() = 0;
            virtual void Changed(double, EditPhase) = 0;
            virtual bool Finish(EditPhase) = 0;
            virtual bool HasActiveEdit() const = 0;
            virtual void Step(int, int) = 0;
            virtual void Display(SliderValueMode) = 0;
            virtual Control* Field() const = 0;
        };
    }  // namespace internal
    class Slider : public Container
    {
      public:

        Slider();
        ~Slider() override;
        void SetValue(double value);
        // Normalized Value/OnEdit stay source compatible; configured typed values never pass through double storage.
        template <class T>
        SliderValue<T>& ConfigureValue(NumericSpec<T> spec, T value, SliderValueMode mode = SliderValueMode::Editable);
        void SetValueDisplay(SliderValueMode mode);
        SliderValueMode ValueDisplay() const { return valueMode_; }
        Control* ValueField() const;
        Rect TrackBounds() const;
        double Value() const { return value_; }
        bool filled = false;
        double keyboardStep = .01;
        bool Focusable() const override { return true; }
        bool Finish(EditPhase phase) override;
        LWSUI::Event<void(double, EditPhase)> OnEdit;

      protected:

        Size OnMeasure(Size available) override;
        void OnArrange() override;
        void OnDetach() override { Abort(); }
        void Abort();
        void OnRender(Canvas&) override;
        bool OnInput(const Input&) override;
        virtual double Fraction(float x, float y) const;
        bool dragging_ = false;
        double value_ = 0, start_ = 0;

      private:

        template <class T>
        friend class SliderValue;
        using Container::Add;
        using Container::Clear;
        using Container::Emplace;
        using Container::Remove;
        void Publish(EditPhase);
        float FieldWidth() const;
        float grab_ = 0;
        SliderValueMode valueMode_ = SliderValueMode::Hidden;
        std::unique_ptr<internal::SliderValueBinding> valueBinding_;
    };
    // Content distance per logical pointer pixel at the configured inward endpoint.
    enum class ScrollResolution
    {
        Row,
        Pixel
    };
    class ScrollBar : public Slider
    {
      public:

        void SetDynamicResolution(bool);
        void SetResolutionAxisLock(bool enabled) { resolutionAxisLock_ = enabled; }
        // Fraction of the full control width (vertical bar) or height (horizontal bar), in (0, 1].
        void SetInwardDistance(double fraction);
        double InwardDistance() const { return inwardDistance_; }
        // Fraction of a row or content pixel per logical pointer pixel at the inward endpoint.
        void SetResolutionFraction(double fraction);
        double ResolutionFraction() const { return resolutionFraction_; }
        // Requires dynamic resolution, maximum speed is a percent of normal sensitivity.
        void SetOutwardAcceleration(bool);
        bool OutwardAcceleration() const { return outwardAcceleration_; }
        void SetMaximumScrollSpeed(double percent);
        double MaximumScrollSpeed() const { return maximumScrollSpeed_; }
        // Fraction of control width or height measured beyond the scrollbar outer edge, in (0, 1].
        void SetOutwardDistance(double fraction);
        double OutwardDistance() const { return outwardDistance_; }
        void RenderResolutionGuide(Canvas&) const;
        bool DynamicResolution() const { return dynamicResolution_; }
        // contentRange is the maximum content offset, lineSize is a row height or estimated line unit.
        // Horizontal row mode uses lineSize as an estimate rather than an actual column width.
        // TODO: Find a better horizontal unit based on column widths or another meaningful measure.
        void ConfigureResolution(Rect controlBounds, double contentRange, double lineSize,
                                 ScrollResolution mode = ScrollResolution::Row);
        // Display scale: normal 100%, one line 1%, one pixel 1/lineSize percent, scaled by ResolutionFraction.
        double ScrollSpeed() const { return speed_; }
        bool ResolutionDragging() const { return resolutionDragging_; }
        float ResolutionPosition() const { return inward_; }
        ScrollResolution CenterResolution() const { return resolutionMode_; }
        bool Finish(EditPhase) override;
        Event<void(double)> OnScrollSpeed;
        void SetOrientation(Orientation value)
        {
            if (orientation_ != value)
            {
                Finish(EditPhase::Cancel);
                orientation_ = value;
                Invalidate(true);
            }
        }
        Orientation GetOrientation() const { return orientation_; }
        void SetPage(double page);
        void SetPage(double page, bool cancelResolutionDrag);
        // Layout may move the thumb while a live-content drag remains captured.
        void SetValue(double value);

      protected:

        void OnArrange() override;
        void OnDetach() override { Finish(EditPhase::Cancel); }
        void OnRender(Canvas&) override;
        bool OnInput(const Input&) override;
        double Fraction(float, float) const override;

      private:

        using Slider::ConfigureValue;
        using Slider::SetValueDisplay;
        Rect Thumb() const;
        Orientation orientation_ = Orientation::Vertical;
        void UpdateSpeed(float x, float y);
        void RebaseDrag();
        bool dynamicResolution_ = false, resolutionDragging_ = false;
        Rect resolutionBounds_{}, arrangedBounds_{};
        double contentRange_ = 0, lineSize_ = 1, sensitivity_ = 0, speed_ = 100;
        ScrollResolution resolutionMode_ = ScrollResolution::Row;
        bool resolutionAxisLock_ = false;
        float lastAxis_ = 0, lastCrossAxis_ = 0, inward_ = 0;
        double inwardDistance_ = .5, outwardDistance_ = .1, maximumScrollSpeed_ = 400, resolutionFraction_ = .2;
        double outwardMultiplier_ = 1;
        bool outwardAcceleration_ = false;
        double page_ = 1;
        float grab_ = 0.5f;
    };
    class ColorSwatch : public Button
    {
      public:

        void SetValue(LLUtils::Color value)
        {
            value_ = value;
            Invalidate();
        }
        LLUtils::Color Value() const { return value_; }

      protected:

        void OnRender(Canvas&) override;

      private:

        LLUtils::Color value_{uint32_t{0x000000ff}};
    };
}  // namespace LWSUI
