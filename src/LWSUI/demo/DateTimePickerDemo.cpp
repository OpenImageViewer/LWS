#include <LWS/Platform.hpp>
#ifdef LWS_HAS_WIN32_BACKEND
#include <LWS/Win32/Platform.hpp>
#endif
#include <LWSUI/Composites.hpp>
#include <LWSUI/Containers.hpp>
#include <LWSUI/UIHost.hpp>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <variant>

namespace
{
    using namespace LWSUI;
    struct DateTimeValue
    {
        std::chrono::year_month_day date;
        int hour, minute, second;
    };
    bool Parse(std::string_view text, DateTimeValue& value)
    {
        if (text.size() != 19 || text[2] != '/' || text[5] != '/' || text[10] != ' ' ||
            text[13] != ':' || text[16] != ':') return false;
        const auto number = [&](size_t begin, size_t end, int& result)
        {
            const auto [last, error] = std::from_chars(text.data() + begin, text.data() + end, result);
            return error == std::errc{} && last == text.data() + end;
        };
        int day, month, year;
        if (!number(0, 2, day) || !number(3, 5, month) || !number(6, 10, year) ||
            !number(11, 13, value.hour) || !number(14, 16, value.minute) || !number(17, 19, value.second))
            return false;
        value.date = {std::chrono::year{year}, std::chrono::month{unsigned(month)}, std::chrono::day{unsigned(day)}};
        return year >= 1 && value.date.ok() && value.hour >= 0 && value.hour < 24 &&
               value.minute >= 0 && value.minute < 60 && value.second >= 0 && value.second < 60;
    }
    std::string Format(const DateTimePicker& picker)
    {
        char text[20];
        std::snprintf(text, sizeof(text), "%02u/%02u/%04d %02d:%02d:%02d", unsigned(picker.Date().day()),
                      unsigned(picker.Date().month()), int(picker.Date().year()), picker.Hour(),
                      picker.Minute(), picker.Second());
        return text;
    }
    class DateTimeField final : public TextBox
    {
      public:
        explicit DateTimeField(DateTimePicker& picker) : TextBox({}, TextBoxMode::SingleLine), picker_(picker)
        {
            if (auto result = SetInputMask("00/00/0000 00:00:00", "dd/MM/yyyy HH:mm:ss"); !result)
                throw std::runtime_error(result.error());
        }
        bool Finish(EditPhase phase) override
        {
            DateTimeValue value;
            if (phase == EditPhase::Commit && !Parse(Text(), value))
            {
                SetValidation("Enter a valid date and time in DD/MM/YYYY HH:mm:ss format");
                return false;
            }
            return TextBox::Finish(phase);
        }
      protected:
        bool OnInput(const Input& input) override
        {
            if (input.kind == InputKind::Down && input.clickCount >= 2) picker_.OpenAt(*this, Bounds());
            return TextBox::OnInput(input);
        }
      private:
        DateTimePicker& picker_;
    };
}

