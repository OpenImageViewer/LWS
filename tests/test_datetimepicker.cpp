#ifdef LWS_TEST_UI
    #include <algorithm>
    #include <catch2/catch_test_macros.hpp>
    #include <LWSUI/Composites.hpp>
    #include <LWSUI/UIHost.hpp>
    #include <LWS/Platform.hpp>
    #ifdef LWS_HAS_WIN32_BACKEND
        #include <LWS/Win32/Platform.hpp>
    #endif
    #include <memory>
    #include <stdexcept>
    #include <string_view>
#include <thread>
    #include <vector>
#endif

#ifdef LWS_TEST_UI
namespace
{
    constexpr float CalendarDayRowHeight = 12.f * 1.05f * 2.4f;
    void WaitForConfigured(LWS::PlatformContext& platform, LWS::Window& window)
    {
#ifndef LWS_HAS_WIN32_BACKEND
        for (int i = 0; i < 500 && !window.IsConfigured(); ++i)
        {
            REQUIRE(platform.ProcessMessages() == LWS::LoopResult::Continue);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(window.IsConfigured());
#endif
    }
    struct DateTimePickerFixture
    {
        DateTimePickerFixture()
        {
            #ifdef LWS_HAS_WIN32_BACKEND
                REQUIRE(LWS::Win32::BootstrapProcess() == LWS::Result::Success);
                REQUIRE(platform.Init({.backend = LWS::BackendId::Win32}) == LWS::Result::Success);
            #else
                REQUIRE(platform.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
            #endif
            window = std::make_unique<LWS::Window>(platform);
            REQUIRE(window->Create({.clientSize = {480, 360}, .visible = true}) == LWS::Result::Success);
            WaitForConfigured(platform, *window);
            host = std::make_unique<LWSUI::UIHost>(*window);
            auto control = std::make_unique<LWSUI::DateTimePicker>();
            picker = control.get();
            host->SetRoot(std::move(control));
            host->Update();
        }

        LWS::PlatformContext platform;
        std::unique_ptr<LWS::Window> window;
        std::unique_ptr<LWSUI::UIHost> host;
        LWSUI::DateTimePicker* picker = nullptr;
    };
    LWSUI::Rect PopupRect(const LWSUI::DateTimePicker& picker,const LWS::Window& window)
    {
        const auto bounds = picker.Bounds();
        const auto size = window.GetClientAreaMetrics().logical;
        return {std::clamp(bounds.x, 0.f, std::max(0.f, float(size.x) - 380)),
                std::clamp(bounds.y + bounds.height, 0.f, std::max(0.f, float(size.y) - 350)), 380, 350};
    }
    LWSUI::Rect PopupRect(const DateTimePickerFixture& fixture)
    { return PopupRect(*fixture.picker,*fixture.window); }
    float TimeRowTargetX(const LWSUI::DateTimePicker& picker,LWSUI::UIHost& host,LWSUI::Rect popup,int field)
    {
        auto font=picker.Font();font.size*=1.3f;font.weight=600;
        auto formatFont=picker.Font();formatFont.size*=.85f*1.15f;formatFont.weight=600;
        const auto width=[&](std::string_view text,const LWSUI::FontSpec& spec)
        { return host.MeasureText(text,380,false,spec).width; };
        const float spacingScale=picker.Font().size/16.f;
        const float chip=width("00",font)+10*spacingScale,gap=3*spacingScale,colon=width(":",font);
        const float minute=chip+2*gap+colon,second=minute+chip+2*gap+colon;
        const float format=second+chip+gap,formatWidth=width(picker.TwelveHour()?"PM":"24H",formatFont)+14*spacingScale;
        const float start=(380-format-formatWidth)/2;
        const float offsets[]{0,minute,second,format};
        return popup.x+start+offsets[field]+(field==3?formatWidth:chip)/2;
    }
    float TimeRowTargetX(const DateTimePickerFixture& fixture,int field)
    { return TimeRowTargetX(*fixture.picker,*fixture.host,PopupRect(fixture),field); }
    struct DateTimePickerDismissFixture
    {
        DateTimePickerDismissFixture()
        {
#ifdef LWS_HAS_WIN32_BACKEND
            REQUIRE(LWS::Win32::BootstrapProcess() == LWS::Result::Success);
            REQUIRE(platform.Init({.backend = LWS::BackendId::Win32}) == LWS::Result::Success);
#else
            REQUIRE(platform.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
#endif
            window = std::make_unique<LWS::Window>(platform);
            REQUIRE(window->Create({.clientSize = {600, 500}, .visible = true}) == LWS::Result::Success);
            WaitForConfigured(platform, *window);
            host = std::make_unique<LWSUI::UIHost>(*window);
            auto content = std::make_unique<LWSUI::StackPanel>();
            picker = &content->Emplace<LWSUI::DateTimePicker>();
            outside = &content->Emplace<LWSUI::Button>("Outside control");
            host->SetRoot(std::move(content));
            host->Update();
        }

        LWS::PlatformContext platform;
        std::unique_ptr<LWS::Window> window;
        std::unique_ptr<LWSUI::UIHost> host;
        LWSUI::DateTimePicker* picker = nullptr;
        LWSUI::Button* outside = nullptr;
    };
}

TEST_CASE("DateTimePicker validates and retains its complete value", "[ui][datetimepicker]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    const year_month_day leapDay{year{2024}, February, day{29}};
    fixture.picker->SetValue(leapDay, 21, 7, 9, true);
    REQUIRE(fixture.picker->Date() == leapDay);
    REQUIRE(fixture.picker->Hour() == 21);
    REQUIRE(fixture.picker->Minute() == 7);
    REQUIRE(fixture.picker->Second() == 9);
    REQUIRE(fixture.picker->TwelveHour());

    const year_month_day invalidDate{year{2024}, February, day{30}};
    REQUIRE_THROWS_AS(fixture.picker->SetValue(invalidDate, 21, 7, 9), std::invalid_argument);
    REQUIRE_THROWS_AS(fixture.picker->SetValue({year{0}, January, day{1}}), std::invalid_argument);
    REQUIRE_THROWS_AS(fixture.picker->SetValue({year{10000}, January, day{1}}), std::invalid_argument);
    REQUIRE(fixture.picker->Date() == leapDay);
    REQUIRE(fixture.picker->Hour() == 21);
    fixture.picker->SetValue({year{2025}, January, day{1}}, 9, 0, 0, false);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
    REQUIRE((fixture.picker->Date() == year_month_day{year{2025}, January, day{1}}));
}

TEST_CASE("DateTimePicker control spacing follows its resolved font size", "[ui][datetimepicker][layout]")
{
    DateTimePickerFixture fixture;
    const auto compactHeight = fixture.picker->Measure({480, 360}).height;
    REQUIRE(compactHeight < 32);

    auto style = fixture.picker->Style();
    style.font.size = 20;
    fixture.picker->SetStyle(style);
    CHECK(fixture.picker->Measure({480, 360}).height > compactHeight);
}

TEST_CASE("DateTimePicker accepts two digit time edits in sequence", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 18, 4, 8, true);

    fixture.picker->BeginManualEdit(0);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "0"}));
    REQUIRE(fixture.picker->Hour() == 18);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "9"}));
    REQUIRE(fixture.picker->Hour() == 21);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "0"}));
    REQUIRE(fixture.picker->Minute() == 4);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "7"}));
    REQUIRE(fixture.picker->Minute() == 7);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "3"}));
    REQUIRE(fixture.picker->Second() == 8);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "2"}));
    REQUIRE(fixture.picker->Second() == 32);
}

