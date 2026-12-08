#pragma once
#include <LWS/Window.hpp>

namespace LWS
{
    enum class WindowPlacementHint
    {
        NearOwner,
        CenterInOwner
    };

    // Limit growth to the remaining work area at the current position; retain explicit minimum sizes.
    LWS::LogicalSize FitWindowClientSize(const LWS::Window& window, LWS::LogicalSize desired);
    // CenterInOwner centers a fitting window without covering the entire owner; otherwise use nearby placement.
    // Places an existing top-level window near its owner when the platform supports absolute placement.
    LWS::Result PlaceWindowNear(LWS::Window& window, LWS::Window& owner,
                                WindowPlacementHint hint = WindowPlacementHint::NearOwner, int32_t gap = 12);
}  // namespace LWS
