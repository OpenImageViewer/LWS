#include <LWS/Platform.hpp>
#include <LWS/Timer.hpp>
#ifdef LWS_HAS_WIN32_BACKEND
#include <LWS/Win32/Platform.hpp>
#endif
#include <LWSUI/Composites.hpp>
#include <LWSUI/Containers.hpp>
#include <LWSUI/UIHost.hpp>
#include <LWSUI/SliderValue.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace
{
    using namespace LWSUI;

    bool StartsWithInsensitive(std::string_view value, std::string_view prefix)
    {
        if (prefix.size() > value.size()) return false;
        return std::equal(prefix.begin(), prefix.end(), value.begin(), [](unsigned char a, unsigned char b)
        { return std::tolower(a) == std::tolower(b); });
    }

    void RefreshHistoryText(const std::vector<std::string>& history, TextBox& output)
    {
        std::string text;
        for (size_t i = 0; i < history.size(); ++i)
        {
            if (i) text += '\n';
            text += std::to_string(i + 1) + ". " + history[i];
        }
        output.SetText(text.empty() ? "No searches yet." : std::move(text));
    }

    LWS::WindowIcon AutocompleteIcon()
    {
        constexpr uint32_t side = 32;
        std::array<std::byte, side * side * 4> pixels{};
        const auto color = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b)
        {
            const auto offset = (static_cast<size_t>(y) * side + static_cast<size_t>(x)) * 4;
            pixels[offset + 0] = std::byte{b};
            pixels[offset + 1] = std::byte{g};
            pixels[offset + 2] = std::byte{r};
            pixels[offset + 3] = std::byte{255};
        };
        for (int y = 2; y < 30; ++y)
            for (int x = 2; x < 30; ++x)
            {
                const int dx = std::max({5 - x, 0, x - 26});
                const int dy = std::max({5 - y, 0, y - 26});
                if (dx * dx + dy * dy <= 16)
                    color(x, y, 25, 43, 73);
            }
        for (int y = 8; y <= 10; ++y)
            for (int x = 8; x <= 21; ++x) color(x, y, 231, 240, 255);
        for (int y = 14; y <= 16; ++y)
            for (int x = 8; x <= 18; ++x) color(x, y, 76, 190, 255);
        for (int y = 20; y <= 22; ++y)
            for (int x = 8; x <= 20; ++x) color(x, y, 162, 184, 215);
        for (const auto [x, y] : {std::pair{24, 13}, std::pair{23, 14}, std::pair{24, 14},
                                  std::pair{25, 14}, std::pair{24, 15}})
            color(x, y, 255, 211, 92);
        const auto icon = LWS::WindowIcon::FromBitmap(
            {pixels, LWS::BitmapPixelFormat::Bgra8Premultiplied, LWS::BitmapRowOrder::TopDown, side, side, side * 4});
        if (!icon) throw std::runtime_error("Cannot create autocomplete icon");
        return *icon;
    }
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
        config.title = LWSUI::NativeText("LWSUI / Autocomplete");
        config.clientSize = {520, 560};
        config.clientSizeLimits.minimum = {480, 520};
        config.styles = LWS::WindowStyle::Caption | LWS::WindowStyle::CloseButton | LWS::WindowStyle::ResizableBorder;
        if (platform.Supports(LWS::PlatformFeature::WindowIcon).value_or(false) &&
            window.SetWindowIcon(AutocompleteIcon()) != LWS::Result::Success)
            throw std::runtime_error("Cannot set autocomplete icon");
        if (window.Create(config) != LWS::Result::Success || window.SetVisible(true) != LWS::Result::Success)
            throw std::runtime_error("Cannot create Autocomplete demo window");

        LWSUI::UIHost host(window);
        auto content = std::make_unique<LWSUI::StackPanel>();
        content->spacing = 6;
        auto& title = content->Emplace<LWSUI::Label>("Autocomplete");
        title.fontRole = LWSUI::Control::FontRole::Heading;
        auto& intro = content->Emplace<LWSUI::Label>(
            "Prefix suggestions · Up/Down browse · Enter accepts");
        intro.fontRole = LWSUI::Control::FontRole::Small;

        auto queryContent = std::make_unique<LWSUI::StackPanel>();
        queryContent->spacing = 3;
        auto& queryTitle = queryContent->Emplace<LWSUI::Label>("Search query");
        queryTitle.fontRole = LWSUI::Control::FontRole::Title;
        auto& search = queryContent->Emplace<LWSUI::TextBox>();
        search.SetPlaceholder("Try typing: doc, image, or source");
        auto queryCard = std::make_unique<LWSUI::Panel>(std::move(queryContent));
        queryCard->padding = LWSUI::Insets{8};
        content->Add(std::move(queryCard));

        auto optionsContent = std::make_unique<LWSUI::StackPanel>();
        optionsContent->spacing = 5;
        auto& optionsTitle = optionsContent->Emplace<LWSUI::Label>("Autocomplete settings");
        optionsTitle.fontRole = LWSUI::Control::FontRole::Title;
        auto& settings = optionsContent->Emplace<LWSUI::Grid>();
        settings.columns = {-1, 180};
        settings.spacing = 4;
        auto& minimumLabel = settings.Emplace<LWSUI::Label>("Minimum characters");
        minimumLabel.verticalAlignment = LWSUI::Alignment::Center;
        auto& minimumSlider = settings.Emplace<LWSUI::Slider>();
        auto& minimumValue = minimumSlider.ConfigureValue<int64_t>({1, 8, 1}, 2, LWSUI::SliderValueMode::ReadOnly);
        auto& historyModeLabel = settings.Emplace<LWSUI::Label>("Save history");
        historyModeLabel.verticalAlignment = LWSUI::Alignment::Center;
        auto& historyMode = settings.Emplace<LWSUI::ComboBox>(std::vector<LWSUI::Choice>{
            {"After 3 sec", "timer"}, {"On Enter", "enter"}});
        historyMode.SetValue("enter");
        auto& status = optionsContent->Emplace<LWSUI::Label>(
            "Enter saves the query. With suggestions open, Enter accepts one first.");
        status.fontRole = LWSUI::Control::FontRole::Small;
        status.trimming = LWSUI::TextTrimming::Ellipsis;
        auto optionsCard = std::make_unique<LWSUI::Panel>(std::move(optionsContent));
        optionsCard->padding = LWSUI::Insets{8};
        content->Add(std::move(optionsCard));

        auto historyContent = std::make_unique<LWSUI::StackPanel>();
        historyContent->spacing = 4;
        auto& historyHeader = historyContent->Emplace<LWSUI::Grid>();
        historyHeader.columns = {-1, 120};
        historyHeader.spacing = 8;
        auto& historyTitle = historyHeader.Emplace<LWSUI::Label>("Recent searches");
        historyTitle.fontRole = LWSUI::Control::FontRole::Title;
        auto& resetHistory = historyHeader.Emplace<LWSUI::Button>("Reset");
        resetHistory.SetTooltip("Restore the initial sample history");
        auto& historyView = historyContent->Emplace<LWSUI::TextBox>("No searches yet.", LWSUI::TextBoxMode::Multiline);
        historyView.SetReadOnly(true);
        historyView.SetVisibleLines(4);
        auto& historyHint = historyContent->Emplace<LWSUI::Label>("Newest first · 20 max · session only");
        historyHint.fontRole = LWSUI::Control::FontRole::Small;
        auto historyCard = std::make_unique<LWSUI::Panel>(std::move(historyContent));
        historyCard->padding = LWSUI::Insets{8};
        content->Add(std::move(historyCard));

        // Search history follows Locate's policy: newest first, duplicate queries move
        // to the front, and the retained list is capped at 20 entries.
        const std::vector<std::string> initialHistory{
            "documents", "downloads", "images", "source code", "project notes", "music", "archive"};
        auto history = initialHistory;
        auto provider = [&history](std::string_view prefix)
        {
            std::vector<LWSUI::TextBoxSuggestion> suggestions;
            for (const auto& query : history)
                if (StartsWithInsensitive(query, prefix))
                    suggestions.push_back({query, "Recent search"});
            return suggestions;
        };
        search.SetAutocompleteProvider(provider, static_cast<size_t>(minimumValue.Value()));
        RefreshHistoryText(history, historyView);

        std::string pendingHistoryQuery;
        std::unique_ptr<LWS::HighPrecisionTimer> historyCommitTimer;
        bool saveHistoryByTimer = false;
        auto saveHistory = [&](const std::string& query)
        {
            if (query.empty()) return;
            std::erase(history, query);
            history.insert(history.begin(), query);
            if (history.size() > 20) history.resize(20);
            RefreshHistoryText(history, historyView);
            search.RefreshAutocomplete();
            status.SetText("Added “" + query + "” to recent searches.");
        };
        historyCommitTimer = std::make_unique<LWS::HighPrecisionTimer>(platform, [&]
        {
            historyCommitTimer->Enable(false);
            auto query = std::move(pendingHistoryQuery);
            pendingHistoryQuery.clear();
            if (query.empty() || search.Text() != query)
                return;
            saveHistory(query);
        });
        historyCommitTimer->SetRepeatInterval(0);

        auto scheduleHistorySave = [&](const std::string& query)
        {
            historyCommitTimer->Enable(false);
            pendingHistoryQuery.clear();
            if (query.empty())
                return;
            pendingHistoryQuery = query;
            historyCommitTimer->SetDueTime(3000);
            historyCommitTimer->Enable(true);
        };

        auto minimumChanged = minimumValue.OnEdit.Connect([&](int64_t value, LWSUI::EditPhase phase)
        {
            if (phase == LWSUI::EditPhase::Preview || phase == LWSUI::EditPhase::Commit)
                search.SetAutocompleteProvider(provider, static_cast<size_t>(value));
        });

        auto historyModeChanged = historyMode.OnChange.Connect([&](const std::string& value)
        {
            saveHistoryByTimer = value == "timer";
            historyCommitTimer->Enable(false);
            pendingHistoryQuery.clear();
            if (saveHistoryByTimer)
            {
                scheduleHistorySave(search.Text());
                status.SetText("Pause on a query for 3 seconds to add it to history.");
            }
            else
                status.SetText("Press Enter to add the current query; popup Enter accepts a suggestion first.");
        });

        auto searchEdit = search.OnEdit.Connect([&](const std::string& query, LWSUI::EditPhase phase)
        {
            if (phase == LWSUI::EditPhase::Preview || phase == LWSUI::EditPhase::Commit)
            {
                if (saveHistoryByTimer)
                {
                    scheduleHistorySave(query);
                    status.SetText(query.empty()
                        ? "Pause on a query for 3 seconds to add it to history."
                        : "Adding to history after 3 seconds without changes...");
                }
                else
                {
                    historyCommitTimer->Enable(false);
                    pendingHistoryQuery.clear();
                    if (phase == LWSUI::EditPhase::Commit)
                        saveHistory(query);
                }
            }
            else if (phase == LWSUI::EditPhase::Cancel)
            {
                historyCommitTimer->Enable(false);
                pendingHistoryQuery.clear();
                status.SetText("Query edit canceled; history was not changed.");
            }
        });
        auto resetHistoryClick = resetHistory.OnClick.Connect([&]
        {
            historyCommitTimer->Enable(false);
            pendingHistoryQuery.clear();
            history = initialHistory;
            RefreshHistoryText(history, historyView);
            search.RefreshAutocomplete();
            status.SetText("Search history reset to its starting entries.");
        });

        auto panel = std::make_unique<LWSUI::Panel>(std::move(content));
        panel->padding = LWSUI::Insets{8};
        host.SetRoot(std::move(panel));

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