TEST_CASE("DateTimePicker time edit arrows navigate without wrapping", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 14, 10, 20, false);
    fixture.picker->BeginManualEdit(1);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "5"}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Right}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Right}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "09"}));
    REQUIRE(fixture.picker->Hour() == 9);
    REQUIRE(fixture.picker->Minute() == 10);
    REQUIRE(fixture.picker->Second() == 20);
}

TEST_CASE("DateTimePicker edit Up and Down adjust the active time field", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 0, 59, 0, false);
    fixture.picker->BeginManualEdit(0);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Hour()==0);
    fixture.picker->BeginManualEdit(1);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Minute()==59);
    fixture.picker->wrapScroll=true;
    fixture.picker->BeginManualEdit(0);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Hour()==23);
    fixture.picker->BeginManualEdit(1);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Minute()==0);
    fixture.picker->BeginManualEdit(2);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Second()==59);
}

TEST_CASE("DateTimePicker Left moves to the previous time element", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},March,day{12}},8,9,10,true);
    fixture.picker->BeginManualEdit(1);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::Text,.text="5"}));
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::Text,.text="2"}));
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::Text,.text="1"}));
    REQUIRE(fixture.picker->Hour()==21);
    REQUIRE(fixture.picker->Minute()==9);
}

TEST_CASE("DateTimePicker Backspace removes the character before the caret", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},March,day{12}},8,9,10,true);
    fixture.picker->BeginManualEdit(1);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::Text,.text="5"}));
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Backspace}));
    REQUIRE(fixture.picker->Minute()==9);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE(fixture.picker->Minute()==9);
    fixture.picker->BeginManualEdit(0);
    REQUIRE(fixture.picker->Dispatch({.kind=LWSUI::InputKind::Text,.text="14"}));
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==14);

    fixture.picker->SetValue({year{2024},March,day{12}},8,20,30,false);
    fixture.picker->Open();fixture.host->Update();
    const auto editPopup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,1),.y=editPopup.y+286}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Text,.text="5"}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Backspace}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Hour()==7);
    REQUIRE(fixture.picker->Minute()==20);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);

    fixture.picker->SetValue({year{2024},March,day{12}},8,9,10,true);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,0),.y=popup.y+286,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Text,.text="1"}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Backspace}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Text,.text="1"}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Text,.text="4"}));
    REQUIRE(fixture.picker->Hour()==14);
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
    REQUIRE(fixture.picker->Hour()==8);
    REQUIRE(fixture.picker->TwelveHour());
}

