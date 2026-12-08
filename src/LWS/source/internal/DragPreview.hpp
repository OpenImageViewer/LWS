#pragma once
#include "BitmapValidation.hpp"
#include <LWS/WindowTypes.hpp>

namespace LWS::internal
{
    struct DragPreview
    {
        const BitmapBuffer& bitmap;
        BitmapLayout layout;
        Point hotspot;
    };
}  // namespace LWS::internal
