#pragma once
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace LWSUI::internal
{
    // Display offsets are ordinary TextBox offsets. No second caret coordinate system is needed.
    struct InputMask
    {
        std::string empty;
        std::vector<char> slots;
        static std::expected<InputMask, std::string> Parse(std::string_view pattern, std::string_view prompts = {})
        {
            InputMask mask;
            mask.empty.reserve(pattern.size());
            mask.slots.reserve(pattern.size());
            bool escaped = false, hasSlot = false;
            for (size_t pos = 0; pos < pattern.size(); ++pos)
            {
                const auto c = static_cast<unsigned char>(pattern[pos]);
                if (c < 32 || c > 126 || c == '_')
                    return std::unexpected("Masks require printable ASCII without underscores");
                if (!escaped && c == '\\')
                {
                    escaped = true;
                    continue;
                }
                const char slot = !escaped && (c == '0' || c == 'A' || c == 'X') ? char(c) : 0;
                if (!prompts.empty() && mask.slots.size() == prompts.size())
                    return std::unexpected("Placeholder pattern must match the mask length");
                const char prompt = prompts.empty() ? '_' : prompts[mask.slots.size()];
                if (prompt < 32 || prompt > 126 || (slot ? AcceptSlot(slot, prompt) : !prompts.empty() && prompt != c))
                    return std::unexpected("Placeholders must match mask literals and not match their slot type");
                mask.slots.push_back(slot);
                mask.empty += slot ? prompt : char(c);
                hasSlot |= slot != 0;
                escaped = false;
            }
            if (escaped || (!pattern.empty() && !hasSlot))
                return std::unexpected("A mask needs slots and complete escapes");
            if (!prompts.empty() && prompts.size() != mask.slots.size())
                return std::unexpected("Placeholder pattern must match the mask length");
            return mask;
        }
        bool Accept(size_t i, char c) const
        {
            return AcceptSlot(slots[i], c);
        }
        static bool AcceptSlot(char slot, char c)
        {
            const bool digit = c >= '0' && c <= '9';
            const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            return slot == '0' ? digit : slot == 'A' ? letter : digit || letter;
        }
        bool IsEmpty(std::string_view display, size_t i) const { return slots[i] && display[i] == empty[i]; }
        size_t FirstEmpty(std::string_view display) const
        {
            for (size_t i = 0; i < slots.size(); ++i)
                if (IsEmpty(display, i)) return i;
            return slots.size();
        }
        void RemovePrompts(std::string& value, size_t offset) const
        {
            size_t write = 0;
            for (size_t i = 0; i < value.size(); ++i)
                if (offset + i >= slots.size() || !slots[offset + i] || value[i] != empty[offset + i])
                    value[write++] = value[i];
            value.resize(write);
        }
        size_t Next(size_t i) const
        {
            while (i < slots.size() && !slots[i])
                ++i;
            return i;
        }
        std::string Value(std::string_view display, bool raw = false) const
        {
            std::string result;
            result.reserve(display.size());
            bool any = false;
            for (size_t i = 0; i < display.size(); ++i)
            {
                if (IsEmpty(display, i))
                    continue;
                any |= slots[i] != 0;
                if (!raw || slots[i])
                    result += display[i];
            }
            if (!any)
                return {};
            return result;
        }
        std::expected<size_t, std::string> Replace(std::string& display, size_t first, size_t last,
                                                   std::string_view input) const
        {
            for (size_t i = first; i < last; ++i)
                if (slots[i])
                    display[i] = empty[i];
            size_t at = first;
            for (char c : input)
            {
                if (at < slots.size() && !slots[at] && c == empty[at])
                {
                    ++at;
                    continue;
                }
                at = Next(at);
                if (at == slots.size() || !Accept(at, c))
                    return std::unexpected("Input does not match the mask");
                display[at++] = c;
            }
            return input.empty() ? first : Next(at);
        }
        std::expected<std::string, std::string> Format(std::string_view value) const
        {
            std::string result = empty;
            auto applied = Replace(result, 0, 0, value);
            if (!applied)
                return std::unexpected(applied.error());
            return result;
        }
    };
}  // namespace LWSUI::internal