TEST_CASE("DateTimePicker keyboard opening focuses the popup", "[ui][datetimepicker][keyboard]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},10,20,30,false);
    REQUIRE(fixture.host->Focus(fixture.picker));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Enter}));
    REQUIRE(fixture.host->HasPopup());
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Date().day()==day{17});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
    REQUIRE(fixture.picker->Date().day()==day{18});
}

TEST_CASE("DateTimePicker calendar navigation stays within years 1 through 9999", "[ui][datetimepicker][calendar]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{1},January,day{1}},10,20,30,false);
    fixture.picker->Open();fixture.host->Update();
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{1},January,day{1}}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{1},January,day{1}}));
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
    fixture.picker->SetValue({year{9999},December,day{31}},10,20,30,false);
    fixture.picker->Open();fixture.host->Update();
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Right}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{9999},December,day{31}}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{9999},December,day{31}}));
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker Up and Down adjust the focused selector value", "[ui][datetimepicker][selectors]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},January,day{1}},23,59,10,false);
    fixture.picker->Open();fixture.host->Update();
    auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+80,.y=popup.y+20}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Enter}));
    const year_month_day febFirst{year{2024},February,day{1}};
    const int febOffset=(int(weekday{sys_days{febFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(febOffset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().month()==February);

    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Enter}));
    const year_month_day feb2025{year{2025},February,day{1}};
    const int nextOffset=(int(weekday{sys_days{feb2025}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(nextOffset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().year()==year{2025});

    fixture.picker->wrapScroll=true;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,1),.y=popup.y+286,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Minute()==0);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Minute()==59);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+305,.y=popup.y+52}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==11);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker Up and Down move the focused calendar day by a week", "[ui][datetimepicker][calendar]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},10,20,30,false);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    const year_month_day aprilFirst{year{2024},April,day{1}};
    const int offset=(int(weekday{sys_days{aprilFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    const int selectedCell=offset+17;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(selectedCell%7+.5f)*popup.width/7,.y=popup.y+80+(selectedCell/7+.5f)*CalendarDayRowHeight}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Date().day()==day{11});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Date().day()==day{18});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Date().day()==day{25});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Right}));
    REQUIRE(fixture.picker->Date().day()==day{26});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Date().day()==day{25});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker calendar day navigation wraps when configured", "[ui][datetimepicker][calendar]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{30}},10,20,30,false);
    fixture.picker->wrapScroll=true;
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    const year_month_day aprilFirst{year{2024},April,day{1}};
    const int offset=(int(weekday{sys_days{aprilFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    const int cell=offset+29;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(cell%7+.5f)*popup.width/7,.y=popup.y+80+(cell/7+.5f)*CalendarDayRowHeight}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Right}));
    REQUIRE(fixture.picker->Date().month()==April);
    REQUIRE(fixture.picker->Date().day()==day{1});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Left}));
    REQUIRE(fixture.picker->Date().day()==day{30});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+(cell%7+.5f)*popup.width/7,.y=popup.y+80+(cell/7+.5f)*CalendarDayRowHeight,.wheel=4}));
    REQUIRE(fixture.picker->Date().day()==day{29});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker time selector columns follow Tab order", "[ui][datetimepicker][selectors]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},8,20,30,false);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,0),.y=popup.y+286,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Tab}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Minute()==19);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Tab}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Second()==29);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Tab}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==20);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Tab,.shift=true}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Second()==28);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker header arrows repeat while held", "[ui][datetimepicker][repeat]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    // Use short repeat intervals but leave enough time for timer messages on a busy CI worker.
    auto repeatTheme = fixture.host->Style();
    repeatTheme.repeatDelayMs = 50;
    repeatTheme.repeatIntervalMs = 50;
    fixture.host->SetTheme(repeatTheme);
    fixture.picker->SetValue({year{2024},January,day{1}},8,9,10,false);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    const float x=popup.x+330,y=popup.y+20;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=x,.y=y}));
    const auto deadline=steady_clock::now()+milliseconds(1500);
    while(steady_clock::now()<deadline)
    {
        std::ignore=fixture.platform.ProcessMessages();
        // Down is routed directly through UIHost, so keep the simulated held
        // pointer over the arrow while native timer messages are dispatched.
        std::ignore=fixture.host->Route({.kind=LWSUI::InputKind::Move,.x=x,.y=y});
        std::this_thread::sleep_for(milliseconds(2));
    }
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Up,.x=x,.y=y}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+350,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().year()>year{2025});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker selector scrolling wraps years, months, and time values", "[ui][datetimepicker][scroll]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->wrapScroll=true;
    fixture.picker->SetValue({year{1}, January, day{1}}, 23, 59, 59, false);
    fixture.picker->Open();fixture.host->Update();
    auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+80,.y=popup.y+20}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+80,.y=popup.y+100,.wheel=1}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+70,.y=popup.y+260}));
    const year_month_day decemberFirst{year{1},December,day{1}};
    const int decemberOffset=(int(weekday{sys_days{decemberFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(decemberOffset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().month()==December);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);

    fixture.picker->SetValue({year{1}, January, day{1}}, 23, 59, 59, false);
    fixture.picker->Open();fixture.host->Update();popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+230,.y=popup.y+100,.wheel=1}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+250,.y=popup.y+266}));
    const year_month_day firstOfYear{year{9999},January,day{1}};
    const int yearOffset=(int(weekday{sys_days{firstOfYear}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(yearOffset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().year()==year{9999});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);

    fixture.picker->Open();fixture.host->Update();popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,0),.y=popup.y+286,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+40,.y=popup.y+50,.wheel=-1}));
    REQUIRE(fixture.picker->Hour()==0);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+140,.y=popup.y+50,.wheel=-1}));
    REQUIRE(fixture.picker->Minute()==0);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker year edit uses Up and Down with optional wrapping", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{1}, January, day{1}}, 8, 9, 10, false);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Date().year()==year{1});
    fixture.picker->wrapScroll=true;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Up}));
    REQUIRE(fixture.picker->Date().year()==year{9999});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Down}));
    REQUIRE(fixture.picker->Date().year()==year{1});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker time edit wheel changes the field under the pointer", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 21, 30, 30, true);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,0),.y=popup.y+286}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=TimeRowTargetX(fixture,0),.y=popup.y+286,.wheel=1}));
    REQUIRE(fixture.picker->Hour()==20);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=TimeRowTargetX(fixture,1),.y=popup.y+286,.wheel=-1}));
    REQUIRE(fixture.picker->Minute()==31);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=TimeRowTargetX(fixture,2),.y=popup.y+286,.wheel=1}));
    REQUIRE(fixture.picker->Second()==29);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Text,.text="42"}));
    REQUIRE(fixture.picker->Second()==42);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker edit wheel accelerates repeated adjustments", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 12, 20, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup=PopupRect(fixture);
    const float x=TimeRowTargetX(fixture,1),y=popup.y+286;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(fixture,1),.y=y}));
    for(int i=0;i<4;++i)
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=x,.y=y,.wheel=-1}));
    REQUIRE(fixture.picker->Minute()==25);
    const float hourX=TimeRowTargetX(fixture,0);
    for(int i=0;i<4;++i)
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=hourX,.y=y,.wheel=-1}));
    REQUIRE(fixture.picker->Hour()==16);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker wheel works over the main date and time fields", "[ui][datetimepicker][scroll]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->wrapScroll=true;
    fixture.picker->SetValue({year{2024},April,day{30}},23,59,10,false);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=TimeRowTargetX(fixture,0),.y=popup.y+286,.wheel=-1}));
    REQUIRE(fixture.picker->Hour()==0);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=TimeRowTargetX(fixture,1),.y=popup.y+286,.wheel=-1}));
    REQUIRE(fixture.picker->Minute()==0);

    const year_month_day aprilFirst{year{2024},April,day{1}};
    const int aprilOffset=(int(weekday{sys_days{aprilFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    const int april30Cell=aprilOffset+29;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+(april30Cell%7+.5f)*popup.width/7,.y=popup.y+80+(april30Cell/7)*CalendarDayRowHeight+CalendarDayRowHeight/2,.wheel=1}));
    REQUIRE(fixture.picker->Date().day()==day{29});
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+(aprilOffset+.5f)*popup.width/7,.y=popup.y+95,.wheel=1}));
    REQUIRE(fixture.picker->Date().day()==day{28});

    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+80,.y=popup.y+20,.wheel=-1}));
    const year_month_day mayFirst{year{2024},May,day{1}};
    const int mayOffset=(int(weekday{sys_days{mayFirst}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(mayOffset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().month()==May);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+230,.y=popup.y+20,.wheel=-1}));
    const year_month_day may2025{year{2025},May,day{1}};
    const int may2025Offset=(int(weekday{sys_days{may2025}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+(may2025Offset+.5f)*popup.width/7,.y=popup.y+95}));
    REQUIRE(fixture.picker->Date().year()==year{2025});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker year edit wheel applies immediately and preserves a valid date", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, February, day{29}}, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup=PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+230,.y=popup.y+20,.wheel=1}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{2023},February,day{28}}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Enter}));
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker day wheel still works while the year header is focused", "[ui][datetimepicker][scroll]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}});
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);

    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Wheel,.x=popup.x+25,.y=popup.y+95,.wheel=1}));
    CHECK(fixture.picker->Date().day() == day{17});
}

