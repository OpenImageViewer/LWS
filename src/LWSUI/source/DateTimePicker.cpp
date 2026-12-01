#if defined(__linux__) && !defined(_GNU_SOURCE)
    #define _GNU_SOURCE 1
#endif
#if defined(__linux__)
    #include <features.h>
#endif
#include <LWSUI/Composites.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <chrono>
#include <ctime>
#include <string>
#include <string_view>
#include <LWS/Platform.hpp>
#if defined(_WIN32)
    #include <windows.h>
#elif defined(__GLIBC__)
    #include <langinfo.h>
    #include <locale.h>
#endif

namespace LWSUI
{
    namespace
    {
        constexpr std::array<const char*, 12> months{"January", "February", "March", "April", "May", "June",
                                                      "July", "August", "September", "October", "November", "December"};
        int DigitsValue(std::string_view digits)
        {
            int value = 0;
            for (char digit : digits)
                value = value * 10 + (digit - '0');
            return value;
        }
        std::tm LocalNow()
        {
            const std::time_t now=std::time(nullptr);
            std::tm result{};
#if defined(_WIN32)
            localtime_s(&result,&now);
#else
            localtime_r(&now,&result);
#endif
            return result;
        }
        std::chrono::weekday SystemFirstDayOfWeek()
        {
#if defined(_WIN32)
            DWORD firstDay = 0;
            if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER,
                                reinterpret_cast<LPWSTR>(&firstDay), sizeof(firstDay) / sizeof(wchar_t)))
                return std::chrono::weekday{unsigned((firstDay + 1) % 7)};
#elif defined(__GLIBC__)
            if (locale_t locale = newlocale(LC_TIME_MASK, "", nullptr))
            {
                const auto firstDay = *reinterpret_cast<const unsigned char*>(nl_langinfo_l(_NL_TIME_FIRST_WEEKDAY, locale));
                freelocale(locale);
                if (firstDay >= 1 && firstDay <= 7) return std::chrono::weekday{unsigned(firstDay - 1)};
            }
#endif
            return std::chrono::weekday{1};
        }
    }
    bool DateTimePicker::SetTypedTimeValue(int column,int value)
    {
        if(column==0)
        {
            const bool switchedTo24Hour=twelveHour_&&value>13;
            if(switchedTo24Hour){twelveHour_=false;hour_=value%24;}
            else hour_=twelveHour_?value%12+(hour_>=12?12:0):value%24;
            return switchedTo24Hour;
        }
        if(column==1)minute_=value%60;
        else second_=value%60;
        return false;
    }
    bool DateTimePicker::InputTimeDigit(char ch)
    {
        if(ch<'0'||ch>'9')return false;
        editCleared_=false;
        if(!editDigits_.empty()&&editCaretPosition_==0)editDigits_[0]=ch;
        else editDigits_+=ch;
        editCaretPosition_=1;
        if(editDigits_.size()!=2)return false;

        const bool switchedTo24Hour=SetTypedTimeValue(editColumn_,DigitsValue(editDigits_));
        editDigits_.clear();editCleared_=false;editCaretPosition_=1;
        if(editColumn_<2)++editColumn_;else manualEdit_=false;
        return switchedTo24Hour;
    }
    class DateTimePopup final : public Control
    {
            static constexpr float MonthPanelX = 32, MonthPanelY = 50, MonthPanelWidth = 200, MonthPanelHeight = 250;
            static constexpr float YearPanelX = 180, YearPanelY = 50, YearPanelWidth = 160, YearPanelHeight = 250;
          public:
            DateTimePopup(DateTimePicker& picker) : picker(picker), yearValue(int(picker.Date().year())), monthValue(int(unsigned(picker.Date().month())))
            {
                scroll[0] = std::clamp((picker.TwelveHour() ? (picker.Hour() % 12) : picker.Hour()) - 3, 0, (picker.TwelveHour() ? 11 : 23) - 6);
                scroll[1] = std::clamp(picker.Minute() - 3, 0, 53);
                scroll[2] = std::clamp(picker.Second() - 3, 0, 53);
                yearScroll = std::clamp(yearValue - 4, 0, 9992);
            }
            bool YearEditing() const { return yearEditMode; }
            void OnDetach() override { StopArrowRepeat();arrowTimer_.reset(); }
          protected:
            Size OnMeasure(Size) override { return {380, 350}; }
            bool Focusable() const override { return true; }
            bool OnPreviewInput(const Input& input) override
            {
                if(input.kind==InputKind::Down&&!Bounds().Contains(input.x,input.y))
                {
                    if(picker.closeOnFocusLoss)Host()->ClosePopup(EditPhase::Cancel);
                    else DismissSelector();
                }
                return false;
            }
            void OnRender(Canvas& c) override
            {
                auto b = Bounds(); const auto& s = Style();
                const auto now=LocalNow();
                const LLUtils::Color hoverHighlight{uint32_t{0xc9e8caff}};
                const LLUtils::Color currentHighlight{uint32_t{0xffd99cff}};
                c.Fill(b.x, b.y, b.width, b.height, s.surface);
                c.StrokeRoundedRect(b.x + .5f, b.y + .5f, b.width - 1, b.height - 1, CornerRadius(), s.borderWidth, s.line);
                auto text = [&](std::string v, float x, float y, float w, float h, LLUtils::Color color)
                    { c.CenteredText(v, x, y, w, h, color, Font()); };
                auto prominentText = [&](std::string v, float x, float y, float w, float h, LLUtils::Color color)
                {
                    auto font = Font();
                    font.size *= 1.12f;
                    c.CenteredText(v, x, y, w, h, color, font);
                };
                if(Hover(0,8,32,32))c.FillRoundedRect(b.x+2,b.y+8,32,32,5,hoverHighlight);
                c.FillRoundedRect(b.x+32,b.y+8,100,32,5,monthMode?s.accent:Hover(32,8,100,32)?hoverHighlight:s.selectedRow);
                if(Hover(132,8,28,32))c.FillRoundedRect(b.x+132,b.y+8,28,32,5,hoverHighlight);
                if(Hover(168,8,28,32))c.FillRoundedRect(b.x+168,b.y+8,28,32,5,hoverHighlight);
                c.FillRoundedRect(b.x+196,b.y+8,128,32,5,yearMode?s.accent:Hover(196,8,128,32)?hoverHighlight:s.selectedRow);
                if(Hover(324,8,32,32))c.FillRoundedRect(b.x+324,b.y+8,32,32,5,hoverHighlight);
                text("‹", b.x+4, b.y, 28, 48, s.muted); prominentText(months[monthValue-1], b.x+32, b.y, 100, 48, monthMode?s.surface:s.accent);
                text("›", b.x+132, b.y, 28, 48, s.muted); text("‹", b.x+168, b.y, 28, 48, s.muted);
                const std::string yearText=yearEditMode&&!yearDigits.empty()?yearDigits:std::to_string(yearValue);
                if(yearEditMode&&yearDigits.empty())
                {
                    const float selectionWidth=Host()->MeasureText(yearText,128,false,Font()).width+4;
                    c.FillRoundedRect(b.x+260-selectionWidth/2,b.y+9,selectionWidth,30,3,s.accent);
                }
                prominentText(yearText,b.x+196,b.y,128,48,yearMode||(yearEditMode&&yearDigits.empty())?s.surface:s.accent);
                text("›", b.x+324, b.y, 28, 48, s.muted);
                c.Line(b.x,b.y+48,b.x+b.width,b.y+48,1,s.line);
                // Month/year panels cover this part of the parent view. Avoid
                // drawing the parent's time divider through the child layer.
                if(!monthMode&&!yearMode)c.Line(b.x,b.y+270,b.x+b.width,b.y+270,1,s.line);
                if (monthMode)
                {
                    const float px=b.x+MonthPanelX, py=b.y+MonthPanelY;
                    const int currentMonth=now.tm_year+1900==yearValue?now.tm_mon+1:0;
                    c.Fill(px,py,MonthPanelWidth,MonthPanelHeight,s.surface);
                    c.StrokeRoundedRect(px+.5f,py+.5f,MonthPanelWidth-1,MonthPanelHeight-1,3,s.borderWidth,s.line);
                    for(int row=0;row<6;++row){int monthIndex=monthScroll+row;if(monthIndex>=int(months.size()))continue;bool selected=monthIndex+1==monthValue;bool current=monthIndex+1==currentMonth;float y=py+4+row*40;if(selected)c.FillRoundedRect(px+6,y+2,MonthPanelWidth-38,34,4,s.accent);else if(Hover(MonthPanelX+6,MonthPanelY+6+row*40,MonthPanelWidth-38,34))c.FillRoundedRect(px+6,y+2,MonthPanelWidth-38,34,4,hoverHighlight);else if(current)c.FillRoundedRect(px+9,y+5,MonthPanelWidth-44,28,4,currentHighlight);prominentText(std::to_string(monthIndex+1)+"  "+months[monthIndex],px+12,y,MonthPanelWidth-50,38,selected?s.surface:s.foreground);}
                    DrawScrollbar(c,px+MonthPanelWidth-22,py+6,8,240,6,12,monthScroll,s);
                }
                else if (yearMode)
                {
                    const float px=b.x+YearPanelX, py=b.y+YearPanelY;
                    const int currentYear=now.tm_year+1900;
                    c.Fill(px,py,YearPanelWidth,YearPanelHeight,s.surface);
                    c.StrokeRoundedRect(px+.5f,py+.5f,YearPanelWidth-1,YearPanelHeight-1,3,s.borderWidth,s.line);
                    for(int i=0;i<7;++i){int year=yearScroll+i+1;bool selected=year==yearValue;bool current=year==currentYear;float y=py+8+i*32;if(selected)c.FillRoundedRect(px+6,y+2,YearPanelWidth-38,28,4,s.accent);else if(Hover(YearPanelX+6,YearPanelY+10+i*32,YearPanelWidth-38,28))c.FillRoundedRect(px+6,y+2,YearPanelWidth-38,28,4,hoverHighlight);else if(current)c.FillRoundedRect(px+9,y+5,YearPanelWidth-44,22,4,currentHighlight);prominentText(std::to_string(year),px+10,y,YearPanelWidth-50,32,selected?s.surface:s.foreground);}
                    DrawScrollbar(c,px+YearPanelWidth-22,py+14,8,224,7,9999,yearScroll,s);
                }
                else
                {
                    const float dayRowHeight = CalendarDayRowHeight();
                    constexpr const char* weekdays[] = {"Su","Mo","Tu","We","Th","Fr","Sa"};
                    const int weekStart=int(picker.FirstDayOfWeek().c_encoding());
                    for(int col=0;col<7;++col) text(weekdays[(weekStart+col)%7],b.x+col*b.width/7,b.y+54,b.width/7,26,s.muted);
                    using namespace std::chrono;
                    year_month_day first{std::chrono::year{yearValue}, std::chrono::month{unsigned(monthValue)}, day{1}};
                    int offset=(int(weekday{sys_days{first}}.c_encoding())-weekStart+7)%7;
                    int count=int(unsigned(year_month_day_last{std::chrono::year{yearValue},month_day_last{std::chrono::month{unsigned(monthValue)}}}.day()));
                    auto today=year_month_day{std::chrono::year{now.tm_year+1900},std::chrono::month{unsigned(now.tm_mon+1)},day{unsigned(now.tm_mday)}};
                    auto dayFont = Font();
                    dayFont.size *= 1.05f;
                    for(int i=0;i<42;++i){int d=i-offset+1; if(d<1||d>count)continue; float x=b.x+(i%7)*b.width/7,y=b.y+80+(i/7)*dayRowHeight; bool selected=int(picker.Date().year())==yearValue&&unsigned(picker.Date().month())==unsigned(monthValue)&&unsigned(picker.Date().day())==unsigned(d);bool current=int(today.year())==yearValue&&unsigned(today.month())==unsigned(monthValue)&&unsigned(today.day())==unsigned(d);if(selected)c.FillRoundedRect(x+6,y+2,b.width/7-12,dayRowHeight-4,4,s.accent);else if(Hover(x-b.x,y-b.y,b.width/7,dayRowHeight))c.FillRoundedRect(x+6,y+2,b.width/7-12,dayRowHeight-4,4,hoverHighlight);else if(current)c.FillRoundedRect(x+9,y+5,b.width/7-18,dayRowHeight-10,9,currentHighlight);c.CenteredText(std::to_string(d),x,y,b.width/7,dayRowHeight,selected?s.surface:s.foreground,dayFont);}
                }
                if(timeMode){DrawTimeColumns(c,now);DrawTimeButtons(c);}
                if(!monthMode&&!yearMode)
                {
                    const auto time=TimeRow();
                    const float y=b.y+270;
                    const float x=b.x+time.start;
                    for(float fieldX:{x,x+time.minuteX,x+time.secondX})
                        c.FillRoundedRect(fieldX,y+4,time.hourWidth,32,6,s.selectedRow);
                    for(int field=0;field<3;++field){const float fieldX=x+(field==0?0:field==1?time.minuteX:time.secondX);if(Hover(fieldX-b.x,y-b.y,time.hourWidth,40))c.FillRoundedRect(fieldX,y+4,time.hourWidth,32,6,hoverHighlight);}
                    if(picker.manualEdit_)
                    {
                        const float fieldX=x+(picker.editColumn_==0?0:picker.editColumn_==1?time.minuteX:time.secondX);
                        c.FillRoundedRect(fieldX,y+2,time.hourWidth,36,6,s.accent);
                    }
                    c.FillRoundedRect(x+time.formatX,y+6,time.formatWidth,28,6,Hover(x+time.formatX-b.x,y-b.y,time.formatWidth,40)?hoverHighlight:s.selectedOption);
                    const auto fieldText=[&](int field,const std::string& value)
                    {
                        if(!picker.manualEdit_||picker.editColumn_!=field)return value;
                        if(picker.editCleared_)return std::string{};
                        if(picker.editDigits_.empty())return value;
                        return picker.editDigits_;
                    };
                    const auto fieldColor=[&](int field)
                    { return picker.manualEdit_&&picker.editColumn_==field?s.surface:s.foreground; };
                    c.CenteredText(fieldText(0,time.hour),x,y,time.hourWidth,40,fieldColor(0),time.font);
                    c.CenteredText(":",x+time.hourWidth+time.gap,y,time.colonWidth,40,s.muted,time.font);
                    c.CenteredText(fieldText(1,time.minute),x+time.minuteX,y,time.minuteWidth,40,fieldColor(1),time.font);
                    c.CenteredText(":",x+time.minuteX+time.minuteWidth+time.gap,y,time.colonWidth,40,s.muted,time.font);
                    c.CenteredText(fieldText(2,time.second),x+time.secondX,y,time.secondWidth,40,fieldColor(2),time.font);
                    if(picker.manualEdit_&&!picker.editDigits_.empty())
                    {
                        const float fieldX=x+(picker.editColumn_==0?0:picker.editColumn_==1?time.minuteX:time.secondX);
                        const float textWidth=TextWidth(picker.editDigits_,time.font);
                        const float left=fieldX+(time.hourWidth-textWidth)/2;
                        const float caretX=left+(picker.editCaretPosition_?textWidth:0);
                        c.Line(caretX,y+9,caretX,y+31,2,s.surface);
                    }
                    auto formatFont = time.formatFont;
                    formatFont.size *= 1.15f;
                    c.CenteredText(time.format,x+time.formatX,y,time.formatWidth,40,s.accent,formatFont);
                }
                c.Line(b.x,b.y+310,b.x+b.width,b.y+310,1,s.line);
                c.FillRoundedRect(b.x+8,b.y+315,80,30,5,s.selectedRow);
                c.StrokeRoundedRect(b.x+250.5f,b.y+315.5f,64,29,5,s.borderWidth,s.line);
                c.FillRoundedRect(b.x+320,b.y+315,52,30,5,s.accent);
                prominentText("Today",b.x+8,b.y+312,80,36,s.accent); text("Cancel",b.x+250,b.y+312,65,36,s.foreground); text("OK",b.x+320,b.y+312,54,36,s.surface);
            }
            bool OnInput(const Input& e) override
            {
                using namespace std::chrono;
                auto b=Bounds();
                if(e.kind==InputKind::Move)
                {
                    SetHover(e.x-b.x,e.y-b.y);
                    if(arrowRepeating_){arrowPointerInside_=IsArrow(e.x-b.x,e.y-b.y);Invalidate();return true;}
                    if(dragging){SetDraggedScroll(e.y-b.y);Invalidate();return true;}
                    Invalidate();
                    return true;
                }
                if((e.kind==InputKind::Up||e.kind==InputKind::Cancel)&&arrowRepeating_){StopArrowRepeat();return true;}
                if((e.kind==InputKind::Up||e.kind==InputKind::Cancel)&&dragging){dragging=false;ReleaseCapture();return true;}
                if(e.kind==InputKind::Wheel)
                {
                    SetHover(e.x-b.x,e.y-b.y);
                    const int direction=e.wheel>0?1:-1;
                    if(monthMode){int index=monthValue-1;ScrollSelection(index,monthScroll,0,11,6,direction);monthValue=index+1;}
                    else if(yearEditMode&&e.y-b.y>=0&&e.y-b.y<48&&e.x-b.x>=196&&e.x-b.x<324)
                    {
                        const int steps=AcceleratedSteps(3,8);
                        int year=yearValue-1;
                        for(int i=0;i<steps;++i)ScrollSelection(year,yearScroll,0,9998,7,direction);
                        yearDigits.clear();SetYear(year+1);
                    }
                    else if(yearMode){int steps=AcceleratedSteps(3,8);for(int i=0;i<steps;++i){int index=yearValue-1;ScrollSelection(index,yearScroll,0,9998,7,direction);yearValue=index+1;}}
                    else if(!timeMode&&!monthMode&&!yearMode&&!yearEditMode&&e.y-b.y>=272&&e.y-b.y<310)
                    {
                        const auto row=TimeRow();
                        const int column=TimeFieldAt(row,e.x-b.x);
                        if(column>=0)
                        {
                            if(picker.manualEdit_){picker.editColumn_=column;picker.editDigits_.clear();picker.editCleared_=false;picker.editCaretPosition_=1;}
                            int value=TimeIndex(column);
                            // Hour changes stay one step; acceleration is reserved for minutes and seconds.
                            const int steps=column==0?1:AcceleratedSteps(column,3);
                            for(int i=0;i<steps;++i)value=ScrollValue(value,0,MaxTimeIndex(column),direction);
                            SetTimeIndex(column,value);picker.Invalidate();
                        }
                        else if(e.x-b.x>=row.start+row.formatX&&e.x-b.x<row.start+row.formatX+row.formatWidth)
                        {
                            const int format=picker.TwelveHour()?(picker.Hour()<12?1:2):0;
                            SetFormat((format-direction+3)%3);
                        }
                    }
                    else if(timeMode&&e.y-b.y>=0&&e.y-b.y<234)
                    {
                        int col=std::clamp(int((e.x-b.x)/(b.width/4)),0,3);
                        // Hour changes stay one step; acceleration is reserved for minutes and seconds.
                        if(col<3){const int steps=col==0?1:AcceleratedSteps(col,3);for(int i=0;i<steps;++i){int selected=TimeIndex(col);ScrollSelection(selected,scroll[col],0,MaxTimeIndex(col),7,direction);SetTimeIndex(col,selected);}}
                        else{int format=picker.TwelveHour()?(picker.Hour()<12?1:2):0;SetFormat((format-direction+3)%3);}
                        picker.Invalidate();
                    }
                    else if(!monthMode&&!yearMode&&!timeMode&&!yearEditMode&&e.y-b.y<48&&e.x-b.x<160)
                        StepMonthView(direction>0?-1:1);
                    else if(!monthMode&&!yearMode&&!timeMode&&!yearEditMode&&e.y-b.y<48&&e.x-b.x>=160&&e.x-b.x<356)
                    {
                        const int steps=AcceleratedSteps(3,8);int index=yearValue-1;
                        for(int i=0;i<steps;++i)ScrollSelection(index,yearScroll,0,9998,7,direction);
                        yearValue=index+1;
                    }
                    else if(!monthMode&&!yearMode&&!timeMode&&e.y-b.y>=80&&e.y-b.y<80+6*CalendarDayRowHeight())
                    {
                        StepDay(direction>0?-1:1);
                    }
                    Invalidate();return true;
                }
                if(e.kind==InputKind::Text && picker.manualEdit_&&!timeMode){for(char ch:e.text)if(picker.InputTimeDigit(ch))AlignTimeScroll();picker.Invalidate();Invalidate();return true;}
                if(e.kind==InputKind::Text && timeMode){for(char ch:e.text){if(ch>='0'&&ch<='9'){digits+=ch;if(digits.size()==2){int v=DigitsValue(digits);if(activeColumn==0)SetTypedHour(v);else if(activeColumn==1)picker.minute_=v%60;else if(activeColumn==2)picker.second_=v%60;digits.clear();if(activeColumn<2)++activeColumn;}}}picker.Invalidate();Invalidate();return true;}
                if(e.kind==InputKind::Text && yearEditMode){for(char ch:e.text)if(ch>='0'&&ch<='9'&&yearDigits.size()<4)yearDigits+=ch;Invalidate();return true;}
                if(e.kind==InputKind::Text && yearMode){for(char ch:e.text)if(ch>='0'&&ch<='9'&&digits.size()<4){digits+=ch;yearValue=std::clamp(DigitsValue(digits),1,9999);}Invalidate();return true;}
                if(e.kind==InputKind::KeyDown&&e.key==LWS::KeyCode::Backspace&&(yearEditMode||yearMode||timeMode||picker.manualEdit_))
                {
                    if(yearEditMode&&!yearDigits.empty())yearDigits.pop_back();
                    else if(yearMode||timeMode){if(!digits.empty())digits.pop_back();if(yearMode)yearValue=digits.empty()?selectorYear:std::clamp(DigitsValue(digits),1,9999);}
                    else if(!picker.editDigits_.empty()&&picker.editCaretPosition_>0){picker.editDigits_.erase(--picker.editCaretPosition_,1);picker.editCleared_=picker.editDigits_.empty();}
                    picker.Invalidate();Invalidate();return true;
                }
                if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Enter||e.key==LWS::KeyCode::NumpadEnter)&&yearEditMode){CommitYearEdit();return true;}
                if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Enter||e.key==LWS::KeyCode::NumpadEnter)&&picker.manualEdit_){picker.manualEdit_=false;picker.editDigits_.clear();picker.editCaretPosition_=1;Invalidate();return true;}
                if(e.kind==InputKind::KeyDown&&(yearEditMode||picker.manualEdit_)&&(e.key==LWS::KeyCode::Up||e.key==LWS::KeyCode::Down))
                {
                    const int direction=e.key==LWS::KeyCode::Up?1:-1;
                    if(yearEditMode)
                    {
                        int index=yearValue-1;
                        const int steps=AcceleratedSteps(3,8);
                        for(int i=0;i<steps;++i)ScrollSelection(index,yearScroll,0,9998,7,direction);
                        yearDigits.clear();SetYear(index+1);
                    }
                    else
                    {
                        const int column=picker.editColumn_;
                        int value=TimeIndex(column);
                        // Hour changes stay one step; acceleration is reserved for minutes and seconds.
                        const int steps=column==0?1:AcceleratedSteps(column,3);
                        for(int i=0;i<steps;++i)value=ScrollValue(value,0,MaxTimeIndex(column),direction);
                        picker.editDigits_.clear();picker.editCleared_=false;picker.editCaretPosition_=1;SetTimeIndex(column,value);picker.Invalidate();
                    }
                    Invalidate();return true;
                }
                if(timeMode&&e.kind==InputKind::KeyDown&&e.key==LWS::KeyCode::Tab)
                {
                    activeColumn=(activeColumn+(e.shift?3:1))%4;digits.clear();Invalidate();return true;
                }
                if(timeMode&&e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Left||e.key==LWS::KeyCode::Right))
                {
                    activeColumn=std::clamp(activeColumn+(e.key==LWS::KeyCode::Left?-1:1),0,3);digits.clear();Invalidate();return true;
                }
                if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Left||e.key==LWS::KeyCode::Right)&&!monthMode&&!yearMode&&!timeMode&&!yearEditMode&&!picker.manualEdit_)
                {
                    StepDay(e.key==LWS::KeyCode::Left?-1:1);
                    picker.Invalidate();Invalidate();return true;
                }
                if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Up||e.key==LWS::KeyCode::Down))
                {
                    const int direction=e.key==LWS::KeyCode::Up?1:-1;
                    if(monthMode)
                    {
                        int index=monthValue-1;ScrollSelection(index,monthScroll,0,11,6,direction);monthValue=index+1;
                    }
                    else if(yearMode)
                    {
                        int index=yearValue-1;const int steps=AcceleratedSteps(3,8);
                        for(int i=0;i<steps;++i)ScrollSelection(index,yearScroll,0,9998,7,direction);
                        yearValue=index+1;digits.clear();
                    }
                    else if(timeMode)
                    {
                        if(activeColumn<3)
                        {
                            int index=TimeIndex(activeColumn);
                            // Keep hour and month navigation single-step; minute and second use the normal acceleration.
                            const int steps=activeColumn==0?1:AcceleratedSteps(activeColumn,3);
                            for(int i=0;i<steps;++i)ScrollSelection(index,scroll[activeColumn],0,MaxTimeIndex(activeColumn),7,direction);
                            SetTimeIndex(activeColumn,index);
                        }
                        else
                        {
                            const int format=picker.TwelveHour()?(picker.Hour()<12?1:2):0;
                            SetFormat((format-direction+3)%3);
                        }
                    }
                    else
                    {
                        StepDay(direction>0?-7:7,false);
                    }
                    picker.Invalidate();Invalidate();return true;
                }
                if(e.kind==InputKind::KeyDown&&picker.manualEdit_&&(e.key==LWS::KeyCode::Left||e.key==LWS::KeyCode::Right))
                {
                    picker.editColumn_=std::clamp(picker.editColumn_+(e.key==LWS::KeyCode::Left?-1:1),0,2);
                    picker.editDigits_.clear();picker.editCleared_=false;picker.editCaretPosition_=1;
                    picker.Invalidate();Invalidate();return true;
                }
                if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Enter||e.key==LWS::KeyCode::NumpadEnter)&&(monthMode||yearMode)){monthMode=yearMode=false;Invalidate();return true;}
                if((yearEditMode||picker.manualEdit_)&&e.kind==InputKind::Blur)
                {
                    yearEditMode=false;yearDigits.clear();picker.manualEdit_=false;picker.editDigits_.clear();picker.editCleared_=false;Invalidate();
                    return false;
                }
                if((yearEditMode||picker.manualEdit_)&&e.kind==InputKind::KeyDown&&e.key==LWS::KeyCode::Tab)
                {
                    yearEditMode=false;yearDigits.clear();picker.manualEdit_=false;picker.editDigits_.clear();picker.editCleared_=false;Invalidate();
                    return false;
                }
                if(e.kind==InputKind::KeyDown&&e.key==LWS::KeyCode::Escape)
                {
                    if(yearEditMode){yearEditMode=false;yearDigits.clear();}
                    else if(monthMode){monthValue=selectorMonth;yearValue=selectorYear;monthMode=false;}
                    else if(yearMode){monthValue=selectorMonth;yearValue=selectorYear;yearMode=false;}
                    else if(timeMode){RestoreTime();timeMode=false;picker.manualEdit_=false;}
                    else{picker.ClosePopups();return true;}
                    Invalidate();return true;
                }
                if(e.kind!=InputKind::Down)return false;
                float x=e.x-b.x,y=e.y-b.y;
                SetHover(x,y);
                if(monthMode&&(x<MonthPanelX||x>=MonthPanelX+MonthPanelWidth||y<MonthPanelY||y>=MonthPanelY+MonthPanelHeight)){monthValue=selectorMonth;yearValue=selectorYear;monthMode=false;Invalidate();return true;}
                const bool yearHeaderClick=y<48&&x>=196&&x<324;
                if(yearMode&&!yearHeaderClick&&(x<YearPanelX||x>=YearPanelX+YearPanelWidth||y<YearPanelY||y>=YearPanelY+YearPanelHeight)){monthValue=selectorMonth;yearValue=selectorYear;yearMode=false;Invalidate();return true;}
                if(monthMode&&y>=MonthPanelY&&y<MonthPanelY+MonthPanelHeight){if(x>=MonthPanelX+MonthPanelWidth-28){dragType=1;dragging=true;Capture();SetDraggedScroll(y);}else{int index=monthScroll+int((y-(MonthPanelY+4))/40);if(index>=0&&index<12){monthValue=index+1;monthMode=false;}}Invalidate();return true;}
                if(yearMode&&y>=YearPanelY&&y<YearPanelY+YearPanelHeight){if(x>=YearPanelX+YearPanelWidth-28){dragType=2;dragging=true;Capture();SetDraggedScroll(y);}else{int index=yearScroll+int((y-(YearPanelY+8))/32)+1;if(index>=1&&index<=9999){yearValue=index;yearMode=false;}}Invalidate();return true;}
                if(timeMode&&(x<4||x>=b.width-4||y<2||y>=268)){RestoreTime();timeMode=false;picker.manualEdit_=false;Invalidate();return true;}
                // The time editor is a child surface. Only its columns and its
                // Clear/Now/OK buttons accept clicks while it is open; consume
                // clicks elsewhere instead of letting them reach the calendar
                // header, days, or footer underneath.
                if(timeMode&&!((y>=38&&y<234)||(y>=242&&y<268)))return true;
                if(yearEditMode&&!(y<48&&x>=196&&x<324)){yearEditMode=false;yearDigits.clear();}
                if(picker.manualEdit_&&!(y>=272&&y<310)){picker.manualEdit_=false;picker.editDigits_.clear();picker.editCleared_=false;}
                if(y>=272&&y<310){const auto time=TimeRow();const bool formatField=x>=time.start+time.formatX&&x<time.start+time.formatX+time.formatWidth;if(formatField){picker.manualEdit_=false;picker.editDigits_.clear();picker.editCleared_=false;picker.editCaretPosition_=1;
                    // Preserve the explicit 24H -> AM -> PM -> 24H cycle: 21:00 becomes 9:00 AM, then 9:00 PM, then 21:00.
                    const int format=picker.TwelveHour()?(picker.Hour()<12?1:2):0;SetFormat((format+1)%3);picker.Invalidate();Invalidate();return true;}if(e.clickCount>=2){const int field=TimeFieldAt(time,x);OpenTimeSelector(std::max(field,0));return true;}if(const int field=TimeFieldAt(time,x);field>=0){if(picker.manualEdit_&&picker.editColumn_==field)OpenTimeSelector(field);else picker.BeginManualEdit(field);Invalidate();return true;}return true;}
                if(timeMode&&y>=40&&y<234&&x-(std::clamp(int(x/(b.width/4)),0,3)*(b.width/4))>b.width/4-14){int col=std::clamp(int(x/(b.width/4)),0,3);if(col<3){dragType=3;dragColumn=col;dragging=true;Capture();SetDraggedScroll(y);Invalidate();return true;}}
                if(timeMode&&y>=38&&y<234){int col=std::clamp(int(x/(b.width/4)),0,3),row=std::clamp(int((y-38)/28),0,6),index=col==3?row:scroll[col]+row;activeColumn=col;digits.clear();if(col<3){if(index<0||index>MaxTimeIndex(col))return true;SetTimeIndex(col,index);}else if(index<3)SetFormat(index);else return true;picker.Invalidate();Invalidate();return true;}
                if(timeMode&&y>=242&&y<268){if(x>=20&&x<105){picker.hour_=picker.minute_=picker.second_=0;AlignTimeScroll();}else if(x>=145&&x<235){auto now=LocalNow();picker.hour_=now.tm_hour;picker.minute_=now.tm_min;picker.second_=now.tm_sec;AlignTimeScroll();}else if(x>=275&&x<360){timeMode=false;picker.manualEdit_=false;}picker.Invalidate();Invalidate();return true;}
                if(y<48){if(IsArrow(x,y)){StartArrowRepeat(ArrowAt(x));return true;}else if(x<132){if(!monthMode){monthScroll=std::clamp(monthValue-3,0,6);selectorYear=yearValue;selectorMonth=monthValue;}monthMode=!monthMode;yearMode=timeMode=false;yearEditMode=false;}else if(x<324){if(e.clickCount>=2||yearEditMode){yearEditMode=false;yearDigits.clear();if(!yearMode){selectorYear=yearValue;selectorMonth=monthValue;digits.clear();}yearMode=true;monthMode=timeMode=false;yearScroll=std::clamp(yearValue-4,0,9992);}else{yearEditMode=true;yearDigits.clear();yearMode=monthMode=timeMode=false;picker.manualEdit_=false;picker.editDigits_.clear();picker.editCaretPosition_=1;}}Invalidate();return true;}
                if(!monthMode&&!yearMode&&y>=80&&y<80+6*CalendarDayRowHeight()){const float dayRowHeight=CalendarDayRowHeight();int col=std::clamp(int(x/(b.width/7)),0,6),row=int((y-80)/dayRowHeight),offset=(int(weekday{sys_days{year_month_day{std::chrono::year{yearValue},std::chrono::month{unsigned(monthValue)},day{1}}}}.c_encoding())-int(picker.FirstDayOfWeek().c_encoding())+7)%7;int d=row*7+col-offset+1;year_month_day candidate{std::chrono::year{yearValue},std::chrono::month{unsigned(monthValue)},day{unsigned(std::max(d,1))}};if(d>0&&candidate.ok())picker.date_=candidate;picker.Invalidate();Invalidate();return true;}
                if(y>=310){if(x<95){auto now=LocalNow();picker.date_=year_month_day{std::chrono::year{now.tm_year+1900},std::chrono::month{unsigned(now.tm_mon+1)},day{unsigned(now.tm_mday)}};yearValue=int(picker.date_.year());monthValue=int(unsigned(picker.date_.month()));picker.Invalidate();}else if(x>=315){picker.ClosePopups(EditPhase::Commit);return true;}else if(x>=235){picker.ClosePopups(EditPhase::Cancel);return true;}Invalidate();return true;}
                return true;
            }
          private:
            float CalendarDayRowHeight() const
            {
                auto dayFont = Font();
                dayFont.size *= 1.05f;
                return std::min(31.f, std::max(1.f, dayFont.size * 2.4f));
            }
            bool Hover(float x,float y,float width,float height) const
            { return hoverValid_&&hoverX_>=x&&hoverX_<x+width&&hoverY_>=y&&hoverY_<y+height; }
            void SetHover(float x,float y)
            { hoverX_=x;hoverY_=y;hoverValid_=x>=0&&x<Bounds().width&&y>=0&&y<Bounds().height; }
            bool IsArrow(float x,float y) const
            { return y>=0&&y<48&&(x<32||(x>=132&&x<160)||(x>=160&&x<196)||x>=324); }
            int ArrowAt(float x) const
            { return x<32?-1:x<160?1:x<196?-2:2; }
            void StartArrowRepeat(int direction)
            {
                arrowRepeating_=true;arrowPointerInside_=true;arrowDirection_=direction;arrowStarted_=std::chrono::steady_clock::now();
                ApplyHeaderArrow(1);Capture();
                if(!Host())return;
                if(!arrowTimer_)
                {
                    arrowTimer_=std::make_unique<LWS::Timer>(Host()->Window().GetPlatformContext());
                    if(arrowTimer_->SetTargetWindow(&Host()->Window())!=LWS::Result::Success)
                        throw std::runtime_error("Cannot attach DateTimePicker arrow repeat timer");
                    arrowTimer_->SetCallback([this]{RepeatArrow();});
                }
                arrowTimer_->SetInterval(std::max(1,Style().repeatDelayMs));
            }
            void RepeatArrow()
            {
                if(!arrowRepeating_||!Host()||!Host()->Window().IsVisible()){StopArrowRepeat();return;}
                arrowTimer_->SetInterval(std::max(1,Style().repeatIntervalMs));
                if(!arrowPointerInside_)return;
                const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-arrowStarted_).count();
                // Month arrows remain one step per repeat; only year arrows accelerate.
                ApplyHeaderArrow(std::abs(arrowDirection_)==1?1:elapsed>=Style().accelerationMs*2?100:elapsed>=Style().accelerationMs?10:1);
            }
            void StopArrowRepeat()
            {
                if(!arrowRepeating_)return;
                arrowRepeating_=false;if(arrowTimer_)arrowTimer_->SetInterval(0);ReleaseCapture();
            }
            void ApplyHeaderArrow(int steps)
            {
                const int direction=arrowDirection_==1||arrowDirection_==-1?arrowDirection_:arrowDirection_/2;
                for(int i=0;i<steps;++i)
                {
                    if(std::abs(arrowDirection_)==1)StepMonthView(direction);
                    else
                    {
                        const int next=yearValue+direction;
                        yearValue=picker.wrapScroll?(next<1?9999:next>9999?1:next):std::clamp(next,1,9999);
                    }
                }
                monthMode=yearMode=timeMode=yearEditMode=false;yearDigits.clear();digits.clear();picker.Invalidate();Invalidate();
            }
            void StepMonthView(int direction)
            {
                if(direction<0)
                {
                    if(monthValue>1)--monthValue;
                    else if(yearValue>1||picker.wrapScroll){monthValue=12;yearValue=yearValue>1?yearValue-1:9999;}
                }
                else if(monthValue<12)++monthValue;
                else if(yearValue<9999||picker.wrapScroll){monthValue=1;yearValue=yearValue<9999?yearValue+1:1;}
            }
            struct TimeRowLayout
            {
                std::string hour,minute,second,format;
                FontSpec font,formatFont;
                float start=0,hourWidth=0,minuteX=0,minuteWidth=0,secondX=0,secondWidth=0,colonWidth=0,gap=3,formatX=0,formatWidth=0;
            };
            float TextWidth(std::string_view value,const FontSpec& font) const
            { return Host()->MeasureText(value,Bounds().width,false,font).width; }
            TimeRowLayout TimeRow() const
            {
                char hour[3],minute[3],second[3];
                const int shown=picker.TwelveHour()?(picker.Hour()%12?picker.Hour()%12:12):picker.Hour();
                std::snprintf(hour,sizeof(hour),"%02d",shown);std::snprintf(minute,sizeof(minute),"%02d",picker.Minute());std::snprintf(second,sizeof(second),"%02d",picker.Second());
                const std::string format=picker.TwelveHour()?(picker.Hour()<12?"AM":"PM"):"24H";
                TimeRowLayout row;
                row.hour=hour;row.minute=minute;row.second=second;
                row.format=format;
                row.font=Font();row.font.size*=1.3f;row.font.weight=600;
                row.formatFont=Font();row.formatFont.size*=.85f*1.15f;row.formatFont.weight=600;
                const float spacingScale=Font().size/16.f;
                row.gap=3*spacingScale;
                row.hourWidth=TextWidth("00",row.font)+10*spacingScale;row.minuteWidth=row.secondWidth=row.hourWidth;
                row.colonWidth=TextWidth(":",row.font);
                row.minuteX=row.hourWidth+2*row.gap+row.colonWidth;
                row.secondX=row.minuteX+row.hourWidth+2*row.gap+row.colonWidth;
                row.formatX=row.secondX+row.hourWidth+row.gap;
                row.formatWidth=TextWidth(format,row.formatFont)+14*spacingScale;
                row.start=(Bounds().width-row.formatX-row.formatWidth)/2;
                return row;
            }
            int TimeFieldAt(const TimeRowLayout& row,float x) const
            {
                x-=row.start;
                if(x>=0&&x<row.hourWidth)return 0;
                if(x>=row.minuteX&&x<row.minuteX+row.minuteWidth)return 1;
                if(x>=row.secondX&&x<row.secondX+row.secondWidth)return 2;
                return -1;
            }
            void DismissSelector()
            {
                if(monthMode||yearMode)
                { monthValue=selectorMonth;yearValue=selectorYear;monthMode=yearMode=false; }
                else if(timeMode)
                { RestoreTime();timeMode=false;picker.manualEdit_=false;picker.editDigits_.clear();picker.editCaretPosition_=1; }
                else if(yearEditMode)
                { yearEditMode=false;yearDigits.clear(); }
                else return;
                Invalidate();
            }
            void SetYear(int year)
            {
                const auto date=picker.Date();
                const auto last=std::chrono::year_month_day_last{std::chrono::year{year},std::chrono::month_day_last{date.month()}}.day();
                picker.date_=std::chrono::year_month_day{std::chrono::year{year},date.month(),std::chrono::day{std::min(unsigned(date.day()),unsigned(last))}};
                yearValue=year;monthValue=int(unsigned(date.month()));yearScroll=std::clamp(year-4,0,9992);picker.Invalidate();
            }
            void OpenTimeSelector(int column=0)
            {
                openingHour=picker.Hour();openingMinute=picker.Minute();openingSecond=picker.Second();openingFormat=picker.TwelveHour();
                activeColumn=std::clamp(column,0,3);picker.manualEdit_=false;picker.editDigits_.clear();picker.editCaretPosition_=1;timeMode=true;yearEditMode=false;yearDigits.clear();monthMode=yearMode=false;digits.clear();AlignTimeScroll();Invalidate();
            }
            void CommitYearEdit()
            {
                if(yearDigits.size()==4){const int year=DigitsValue(yearDigits);if(year>=1&&year<=9999)SetYear(year);}
                yearEditMode=false;yearDigits.clear();picker.Invalidate();Invalidate();
            }
            // Month navigation and hour changes intentionally bypass acceleration.
            int AcceleratedSteps(int column,int maximum)
            {
                const auto now=std::chrono::steady_clock::now();
                auto& last=lastTimeWheel[column];
                auto& acceleration=wheelAcceleration[column];
                auto& rapidTicks=wheelRun[column];
                if(last.time_since_epoch().count()==0||now-last>=std::chrono::milliseconds(250))
                {
                    acceleration=1;
                    rapidTicks=0;
                }
                else if(++rapidTicks>=3)
                {
                    acceleration=std::min(acceleration+1,maximum);
                    rapidTicks=0;
                }
                last=now;
                return acceleration;
            }
            void ScrollSelection(int& selected,int& offset,int minimum,int maximum,int visible,int direction)
            {
                selected+=direction>0?-1:1;
                if(picker.wrapScroll)selected=selected<minimum?maximum:selected>maximum?minimum:selected;
                else selected=std::clamp(selected,minimum,maximum);
                if(selected<offset)offset=selected;
                else if(selected>=offset+visible)offset=selected-visible+1;
                offset=std::clamp(offset,minimum,maximum-visible+1);
            }
            int ScrollValue(int value,int minimum,int maximum,int direction) const
            {
                value+=direction>0?-1:1;
                if(picker.wrapScroll)return value<minimum?maximum:value>maximum?minimum:value;
                return std::clamp(value,minimum,maximum);
            }
            void StepDay(int direction,bool wrapWithinMonth=true)
            {
                const auto date=picker.Date();
                if(picker.wrapScroll&&wrapWithinMonth)
                {
                    const int last=int(unsigned(std::chrono::year_month_day_last{date.year(),std::chrono::month_day_last{date.month()}}.day()));
                    const int offset=(int(unsigned(date.day()))-1+direction%last+last)%last;
                    picker.date_=std::chrono::year_month_day{date.year(),date.month(),std::chrono::day{unsigned(offset+1)}};
                }
                else
                {
                    const auto first=std::chrono::sys_days{std::chrono::year{1}/std::chrono::January/1};
                    const auto last=std::chrono::sys_days{std::chrono::year{9999}/std::chrono::December/31};
                    picker.date_=std::chrono::year_month_day{std::clamp(std::chrono::sys_days{date}+std::chrono::days{direction},first,last)};
                    yearValue=int(picker.date_.year());monthValue=int(unsigned(picker.date_.month()));
                    monthScroll=std::clamp(monthValue-3,0,6);yearScroll=std::clamp(yearValue-4,0,9992);
                }
            }
            int MaxTimeIndex(int col) const { return col==0?(picker.TwelveHour()?11:23):59; }
            int TimeIndex(int col) const
            { return col==0?(picker.TwelveHour()?picker.Hour()%12:picker.Hour()):col==1?picker.Minute():picker.Second(); }
            void SetTimeIndex(int col,int index)
            { if(col==0)picker.hour_=picker.TwelveHour()?index+(picker.Hour()>=12?12:0):index;else if(col==1)picker.minute_=index;else picker.second_=index; }
            void SetTypedHour(int value)
            {
                if(picker.SetTypedTimeValue(0,value)){SetFormat(0);AlignTimeScroll();}
            }
            void SetFormat(int format)
            {
                picker.twelveHour_=format!=0;
                if(format==1&&picker.Hour()>=12)picker.hour_-=12;
                if(format==2&&picker.Hour()<12)picker.hour_+=12;
                const int value=picker.TwelveHour()?picker.Hour()%12:picker.Hour();
                scroll[0]=std::clamp(value-3,0,std::max(0,MaxTimeIndex(0)-6));
            }
            void DrawTimeColumns(Canvas& c,const std::tm& now)
            {
                const auto b=Bounds(); const auto& s=Style(); const std::array<const char*,4> names{"Hour","Minute","Second","Format"};
                const LLUtils::Color hoverHighlight{uint32_t{0xc9e8caff}};
                const LLUtils::Color currentHighlight{uint32_t{0xffd99cff}};
                const int current[4]{picker.TwelveHour()?(picker.Hour()%12):picker.Hour(),picker.Minute(),picker.Second(),picker.TwelveHour()?(picker.Hour()<12?1:2):0};
                c.Fill(b.x+4,b.y+2,b.width-8,266,s.surface);
                c.StrokeRoundedRect(b.x+4.5f,b.y+2.5f,b.width-9,265,5,s.borderWidth,s.line);
                for(int col=0;col<4;++col){float x=b.x+col*b.width/4,colWidth=b.width/4;c.Line(x,b.y+4,x,b.y+238,1,s.line);c.CenteredText(names[col],x,b.y+8,colWidth-12,26,s.muted,Font());
                    if(col==activeColumn)c.StrokeRoundedRect(x+2,b.y+2,colWidth-4,236,4,1,s.accent);
                    for(int row=0;row<7;++row){int index=scroll[col]+row;std::string label;bool valid=true;
                        if(col==0){int max=picker.TwelveHour()?11:23;valid=index>=0&&index<=max;if(valid){int v=picker.TwelveHour()?(index==0?12:index):index;char value[8];std::snprintf(value,sizeof(value),"%02d",v);label=value;}}
                        else if(col<3){valid=index>=0&&index<60;if(valid){char value[8];std::snprintf(value,sizeof(value),"%02d",index);label=value;}}
                        else {valid=row<3;if(valid)label=row==0?"24H":row==1?"AM":"PM";}
                        if(!valid)continue;float y=b.y+38+row*28;bool selected=index==current[col];bool currentValue=col==0?index==now.tm_hour%(picker.TwelveHour()?12:24):col==1?index==now.tm_min:col==2&&index==now.tm_sec;if(selected)c.FillRoundedRect(x+2,y+1,colWidth-14,26,4,s.accent);else if(Hover(x+2-b.x,y+1-b.y,colWidth-14,26))c.FillRoundedRect(x+2,y+1,colWidth-14,26,4,hoverHighlight);else if(currentValue)c.FillRoundedRect(x+4,y+3,colWidth-18,22,4,currentHighlight);c.CenteredText(label,x,y,colWidth-12,28,selected?s.surface:s.foreground,Font());
                    }
                    if(col<3){int maxIndex=col==0?(picker.TwelveHour()?11:23):59;DrawScrollbar(c,x+colWidth-11,b.y+40,7,194,7,maxIndex+1,scroll[col],s);}
                }
            }
            void DrawTimeButtons(Canvas& c)
            {
                const auto b=Bounds();const auto& s=Style();const std::array<const char*,3> labels{"Clear","Now","OK"};
                const float positions[]{20,145,275};
                for(int i=0;i<3;++i){float x=b.x+positions[i];c.FillRoundedRect(x,b.y+242,85,24,4,s.surface);c.StrokeRoundedRect(x+.5f,b.y+242.5f,84,23,4,s.borderWidth,s.line);c.CenteredText(labels[i],x,b.y+242,85,24,s.accent,Font());}
            }
            void SetDraggedScroll(float y)
            {
                if(dragType==1)monthScroll=std::clamp(int((y-56)*6/240),0,6);
                else if(dragType==2)yearScroll=std::clamp(int((y-(YearPanelY+14))*9992/224),0,9992);
                else if(dragType==3){int maxIndex=dragColumn==0?(picker.TwelveHour()?11:23):59;scroll[dragColumn]=std::clamp(int((y-40)*std::max(0,maxIndex-6)/194),0,std::max(0,maxIndex-6));}
            }
            void AlignTimeScroll()
            {
                scroll[0]=std::clamp((picker.TwelveHour()?picker.Hour()%12:picker.Hour())-3,0,(picker.TwelveHour()?11:23)-6);
                scroll[1]=std::clamp(picker.Minute()-3,0,53);
                scroll[2]=std::clamp(picker.Second()-3,0,53);
            }
            void RestoreTime(){picker.hour_=openingHour;picker.minute_=openingMinute;picker.second_=openingSecond;picker.twelveHour_=openingFormat;AlignTimeScroll();picker.Invalidate();}
            void DrawScrollbar(Canvas& c,float x,float y,float width,float height,int visible,int total,int offset,const Theme& s)
            {
                c.FillRoundedRect(x,y,width,height,width/2,s.line);
                float thumb=std::max(18.f,height*float(visible)/total);
                float travel=height-thumb;
                float top=y+(total>visible?travel*float(offset)/(total-visible):0);
                c.FillRoundedRect(x,top,width,thumb,width/2,s.accent);
            }
            DateTimePicker& picker; int yearValue=2010,monthValue=5,selectorYear=2010,selectorMonth=5,activeColumn=0,monthScroll=0,yearScroll=0,dragColumn=0,dragType=0,openingHour=12,openingMinute=0,openingSecond=0,arrowDirection_=0; float hoverX_=0,hoverY_=0;bool hoverValid_=false,openingFormat=true,arrowRepeating_=false,arrowPointerInside_=false;std::chrono::steady_clock::time_point arrowStarted_{};std::unique_ptr<LWS::Timer> arrowTimer_; std::array<int,4> wheelAcceleration{1,1,1,1},wheelRun{}; std::array<std::chrono::steady_clock::time_point,4> lastTimeWheel{}; std::string digits,yearDigits; std::array<int,4> scroll{}; bool monthMode=false,yearMode=false,timeMode=false,yearEditMode=false,dragging=false;
        };
    struct DateTimePicker::PopupState
    {
        DateTimePopup* popup = nullptr;
        ControlHandle owner;
        LWSUI::Event<void(const Input&, bool&)>::Connection commandInput;
    };
    DateTimePicker::DateTimePicker() : firstDayOfWeek_(SystemFirstDayOfWeek()) {}
    DateTimePicker::~DateTimePicker() = default;
    void DateTimePicker::SetFirstDayOfWeek(std::chrono::weekday value)
    { if(!value.ok())throw std::invalid_argument("Invalid first day of week");firstDayOfWeek_=value;Invalidate(); }
    void DateTimePicker::SetValue(std::chrono::year_month_day date,int hour,int minute,int second,bool twelveHour)
    { if(!date.ok()||int(date.year())<1||int(date.year())>9999||hour<0||hour>23||minute<0||minute>59||second<0||second>59)throw std::invalid_argument("Invalid date-time value");date_=date;hour_=hour;minute_=minute;second_=second;twelveHour_=twelveHour;manualEdit_=false;editDigits_.clear();editCleared_=false;editCaretPosition_=1;Invalidate(); }
    Size DateTimePicker::OnMeasure(Size a)
    {
        const float lineHeight=Host()?Host()->MeasureText("Mg",10000,false,Font()).height:Font().size*1.4f;
        return {a.width,std::max(Style().menuRowHeight,lineHeight+2*Style().labelPadding)};
    }
    void DateTimePicker::OnRender(Canvas& c){auto b=Bounds();c.FillRoundedRect(b.x,b.y,b.width,b.height,CornerRadius(),Style().surface);c.StrokeRoundedRect(b.x+.5f,b.y+.5f,b.width-1,b.height-1,CornerRadius(),Style().borderWidth,Style().line);char value[80];const int shown=twelveHour_?(hour_%12?hour_%12:12):hour_;std::snprintf(value,sizeof(value),"%04d-%02u-%02u %02d:%02d:%02d %s",int(date_.year()),unsigned(date_.month()),unsigned(date_.day()),shown,minute_,second_,twelveHour_?(hour_<12?"AM":"PM"):"24H");DrawText(c,value,b.x+Style().textPadding,b.y,b.width-2*Style().textPadding,b.height,Foreground());}
    bool DateTimePicker::OnInput(const Input& e)
    {
        if(manualEdit_&&e.kind==InputKind::Text)
        {
            for(char ch:e.text)InputTimeDigit(ch);
            Invalidate();return true;
        }
        if(manualEdit_&&e.kind==InputKind::KeyDown)
        {
            if(e.key==LWS::KeyCode::Up||e.key==LWS::KeyCode::Down)
            {
                int* value=editColumn_==0?&hour_:editColumn_==1?&minute_:&second_;
                const int maximum=editColumn_==0?23:59;
                *value+=e.key==LWS::KeyCode::Up?-1:1;
                if(wrapScroll)*value=*value<0?maximum:*value>maximum?0:*value;
                else *value=std::clamp(*value,0,maximum);
                editDigits_.clear();editCaretPosition_=1;
            }
            else if(e.key==LWS::KeyCode::Backspace&&!editDigits_.empty()&&editCaretPosition_>0)
            { editDigits_.erase(--editCaretPosition_,1);editCleared_=editDigits_.empty(); }
            else if(e.key==LWS::KeyCode::Left||e.key==LWS::KeyCode::Right)
            {
                editColumn_=std::clamp(editColumn_+(e.key==LWS::KeyCode::Left?-1:1),0,2);
                editDigits_.clear();editCleared_=false;editCaretPosition_=1;
            }
            else if(e.key==LWS::KeyCode::Escape||e.key==LWS::KeyCode::Enter||e.key==LWS::KeyCode::NumpadEnter){manualEdit_=false;editDigits_.clear();editCleared_=false;editCaretPosition_=1;}
            Invalidate();return true;
        }
        if(HasOpenPopup())return true;
        if(e.kind==InputKind::Down){Open();return true;}
        if(e.kind==InputKind::KeyDown&&(e.key==LWS::KeyCode::Enter||e.key==LWS::KeyCode::NumpadEnter||e.key==LWS::KeyCode::Space)){Open();return true;}
        return false;
    }
    void DateTimePicker::BeginManualEdit(int field)
    {
        manualEdit_=true;editColumn_=std::clamp(field,0,2);editDigits_.clear();editCleared_=false;editCaretPosition_=1;
        if(Host())Host()->Focus(popupState_&&popupState_->popup&&HasOpenPopup()?static_cast<Control*>(popupState_->popup):this);
        Invalidate();
    }
    void DateTimePicker::Open()
    {
        OpenAt(Bounds());
    }
    void DateTimePicker::OpenAt(Rect anchor)
    {
        OpenAt(*this,anchor);
    }
    void DateTimePicker::OpenAt(Control& owner,Rect anchor)
    {
        if (!Host()||owner.Host()!=Host()||HasOpenPopup()) return;
        openingDate_=date_;openingHour_=hour_;openingMinute_=minute_;openingSecond_=second_;openingTwelveHour_=twelveHour_;
        if(!popupState_)popupState_=std::make_unique<PopupState>();
        auto popup=std::make_unique<DateTimePopup>(*this);
        auto* popupControl=popup.get();
        if(!Host()->OpenPopup(owner,std::move(popup),{anchor.x,anchor.y+anchor.height,380,350},
                              [this](EditPhase phase)
                              {
                                  if(popupState_){popupState_->commandInput.Disconnect();popupState_->popup=nullptr;popupState_->owner={};}
                                  if(phase==EditPhase::Cancel){date_=openingDate_;hour_=openingHour_;minute_=openingMinute_;second_=openingSecond_;twelveHour_=openingTwelveHour_;}
                                  manualEdit_=false;editDigits_.clear();Invalidate();OnEdit.Raise(phase);
                              },false,{.allowOutsideInput=true,.closeOnFocusLoss=closeOnFocusLoss}))return;
        popupState_->popup=popupControl;
        popupState_->owner=owner.Handle();
        popupState_->commandInput=Host()->OnCommandInput.Connect([popupControl](const Input& input,bool& handled)
        {
            if(handled||input.kind!=InputKind::KeyDown)return;
            if(input.key==LWS::KeyCode::Escape||(popupControl->YearEditing()&&(input.key==LWS::KeyCode::Enter||input.key==LWS::KeyCode::NumpadEnter)))
                handled=popupControl->Dispatch(input);
        });
        Host()->Focus(popupControl);
    }
    void DateTimePicker::ClosePopups(EditPhase phase)
    {
        if(HasOpenPopup()){Host()->ClosePopup(phase);return;}
        manualEdit_=false;editDigits_.clear();editCleared_=false;if(popupState_)popupState_->commandInput.Disconnect();
    }
    bool DateTimePicker::HasOpenPopup() const
    {
        if(!Host())return false;
        auto* owner=popupState_?popupState_->owner.Get():nullptr;
        return owner?Host()->HasPopupWithin(*owner):Host()->HasPopupWithin(*this);
    }
    void DateTimePicker::OnDetach()
    {
        ClosePopups();
        popupState_.reset();
    }
}

