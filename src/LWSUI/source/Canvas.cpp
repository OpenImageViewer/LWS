#include <LWSUI/Canvas.hpp>
#include <LWSUI/TextEditing.hpp>

namespace LWSUI
{
    void Canvas::Text(std::string_view text, float x, float y, float width, float height, LLUtils::Color color,
                      const FontSpec& font, bool wrap, std::span<const TextSpan> spans, TextDirection direction)
    {
        PaintText(text, x, y, width, height, color, font, wrap, spans, false, direction);
    }
    void Canvas::CenteredText(std::string_view text, float x, float y, float width, float height, LLUtils::Color color,
                              const FontSpec& font, std::span<const TextSpan> spans)
    {
        PaintText(text, x, y, width, height, color, font, false, spans, true, TextDirection::Auto);
    }
    float Canvas::Measure(std::string_view text, const FontSpec& font)
    {
        return MeasureText(text, 100000, font, false).width;
    }
    void Canvas::StrokeRoundedRect(float x, float y, float width, float height, float radius, float thickness,
                                   LLUtils::Color color)
    {
        if (width <= 0 || height <= 0 || thickness <= 0)
            return;
        radius = std::clamp(radius, 0.f, std::min(width, height) / 2);
        thickness = std::min(thickness, std::min(width, height));
        x += thickness / 2;
        y += thickness / 2;
        width -= thickness;
        height -= thickness;
        radius = std::max(0.f, radius - thickness / 2);
        DrawRoundedStroke(x, y, width, height, radius, thickness, color);
    }
    float Canvas::TextHeight(std::string_view text, float width, const FontSpec& font, bool wrap)
    {
        return MeasureText(text, width, font, wrap).height;
    }
    size_t Canvas::HitTestText(std::string_view text, float x, const FontSpec& font)
    {
        return HitText(text, x, 0, 100000, font, false).offset;
    }
    TextPosition Canvas::HitTestText(std::string_view text, float x, float y, float width, const FontSpec& font)
    {
        return HitText(text, x, y, width, font, true);
    }
    TextPosition Canvas::NativeCaretPosition(std::string_view text, TextPosition position)
    {
        position.offset = std::min(position.offset, text.size());
        position.upstream = position.upstream && position.offset && text[position.offset - 1] != '\n';
        if (position.upstream)
            position.offset = PreviousCharacter(text, position.offset);
        return position;
    }
}  // namespace LWSUI