TEST_CASE("DateTimePicker popup advances time editing across fields", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 18, 4, 8, true);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = TimeRowTargetX(fixture,0), .y = popup.y + 286}));
    for (const char digit : std::string_view{"090732"})
        REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Text, .text = std::string(1, digit)}));
    REQUIRE(fixture.picker->Hour() == 21);
    REQUIRE(fixture.picker->Minute() == 7);
    REQUIRE(fixture.picker->Second() == 32);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker Enter ends time field editing", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, March, day{12}}, 14, 4, 8, false);
    fixture.picker->BeginManualEdit(0);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "09"}));
    REQUIRE(fixture.picker->Hour() == 9);
    REQUIRE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::NumpadEnter}));
    REQUIRE_FALSE(fixture.picker->Dispatch({.kind = LWSUI::InputKind::Text, .text = "07"}));
    REQUIRE(fixture.picker->Minute() == 4);
}

TEST_CASE("DateTimePicker accepts Numpad Enter to commit an edited year", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}}, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = 230, .y = 30}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Text, .text = "2025"}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::NumpadEnter}));
    REQUIRE(fixture.picker->Date().year() == year{2025});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker year selector header enters edit mode on a single click", "[ui][datetimepicker][edit]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}}, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = popup.x + 230, .y = popup.y + 20, .clickCount = 2}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = popup.x + 230, .y = popup.y + 20}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Text, .text = "2025"}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Backspace}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Text, .text = "6"}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Enter}));
    REQUIRE(fixture.picker->Date().year() == year{2026});
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker month and year selectors apply on Enter and Numpad Enter", "[ui][datetimepicker][selectors]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}}, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    const auto click = [&](float x, float y, unsigned count = 1)
    {
        REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y, .clickCount = count}));
        REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Up, .x = x, .y = y, .clickCount = count}));
    };
    const auto selectFirstOfMonth = [&](int yearValue, unsigned monthValue)
    {
        const year_month_day first{year{yearValue}, month{monthValue}, day{1}};
        const int offset=(int(weekday{sys_days{first}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
        const float x=popup.x+(offset+.5f)*popup.width/7, y=popup.y+95;
        click(x,y);
    };

    click(popup.x + 80, popup.y + 20);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Wheel, .x = popup.x + 80, .y = popup.y + 100, .wheel = 1}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::NumpadEnter}));
    REQUIRE((fixture.picker->Date() == year_month_day{year{2024}, April, day{18}}));
    selectFirstOfMonth(2024, 3);
    REQUIRE((fixture.picker->Date() == year_month_day{year{2024}, March, day{1}}));

    click(popup.x + 230, popup.y + 20, 2);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Wheel, .x = popup.x + 230, .y = popup.y + 100, .wheel = 1}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Enter}));
    REQUIRE((fixture.picker->Date() == year_month_day{year{2024}, March, day{1}}));
    selectFirstOfMonth(2023, 3);
    REQUIRE((fixture.picker->Date() == year_month_day{year{2023}, March, day{1}}));
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker week start changes calendar columns", "[ui][datetimepicker][calendar]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2025}, May, day{18}}, 8, 9, 10, false);
    fixture.picker->SetFirstDayOfWeek(weekday{0});
    REQUIRE(fixture.picker->FirstDayOfWeek() == weekday{0});
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    const int offset=weekday{sys_days{year_month_day{year{2025}, May, day{1}}}}.c_encoding();
    const float x=popup.x+(offset+.5f)*popup.width/7, y=popup.y+95;
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y}));
    REQUIRE((fixture.picker->Date() == year_month_day{year{2025}, May, day{1}}));
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker format click events toggle without opening the selector", "[ui][datetimepicker][time]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}}, 14, 30, 0, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    const float x = TimeRowTargetX(fixture,3);
    const float y = popup.y + 282;
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y, .clickCount = 2}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Up, .x = x, .y = y, .clickCount = 2}));
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour() == 2);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y, .clickCount = 1}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Up, .x = x, .y = y, .clickCount = 1}));
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour() == 14);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = popup.x + 60, .y = popup.y + 252}));
    REQUIRE(fixture.picker->Hour() == 14);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());
}

