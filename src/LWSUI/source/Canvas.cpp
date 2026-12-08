#include <LWSUI/Canvas.hpp>

namespace LWSUI
{
    void Canvas::Text(std::string_view text, float x, float y, float width, float height, LLUtils::Color color,
                      const FontSpec& font, bool wrap, std::span<const TextSpan> spans)
    {
        PaintText(text, x, y, width, height, color, font, wrap, spans, false);
    }
    void Canvas::CenteredText(std::string_view text, float x, float y, float width, float height, LLUtils::Color color,
                              const FontSpec& font, std::span<const TextSpan> spans)
    {
        PaintText(text, x, y, width, height, color, font, false, spans, true);
    }
    float Canvas::Measure(std::string_view text, const FontSpec& font)
    {
        return MeasureText(text, 100000, font, false).width;
    }
}  // namespace LWSUI
