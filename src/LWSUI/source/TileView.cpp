#include <LWSUI/TileView.hpp>
#include <LWSUI/UIHost.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace LWSUI
{
    namespace
    {
        constexpr size_t MinimumRowsForMultiRow = 2;
    }

    TileView::TileView()
    {
        hitTestBackground = true;
        auto scrollBar = std::make_unique<ScrollBar>();
        scrollBar_ = scrollBar.get();
        SetContent(std::move(scrollBar));
        scrollConnection_ = scrollBar_->OnEdit.Connect(
            [this](double value, EditPhase)
            {
                if (smoothScroll_)
                    SetScrollOffset(value * MaxScrollOffset());
                else if (singleRow_)
                    SetFirstItem(static_cast<size_t>(std::lround(value * MaxFirstItem())), false);
                else
                    SetFirstRow(static_cast<size_t>(std::lround(value * MaxFirstRow())), false);
            });
    }

    void TileView::SetItemCount(size_t count, bool resetView)
    {
        if (itemCount_ != count || resetView)
        {
            itemCount_ = count;
            if (resetView || selected_ >= count)
                selected_ = NoSelection;
            if (resetView)
            {
                firstItem_ = 0;
                firstRow_ = 0;
                smoothOffset_ = 0;
                pressedItem_ = NoSelection;
                hoveredItem_ = NoSelection;
                ReleaseCapture();
            }
            forceViewportNotification_ = true;
            OnArrange();
            Invalidate(true);
        }
    }

    void TileView::SetTileMetrics(Size itemSize, float gap, float itemInset)
    {
        if (!std::isfinite(itemSize.width) || !std::isfinite(itemSize.height) || itemSize.width <= 0 ||
            itemSize.height <= 0 || !std::isfinite(gap) || gap < 0 || !std::isfinite(itemInset) || itemInset < 0)
            throw std::invalid_argument("Invalid tile view metrics");
        if (itemSize_.width != itemSize.width || itemSize_.height != itemSize.height || gap_ != gap ||
            itemInset_ != itemInset)
        {
            itemSize_ = itemSize;
            gap_ = gap;
            itemInset_ = itemInset;
            OnArrange();
            Invalidate(true);
        }
    }

    void TileView::SetViewportPadding(size_t padding)
    {
        if (viewportPadding_ != padding)
        {
            viewportPadding_ = padding;
            PublishViewportChanged();
        }
    }

    void TileView::SetSmoothScroll(bool enabled)
    {
        if (smoothScroll_ == enabled)
            return;
        if (enabled)
            smoothOffset_ = singleRow_ ? static_cast<double>(firstItem_) : static_cast<double>(firstRow_);
        else if (singleRow_)
            firstItem_ = static_cast<size_t>(std::max(0L, std::lround(smoothOffset_)));
        else
            firstRow_ = static_cast<size_t>(std::max(0L, std::lround(smoothOffset_)));
        smoothScroll_ = enabled;
        OnArrange();
        Invalidate();
    }

    void TileView::SetSelectedIndex(size_t index, bool ensureVisible)
    {
        if (index >= itemCount_)
            return;
        selected_ = index;
        if (ensureVisible)
        {
            if (smoothScroll_)
            {
                if (singleRow_)
                {
                    const double visibleItems = viewportWidth_ / (itemSize_.width + gap_);
                    if (selected_ < smoothOffset_)
                        SetScrollOffset(static_cast<double>(selected_));
                    else if (selected_ + 1 > smoothOffset_ + visibleItems)
                        SetScrollOffset(selected_ + 1 - visibleItems);
                }
                else
                {
                    const auto row = selected_ / columns_;
                    const double visibleRows = viewportHeight_ / (itemSize_.height + gap_);
                    if (row < smoothOffset_)
                        SetScrollOffset(static_cast<double>(row));
                    else if (row + 1 > smoothOffset_ + visibleRows)
                        SetScrollOffset(row + 1 - visibleRows);
                }
            }
            else if (singleRow_)
            {
                const auto visibleItems = static_cast<size_t>(
                    std::max(1.f, std::floor(viewportWidth_ / (itemSize_.width + gap_))));
                if (selected_ < firstItem_)
                    SetFirstItem(selected_);
                else if (selected_ >= firstItem_ + visibleItems)
                    SetFirstItem(selected_ - visibleItems + 1);
            }
            else
            {
                const auto row = selected_ / columns_;
                if (row < firstRow_)
                    SetFirstRow(row);
                else if (row >= firstRow_ + fullyVisibleRows_)
                    SetFirstRow(row - fullyVisibleRows_ + 1);
            }
        }
        Invalidate();
    }

    TileViewViewport TileView::GetViewport() const
    {
        const double offset = smoothScroll_ ? smoothOffset_
                              : singleRow_  ? static_cast<double>(firstItem_)
                                            : static_cast<double>(firstRow_);
        const auto first = singleRow_ ? std::min(static_cast<size_t>(std::floor(offset)), itemCount_)
                                      : std::min(static_cast<size_t>(std::floor(offset)) * columns_, itemCount_);
        const auto count = singleRow_ ? columns_ + (offset > std::floor(offset) ? 1 : 0)
                                      : columns_ * (visibleRows_ + (offset > std::floor(offset) ? 1 : 0));
        return {.first = first, .last = std::min(itemCount_, first + count), .padding = viewportPadding_};
    }

    bool TileView::HandleNavigationKey(const Input& input)
    {
        if (input.kind != InputKind::KeyDown || itemCount_ == 0 ||
            (input.key != LWS::KeyCode::Left && input.key != LWS::KeyCode::Right && input.key != LWS::KeyCode::Up &&
             input.key != LWS::KeyCode::Down && input.key != LWS::KeyCode::PageUp &&
             input.key != LWS::KeyCode::PageDown))
            return false;

        const auto firstVisible = singleRow_ ? firstItem_ : firstRow_ * columns_;
        const auto current = selected_ < itemCount_ ? selected_ : std::min(firstVisible, itemCount_ - 1);
        const bool vertical = input.key == LWS::KeyCode::Up || input.key == LWS::KeyCode::Down;
        const bool page = input.key == LWS::KeyCode::PageUp || input.key == LWS::KeyCode::PageDown;
        const auto pageSize = singleRow_
                                  ? std::max(size_t{1},
                                             static_cast<size_t>(std::floor(viewportWidth_ / (itemSize_.width + gap_))))
                                  : std::max(size_t{1}, columns_ * fullyVisibleRows_);
        const auto step = page ? pageSize : vertical ? (singleRow_ ? size_t{0} : columns_) : size_t{1};
        const bool backward = input.key == LWS::KeyCode::Up || input.key == LWS::KeyCode::Left ||
                              input.key == LWS::KeyCode::PageUp;
        const bool noRowBelow = input.key == LWS::KeyCode::Down && step != 0 && step >= itemCount_ - current;
        const auto last = itemCount_ - 1;
        const auto target = page                      ? (backward ? (step >= current ? 0 : current - step)
                                                                  : (step >= last - current ? last : current + step))
                            : step == 0 || noRowBelow ? current
                            : backward                ? (current >= step ? current - step : current)
                                                      : std::min(current + step, last);
        if (target != current)
        {
            SetSelectedIndex(target);
            ItemActivated.Raise(target);
        }
        return true;
    }

    void TileView::OnArrange()
    {
        const auto bounds = Bounds();
        const auto oldColumns = columns_;
        const double oldOffset = smoothScroll_ ? smoothOffset_
                                 : singleRow_  ? static_cast<double>(firstItem_)
                                               : static_cast<double>(firstRow_);
        const bool oldSingleRow = singleRow_;
        const float scrollBarThickness = Style().scrollbarWidth + Style().scrollbarMargin;
        const float widthPitch = itemSize_.width + gap_;
        const float heightPitch = itemSize_.height + gap_;
        const auto columnsForWidth = [&](float width)
        { return static_cast<size_t>(std::max(1.f, std::floor(width / widthPitch))); };

        // Vertical scrolling uses a side gutter, so it does not reduce the height available for rows.
        singleRow_ = bounds.height < MinimumRowsForMultiRow * heightPitch;
        scrollBar_->SetOrientation(singleRow_ ? Orientation::Horizontal : Orientation::Vertical);
        bool showScrollBar = false;
        if (singleRow_)
        {
            columns_ = static_cast<size_t>(std::max(1.f, std::ceil(bounds.width / widthPitch)));
            showScrollBar = itemCount_ > columns_;
            viewportWidth_ = std::max(0.f, bounds.width);
            viewportHeight_ = std::max(0.f, bounds.height - (showScrollBar ? scrollBarThickness : 0.f));
            visibleRows_ = 1;
        }
        else
        {
            viewportHeight_ = std::max(0.f, bounds.height);
            fullyVisibleRows_ = static_cast<size_t>(std::max(2.f, std::floor(viewportHeight_ / heightPitch)));
            visibleRows_ = static_cast<size_t>(std::ceil(viewportHeight_ / heightPitch));
            columns_ = columnsForWidth(bounds.width);
            auto totalRows = (itemCount_ + columns_ - 1) / columns_;
            showScrollBar = totalRows > fullyVisibleRows_;
            viewportWidth_ = std::max(0.f, bounds.width - (showScrollBar ? scrollBarThickness : 0.f));
            columns_ = columnsForWidth(viewportWidth_);
            totalRows = (itemCount_ + columns_ - 1) / columns_;
            scrollBar_->SetPage(totalRows == 0 ? 1.0
                                               : std::min(1.0, double(viewportHeight_) / (heightPitch * totalRows)));
        }

        if (oldSingleRow != singleRow_)
        {
            const double oldItemOffset = oldSingleRow ? oldOffset : oldOffset * oldColumns;
            if (singleRow_)
                firstItem_ = static_cast<size_t>(std::floor(oldItemOffset));
            else
                firstRow_ = static_cast<size_t>(std::floor(oldItemOffset / columns_));
            smoothOffset_ = singleRow_ ? oldItemOffset : oldItemOffset / columns_;
        }
        scrollBar_->SetVisible(showScrollBar);
        if (singleRow_)
        {
            firstItem_ = std::min(firstItem_, MaxFirstItem());
            if (selected_ < itemCount_ && smoothScroll_)
            {
                const double visibleItems = viewportWidth_ / widthPitch;
                if (selected_ < smoothOffset_)
                    smoothOffset_ = static_cast<double>(selected_);
                else if (selected_ + 1 > smoothOffset_ + visibleItems)
                    smoothOffset_ = selected_ + 1 - visibleItems;
            }
            else if (selected_ < itemCount_)
            {
                const auto visibleItems = static_cast<size_t>(std::max(1.f, std::floor(viewportWidth_ / widthPitch)));
                if (selected_ < firstItem_)
                    firstItem_ = selected_;
                else if (selected_ >= firstItem_ + visibleItems)
                    firstItem_ = selected_ - visibleItems + 1;
                firstItem_ = std::min(firstItem_, MaxFirstItem());
            }
            const auto maximum = MaxFirstItem();
            const double smoothMaximum = MaxScrollOffset();
            if (smoothScroll_)
                smoothOffset_ = std::clamp(smoothOffset_, 0.0, smoothMaximum);
            scrollBar_->SetPage(itemCount_ == 0 ? 1.0
                                                : std::min(1.0, double(viewportWidth_) / (widthPitch * itemCount_)));
            scrollBar_->SetValue(smoothScroll_ ? (smoothMaximum ? smoothOffset_ / smoothMaximum : 0)
                                               : (maximum ? double(firstItem_) / maximum : 0));
            scrollBar_->Measure({bounds.width, scrollBarThickness});
            scrollBar_->Arrange(
                {bounds.x, bounds.y + bounds.height - scrollBarThickness, bounds.width, scrollBarThickness});
        }
        else
        {
            firstRow_ = std::min(firstRow_, MaxFirstRow());
            if (selected_ < itemCount_ && smoothScroll_)
            {
                const auto selectedRow = selected_ / columns_;
                const double rowsInView = viewportHeight_ / heightPitch;
                if (selectedRow < smoothOffset_)
                    smoothOffset_ = static_cast<double>(selectedRow);
                else if (selectedRow + 1 > smoothOffset_ + rowsInView)
                    smoothOffset_ = selectedRow + 1 - rowsInView;
            }
            else if (selected_ < itemCount_)
            {
                const auto selectedRow = selected_ / columns_;
                if (selectedRow < firstRow_)
                    firstRow_ = selectedRow;
                else if (selectedRow >= firstRow_ + fullyVisibleRows_)
                    firstRow_ = selectedRow - fullyVisibleRows_ + 1;
                firstRow_ = std::min(firstRow_, MaxFirstRow());
            }
            const auto maximum = MaxFirstRow();
            const double smoothMaximum = MaxScrollOffset();
            if (smoothScroll_)
                smoothOffset_ = std::clamp(smoothOffset_, 0.0, smoothMaximum);
            scrollBar_->SetValue(smoothScroll_ ? (smoothMaximum ? smoothOffset_ / smoothMaximum : 0)
                                               : (maximum ? double(firstRow_) / maximum : 0));
            scrollBar_->Measure({scrollBarThickness, bounds.height});
            scrollBar_->Arrange(
                {bounds.x + bounds.width - scrollBarThickness, bounds.y, scrollBarThickness, bounds.height});
        }
        RefreshHoveredItem();
        PublishViewportChanged(forceViewportNotification_);
        forceViewportNotification_ = false;
    }

    void TileView::OnRender(Canvas& canvas)
    {
        lastRenderScale_ = canvas.Scale();
        Panel::OnRender(canvas);
        const auto bounds = Bounds();
        Canvas::ClipScope clip(canvas, bounds.x, bounds.y, viewportWidth_, viewportHeight_);
        const auto viewport = GetViewport();
        for (size_t index = viewport.first; index < viewport.last; ++index)
        {
            auto item = ItemAt(index);
            item.selected = index == selected_;
            item.hovered = index == hoveredItem_;
            RenderItem(canvas, item);
        }
    }

    bool TileView::OnPreviewInput(const Input& input)
    {
        const bool navigation = input.kind == InputKind::KeyDown &&
                                (input.key == LWS::KeyCode::Up || input.key == LWS::KeyCode::Down ||
                                 input.key == LWS::KeyCode::PageUp || input.key == LWS::KeyCode::PageDown);
        if (navigation && Host() && (Host()->Root() == this || Host()->HasFocusWithin(*this)) &&
            HandleNavigationKey(input))
            return true;
        return Panel::OnPreviewInput(input);
    }

    bool TileView::OnInput(const Input& input)
    {
        if (HandleNavigationKey(input))
            return true;
        if (input.kind == InputKind::Move && pressedItem_ == NoSelection)
        {
            pointerInside_ = true;
            pointerX_ = input.x;
            pointerY_ = input.y;
            if (RefreshHoveredItem())
                Invalidate();
            return false;
        }
        if (input.kind == InputKind::Down && input.button == LWS::MouseButton::Left)
        {
            const auto item = ItemAtPosition(input.x, input.y);
            if (item && ItemHitTest(*item, input.x, input.y))
            {
                pressedItem_ = item->index;
                pressX_ = input.x;
                pressY_ = input.y;
                Capture();
            }
            return true;
        }
        if (input.kind == InputKind::Move && pressedItem_ < itemCount_)
        {
            constexpr float dragThreshold = 5;
            const float dx = input.x - pressX_, dy = input.y - pressY_;
            if (dx * dx + dy * dy >= dragThreshold * dragThreshold && BeginItemDrag(pressedItem_))
            {
                pressedItem_ = NoSelection;
                ReleaseCapture();
            }
            return true;
        }
        if (input.kind == InputKind::Up && input.button == LWS::MouseButton::Left && pressedItem_ < itemCount_)
        {
            const auto index = pressedItem_;
            pressedItem_ = NoSelection;
            ReleaseCapture();
            SetSelectedIndex(index, false);
            ItemActivated.Raise(index);
            return true;
        }
        if (input.kind == InputKind::Cancel && pressedItem_ < itemCount_)
        {
            pressedItem_ = NoSelection;
            ReleaseCapture();
            return true;
        }
        if (input.kind == InputKind::Wheel && input.wheel != 0)
        {
            if (smoothScroll_)
                SetScrollOffset(smoothOffset_ - input.wheel);
            else if (singleRow_)
                SetFirstItem(input.wheel < 0 ? std::min(firstItem_ + 1, MaxFirstItem())
                                             : (firstItem_ > 0 ? firstItem_ - 1 : 0));
            else
                SetFirstRow(input.wheel < 0 ? std::min(firstRow_ + 1, MaxFirstRow())
                                            : (firstRow_ > 0 ? firstRow_ - 1 : 0));
            return true;
        }
        return false;
    }

    void TileView::OnPointerLeave()
    {
        pointerInside_ = false;
        if (std::exchange(hoveredItem_, NoSelection) != NoSelection)
            Invalidate();
    }

    bool TileView::ItemHitTest(const TileViewItem& item, float x, float y) const
    {
        return item.bounds.Contains(x, y);
    }

    double TileView::MaxScrollOffset() const
    {
        if (singleRow_)
            return std::max(0.0, static_cast<double>(itemCount_) - viewportWidth_ / (itemSize_.width + gap_));
        const auto rows = (itemCount_ + columns_ - 1) / columns_;
        return std::max(0.0, static_cast<double>(rows) - viewportHeight_ / (itemSize_.height + gap_));
    }

    void TileView::SetScrollOffset(double offset)
    {
        const auto maximum = MaxScrollOffset();
        const auto clamped = std::clamp(offset, 0.0, maximum);
        if (clamped != smoothOffset_)
        {
            smoothOffset_ = clamped;
            scrollBar_->SetValue(maximum ? clamped / maximum : 0);
            RefreshHoveredItem();
            Invalidate();
            PublishViewportChanged();
        }
    }

    void TileView::SetFirstItem(size_t item, bool updateScrollBar)
    {
        item = std::min(item, MaxFirstItem());
        if (item != firstItem_)
        {
            firstItem_ = item;
            if (updateScrollBar)
                scrollBar_->SetValue(MaxFirstItem() ? double(firstItem_) / MaxFirstItem() : 0);
            RefreshHoveredItem();
            Invalidate();
            PublishViewportChanged();
        }
    }

    void TileView::SetFirstRow(size_t row, bool updateScrollBar)
    {
        row = std::min(row, MaxFirstRow());
        if (row != firstRow_)
        {
            firstRow_ = row;
            if (updateScrollBar)
                scrollBar_->SetValue(MaxFirstRow() ? double(firstRow_) / MaxFirstRow() : 0);
            RefreshHoveredItem();
            Invalidate();
            PublishViewportChanged();
        }
    }

    size_t TileView::MaxFirstItem() const
    {
        return itemCount_ > columns_ ? itemCount_ - columns_ : 0;
    }

    bool TileView::RefreshHoveredItem()
    {
        if (!pointerInside_)
            return false;
        const auto item = ItemAtPosition(pointerX_, pointerY_);
        const auto hovered = item && ItemHitTest(*item, pointerX_, pointerY_) ? item->index : NoSelection;
        if (hovered == hoveredItem_)
            return false;
        hoveredItem_ = hovered;
        return true;
    }

    size_t TileView::MaxFirstRow() const
    {
        const auto rows = (itemCount_ + columns_ - 1) / columns_;
        return rows > fullyVisibleRows_ ? rows - fullyVisibleRows_ : 0;
    }

    TileViewItem TileView::ItemAt(size_t index) const
    {
        const double offset = smoothScroll_ ? smoothOffset_
                              : singleRow_  ? static_cast<double>(firstItem_)
                                            : static_cast<double>(firstRow_);
        const auto bounds = Bounds();
        const size_t row = singleRow_ ? 0 : index / columns_;
        const size_t column = singleRow_ ? 0 : index % columns_;
        // Rendering and hit testing share this pixel snapping. Using logical bounds only for input made fractional-DPI
        // clicks miss the pixels users actually saw.
        const auto scale = lastRenderScale_;
        const auto snap = [](float value, double pixelsPerLogicalUnit)
        {
            return pixelsPerLogicalUnit > 0 ? float(std::round(value * pixelsPerLogicalUnit) / pixelsPerLogicalUnit)
                                            : value;
        };
        return {
            .index = index,
            .bounds = {snap(bounds.x + itemInset_ +
                                static_cast<float>(singleRow_ ? double(index) - offset : column) *
                                    (itemSize_.width + gap_),
                            scale.x),
                       snap(bounds.y + itemInset_ +
                                static_cast<float>(singleRow_ ? 0.0 : double(row) - offset) * (itemSize_.height + gap_),
                            scale.y),
                       itemSize_.width, itemSize_.height}};
    }

    std::optional<TileViewItem> TileView::ItemAtPosition(float x, float y) const
    {
        const auto bounds = Bounds();
        const float localX = x - bounds.x, localY = y - bounds.y;
        if (localX < 0 || localY < 0 || localX >= viewportWidth_ || localY >= viewportHeight_)
            return {};
        const double offset = smoothScroll_ ? smoothOffset_
                              : singleRow_  ? static_cast<double>(firstItem_)
                                            : static_cast<double>(firstRow_);
        const float pitchX = itemSize_.width + gap_, pitchY = itemSize_.height + gap_;
        const auto column = static_cast<size_t>(
            std::max(0.0, std::floor((localX - itemInset_) / pitchX + (singleRow_ ? offset : 0.0))));
        const auto row = static_cast<size_t>(
            std::max(0.0, std::floor((localY - itemInset_) / pitchY + (singleRow_ ? 0.0 : offset))));
        for (int rowOffset = singleRow_ ? 0 : -1; rowOffset <= (singleRow_ ? 0 : 1); ++rowOffset)
            for (int columnOffset = -1; columnOffset <= 1; ++columnOffset)
            {
                const auto candidateRow = static_cast<int64_t>(row) + rowOffset;
                const auto candidateColumn = static_cast<int64_t>(column) + columnOffset;
                if (candidateRow < 0 || candidateColumn < 0 ||
                    (!singleRow_ && static_cast<size_t>(candidateColumn) >= columns_))
                    continue;
                const auto index = singleRow_ ? static_cast<size_t>(candidateColumn)
                                              : static_cast<size_t>(candidateRow) * columns_ +
                                                    static_cast<size_t>(candidateColumn);
                if (index < itemCount_)
                {
                    auto item = ItemAt(index);
                    if (item.bounds.Contains(x, y))
                        return item;
                }
            }
        return {};
    }

    void TileView::PublishViewportChanged(bool force)
    {
        const auto viewport = GetViewport();
        if (force || viewport != lastPublishedViewport_)
        {
            lastPublishedViewport_ = viewport;
            ViewportChanged.Raise(viewport);
        }
    }
}  // namespace LWSUI