TEST_CASE("DateTimePicker format changes preserve midnight, noon, and afternoon hours", "[ui][datetimepicker][time]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},0,0,0,false);
    fixture.picker->Open();fixture.host->Update();
    const auto toggleFormat=[&]
    {
        const auto popup=PopupRect(fixture);
        const float x=TimeRowTargetX(fixture,3),y=popup.y+286;
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=x,.y=y}));
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Up,.x=x,.y=y}));
    };

    toggleFormat();
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==0);
    toggleFormat();
    REQUIRE(fixture.picker->Hour()==12);
    toggleFormat();
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==12);

    fixture.picker->SetValue({year{2024},April,day{18}},12,0,0,false);
    toggleFormat();
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==0);
    toggleFormat();
    REQUIRE(fixture.picker->Hour()==12);
    toggleFormat();
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==12);
    fixture.picker->SetValue({year{2024},April,day{18}},21,0,0,false);
    toggleFormat();
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==9);
    toggleFormat();
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==21);
    toggleFormat();
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour()==21);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker format selector converts AM and PM to 24-hour values", "[ui][datetimepicker][time]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024}, April, day{18}}, 21, 0, 0, false);
    fixture.picker->Open();
    fixture.host->Update();
    const auto popup = PopupRect(fixture);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = TimeRowTargetX(fixture, 0),
                                 .y = popup.y + 286, .clickCount = 2}));
    const auto selectFormat = [&](int row)
    {
        REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = popup.x + popup.width * 3.5f / 4,
                                     .y = popup.y + 38 + row * 28 + 14}));
    };
    selectFormat(1);
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour() == 9);
    selectFormat(2);
    REQUIRE(fixture.picker->Hour() == 21);
    selectFormat(0);
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(fixture.picker->Hour() == 21);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
}

