#pragma once
#include <LWSUI/TextStyle.hpp>
#include <tuple>
#include <string_view>
namespace LWSUI::internal
{
    struct LayoutKey
    {
        std::string text;
        float width;
        FontSpec font;
        bool wrap;
        TextDirection direction;
    };
    struct LayoutKeyView
    {
        std::string_view text;
        float width;
        const FontSpec& font;
        bool wrap;
        TextDirection direction;
    };
    struct LayoutKeyLess
    {
        using is_transparent = void;
        template <class Left, class Right>
        bool operator()(const Left& left, const Right& right) const
        {
            const auto leftText = std::string_view(left.text), rightText = std::string_view(right.text);
            if (leftText != rightText)
                return leftText < rightText;
            return std::tie(left.width, left.font, left.wrap, left.direction) <
                   std::tie(right.width, right.font, right.wrap, right.direction);
        }
    };
}  // namespace LWSUI::internal
