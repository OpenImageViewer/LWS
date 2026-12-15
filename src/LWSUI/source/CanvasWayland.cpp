#include <LWSUI/Canvas.hpp>
#include "CanvasLayoutKey.hpp"
#include <LWSUI/TextEditing.hpp>
#include <LWS/Bitmap.hpp>
#include <LWS/Window.hpp>
#include <algorithm>
#include <climits>
#include <stdexcept>
#include <string>
#include <map>
#include <numbers>
#include <tuple>
#include <pango/pangocairo.h>
#include <fontconfig/fontconfig.h>

namespace LWSUI
{
    namespace
    {
        void RoundedRectPath(cairo_t* context, float x, float y, float width, float height, float radius)
        {
            cairo_new_path(context);
            if (radius == 0)
                cairo_rectangle(context, x, y, width, height);
            else
            {
                constexpr double pi = std::numbers::pi;
                cairo_arc(context, x + width - radius, y + radius, radius, -pi / 2, 0);
                cairo_arc(context, x + width - radius, y + height - radius, radius, 0, pi / 2);
                cairo_arc(context, x + radius, y + height - radius, radius, pi / 2, pi);
                cairo_arc(context, x + radius, y + radius, radius, pi, 3 * pi / 2);
                cairo_close_path(context);
            }
        }
    }  // namespace