TEST_CASE("DateTimePicker time selector Escape restores its opening value after focus moves", "[ui][datetimepicker][popup]")
{
    DateTimePickerDismissFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},21,30,30,true);
    fixture.picker->Open();fixture.host->Update();
    const auto popup=PopupRect(*fixture.picker,*fixture.window);
    const float minuteX=TimeRowTargetX(*fixture.picker,*fixture.host,popup,1);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(*fixture.picker,*fixture.host,popup,0),.y=popup.y+282,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=minuteX,.y=popup.y+38+4*28+14}));
    REQUIRE(fixture.picker->Minute()==31);
    const float optionX=popup.x+popup.width*1.5f/4;
    const float nextMinuteY=popup.y+38+5*28+14;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=optionX,.y=nextMinuteY}));
    REQUIRE(fixture.picker->Minute()==32);
    REQUIRE(fixture.host->Focus(fixture.outside));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE(fixture.host->HasPopup());
    REQUIRE(fixture.picker->Hour()==21);
    REQUIRE(fixture.picker->Minute()==30);
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());
}

TEST_CASE("DateTimePicker restores focus to the external popup owner", "[ui][datetimepicker][popup]")
{
    DateTimePickerDismissFixture fixture;
    fixture.host->Update();
    REQUIRE(fixture.host->Focus(fixture.outside));
    fixture.picker->OpenAt(*fixture.outside,fixture.outside->Bounds());
    fixture.host->Update();
    REQUIRE(fixture.host->HasPopup());
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());
    REQUIRE(fixture.host->IsFocused(*fixture.outside));
}

