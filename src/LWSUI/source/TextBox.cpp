#include <LWSUI/Primitives.hpp>
#include <LWSUI/Containers.hpp>
#include <LWSUI/UIHost.hpp>
#include <LWSUI/TextEditing.hpp>
#include <LWS/TextClipboard.hpp>
#include <LWS/Timer.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace LWSUI
{
    namespace
    {
        std::string MultilineText(std::string_view text)
        {
            std::string result;
            result.reserve(text.size());
            for (size_t i = 0; i < text.size(); ++i)
            {
                const unsigned char c = text[i];
                if (c == '\r')
                {
                    result += '\n';
                    if (i + 1 < text.size() && text[i + 1] == '\n')
                        ++i;
                }
                else if (c == '\n' || c == '\t' || (c >= 32 && c != 127))
                    result += char(c);
            }
            return result;
        }
        float AutocompleteRowHeight(bool hasDetail, float fontSize,
                                    float menuRowHeight, float menuPadding)
        {
            return std::max(menuRowHeight,
                fontSize * (hasDetail ? 2.2f : 1.4f) + 2 * menuPadding);
        }
        size_t Utf8CodePointCount(std::string_view text)
        {
            size_t count = 0;
            for (const unsigned char byte : text)
                if ((byte & 0xc0) != 0x80)
                    ++count;
            return count;
        }
        size_t Utf8ByteOffsetAfterCodePoints(std::string_view text, size_t count)
        {
            if (!count) return 0;
            size_t seen = 0;
            for (size_t i = 0; i < text.size(); ++i)
                if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80 && ++seen == count)
                    return i + 1;
            return text.size();
        }
        bool StartsWithAutocompletePrefix(std::string_view value, std::string_view prefix)
        {
            if (prefix.empty()) return true;
#ifdef _WIN32
            const auto to_wide = [](std::string_view text) {
                std::wstring result;
                if (text.empty() || text.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
                    return result;
                const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                    text.data(), static_cast<int>(text.size()), nullptr, 0);
                if (size <= 0) return result;
                result.resize(static_cast<size_t>(size));
                if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), result.data(), size))
                    result.clear();
                return result;
            };
            const auto wide_value = to_wide(value);
            const auto wide_prefix = to_wide(prefix);
            return !wide_prefix.empty() && wide_value.size() >= wide_prefix.size() &&
                   CompareStringOrdinal(wide_value.data(), static_cast<int>(wide_prefix.size()),
                       wide_prefix.data(), static_cast<int>(wide_prefix.size()), TRUE) == CSTR_EQUAL;
#else
            if (value.size() < prefix.size()) return false;
            return std::equal(prefix.begin(), prefix.end(), value.begin(), [](char left, char right) {
                const auto fold = [](unsigned char c) {
                    return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
                };
                return fold(static_cast<unsigned char>(left)) == fold(static_cast<unsigned char>(right));
            });