    struct Canvas::Impl
    {
        int width = 0, height = 0;
        Impl()
        {
            if (!FcInit())
                throw std::runtime_error("Cannot initialize system fonts");
            surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
            context = cairo_create(surface);
        }
        std::vector<std::byte> pixels;
        LWS::BitmapBufferLease windowBuffer;
        std::span<std::byte> outputPixels;
        LWS::Window* windowTarget = nullptr;
        cairo_surface_t* surface = nullptr;
        cairo_t* context = nullptr;
        using LayoutPtr = std::unique_ptr<PangoLayout, decltype(&g_object_unref)>;
        std::map<internal::LayoutKey, LayoutPtr, internal::LayoutKeyLess> layouts;
        ~Impl()
        {
            layouts.clear();
            if (context)
                cairo_destroy(context);
            if (surface)
                cairo_surface_destroy(surface);
        }
        // Callers finish using the borrowed layout before the next cache lookup can evict it.
        PangoLayout* Layout(std::string_view text, float width, const FontSpec& font, bool wrap,
                            TextDirection direction = TextDirection::Auto)
        {
            const internal::LayoutKeyView key{text, wrap ? width : 100000.f, font, wrap, direction};
            if (auto found = layouts.find(key); found != layouts.end())
            {
                return found->second.get();
            }
            // Bound memory with simple eviction. An LRU needs extra ownership and
            // recency bookkeeping; defer it until measured cache churn warrants it.
            if (layouts.size() > 512)
                layouts.clear();
            PangoLayout* layout = pango_cairo_create_layout(context);
            if (direction != TextDirection::Auto)
            {
                pango_context_set_base_dir(pango_layout_get_context(layout),
                                           direction == TextDirection::LeftToRight ? PANGO_DIRECTION_LTR
                                                                                   : PANGO_DIRECTION_RTL);
                pango_layout_set_auto_dir(layout, FALSE);
            }
            pango_layout_set_text(layout, text.data(), int(text.size()));
            auto* description = pango_font_description_new();
            pango_font_description_set_family(description, font.family.empty() ? "sans-serif" : font.family.c_str());
            pango_font_description_set_absolute_size(description, font.size * PANGO_SCALE);
            pango_font_description_set_weight(description, PangoWeight(font.weight));
            pango_font_description_set_style(description, font.italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
            pango_layout_set_font_description(layout, description);
            pango_font_description_free(description);
            if (wrap)
            {
                pango_layout_set_width(layout, int(width * PANGO_SCALE));
                pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
            }
            auto entry = layouts.emplace(internal::LayoutKey{std::string(text), key.width, font, wrap, direction},
                                         LayoutPtr(layout, &g_object_unref));
            return entry.first->second.get();
        }
    };
    Canvas::Canvas() : impl_(std::make_unique<Impl>()) {}
    Canvas::~Canvas() = default;
    bool Canvas::SetWindowTarget(LWS::Window& window)
    {
        impl_->windowTarget = &window;
        return true;
    }
    void Canvas::Begin(int width, int height, LWS::ContentScale scale)
    {
        auto& c = *impl_;
        width = std::max(1, width);
        height = std::max(1, height);
        if (width != c.width || height != c.height)
        {
            // Drop Cairo's old reference before acquiring a differently sized backend buffer,
            // since that acquisition may retire the old shared-memory mapping.
            if (c.context)
            {
                cairo_destroy(c.context);
                c.context = nullptr;
            }
            if (c.surface)
            {
                cairo_surface_destroy(c.surface);
                c.surface = nullptr;
            }
            c.outputPixels = {};
            c.windowBuffer = {};
        }
        LWS::BitmapBufferLease windowBuffer;
        std::span<std::byte> pixels;
        if (c.windowTarget)
            if (auto acquired = c.windowTarget->AcquireBitmapBuffer({width, height}); acquired)
            {
                windowBuffer = std::move(*acquired);
                pixels = windowBuffer.Pixels();
            }
        if (pixels.empty())
        {
            c.pixels.resize(size_t(width) * size_t(height) * 4);
            pixels = c.pixels;
        }
        if (width != c.width || height != c.height || pixels.data() != c.outputPixels.data())
        {
            if (c.context)
                cairo_destroy(c.context);
            if (c.surface)
                cairo_surface_destroy(c.surface);
            c.surface = cairo_image_surface_create_for_data(reinterpret_cast<unsigned char*>(pixels.data()),
                                                            CAIRO_FORMAT_ARGB32, width, height, width * 4);
            c.context = cairo_create(c.surface);
            c.windowBuffer = std::move(windowBuffer);
            if (cairo_status(c.context) != CAIRO_STATUS_SUCCESS)
                throw std::runtime_error("Cannot create settings canvas");
        }
        c.outputPixels = pixels;
        cairo_identity_matrix(c.context);
        cairo_scale(c.context, scale.x, scale.y);
        c.width = width;
        c.height = height;
        scale_ = scale;
    }
    void Canvas::Fill(float x, float y, float width, float height, LLUtils::Color color)
    {
        if (width <= 0 || height <= 0)
            return;
        auto* c = impl_->context;
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        cairo_rectangle(c, x, y, width, height);
        cairo_fill(c);
    }
    void Canvas::FillRoundedRect(float x, float y, float width, float height, float radius, LLUtils::Color color)
    {
        if (width <= 0 || height <= 0)
            return;
        radius = std::clamp(radius, 0.f, std::min(width, height) / 2);
        if (radius == 0)
        {
            Fill(x, y, width, height, color);
            return;
        }
        auto* c = impl_->context;
        cairo_save(c);
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        RoundedRectPath(c, x, y, width, height, radius);
        cairo_fill(c);
        cairo_restore(c);
    }
    void Canvas::DrawRoundedStroke(float x, float y, float width, float height, float radius, float thickness,
                                   LLUtils::Color color)
    {
        auto* c = impl_->context;
        cairo_save(c);
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        RoundedRectPath(c, x, y, width, height, radius);
        cairo_set_line_width(c, thickness);
        cairo_stroke(c);
        cairo_restore(c);
    }
    void Canvas::PaintText(std::string_view text, float x, float y, float width, float height, LLUtils::Color color,
                           const FontSpec& font, bool wrap, std::span<const TextSpan> spans, bool centered,
                           TextDirection direction)
    {
        if (text.empty() || width <= 0 || height <= 0)
            return;
        ClipScope clip(*this, x, y, width, height);
        auto* layout = impl_->Layout(text, width, font, wrap, direction);
        if (centered)
        {
            PangoRectangle ink{};
            pango_layout_get_extents(layout, &ink, nullptr);
            x += std::max(0.f, (width - float(ink.width) / PANGO_SCALE) / 2) - float(ink.x) / PANGO_SCALE;
            y += (height - float(ink.height) / PANGO_SCALE) / 2 - float(ink.y) / PANGO_SCALE;
        }
        if (!spans.empty())
        {
            auto* attributes = pango_attr_list_new();
            for (const auto& span : spans)
            {
                auto add = [&](PangoAttribute* attribute)
                {
                    attribute->start_index = unsigned(span.offset);
                    attribute->end_index = unsigned(span.offset + span.length);
                    pango_attr_list_change(attributes, attribute);
                };
                auto f = span.foreground, b = span.background;
                add(pango_attr_foreground_new(f.R() * 257, f.G() * 257, f.B() * 257));
                add(pango_attr_foreground_alpha_new(f.A() * 257));
                add(pango_attr_background_new(b.R() * 257, b.G() * 257, b.B() * 257));
                add(pango_attr_background_alpha_new(b.A() * 257));
            }
            pango_layout_set_attributes(layout, attributes);
            pango_attr_list_unref(attributes);
        }
        cairo_set_source_rgba(impl_->context, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        cairo_move_to(impl_->context, x, y);
        pango_cairo_show_layout(impl_->context, layout);
        if (!spans.empty())
            pango_layout_set_attributes(layout, nullptr);
    }
    void Canvas::Line(float x1, float y1, float x2, float y2, float thickness, LLUtils::Color color)
    {
        if (thickness <= 0)
            return;
        auto* c = impl_->context;
        cairo_save(c);
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        cairo_set_line_width(c, thickness);
        cairo_move_to(c, x1, y1);
        cairo_line_to(c, x2, y2);
        cairo_stroke(c);
        cairo_restore(c);
    }
    void Canvas::FillCircle(float centerX, float centerY, float radius, LLUtils::Color color)
    {
        if (radius <= 0)
            return;
        auto* c = impl_->context;
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        cairo_new_path(c);
        cairo_arc(c, centerX, centerY, radius, 0, 2 * std::numbers::pi);
        cairo_fill(c);
    }
    void Canvas::StrokeCircle(float centerX, float centerY, float radius, float thickness, LLUtils::Color color)
    {
        if (radius <= 0 || thickness <= 0)
            return;
        auto* c = impl_->context;
        cairo_save(c);
        cairo_set_source_rgba(c, color.R() / 255., color.G() / 255., color.B() / 255., color.A() / 255.);
        cairo_set_line_width(c, thickness);
        cairo_new_path(c);
        cairo_arc(c, centerX, centerY, radius, 0, 2 * std::numbers::pi);
        cairo_close_path(c);
        cairo_stroke(c);
        cairo_restore(c);
    }
    static void DrawImage(cairo_t* c, const LWS::BitmapBuffer& image, float x, float y, float width, float height)
    {
        auto* surface = cairo_image_surface_create_for_data(
            reinterpret_cast<unsigned char*>(const_cast<std::byte*>(image.pixels.data())), CAIRO_FORMAT_ARGB32,
            int(image.width), int(image.height), int(image.rowPitch));

        cairo_save(c);
        cairo_translate(c, x, y);
        cairo_scale(c, width / image.width, height / image.height);
        cairo_set_source_surface(c, surface, 0, 0);
        cairo_rectangle(c, 0, 0, image.width, image.height);
        cairo_fill(c);
        cairo_restore(c);
        cairo_surface_destroy(surface);
    }
    void Canvas::Image(const LWS::BitmapBuffer& source, float x, float y, float width, float height)
    {
        if (width > 0 && height > 0)
            DrawImage(impl_->context, LWS::Bitmap(source).GetBuffer(), x, y, width, height);
    }
    void Canvas::Image(const LWS::BitmapSharedPtr& source, float x, float y, float width, float height)
    {
        if (source && width > 0 && height > 0)
            DrawImage(impl_->context, source->GetBuffer(), x, y, width, height);
    }
    Size Canvas::MeasureText(std::string_view text, float width, const FontSpec& font, bool wrap)
    {
        auto* layout = impl_->Layout(text, width, font, wrap);
        int measuredWidth = 0, height = 0;
        pango_layout_get_pixel_size(layout, &measuredWidth, &height);
        return {float(measuredWidth), float(height)};
    }

    float Canvas::Caret(std::string_view text, size_t byteOffset, const FontSpec& font)
    {
        auto* layout = impl_->Layout(text, 100000, font, false);
        PangoRectangle strong{}, weak{};
        pango_layout_get_cursor_pos(layout, int(byteOffset), &strong, &weak);
        return float(strong.x) / PANGO_SCALE;
    }
    std::vector<TextLine> Canvas::TextLines(std::string_view text, float width, const FontSpec& font)
    {
        auto* layout = impl_->Layout(text, std::max(1.f, width), font, true);
        auto* iterator = pango_layout_get_iter(layout);
        std::vector<TextLine> lines;
        do
        {
            const auto* line = pango_layout_iter_get_line_readonly(iterator);
            PangoRectangle bounds{};
            pango_layout_iter_get_line_extents(iterator, nullptr, &bounds);
            size_t length = size_t(line->length);
            while (length && (text[size_t(line->start_index) + length - 1] == '\n' ||
                              text[size_t(line->start_index) + length - 1] == '\r'))
                --length;
            lines.push_back({{size_t(line->start_index), length},
                             float(bounds.y) / PANGO_SCALE,
                             float(bounds.height) / PANGO_SCALE});
        } while (pango_layout_iter_next_line(iterator));
        pango_layout_iter_free(iterator);
        return lines;
    }
    TextPosition Canvas::HitText(std::string_view text, float x, float y, float width, const FontSpec& font, bool wrap)
    {
        auto* layout = impl_->Layout(text, std::max(1.f, width), font, wrap);
        const auto unit = [](float value)
        { return int(std::clamp(double(value) * PANGO_SCALE, double(INT_MIN), double(INT_MAX))); };
        int index = 0, trailing = 0;
        pango_layout_xy_to_index(layout, unit(x), unit(y), &index, &trailing);
        size_t offset = std::min(size_t(std::max(0, index)), text.size());
        const bool upstream = trailing > 0;
        while (trailing-- > 0 && offset < text.size())
            offset = NextCharacter(text, offset);
        return {offset, upstream && offset > 0 && text[offset - 1] != '\n'};
    }
    TextCaret Canvas::CaretBounds(std::string_view text, TextPosition position, float width, const FontSpec& font)
    {
        auto* layout = impl_->Layout(text, std::max(1.f, width), font, true);
        const auto [offset, trailing] = NativeCaretPosition(text, position);
        int line = 0, x = 0;
        pango_layout_index_to_line_x(layout, int(offset), trailing, &line, &x);
        auto* iterator = pango_layout_get_iter(layout);
        while (line-- > 0)
            pango_layout_iter_next_line(iterator);
        PangoRectangle bounds{};
        pango_layout_iter_get_line_extents(iterator, nullptr, &bounds);
        TextCaret caret{float(bounds.x + x) / PANGO_SCALE, float(bounds.y) / PANGO_SCALE,
                        float(bounds.height) / PANGO_SCALE};
        pango_layout_iter_free(iterator);
        return caret;
    }

    void Canvas::Clip(float x, float y, float width, float height)
    {
        cairo_save(impl_->context);
        cairo_rectangle(impl_->context, x, y, std::max(0.f, width), std::max(0.f, height));
        cairo_clip(impl_->context);
    }
    void Canvas::Unclip()
    {
        cairo_restore(impl_->context);
    }
    LWS::BitmapBuffer Canvas::End()
    {
        auto& c = *impl_;
        cairo_surface_flush(c.surface);
        return {c.outputPixels,
                LWS::BitmapPixelFormat::Bgra8Premultiplied,
                LWS::BitmapRowOrder::TopDown,
                uint32_t(c.width),
                uint32_t(c.height),
                uint32_t(c.width * 4)};
    }
}  // namespace LWSUI