int main()
{
    try
    {
#ifdef LWS_HAS_WIN32_BACKEND
        if (LWS::Win32::BootstrapProcess() != LWS::Result::Success)
            throw std::runtime_error("Cannot initialize Win32");
#endif
        LWS::PlatformContext platform;
        if (platform.Init({
#ifdef LWS_HAS_WIN32_BACKEND
                .backend = LWS::BackendId::Win32,
#else
                .backend = LWS::BackendId::Wayland,
#endif
            }) != LWS::Result::Success)
            throw std::runtime_error("Cannot initialize platform");

        LWS::Window window(platform);
        LWS::WindowConfig config;
        config.title = LWSUI::NativeText("LWSUI / DateTimePicker");
        config.clientSize = {520, 440};
        config.clientSizeLimits.minimum = {420, 420};
        config.styles = LWS::WindowStyle::Caption | LWS::WindowStyle::CloseButton | LWS::WindowStyle::ResizableBorder;
        if (window.Create(config) != LWS::Result::Success || window.SetVisible(true) != LWS::Result::Success)
            throw std::runtime_error("Cannot create DateTimePicker window");

        LWSUI::UIHost host(window);
        auto content = std::make_unique<LWSUI::StackPanel>();
        content->spacing = 10;
        content->Emplace<LWSUI::Label>("Date and time");
        content->Emplace<LWSUI::Label>("First day of week");
        auto& firstDay = content->Emplace<LWSUI::ComboBox>(std::vector<LWSUI::Choice>{{"Sunday", "0"}, {"Monday", "1"},
            {"Tuesday", "2"}, {"Wednesday", "3"}, {"Thursday", "4"}, {"Friday", "5"}, {"Saturday", "6"}});
        auto& picker = content->Emplace<LWSUI::DateTimePicker>();
        firstDay.SetValue(std::to_string(picker.FirstDayOfWeek().c_encoding()));
        picker.SetVisible(false);
        picker.SetValue({std::chrono::year{2026}, std::chrono::November, std::chrono::day{30}}, 14, 30, 0, false);
        auto& dateTimeRow = content->Emplace<LWSUI::Grid>();
        dateTimeRow.columns = {-1, 68};
        dateTimeRow.spacing = 8;
        auto& field = dateTimeRow.Emplace<DateTimeField>(picker);
        field.SetText(Format(picker));
        auto& openPicker = dateTimeRow.Emplace<LWSUI::Button>("Choose");
        auto openPickerClick = openPicker.OnClick.Connect([&] { picker.OpenAt(field, field.Bounds()); });
        auto& dismiss = content->Emplace<LWSUI::CheckBox>("Close on outside click or focus loss");
        auto& wrapScroll = content->Emplace<LWSUI::CheckBox>("Wrap scroll at limits");
        auto panel = std::make_unique<LWSUI::Panel>(std::move(content));
        panel->padding = LWSUI::Insets{16};
        host.SetRoot(std::move(panel));

        DateTimeValue committed{picker.Date(), picker.Hour(), picker.Minute(), picker.Second()};
        auto fieldEdit = field.OnEdit.Connect([&](const std::string& text, LWSUI::EditPhase phase)
        {
            DateTimeValue value;
            if (phase == LWSUI::EditPhase::Preview)
            {
                if (Parse(text, value))
                {
                    picker.SetValue(value.date, value.hour, value.minute, value.second, false);
                    field.SetValidation({});
                }
                else field.SetValidation("Use DD/MM/YYYY HH:mm:ss");
            }
            else if (phase == LWSUI::EditPhase::Commit && Parse(text, value))
            {
                committed = value;
                picker.SetValue(value.date, value.hour, value.minute, value.second, false);
                field.SetValidation({});
            }
            else if (phase == LWSUI::EditPhase::Cancel)
            {
                picker.SetValue(committed.date, committed.hour, committed.minute, committed.second, false);
                field.SetValidation({});
            }
        });
        auto pickerEdit = picker.OnEdit.Connect([&](LWSUI::EditPhase phase)
        {
            if (phase == LWSUI::EditPhase::Commit)
            {
                committed = {picker.Date(), picker.Hour(), picker.Minute(), picker.Second()};
                field.SetText(Format(picker));
                field.SetValidation({});
            }
        });
        auto closeOption = dismiss.OnChange.Connect([&](bool value)
        {
            picker.closeOnFocusLoss = value;
            host.SetPopupCloseOnFocusLoss(value);
        });
        auto wrapOption = wrapScroll.OnChange.Connect([&](bool value) { picker.wrapScroll = value; });
        auto weekStart = firstDay.OnChange.Connect([&](const std::string& value)
        { picker.SetFirstDayOfWeek(std::chrono::weekday{unsigned(std::stoi(value))}); });
        auto closing = window.Listen([&](const LWS::AnyEvent& event)
        {
            if (!std::holds_alternative<LWS::EventCloseRequested>(event))
                return LWS::EventResponse::Unhandled;
            host.Finish(LWSUI::EditPhase::Cancel);
            platform.RequestQuit();
            return LWS::EventResponse::Unhandled;
        });
        if (!closing) throw std::runtime_error("Cannot register window close handler");
        host.Update();
        return platform.RunMessageLoop() == LWS::LoopResult::Failed ? 1 : 0;
    }
    catch (...)
    {
        return 1;
    }
}