#endif
        }
        bool SameAutocompleteValue(std::string_view left, std::string_view right)
        {
            return left.size() == right.size() && StartsWithAutocompletePrefix(left, right) &&
                   StartsWithAutocompletePrefix(right, left);
        }
        class TextScrollBar final : public ScrollBar
        {
          public:

            bool Focusable() const override { return false; }
        };
        class AutocompleteOptionButton final : public Button
        {
          public:

            AutocompleteOptionButton(TextBoxSuggestion suggestion, bool recommended, bool selected,
                                     std::function<void()> activate)
                : Button(std::move(suggestion.value)), detail_(std::move(suggestion.detail)),
                  recommended_(recommended), selected_(selected), activate_(std::move(activate))
            {
                flat = true;
            }
            void SetSelected(bool selected)
            {
                if (selected_ == selected) return;
                selected_ = selected;
                Invalidate();
            }

          protected:

            Size OnMeasure(Size available) override
            {
                return {available.width, AutocompleteRowHeight(!detail_.empty(), Font().size,
                    Style().menuRowHeight, Style().menuPadding)};
            }
            void OnRender(Canvas& canvas) override
            {
                const auto bounds = Bounds();
                const float padding = Style().menuPadding;
                canvas.Fill(bounds.x, bounds.y, bounds.width, bounds.height,
                            selected_ || Hovered() ? Style().selectedOption : Style().popupSurface);
                if (recommended_)
                    canvas.Fill(bounds.x, bounds.y, Style().focusWidth, bounds.height, Style().accent);
                const float left = bounds.x + padding + (recommended_ ? Style().focusWidth : 0.f);
                const float width = std::max(0.f, bounds.width - 2 * padding - (recommended_ ? Style().focusWidth : 0.f));
                const float textHeight = std::max(1.f, Font().size * 1.4f);
                const float textY = detail_.empty()
                    ? bounds.y + std::max(padding, (bounds.height - textHeight) / 2.f)
                    : bounds.y + padding;
                canvas.Text(text_, left, textY, width,
                            std::max(1.f, detail_.empty() ? bounds.height - 2 * padding
                                                         : bounds.height / 2.f), Foreground(), Font());
                if (!detail_.empty())
                {
                    auto detailFont = Font();
                    detailFont.size *= .78f;
                    canvas.Text(detail_, left, bounds.y + bounds.height - detailFont.size - padding, width,
                                detailFont.size + padding, Style().muted, detailFont);
                }
            }
            void Activate() override { activate_(); }

          private:

            std::string detail_;
            bool recommended_{}, selected_{};
            std::function<void()> activate_;
        };
    }  // namespace
    class TextBoxAutocompletePopup final : public ScrollView
    {
      public:

        TextBoxAutocompletePopup(const std::vector<TextBoxSuggestion>& suggestions, size_t selected,
                                 Theme popupStyle,
                                 std::function<void(size_t)> accept)
            : selected_(selected), accept_(std::move(accept))
        {
            SetStyle(std::move(popupStyle));
            rowHasDetails_.reserve(suggestions.size());
            rowOffsets_.reserve(suggestions.size() + 1);
            rowOffsets_.push_back(0.f);
            auto list = std::make_unique<StackPanel>();
            list->spacing = 0;
            for (size_t i = 0; i < suggestions.size(); ++i)
            {
                rowHasDetails_.push_back(!suggestions[i].detail.empty());
                rowOffsets_.push_back(rowOffsets_.back() + AutocompleteRowHeight(
                    rowHasDetails_.back(), Font().size, Style().menuRowHeight, Style().menuPadding));
                auto button = std::make_unique<AutocompleteOptionButton>(suggestions[i], i == 0, i == selected_,
                    [this, i] { selected_ = i; accept_(i); });
                buttons_.push_back(button.get());
                list->Add(std::move(button));
            }
            SetContent(std::move(list));
            overlayScrollBar = true;
        }
        size_t Selection() const { return selected_; }
        size_t Count() const { return buttons_.size(); }
        void SetSelection(size_t selection)
        {
            if (buttons_.empty()) return;
            const size_t previous = selected_;
            selected_ = selection % buttons_.size();
            if (previous != selected_)
            {
                buttons_[previous]->SetSelected(false);
                buttons_[selected_]->SetSelected(true);
            }
            SetOffset(rowOffsets_[selected_]);
        }

      private:

        size_t selected_{};
        std::function<void(size_t)> accept_;
        std::vector<bool> rowHasDetails_;
        std::vector<float> rowOffsets_;
        std::vector<AutocompleteOptionButton*> buttons_;
    };
    TextBox::TextBox(std::string value, TextBoxMode mode)
        : mode_(mode), text_(mode == TextBoxMode::Multiline ? MultilineText(value) : std::move(value)),
          committed_(text_)
    {
        if (mode_ == TextBoxMode::Multiline)
        {
            scrollbar_ = &Emplace<TextScrollBar>();
            scrollbar_->SetVisible(false);
            scrollConnection_ = scrollbar_->OnEdit.Connect(
                [this](double fraction, EditPhase)
                { SetScrollOffset(float(fraction) * std::max(0.f, contentHeight_ - viewport_.height)); });
        }
        SetContextMenuProvider([](Control& owner, const ContextMenuRequest& request)
                               { return static_cast<TextBox&>(owner).TextMenu(request); });
    }
    void TextBox::SelectAll()
    {
        ++pasteGeneration_;
        anchor_ = 0;
        caret_ = text_.size();
        caretUpstream_ = false;
        preferredX_.reset();
        UpdateGeometry(true);
        Invalidate();
    }
    void TextBox::Copy(bool cut)
    {
        if (!Host() || caret_ == anchor_ || (cut && readOnly_))
            return;
        const auto first = std::min(caret_, anchor_);
        if (cut)
            Replace({}, TextEditOrigin::Cut, first, std::max(caret_, anchor_), true);
        else
        {
            auto selected = text_.substr(first, std::max(caret_, anchor_) - first);
            if (mask_)
                mask_->RemovePrompts(selected, first);
            LWS::SetClipboardText(Host()->Window(), selected);
        }
    }
    void TextBox::Paste()
    {
        if (readOnly_ || !Host())
            return;
        const auto generation = ++pasteGeneration_;
        pendingPasteGeneration_ = generation;
        LWS::RequestClipboardText(Host()->Window(),
                                  [handle = Handle(), generation](auto result, std::string text)
                                  {
                                      auto* control = static_cast<TextBox*>(handle.Get());
                                      if (control && control->pendingPasteGeneration_ == generation)
                                          control->pendingPasteGeneration_ = 0;
                                      if (control && !control->readOnly_ && result == LWS::ClipboardResult::Success &&
                                          control->pasteGeneration_ == generation && control->Host() &&
                                          control->Host()->IsFocused(*control))
                                          control->Replace(std::move(text), TextEditOrigin::Paste);
                                  });
    }
    std::vector<ContextMenuItem> TextBox::TextMenu(const ContextMenuRequest& request)
    {
        ++pasteGeneration_;
        if (!request.keyboard)
        {
            const auto position = Position(request.x, request.y);
            const auto at = position.offset;
            if (at < std::min(caret_, anchor_) || at >= std::max(caret_, anchor_))
            {
                caret_ = anchor_ = at;
                caretUpstream_ = position.upstream;
            }
            UpdateGeometry(true);
            Invalidate();
        }
        const bool selected = caret_ != anchor_;
        return {{"Cut", "Ctrl+X", [](Control& c) { static_cast<TextBox&>(c).Copy(true); }, selected && !readOnly_},
                {"Copy", "Ctrl+C", [](Control& c) { static_cast<TextBox&>(c).Copy(false); }, selected},
                {"Paste", "Ctrl+V", [](Control& c) { static_cast<TextBox&>(c).Paste(); }, !readOnly_},
                ContextMenuItem::Separator(),
                {"Select All", "Ctrl+A", [](Control& c) { static_cast<TextBox&>(c).SelectAll(); }, !text_.empty()}};
    }
    void TextBox::SetReadOnly(bool value)
    {
        if (readOnly_ == value)
            return;
        readOnly_ = value;
        ++pasteGeneration_;
        if (value)
            Finish(EditPhase::Cancel);
        UpdateClearButton();
        Invalidate();
    }
    bool TextBox::EditText(std::string value)
    {
        return Replace(std::move(value), TextEditOrigin::Typing, 0, text_.size());
    }
    void TextBox::SetAutocompleteProvider(
        std::function<std::vector<TextBoxSuggestion>(std::string_view)> provider, size_t minimumCharacters)
    {
        autocompleteProvider_ = std::move(provider);
        autocompleteMinimumCharacters_ = minimumCharacters;
        UpdateAutocomplete();
    }
    void TextBox::RefreshAutocomplete() { UpdateAutocomplete(); }
    void TextBox::SetClearButtonEnabled(bool enabled)
    {
        if (enabled && mode_ != TextBoxMode::SingleLine)
            throw std::invalid_argument("The TextBox clear button is only available in single-line mode");
        if (clearButtonEnabled_ == enabled)
            return;
        clearButtonEnabled_ = enabled;
        if (enabled && !clearButton_)
        {
            clearButton_ = &Emplace<Button>("×");
            clearButton_->sizeToContent = true;
            clearButtonConnection_ = clearButton_->OnClick.Connect(
                [this]
                {
                    const auto previous = Text();
                    SetText({});
                    if (Text() != previous)
                    {
                        OnEdit.Raise(Text(), EditPhase::Preview);
                        if (Host())
                            Host()->Focus(this);
                    }
                });
        }
        UpdateClearButton();
    }
    void TextBox::UpdateClearButton()
    {
        if (!clearButton_)
            return;
        const bool visible = clearButtonEnabled_ && !readOnly_ && !Text().empty();
        if (!visible && clearButton_->Visible() && Host() && Host()->IsFocused(*clearButton_))
            Host()->Focus(this);
        clearButton_->SetVisible(visible);
    }
    float TextBox::ClearButtonWidth() const
    {
        return clearButton_ && clearButton_->Visible() ? clearButton_->Bounds().width : 0.f;
    }
    void TextBox::SetText(std::string value)
    {
        bool explicitProfile = false;
        if (dynamicMask_)
        {
            auto formatted = dynamicMask_->Format(value);
            if (!formatted)
                return;
            value = std::move(formatted->display);
            explicitProfile = formatted->explicitProfile;
        }
        if (mask_)
        {
            auto formatted = mask_->Format(value);
            if (!formatted)
                return;
            value = std::move(*formatted);
        }
        ++pasteGeneration_;
        StopSelecting();
        text_ = committed_ = mode_ == TextBoxMode::Multiline ? MultilineText(value) : std::move(value);
        dynamicExplicit_ = committedDynamicExplicit_ = explicitProfile;
        caretUpstream_ = false;
        preferredX_.reset();
        caret_ = anchor_ = mask_ ? mask_->FirstEmpty(text_) : text_.size();
        editing_ = caretScrollPending_ = false;
        selecting_ = false;
        blockedDepartureFeedback_ = false;
        validation_.clear();
        inputError_.clear();
        RefreshValue();
        UpdateClearButton();
        geometryDirty_ = true;
        UpdateGeometry(true);
        Invalidate(sizeToContent);
        UpdateAutocomplete();
    }
    void TextBox::UpdateGeometry(bool reveal)
    {
        if (!Host())
            return;  // Detached controls can hold drafts without initializing a drawing backend.
        if (mode_ == TextBoxMode::Multiline)
        {
            const auto b = Bounds();
            const float p = Style().textPadding;
            const Size available{std::max(0.f, b.width - 2 * p), std::max(0.f, b.height - 2 * p)};
            const float gutter = Style().scrollbarWidth + Style().scrollbarMargin;
            const bool rebuild = geometryDirty_ || geometryFont_ != Font() || geometrySize_.width != available.width ||
                                 geometrySize_.height != available.height || geometryGutter_ != gutter;
            viewport_ = {b.x + p, b.y + p, available.width, available.height};
            if (rebuild)
            {
                lines_ = Host()->MeasureTextLines(text_, std::max(1.f, available.width), Font());
                contentHeight_ = lines_.empty() ? 0 : lines_.back().y + lines_.back().height;
                const bool overflow = contentHeight_ > available.height && available.width > gutter;
                scrollbar_->SetVisible(overflow);
                if (overflow)
                {
                    viewport_.width -= gutter;
                    lines_ = Host()->MeasureTextLines(text_, std::max(1.f, viewport_.width), Font());
                    contentHeight_ = lines_.empty() ? 0 : lines_.back().y + lines_.back().height;
                }
                scrollbar_->SetPage(available.height / std::max(1.f, contentHeight_));
                geometrySize_ = available;
                geometryGutter_ = gutter;
                geometryFont_ = Font();
                geometryDirty_ = false;
            }
            else if (scrollbar_->Visible())
                viewport_.width -= gutter;
            scrollbar_->Arrange(
                {b.x + b.width - p - Style().scrollbarWidth, viewport_.y, Style().scrollbarWidth, viewport_.height});
            caretBounds_ = Host()->MeasureTextCaret(text_, {caret_, caretUpstream_}, std::max(1.f, viewport_.width),
                                                    Font());
            float offset = scrollY_;
            if (reveal || rebuild)
            {
                if (caretBounds_.y < offset)
                    offset = caretBounds_.y;
                else if (caretBounds_.y + caretBounds_.height > offset + viewport_.height)
                    offset = caretBounds_.y + caretBounds_.height - viewport_.height;
            }
            SetScrollOffset(offset);
            return;
        }
        const bool rebuild = geometryDirty_ || geometryFont_ != Font();
        if (rebuild)
        {
            textWidth_ = Host()->MeasureText(text_, 100000, false, Font()).width;
            geometryFont_ = Font();
            geometryDirty_ = false;
        }
        if (rebuild || geometryCaret_ != caret_)
        {
            caretX_ = Host()->MeasureCaret(text_, caret_, Font());
            geometryCaret_ = caret_;
        }
        if (Bounds().width <= 0)
            return;
        const float caret = caretX_;
        const float visibleWidth =
            std::max(0.f, Bounds().width - 2 * Style().textPadding - Style().focusWidth - ClearButtonWidth());
        scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, textWidth_ - visibleWidth));
        if (caret > scroll_ + visibleWidth)
            scroll_ = caret - visibleWidth;
        if (caret < scroll_)
            scroll_ = caret;
    }
    void TextBox::OnArrange()
    {
        if (clearButton_ && clearButton_->Visible())
        {
            const auto bounds = Bounds();
            const auto size   = clearButton_->Measure({bounds.width, bounds.height});
            clearButton_->Arrange({bounds.x + bounds.width - size.width, bounds.y, size.width, bounds.height});
        }
        UpdateGeometry();
        if (std::exchange(caretScrollPending_, false))
            ScrollCaretIntoView();
    }
    const FontSpec& TextBox::Font() const
    {
        const auto& inherited = Control::Font();
        if (!fontWeight_ && minimumFontSize_ == 0)
            return inherited;
        if (!fontResolved_ || inheritedFont_ != inherited)
        {
            inheritedFont_ = inherited;
            effectiveFont_ = inherited;
            effectiveFont_.size = std::max(inherited.size, minimumFontSize_);
            if (fontWeight_)
                effectiveFont_.weight = *fontWeight_;
            fontResolved_ = true;
        }
        return effectiveFont_;
    }
    void TextBox::SetFontWeight(std::optional<int> weight)
    {
        if (weight && (*weight < 1 || *weight > 999))
            throw std::invalid_argument("Invalid text font weight");
        if (fontWeight_ == weight)
            return;
        fontWeight_ = weight;
        fontResolved_ = false;
        geometryDirty_ = true;
        UpdateGeometry(true);
        Invalidate(true);
    }
    void TextBox::SetMinimumFontSize(float size)
    {
        if (!std::isfinite(size) || size < 0)
            throw std::invalid_argument("Invalid minimum text font size");
        if (minimumFontSize_ == size)
            return;
        minimumFontSize_ = size;
        fontResolved_ = false;
        geometryDirty_ = true;
        UpdateGeometry(true);
        Invalidate(true);
    }
    void TextBox::SetInputFilter(InputFilter filter)
    {
        ++pasteGeneration_;
        filter_ = std::move(filter);
        inputError_.clear();
        Invalidate();
    }
    std::expected<void, std::string> TextBox::SetInputMask(std::string_view pattern)
    {
        return SetInputMask(pattern, {});
    }
    std::expected<void, std::string> TextBox::SetInputMask(std::string_view pattern, std::string_view placeholders)
    {
        if (mode_ != TextBoxMode::SingleLine)
            return std::unexpected("Masks require a single-line TextBox");
        auto parsed = internal::InputMask::Parse(pattern, placeholders);
        if (!parsed)
            return std::unexpected(parsed.error());
        auto formatted = pattern.empty() ? std::expected<std::string, std::string>(Text()) : parsed->Format(Text());
        if (!formatted)
            return std::unexpected(formatted.error());
        dynamicMask_.reset();
        dynamicExplicit_ = committedDynamicExplicit_ = false;
        mask_ = pattern.empty() ? std::nullopt : std::optional(std::move(*parsed));
        // The assignment below already holds a formatted display, including empty slots.
        ++pasteGeneration_;
        StopSelecting();
        text_ = committed_ = std::move(*formatted);
        RefreshValue();
        caret_ = anchor_ = mask_ ? mask_->Next(0) : text_.size();
        editing_ = false;
        blockedDepartureFeedback_ = false;
        validation_.clear();
        inputError_.clear();
        geometryDirty_ = true;
        UpdateGeometry(true);
        Invalidate();
        return {};
    }
    std::expected<void, std::string> TextBox::SetInputMask(const DynamicMaskDefinition& definition)
    {
        if (mode_ != TextBoxMode::SingleLine)
            return std::unexpected("Masks require a single-line TextBox");
        auto parsed = internal::DynamicMask::Create(definition);
        if (!parsed)
            return std::unexpected(parsed.error());
        auto formatted = parsed->Format(Text());
        if (!formatted)
            return std::unexpected(formatted.error());
        mask_.reset();
        dynamicMask_ = std::move(*parsed);
        SetText(std::move(formatted->display));
        return {};
    }
    void TextBox::RefreshValue()
    {
        value_ = mask_ ? mask_->Value(text_) : std::string{};
    }
    std::string TextBox::UnmaskedText() const
    {
        if (dynamicMask_)
        {
            const auto* profile = dynamicMask_->Profile(text_);
            if (!profile)
                return {};
            auto result = text_.substr(profile->prefix.size());
            std::erase(result, profile->separator);
            return result;
        }
        return mask_ ? mask_->Value(text_, true) : text_;
    }
    bool TextBox::MaskComplete() const
    {
        if (dynamicMask_)
            return dynamicMask_->Complete(text_);
        return !mask_ || mask_->FirstEmpty(text_) == text_.size();
    }
    std::string TextBox::InputFeedback() const
    {
        if (blockedDepartureFeedback_)
            if (const auto error = ValidationError(); !error.empty())
                return "Cannot leave this field: " + error + ". Correct the value or press Escape to restore it.";
        return inputError_.empty() ? std::string{} : "Input not accepted: " + inputError_;
    }
    void TextBox::ShowBlockedDepartureFeedback()
    {
        blockedDepartureFeedback_ = true;
        Invalidate();
    }
    bool TextBox::Reject(std::string message)
    {
        blockedDepartureFeedback_ = false;
        inputError_ = message.empty() ? "Input rejected" : std::move(message);
        Invalidate();
        OnInputRejected.Raise(inputError_);
        return false;
    }
    void TextBox::CloseAutocomplete()
    {
        autocompleteCompletion_.clear();
        if (autocompletePopup_ && Host() && Host()->HasPopupWithin(*this))
            Host()->ClosePopup(EditPhase::Cancel);
        autocompletePopup_ = nullptr;
        Invalidate();
    }
    void TextBox::AcceptAutocomplete(size_t index)
    {
        if (index >= autocompleteSuggestions_.size()) return;
        auto value = autocompleteSuggestions_[index].value;
        CloseAutocomplete();
        autocompleteSuggestions_.clear();
        (void)Replace(std::move(value), TextEditOrigin::Typing, 0, text_.size(), false, false);
    }
    void TextBox::MoveAutocompleteSelection(int direction)
    {
        if (!autocompletePopup_ || !autocompletePopup_->Count()) return;
        const auto count = static_cast<int>(autocompletePopup_->Count());
        const auto current = static_cast<int>(autocompletePopup_->Selection());
        const auto selection = static_cast<size_t>((current + direction + count) % count);
        autocompletePopup_->SetSelection(selection);
    }
    void TextBox::UpdateAutocomplete()
    {
        std::erase_if(autocompleteDemotedSuggestions_, [&](const std::string& suggestion)
                      { return !StartsWithAutocompletePrefix(suggestion, Text()); });
        if (autocompleteDemotedSuggestions_.empty())
            autocompletePriorityOrder_.clear();
        if (mode_ != TextBoxMode::SingleLine || mask_ || dynamicMask_ || readOnly_ || !autocompleteProvider_ ||
            Utf8CodePointCount(Text()) < autocompleteMinimumCharacters_ || caret_ != text_.size() || anchor_ != caret_)
        {
            if (autocompletePopup_) CloseAutocomplete();
            else autocompleteCompletion_.clear();
            autocompleteSuggestions_.clear();
            return;
        }
        autocompleteSuggestions_ = autocompleteProvider_(Text());
        std::erase_if(autocompleteSuggestions_, [](const TextBoxSuggestion& suggestion)
                      { return suggestion.value.empty(); });
        if (!autocompletePriorityOrder_.empty())
        {
            auto priority = [&](std::string_view value)
            {
                const auto it = std::find_if(autocompletePriorityOrder_.begin(), autocompletePriorityOrder_.end(),
                    [&](const std::string& previous) { return SameAutocompleteValue(previous, value); });
                return it == autocompletePriorityOrder_.end()
                    ? autocompletePriorityOrder_.size()
                    : static_cast<size_t>(std::distance(autocompletePriorityOrder_.begin(), it));
            };
            std::stable_sort(autocompleteSuggestions_.begin(), autocompleteSuggestions_.end(),
                [&](const TextBoxSuggestion& left, const TextBoxSuggestion& right)
                { return priority(left.value) < priority(right.value); });
        }
        if (!autocompleteDemotedSuggestions_.empty())
            std::stable_partition(autocompleteSuggestions_.begin(), autocompleteSuggestions_.end(),
                [&](const TextBoxSuggestion& suggestion)
                {
                    return std::none_of(autocompleteDemotedSuggestions_.begin(), autocompleteDemotedSuggestions_.end(),
                        [&](const std::string& demoted)
                        { return SameAutocompleteValue(suggestion.value, demoted); });
                });
        autocompletePriorityOrder_.clear();
        autocompletePriorityOrder_.reserve(autocompleteSuggestions_.size());
        for (const auto& suggestion : autocompleteSuggestions_)
            autocompletePriorityOrder_.push_back(suggestion.value);
        autocompleteCompletion_.clear();
        if (autocompleteSuggestions_.empty())
        {
            if (autocompletePopup_) CloseAutocomplete();
            return;
        }
        std::string completion;
        if (autocompleteSuggestions_.front().value.size() > text_.size() &&
            StartsWithAutocompletePrefix(autocompleteSuggestions_.front().value, text_))
            completion = autocompleteSuggestions_.front().value;
        if (!Host() || !Host()->IsFocused(*this))
        {
            autocompleteCompletion_ = std::move(completion);
            Invalidate();
            return;
        }
        const auto bounds = Bounds();
        const auto client = Host()->Window().GetClientAreaMetrics().logical;
        const float availableHeight = std::max(0.f, static_cast<float>(client.y) - bounds.y - bounds.height);
        float desiredHeight = 0.f;
        const auto& popupStyle = Host()->PopupStyle();
        for (const auto& suggestion : autocompleteSuggestions_)
            desiredHeight += AutocompleteRowHeight(!suggestion.detail.empty(), popupStyle.font.size,
                popupStyle.menuRowHeight, popupStyle.menuPadding);
        const float height = std::min(availableHeight, desiredHeight);
        if (height <= 0.f)
        {
            if (autocompletePopup_) CloseAutocomplete();
            autocompleteCompletion_ = std::move(completion);
            return;
        }
        auto popup = std::make_unique<TextBoxAutocompletePopup>(autocompleteSuggestions_, 0, popupStyle,
            [handle = Handle()](size_t index)
            {
                if (auto* owner = static_cast<TextBox*>(handle.Get())) owner->AcceptAutocomplete(index);
            });
        auto* raw = popup.get();
        const auto handle = Handle();
        PopupOptions options;
        options.allowOutsideInput = true;
        options.closeOnFocusLoss = true;
        if (Host()->OpenPopup(*this, std::move(popup),
                              {bounds.x, bounds.y + bounds.height, bounds.width, height},
                              [handle, raw](EditPhase)
                              {
                                  if (auto* owner = static_cast<TextBox*>(handle.Get());
                                      owner && owner->autocompletePopup_ == raw)
                                  {
                                      owner->autocompletePopup_ = nullptr;
                                      owner->autocompleteCompletion_.clear();
                                      owner->Invalidate();
                                  }
                              }, false, options))
            autocompletePopup_ = raw;
        autocompleteCompletion_ = std::move(completion);
        Invalidate();
    }
    bool TextBox::Replace(std::string text, TextEditOrigin origin, size_t first, size_t last, bool cut,
                          bool refreshAutocomplete)
    {
        if (readOnly_)
            return false;
        ++pasteGeneration_;
        if (first == std::string::npos)
            first = std::min(caret_, anchor_);
        if (last == std::string::npos)
            last = std::max(caret_, anchor_);
        std::string proposed;
        size_t caret;
        bool explicitProfile = dynamicExplicit_;
        if (dynamicMask_)
        {
            auto changed = dynamicMask_->Replace(text_, first, last, text, origin, dynamicExplicit_);
            if (!changed)
                return Reject(changed.error());
            proposed = std::move(changed->display);
            caret = changed->caret;
            explicitProfile = changed->explicitProfile;
        }
        else if (mask_)
        {
            proposed = text_;
            auto changed = mask_->Replace(proposed, first, last, text);
            if (!changed)
                return Reject(changed.error());
            caret = *changed;
        }
        else
        {
            text = mode_ == TextBoxMode::Multiline ? MultilineText(text) : SingleLine(std::move(text));
            caret = first + text.size();
            if (first == 0 && last == text_.size())
                proposed = std::move(text);
            else
            {
                proposed = text_;
                proposed.replace(first, last - first, text);
            }
        }
        if (filter_)
        {
            auto accepted = mask_ ? filter_(mask_->Value(proposed), origin) : filter_(proposed, origin);
            if (!accepted)
                return Reject(accepted.error());
        }
        if (cut)
        {
            auto selected = text_.substr(first, last - first);
            if (mask_)
                mask_->RemovePrompts(selected, first);
            if (!Host() || LWS::SetClipboardText(Host()->Window(), selected) != LWS::ClipboardResult::Success)
                return false;
        }
        if (!editing_)
        {
            committed_ = text_;
            committedDynamicExplicit_ = dynamicExplicit_;
            editing_ = true;
        }
        text_ = std::move(proposed);
        dynamicExplicit_ = explicitProfile;
        RefreshValue();
        UpdateClearButton();
        caretUpstream_ = false;
        preferredX_.reset();
        caret_ = anchor_ = caret;
        blockedDepartureFeedback_ = false;
        validation_.clear();
        inputError_.clear();
        geometryDirty_ = true;
        UpdateGeometry(true);
        caretScrollPending_ = sizeToContent;
        OnEdit.Raise(Text(), EditPhase::Preview);
        if (refreshAutocomplete) UpdateAutocomplete();
        Invalidate(sizeToContent);
        return true;
    }
    bool TextBox::Finish(EditPhase phase)
    {
        ++pasteGeneration_;
        StopSelecting();
        if (scrollbar_)
            scrollbar_->Finish(phase);
        if (clearButton_)
            clearButton_->Finish(phase);
        if (phase == EditPhase::Commit)
            if (const auto error = ValidationError(); !error.empty())
                return validation_.empty() ? Reject(error) : false;
        if (!editing_)
        {
            inputError_.clear();
            Invalidate(sizeToContent);
            return true;
        }
        if (phase == EditPhase::Cancel)
        {
            text_ = committed_;
            dynamicExplicit_ = committedDynamicExplicit_;
            geometryDirty_ = true;
            validation_.clear();
            UpdateClearButton();
        }
        editing_ = false;
        inputError_.clear();
        RefreshValue();
        OnEdit.Raise(Text(), phase);
        committed_ = text_;
        committedDynamicExplicit_ = dynamicExplicit_;
        caretUpstream_ = false;
        preferredX_.reset();
        caret_ = anchor_ = mask_ ? mask_->FirstEmpty(text_) : text_.size();
        UpdateGeometry(true);
        Invalidate(sizeToContent);
        return true;
    }
    TextPosition TextBox::Position(float x, float y)
    {
        UpdateGeometry();
        if (!Host())
            return {text_.size(), false};
        if (mode_ == TextBoxMode::Multiline)
            return Host()->HitTestText(text_, x - viewport_.x, y - viewport_.y + scrollY_,
                                       std::max(1.f, viewport_.width), Font());
        return {Host()->HitTestText(text_, x - Bounds().x - Style().textPadding + scroll_, Font()), false};
    }
    void TextBox::OnRender(Canvas& c)
    {
        auto b = Bounds();
        const float p = Style().textPadding;
        const float textWidth = std::max(0.f, b.width - 2 * p - ClearButtonWidth());
        const bool focused = Host() && Host()->IsFocused(*this);
        if (background_ || !borderless_)
            c.FillRoundedRect(b.x, b.y, b.width, b.height, CornerRadius(),
                              background_.value_or(focused ? Style().line : Style().surface));
        auto spans = textSpanProvider_ ? textSpanProvider_(text_) : std::vector<TextSpan>{};
        auto boundary = [&](size_t offset)
        { return offset == text_.size() || (static_cast<unsigned char>(text_[offset]) & 0xc0) != 0x80; };
        std::erase_if(spans,
                      [&](const TextSpan& span)
                      {
                          return !span.length || span.offset > text_.size() ||
                                 span.length > text_.size() - span.offset || !boundary(span.offset) ||
                                 !boundary(span.offset + span.length);
                      });
        auto highlights = HighlightSpans(text_);
        spans.insert(spans.end(), highlights.begin(), highlights.end());
        if (focused && caret_ != anchor_)
            spans.push_back({{std::min(caret_, anchor_), std::max(caret_, anchor_) - std::min(caret_, anchor_)},
                             Style().selectionForeground,
                             Style().selection});
        if (mode_ == TextBoxMode::Multiline)
        {
            {
                Canvas::ClipScope clip(c, viewport_.x, viewport_.y, viewport_.width, viewport_.height);
                if (text_.empty() && !focused)
                    c.Text(placeholder_, viewport_.x, viewport_.y, viewport_.width, viewport_.height, Style().muted,
                           Font(), true);
                c.Text(text_, viewport_.x, viewport_.y - scrollY_, viewport_.width,
                       std::max(contentHeight_, viewport_.height + scrollY_), Foreground(), Font(), true, spans);
                if (focused)
                    c.Fill(viewport_.x + std::min(caretBounds_.x, std::max(0.f, viewport_.width - Style().borderWidth)),
                           viewport_.y + caretBounds_.y - scrollY_, Style().borderWidth, caretBounds_.height,
                           Style().accent);
            }
            scrollbar_->Render(c);
        }
        else
        {
            Canvas::ClipScope clip(c, b.x + p, b.y + p, textWidth, b.height - 2 * p);
            if (text_.empty() && !focused)
                c.Text(placeholder_, b.x + p, b.y + p, textWidth, b.height - 2 * p, Style().muted, Font());
            const bool showingCompletion = focused && !autocompleteCompletion_.empty() &&
                StartsWithAutocompletePrefix(autocompleteCompletion_, text_);
            const std::string_view displayedText = showingCompletion ? std::string_view(autocompleteCompletion_) :
                                                                        std::string_view(text_);
            const float displayedWidth = std::max(textWidth,
                Host()->MeasureText(displayedText, 100000.f, false, Font()).width);
            float caretX = b.x + p + caretX_ - scroll_;
            if (showingCompletion)
            {
                const size_t prefixBytes = Utf8ByteOffsetAfterCodePoints(
                    autocompleteCompletion_, Utf8CodePointCount(text_));
                auto completionSpans = spans;
                completionSpans.push_back({{prefixBytes, autocompleteCompletion_.size() - prefixBytes},
                                           Style().muted, LLUtils::Color{uint32_t{0x00000000}}});
                c.Text(displayedText, b.x + p - scroll_, b.y + p, displayedWidth + scroll_, b.height - 2 * p,
                       Foreground(), Font(), false, completionSpans);
                caretX = b.x + p + Host()->MeasureCaret(autocompleteCompletion_, prefixBytes, Font()) - scroll_;
            }
            else
                c.Text(text_, b.x + p - scroll_, b.y + p, displayedWidth + scroll_, b.height - 2 * p,
                       Foreground(), Font(), false, spans);
            if (focused)
                c.Fill(caretX, b.y + p, Style().borderWidth, b.height - 2 * p, Style().accent);
        }
        if (clearButton_ && clearButton_->Visible())
            clearButton_->Render(c);
        if (focused && focusOutline_)
        {
            const float width = std::max(0.f, std::min({Style().focusWidth, b.width / 2, b.height / 2}));
            c.StrokeRoundedRect(b.x, b.y, b.width, b.height, CornerRadius(), width, Style().accent);
        }
        if (!validation_.empty() || !inputError_.empty())
        {
            const float width = std::min(b.height, std::max(3.f, Style().focusWidth));
            c.Fill(b.x, b.y + b.height - width, b.width, width, Style().error);
        }
    }
    bool TextBox::OnInput(const Input& e)
    {
        UpdateGeometry();
        using K = LWS::KeyCode;
        if (e.kind == InputKind::Focus)
            UpdateAutocomplete();
        if (e.kind == InputKind::KeyDown && (autocompletePopup_ || !autocompleteCompletion_.empty()) &&
            (e.key == K::Shift || e.key == K::Control || e.key == K::Alt || e.key == K::Win ||
             e.key == K::LShift || e.key == K::RShift || e.key == K::LControl || e.key == K::RControl ||
             e.key == K::LAlt || e.key == K::RAlt))
            return true;
        if (e.kind == InputKind::KeyDown && e.key == K::Backspace && !e.control && !e.shift && !e.alt &&
            !autocompleteCompletion_.empty() && caret_ == anchor_)
        {
            if (std::none_of(autocompleteDemotedSuggestions_.begin(), autocompleteDemotedSuggestions_.end(),
                    [&](const std::string& demoted)
                    { return SameAutocompleteValue(demoted, autocompleteCompletion_); }))
                autocompleteDemotedSuggestions_.push_back(autocompleteCompletion_);
        }
        if (e.kind == InputKind::KeyDown && e.key == K::End && !autocompleteCompletion_.empty())
        {
            AcceptAutocomplete(0);
            return true;
        }
        if (e.kind == InputKind::KeyDown && (e.key == K::Left || e.key == K::Right) &&
            !autocompleteCompletion_.empty())
        {
            const size_t prefixCaret = caret_;
            AcceptAutocomplete(0);
            const size_t movedCaret = e.key == K::Left ? PreviousCharacter(text_, prefixCaret)
                                                        : NextCharacter(text_, prefixCaret);
            if (e.shift)
            {
                SetCaret({text_.size(), false}, false);
                SetCaret({movedCaret, e.key == K::Left}, true);
            }
            else
                SetCaret({movedCaret, e.key == K::Left}, false);
            return true;
        }
        if (e.kind == InputKind::KeyDown && autocompletePopup_)
        {
            if (e.key == K::Down)
            {
                MoveAutocompleteSelection(1);
                return true;
            }
            if (e.key == K::Up)
            {
                MoveAutocompleteSelection(-1);
                return true;
            }
            if (e.key == K::Enter)
            {
                AcceptAutocomplete(autocompletePopup_->Selection());
                return true;
            }
            if (e.key != K::Escape)
                CloseAutocomplete();
        }
        else if (e.kind == InputKind::KeyDown && e.key == K::Escape && !autocompleteCompletion_.empty())
        {
            CloseAutocomplete();
            return true;
        }
        if (readOnly_ && (e.kind == InputKind::Text ||
                          (e.kind == InputKind::KeyDown &&
                           (e.key == K::Backspace || e.key == K::Delete ||
                            (mode_ == TextBoxMode::Multiline && e.key == K::Enter && !e.control) ||
                            ((e.control && (e.key == K::X || e.key == K::V)) || (e.shift && e.key == K::Insert))))))
            return true;
        if (e.kind == InputKind::Focus || e.kind == InputKind::Blur || e.kind == InputKind::Down ||
            (e.kind == InputKind::Move && selecting_))
            ++pasteGeneration_;
        if (e.kind == InputKind::Down)
        {
            if (e.button == LWS::MouseButton::Left && e.clickCount == 2 && doubleClickAction_)
            {
                StopSelecting();
                const auto action = doubleClickAction_;
                if (action())
                    return true;
            }
            preferredX_.reset();
            SetCaret(Position(e.x, e.y), e.shift);
            selecting_ = true;
            Capture();
            UpdateAutocomplete();
            return true;
        }
        if (e.kind == InputKind::Move && selecting_)
        {
            SelectPointer(e.x, e.y);
            return true;
        }
        if (e.kind == InputKind::Up)
        {
            StopSelecting();
            return true;
        }
        if (e.kind == InputKind::Wheel && mode_ == TextBoxMode::Multiline)
        {
            if (sizeToContent)
                return false;
            SetScrollOffset(scrollY_ - e.wheel * Style().scrollStep);
            return true;
        }
        if (e.kind == InputKind::Text)
        {
            Replace(e.text);
            return true;
        }
        if (e.kind == InputKind::Cancel)
            return Finish(EditPhase::Cancel);
        if (e.kind != InputKind::KeyDown)
            return false;
        if (e.key == K::Enter)
        {
            if (mode_ == TextBoxMode::Multiline && !e.control)
            {
                Replace("\n");
                return true;
            }
            return Finish(EditPhase::Commit);
        }
        if (e.key == K::Escape)
        {
            if (!HasActiveEdit())
                return false;
            return Finish(EditPhase::Cancel);
        }
        if (e.control && e.key == K::A)
            SelectAll();
        else if ((e.control && (e.key == K::C || e.key == K::X)) ||
                 (e.control && !e.shift && !e.alt && e.key == K::Insert))
            Copy(e.key == K::X);
        else if ((e.control && e.key == K::V) || (e.shift && !e.control && !e.alt && e.key == K::Insert))
            Paste();
        else if (e.key == K::Backspace || e.key == K::Delete)
        {
            size_t first = std::min(caret_, anchor_), last = std::max(caret_, anchor_);
            if (first == last)
            {
                if (dynamicMask_)
                {
                    const auto* profile = dynamicMask_->Profile(text_);
                    const size_t prefix = profile ? profile->prefix.size() : 0;
                    if (e.key == K::Backspace)
                    {
                        while (first > prefix && profile && text_[first - 1] == profile->separator)
                            --first;
                        last = first;
                        if (first > prefix)
                            --first;
                        else if (first && text_.size() == prefix)
                            --first;
                    }
                    else
                    {
                        while (first < text_.size() && profile && text_[first] == profile->separator)
                            ++first;
                        last = std::min(text_.size(), first + 1);
                    }
                }
                else if (mask_)
                {
                    if (e.key == K::Backspace)
                    {
                        while (first && !mask_->slots[first - 1])
                            --first;
                        if (first)
                            --first;
                    }
                    else
                    {
                        first = mask_->Next(first);
                        last = std::min(text_.size(), first + 1);
                    }
                }
                else if (e.key == K::Backspace)
                    first = PreviousCharacter(text_, caret_);
                else
                    last = NextCharacter(text_, caret_);
            }
            Replace({}, TextEditOrigin::Delete, first, last);
        }
        else if (mode_ == TextBoxMode::Multiline && !lines_.empty() &&
                 (e.key == K::Up || e.key == K::Down || e.key == K::PageUp || e.key == K::PageDown))
        {
            if (!preferredX_)
                preferredX_ = caretBounds_.x;
            const bool up = e.key == K::Up || e.key == K::PageUp;
            size_t target = CaretLine();
            if (e.key == K::Up || e.key == K::Down)
                target = up ? (target ? target - 1 : 0) : std::min(target + 1, lines_.size() - 1);
            else
            {
                const float y = caretBounds_.y + (up ? -1 : 1) * std::max(caretBounds_.height, viewport_.height);
                while (up && target && lines_[target].y > y)
                    --target;
                while (!up && target + 1 < lines_.size() && lines_[target].y < y)
                    ++target;
            }
            const auto& line = lines_[target];
            SetCaret(Host()->HitTestText(text_, *preferredX_, line.y + line.height / 2, std::max(1.f, viewport_.width),
                                         Font()),
                     e.shift);
        }
        else if (e.key == K::Left || e.key == K::Right || e.key == K::Home || e.key == K::End)
        {
            preferredX_.reset();
            TextPosition position;
            if (mode_ == TextBoxMode::Multiline && !e.control && !lines_.empty() &&
                (e.key == K::Home || e.key == K::End))
            {
                const auto& line = lines_[CaretLine()];
                position = {line.range.offset + (e.key == K::End ? line.range.length : 0), e.key == K::End};
            }
            else
                position = {e.key == K::Home   ? 0
                            : e.key == K::End  ? text_.size()
                            : e.key == K::Left ? PreviousCharacter(text_, caret_)
                                               : NextCharacter(text_, caret_),
                            e.key == K::Left};
            SetCaret(position, e.shift);
        }
        else
            return false;
        return true;
    }
    TextBox::~TextBox()
    {
        StopSelecting();
    }
    void TextBox::OnDetach()
    {
        StopSelecting();
        // A detached control may outlive its original platform or be attached to another one.
        selectionTimer_.reset();
    }
    void TextBox::SetVisibleLines(unsigned lines)
    {
        visibleLines_ = std::max(1U, lines);
        Invalidate(true);
    }
    Size TextBox::OnMeasure(Size available)
    {
        if (mode_ == TextBoxMode::SingleLine)
            return Control::OnMeasure(available);
        if (sizeToContent)
        {
            const float padding = Style().textPadding;
            const float height =
                Host() ? Host()->MeasureText(Text(), std::max(1.f, available.width - 2 * padding), true, Font()).height
                       : Font().size * 1.4f;
            return {available.width, height + 2 * padding};
        }
        const float line = Host() ? Host()->MeasureText("Mg", available.width, false, Font()).height
                                  : Font().size * 1.4f;
        return {available.width, std::min(available.height, visibleLines_ * line + 2 * Style().textPadding)};
    }
    void TextBox::SetCaret(TextPosition position, bool extend)
    {
        ++pasteGeneration_;
        caret_ = std::min(position.offset, text_.size());
        caretUpstream_ = position.upstream;
        if (!extend)
            anchor_ = caret_;
        UpdateGeometry(true);
        ScrollCaretIntoView();
        Invalidate();
    }
    void TextBox::ScrollCaretIntoView()
    {
        if (sizeToContent && mode_ == TextBoxMode::Multiline)
            if (auto* scroll = OuterScrollView())
            {
                const auto visible = scroll->Viewport();
                const float top = viewport_.y + caretBounds_.y - scrollY_ - Style().textPadding;
                const float bottom = top + caretBounds_.height + 2 * Style().textPadding;
                if (top < visible.y)
                    scroll->SetOffset(scroll->Offset() + top - visible.y);
                else if (bottom > visible.y + visible.height)
                    scroll->SetOffset(scroll->Offset() + bottom - visible.y - visible.height);
            }
    }
    ScrollView* TextBox::OuterScrollView() const
    {
        for (auto* parent = Parent(); parent; parent = parent->Parent())
            if (auto* scroll = dynamic_cast<ScrollView*>(parent))
                return scroll;
        return nullptr;
    }
    size_t TextBox::CaretLine() const
    {
        size_t line = 0;
        while (line + 1 < lines_.size() && lines_[line + 1].y <= caretBounds_.y + .01f)
            ++line;
        return line;
    }
    void TextBox::SetScrollOffset(float offset)
    {
        const float next = std::clamp(offset, 0.f, std::max(0.f, contentHeight_ - viewport_.height));
        if (next != scrollY_)
        {
            scrollY_ = next;
            Invalidate();
        }
        const double fraction = scrollY_ / std::max(1.f, contentHeight_ - viewport_.height);
        if (scrollbar_ && scrollbar_->Value() != fraction)
            scrollbar_->SetValue(fraction);
    }
    void TextBox::StopSelecting()
    {
        selecting_ = false;
        if (selectionTimer_)
            selectionTimer_->Enable(false);
        ReleaseCapture();
    }
    void TextBox::SelectPointer(float x, float y)
    {
        pointerX_ = x;
        pointerY_ = y;
        if (mode_ == TextBoxMode::Multiline && Host())
        {
            auto* outer = sizeToContent ? OuterScrollView() : nullptr;
            const auto visible = outer ? outer->Viewport() : viewport_;
            const float outside = y < visible.y                    ? y - visible.y
                                  : y > visible.y + visible.height ? y - visible.y - visible.height
                                                                   : 0;
            const float delta = std::clamp(outside, -Style().scrollStep, Style().scrollStep);
            if (outer)
                outer->SetOffset(outer->Offset() + delta);
            else
                SetScrollOffset(scrollY_ + delta);
            if (outside && !selectionTimer_)
            {
                selectionTimer_ = std::make_unique<LWS::HighPrecisionTimer>(Host()->Window().GetPlatformContext(),
                                                                            [this]
                                                                            {
                                                                                if (selecting_)
                                                                                    SelectPointer(pointerX_, pointerY_);
                                                                            });
                selectionTimer_->SetDueTime(16);
                selectionTimer_->SetRepeatInterval(16);
            }
            if (selectionTimer_)
                selectionTimer_->Enable(outside != 0);
            y = std::clamp(y, visible.y, visible.y + std::max(0.f, visible.height - 1));
        }
        SetCaret(Position(x, y), true);
    }
}  // namespace LWSUI
