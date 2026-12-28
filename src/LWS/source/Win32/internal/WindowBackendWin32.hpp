#pragma once
#ifdef LWS_PLATFORM_WIN32

    #include <Windows.h>
    #include <LWS/Bitmap.hpp>

    #include "WindowDragAnchor.hpp"

    #include <optional>
    #include <vector>

    #include <LWS/source/internal/Backends.hpp>
    #include <LWS/Win32/EventWin32.hpp>

namespace LWS::internal
{
    class DragAndDropTarget;
    class MonitorInfo;
}  // namespace LWS::internal

namespace LWS::internal
{
    class SharedWindowClass;
}

namespace LWS
{
    class WindowBackendWin32 : public internal::IWindowBackend
    {
      public:

        WindowBackendWin32(Window& owner, internal::MonitorInfo& monitors);
        ~WindowBackendWin32() override;

        Result create(const internal::NativeWindowConfig& config) override;
        void destroy() override;
        void show() override;
        void hide() override;
        void setModalBlocked(bool blocked) override;
        bool getVisible() const override;
        void setDisplayState(WindowShowState state) override;
        void maximize() override;
        WindowShowState getReportedDisplayState() const override;
        void setTitle(const LWS::string_type& title) override;
        LWS::string_type getTitle() const override;
        Result setWindowIcon(std::shared_ptr<const Bitmap> icon, bool reuseResource = false) override;
        void setPosition(Point pos) override;
        Point getPosition() const override;
        std::expected<Rect, Result> getScreenBounds() const override;
        void setSize(Size sz) override;
        Size getClientSize() const override;
        Size getFramebufferSize() const override;
        void setPlacement(const internal::NativeWindowPlacement& placement) override;
        void setMinMaxSize(Size minSize, Size maxSize) override;
        Size getMinSize() const override;
        Size getMaxSize() const override;
        void setSnappingMode(WindowSnappingMode mode) override;
        void setSnappingRole(WindowSnappingRole role) override;
        WindowSnappingState getSnappingState() const override;
        Result restoreSnappingAttachment(internal::IWindowBackend& leader) override;
        void releaseSnappingAttachments() override;
        void setWindowStyles(WindowStyle styles) override;
        WindowStyle getWindowStyles() const override;
        Result requestActivation() override;
        bool isInFocus() const override;
        void setAlwaysOnTop(bool onTop) override;
        bool getAlwaysOnTop() const override;
        void setTransparent(bool transparent) override;
        bool getTransparent() const override;
        void setBackgroundColor(LLUtils::Color color) override;
        void setEraseBackground(bool erase) override;
        bool getEraseBackground() const override;
        void setFullScreenState(internal::FullScreenState state) override;
        internal::FullScreenState getFullScreenState() const override;
        bool isMouseInClientRect() const override;
        Point getMousePosition() const override;
        Result beginWindowDrag(WindowDragOperation operation) override;
        Result setPointerLocked(bool locked) override;
        Result presentBitmap(const BitmapBuffer& bitmap) override;
        void setCursor(std::shared_ptr<internal::ICursorBackend> cursor) override;
        void setParent(internal::IWindowBackend* parent) override;
        Result enableDragAndDrop(bool enable) override;
        Result beginFileDrag(const std::filesystem::path& path, const internal::DragPreview* preview) override;
        Handle getHandle() const override;
        BackendId backend() const override;
        uintptr_t getCurrentMonitorHandle() const override;

        UINT dpi() const { return fDpi; }
        void setMenuChar(bool suppress);
        void setResizeBorderVisible(bool visible);
        static Result ValidateExternalParent(HWND parent);
        Result reparent(internal::IWindowBackend& parent) override;

      private:

        static LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

        LRESULT windowProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
        LONG composeWindowStyles() const;
        void applyWindowIcon() const;
        void updateWindowStyles();
        [[nodiscard]] bool hasVisibleStyle() const;
        void updateBackgroundBrush();
        void dispatchClientAreaSizeChanged(Size framebufferSize);
        [[nodiscard]] Size getWindowSize() const;
        [[nodiscard]] Point resolvePopupPosition(Size outerSize) const;
        void applyPopupPlacement();
        void setWindowed();
        void setFullScreen(bool multiMonitor);
        LRESULT getCorner(POINTS points) const;
        [[nodiscard]] bool dispatchPlatformEvent(const Win32::PlatformEvent& event, LRESULT& result);

