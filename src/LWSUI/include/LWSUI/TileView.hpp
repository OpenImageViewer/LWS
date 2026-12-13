#pragma once
#include <LWSUI/Containers.hpp>
#include <cstddef>
#include <optional>

namespace LWSUI
{
    struct TileViewViewport
    {
        size_t first = 0, last = 0, padding = 0;
        bool operator==(const TileViewViewport&) const = default;
    };

    struct TileViewItem
    {
        size_t index = 0;
        Rect bounds;
        bool selected = false, hovered = false;
    };

    // Virtualized single-row or multi-row tile layout. Clients supply item count and rendering;
    // viewport notifications let them load only visible items plus their own requested padding.
    class TileView : public Panel
    {
      public:

        static constexpr size_t NoSelection = static_cast<size_t>(-1);

        TileView();
        void SetItemCount(size_t count, bool resetView = false);
        size_t ItemCount() const { return itemCount_; }
        void SetTileMetrics(Size itemSize, float gap, float itemInset = 0);
        void SetViewportPadding(size_t padding);
        void SetSmoothScroll(bool enabled);
        bool SmoothScroll() const { return smoothScroll_; }
        void SetSelectedIndex(size_t index, bool ensureVisible = true);
        size_t SelectedIndex() const { return selected_; }
        /// Returns the item under a host-coordinate pointer, using the same hit bounds as pointer input.
        [[nodiscard]] std::optional<size_t> ItemIndexAtPosition(float x, float y) const;
        bool HandleNavigationKey(const Input&);
        TileViewViewport GetViewport() const;
        bool IsSingleRow() const { return singleRow_; }
        size_t ColumnCount() const { return columns_; }
        size_t FullyVisibleRows() const { return fullyVisibleRows_; }
        float ViewportWidth() const { return viewportWidth_; }
        float ViewportHeight() const { return viewportHeight_; }
        Event<void(const TileViewViewport&)> ViewportChanged;
        Event<void(size_t)> ItemActivated;

      protected:

        Size OnMeasure(Size available) override { return available; }
        void OnArrange() override;
        void OnRender(Canvas&) override;
        bool OnPreviewInput(const Input&) override;
        bool OnInput(const Input&) override;
        void OnPointerLeave() override;
        virtual void RenderItem(Canvas&, const TileViewItem&) = 0;
        virtual bool ItemHitTest(const TileViewItem&, float x, float y) const;
        virtual bool BeginItemDrag(size_t) { return false; }
        ScrollBar& ScrollBarControl() const { return *scrollBar_; }
        void SetScrollOffset(double offset);

      private:

        template <class Offset>
        Offset OffsetShowingSelection(Offset first) const;

        size_t MaxFirstItem() const;
        size_t MaxFirstRow() const;
        double MaxScrollOffset() const;
        void SetFirstItem(size_t item, bool updateScrollBar = true);
        void SetFirstRow(size_t row, bool updateScrollBar = true);
        bool RefreshHoveredItem();
        TileViewItem ItemAt(size_t index) const;
        std::optional<TileViewItem> ItemAtPosition(float x, float y) const;
        void PublishViewportChanged(bool force = false);

        ScrollBar* scrollBar_{};
        Event<void(double, EditPhase)>::Connection scrollConnection_;
        size_t itemCount_{}, selected_ = NoSelection, columns_ = 1;
        size_t visibleRows_ = 1, fullyVisibleRows_ = 1, firstItem_{}, firstRow_{}, viewportPadding_{};
        TileViewViewport lastPublishedViewport_{};
        bool forceViewportNotification_{};
        Size itemSize_{112, 96};
        float gap_ = 6, itemInset_{};
        float viewportWidth_{}, viewportHeight_{};
        LWS::ContentScale lastRenderScale_{};
        double smoothOffset_{};
        bool smoothScroll_{}, singleRow_ = true;
        size_t pressedItem_ = NoSelection;
        size_t hoveredItem_ = NoSelection;
        float pressX_{}, pressY_{}, pointerX_{}, pointerY_{};
        bool pointerInside_{};
    };
}  // namespace LWSUI