TEST_CASE("DateTimePicker keeps an owner popup open while focus stays in its subtree", "[ui][datetimepicker][popup]")
{
    DateTimePickerFixture fixture;
    auto root=std::make_unique<LWSUI::StackPanel>();
    auto& picker=root->Emplace<LWSUI::DateTimePicker>();
    auto& owner=root->Emplace<LWSUI::StackPanel>();
    auto& child=owner.Emplace<LWSUI::Button>("Owner child");
    fixture.host->SetRoot(std::move(root));
    fixture.host->Update();
    picker.closeOnFocusLoss=true;
    picker.OpenAt(owner,owner.Bounds());
    fixture.host->Update();
    REQUIRE(fixture.host->Focus(&child));
    REQUIRE(fixture.host->HasPopup());
    picker.ClosePopups(LWSUI::EditPhase::Cancel);
}

TEST_CASE("DateTimePicker outside-click and focus-loss dismissal are configurable", "[ui][datetimepicker][popup]")
{
    DateTimePickerDismissFixture fixture;
    using namespace std::chrono;
    const year_month_day opening{year{2024}, April, day{18}};
    const year_month_day changed{year{2025}, May, day{19}};
    int clicks = 0;
    auto click = fixture.outside->OnClick.Connect([&] { ++clicks; });

    fixture.picker->SetValue(opening, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    REQUIRE(fixture.host->Focus(fixture.outside));
    REQUIRE(fixture.host->HasPopup());
    const auto b = fixture.outside->Bounds();
    const float x = b.x + b.width - 8, y = b.y + b.height / 2;
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Up, .x = x, .y = y}));
    REQUIRE(clicks == 1);
    REQUIRE(fixture.host->HasPopup());
    fixture.picker->ClosePopups(LWSUI::EditPhase::Cancel);

    fixture.picker->closeOnFocusLoss = true;
    fixture.picker->SetValue(opening, 8, 9, 10, false);
    fixture.picker->Open();
    fixture.host->Update();
    fixture.picker->SetValue(changed, 17, 18, 19, true);
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Down, .x = x, .y = y}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::Up, .x = x, .y = y}));
    REQUIRE(clicks == 2);
    REQUIRE_FALSE(fixture.host->HasPopup());
    REQUIRE(fixture.picker->Date() == opening);
    REQUIRE(fixture.picker->Hour() == 8);
    REQUIRE_FALSE(fixture.picker->TwelveHour());

    fixture.picker->Open();
    fixture.host->Update();
    fixture.picker->SetValue(changed, 17, 18, 19, true);
    REQUIRE(fixture.host->Focus(fixture.picker));
    REQUIRE(fixture.host->Focus(fixture.outside));
    REQUIRE_FALSE(fixture.host->HasPopup());
    REQUIRE(fixture.picker->Date() == opening);
}