        struct SnappingLifetime
        {
            WindowBackendWin32* backend{};
        };
        struct SnappingReference
        {
            std::weak_ptr<SnappingLifetime> lifetime;
            WindowBackendWin32* get() const
            {
                const auto token = lifetime.lock();
                return token ? token->backend : nullptr;
            }
            bool operator==(const SnappingReference& other) const
            {
                return !lifetime.owner_before(other.lifetime) && !other.lifetime.owner_before(lifetime);
            }
        };
        enum class SnappingEdge
        {
            None,
            Left,
            Top,
            Right,
            Bottom
        };
        SnappingReference snappingReference() const { return {fSnappingLifetime}; }
        static SnappingReference snappingReference(HWND window);
        static BOOL CALLBACK collectSnapWindow(HWND window, LPARAM data);
        bool allowsWindowSnapping() const;
        void notifySnappingState();
        void clearAttachments(bool cancelDrag = true);
        void detachForMovement();
        static SnappingEdge touchingEdge(const RECT& follower, const RECT& leader);
        bool remainsSnappedToLeader(const RECT& followerRectangle) const;
        void commitSnapAttachments();
        void moveSnappingFollowers();
        void snapMovingRectangle(RECT& rectangle);
        std::shared_ptr<SnappingLifetime> fSnappingLifetime;
        SnappingReference fSnappingLeader;
        SnappingEdge fSnappingLeaderEdge{SnappingEdge::None};
        std::vector<SnappingReference> fSnappingFollowers;
        std::vector<SnappingReference> fPendingAttachments;
        SnappingReference fSnappingDragLeader;
        SnappingEdge fSnappingDragLeaderEdge{SnappingEdge::None};
        std::optional<POINT> fSnappingDragStartPosition;
        std::optional<POINT> fSnappingPosition;
        std::optional<Size> fSnappingSize;
        std::optional<POINT> fSnappingMoveTarget;
        WindowSnappingMode fSnappingMode{WindowSnappingMode::Disabled};
        WindowSnappingRole fSnappingRole{WindowSnappingRole::Independent};
        WindowSnappingState fPublishedSnappingState;
        uint64_t fAttachmentRevision{};
        internal::WindowDragAnchor fSnappingDragAnchor;
        bool fInSnappingDrag = false;
        bool fAttachmentCancelled = false;
        bool fDestroyingSnapping = false;

        bool drawBitmap(HDC dc) const;
        std::unique_ptr<Bitmap> fPresentedBitmap;
        // Owned packed premultiplied pixels, reused between equal-sized frames.
        std::unique_ptr<std::byte[]> fPresentedPixels;
        size_t fPresentedPixelSize = 0;
        uint32_t fPresentedWidth = 0, fPresentedHeight = 0;
        wchar_t fPendingHighSurrogate = 0;
        bool fModalDisabled{};
        HWND fHwnd = nullptr;
        // Coordinate conversion runs for every input event, so refresh this cache only when the window DPI changes.
        UINT fDpi = 96;
        bool fSuppressMenuChar = false;
        bool fResizeBorderVisible = true;
        Size fMinSize = {0, 0};
        Size fMaxSize = {0, 0};
        bool fEraseBackground = true;
        LLUtils::Color fBackgroundColor = {};
        HBRUSH fBackgroundBrush = nullptr;
        HICON fWindowIcon = nullptr;
        internal::FullScreenState fFullScreenState = internal::FullScreenState::Windowed;
        WINDOWPLACEMENT fSavedFullScreenPlacement = {};
        Size fSavedWindowedClientSize{};
        bool fRestoringFullScreenPlacement = false;
        bool fAlwaysOnTop = false;
        bool fTransparent = false;
        // Popups are owned top-level windows that never activate; geometry is resolved from the anchor.
        std::optional<PopupPlacement> fPopupPlacement;
        WindowStyle fWindowStyles = WindowStyle::NoStyle;
        WindowShowState fDisplayState = WindowShowState::Restored;
        HWND fParentWindow = nullptr;
        static internal::SharedWindowClass& WindowClass();
        bool fClassRegistered = false;
        Point fLastMousePos = {};
        bool fTrackingCaptionMaximizeButton{};
        bool fDndEnabled = false;
        bool fFileDragActive{};
        std::shared_ptr<internal::ICursorBackend> fCursor;
        std::shared_ptr<internal::DragAndDropTarget> fDragAndDrop;
        internal::MonitorInfo& fMonitors;
    };
}  // namespace LWS
#endif  // LWS_PLATFORM_WIN32
