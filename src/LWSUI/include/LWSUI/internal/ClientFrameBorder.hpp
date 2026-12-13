#pragma once

#include <LWSUI/Canvas.hpp>

namespace LWSUI::internal
{
    inline void DrawClientFrameBorder(Canvas& canvas, float width, float height, float borderWidth,
                                      LLUtils::Color color)
    {
        canvas.StrokeRoundedRect(0, 0, width, height, 0, borderWidth, color);
    }
}  // namespace LWSUI::internal