TEST_CASE("DateTimePicker outside clicks dismiss visible selectors", "[ui][datetimepicker][popup]")
{
    DateTimePickerDismissFixture fixture;
    using namespace std::chrono;
    fixture.picker->SetValue({year{2024},April,day{18}},14,30,30,true);
    int clicks=0;
    auto click=fixture.outside->OnClick.Connect([&]{++clicks;});
    const auto outside=fixture.outside->Bounds();
    const float outsideX=outside.x+outside.width-8,outsideY=outside.y+outside.height/2;
    const auto outsideClick=[&]
    {
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=outsideX,.y=outsideY}));
        REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Up,.x=outsideX,.y=outsideY}));
        REQUIRE(fixture.host->HasPopup());
    };
    const auto popup=PopupRect(*fixture.picker,*fixture.window);

    fixture.picker->Open();fixture.host->Update();
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+80,.y=popup.y+20}));
    outsideClick();
    REQUIRE(clicks==1);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());

    fixture.picker->Open();fixture.host->Update();
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=popup.x+230,.y=popup.y+20,.clickCount=2}));
    outsideClick();
    REQUIRE(clicks==2);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());

    fixture.picker->Open();fixture.host->Update();
    const float minuteX=TimeRowTargetX(*fixture.picker,*fixture.host,popup,1);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=TimeRowTargetX(*fixture.picker,*fixture.host,popup,0),.y=popup.y+282,.clickCount=2}));
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=minuteX,.y=popup.y+38+4*28+14}));
    REQUIRE(fixture.picker->Minute()==31);
    outsideClick();
    REQUIRE(clicks==3);
    REQUIRE(fixture.picker->Minute()==30);
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::KeyDown,.key=LWS::KeyCode::Escape}));
    REQUIRE_FALSE(fixture.host->HasPopup());
}

TEST_CASE("DateTimePicker Escape cancels and OK commits the opening value", "[ui][datetimepicker][popup]")
{
    DateTimePickerFixture fixture;
    using namespace std::chrono;
    const year_month_day openingDate{year{2024}, April, day{18}};
    const year_month_day changedDate{year{2025}, May, day{19}};
    fixture.picker->SetValue(openingDate, 8, 9, 10, false);
    std::vector<LWSUI::EditPhase> phases;
    auto edit = fixture.picker->OnEdit.Connect([&](LWSUI::EditPhase phase) { phases.push_back(phase); });

    fixture.picker->Open();fixture.host->Update();
    const int offset=(int(weekday{sys_days{year{2024}/April/1}}.c_encoding())-int(fixture.picker->FirstDayOfWeek().c_encoding())+7)%7;
    const int position=offset+19;
    const auto popup=PopupRect(fixture);
    const float dayX=popup.x+(position%7+.5f)*popup.width/7;
    const float dayY=popup.y+80+(position/7)*CalendarDayRowHeight+CalendarDayRowHeight/2;
    REQUIRE(fixture.host->Route({.kind=LWSUI::InputKind::Down,.x=dayX,.y=dayY}));
    REQUIRE((fixture.picker->Date()==year_month_day{year{2024},April,day{20}}));
    REQUIRE(fixture.host->Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Escape}));
    REQUIRE(fixture.picker->Date() == openingDate);
    REQUIRE(fixture.picker->Hour() == 8);
    REQUIRE_FALSE(fixture.picker->TwelveHour());
    REQUIRE(phases.back() == LWSUI::EditPhase::Cancel);

    fixture.picker->Open();
    fixture.picker->SetValue(changedDate, 17, 18, 19, true);
    fixture.picker->ClosePopups(LWSUI::EditPhase::Commit);
    REQUIRE(fixture.picker->Date() == changedDate);
    REQUIRE(fixture.picker->Hour() == 17);
    REQUIRE(fixture.picker->TwelveHour());
    REQUIRE(phases.back() == LWSUI::EditPhase::Commit);
}
#endif
