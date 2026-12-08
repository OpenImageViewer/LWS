#pragma once
#include <LWS/WindowPlacement.hpp>
#include <span>

namespace LWS::internal
{
    struct PlacementRect
    {
        int32_t left, top, right, bottom;
    };

    struct PlacementArea
    {
        PlacementRect bounds;
        double scale = 1.0;
    };

    // Bounds use screen coordinates. Window size and gap are logical units scaled per work area.
    // Supply the owner's monitor first; prefer it whenever the window fits on that screen.
    LWS::Point ResolveWindowPosition(std::span<const PlacementArea> workAreas, PlacementRect owner,
                                     LWS::Size windowSize, int32_t gap = 0,
                                     WindowPlacementHint hint = WindowPlacementHint::NearOwner);
    LWS::Point ResolveWindowPosition(PlacementRect workArea, PlacementRect owner, LWS::Size windowSize, int32_t gap = 0,
                                     WindowPlacementHint hint = WindowPlacementHint::NearOwner);
}  // namespace LWS::internal
