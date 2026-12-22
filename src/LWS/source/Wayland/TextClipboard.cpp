#ifdef LWS_PLATFORM_WAYLAND
    #include <LWS/TextClipboard.hpp>
    #include <LLUtils/StringUtility.h>
    #include "internal/WaylandTextClipboard.hpp"
    #include "internal/PlatformState.hpp"
    #include "internal/PipeReceive.hpp"
    #include <LWS/source/internal/ClipboardDelivery.hpp>
    #include <algorithm>
    #include <chrono>
    #include <cerrno>
    #include <fcntl.h>
    #include <limits>
    #include <memory>
    #include <stdexcept>
    #include <unistd.h>
    #include <unordered_map>
    #include <utility>
    #include <vector>

namespace LWS::internal
{
    namespace
    {
        bool IsValidText(std::string_view text)
        {
            return text.find('\0') == std::string_view::npos && LLUtils::StringUtility::IsValidUtf8(text);
        }

    }  // namespace
    struct WaylandTextClipboard::State
    {
        explicit State(WaylandPlatformState& value) : platform(value) {}
        struct Source
        {
            Source() = default;
            Source(const Source&) = delete;
            Source& operator=(const Source&) = delete;
            ~Source()
            {
                if (handle)
                    wl_data_source_destroy(handle);
            }
            State* owner{};
            wl_data_source* handle{};
            std::string text;
        };
        struct Transfer
        {
            FileDescriptor fd;
            std::string text;
            size_t offset{};
        };
        struct Request
        {
            FileDescriptor fd;
            std::string text;
            std::vector<std::byte> bytes;
            ClipboardTextCallback callback;
            ClipboardMimeDataCallback dataCallback;
            std::vector<std::string> preferredMimeTypes;
            std::string selectedMimeType;
            Window* owner{};
            State* state{};
            bool cancelled{};
            ClipboardResult failure = ClipboardResult::UnknownError;
            std::unique_ptr<wl_callback, decltype(&wl_callback_destroy)> synchronization{nullptr, wl_callback_destroy};
            EventConnection connection;
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        };
        WaylandPlatformState& platform;
        wl_data_device_manager* manager{};
        wl_data_device* device{};
        std::unique_ptr<wl_data_offer, decltype(&wl_data_offer_destroy)> selection{nullptr, wl_data_offer_destroy};
        std::vector<std::string> mimeTypes;
        std::unordered_map<wl_data_source*, std::unique_ptr<Source>> sources;
        std::vector<Transfer> sends;
        std::vector<std::unique_ptr<Request>> reads;
        static void synchronized(void* data, wl_callback*, uint32_t)
        {
            auto& request = *static_cast<Request*>(data);
            request.synchronization.reset();
            request.state->beginReceive(request);
        }
        void deliver(Request& request, ClipboardResult result)
        {
            if (request.dataCallback)
                ClipboardDelivery{*request.owner}(request.dataCallback, result, std::move(request.selectedMimeType),
                                                  std::move(request.bytes));
            else
                ClipboardDelivery{*request.owner}(request.callback, result, std::move(request.text));
        }
        void enqueueRequest(std::unique_ptr<Request> request)
        {
            if (!platform.hasKeyboardFocus())
            {
                deliver(*request, ClipboardResult::AccessDenied);
                return;
            }

            auto connection = request->owner->Listen(
                [pending = request.get()](const AnyEvent& event)
                {
                    if (std::holds_alternative<EventWindowDestroying>(event) ||
                        std::holds_alternative<EventWindowDestroyed>(event))
                        pending->cancelled = true;
                    return EventResponse::Unhandled;
                });
            if (!connection)
            {
                deliver(*request, ClipboardResult::UnknownError);
                return;
            }
            request->connection = std::move(*connection);
            // Some compositors send selection after keyboard.enter. Wait for the focus event
            // batch before choosing an offer, including requests from FocusGained.
            request->synchronization.reset(wl_display_sync(platform.display()));
            if (!request->synchronization)
            {
                deliver(*request, ClipboardResult::UnknownError);
                return;
            }
            static const wl_callback_listener listener{State::synchronized};
            wl_callback_add_listener(request->synchronization.get(), &listener, request.get());
            reads.push_back(std::move(request));
            wl_display_flush(platform.display());
        }
        void beginReceive(Request& request)
        {
            if (request.cancelled || !request.owner->IsCreated())
                return;
            if (!platform.hasKeyboardFocus())
            {
                request.failure = ClipboardResult::AccessDenied;
                return;
            }
            if (!selection || mimeTypes.empty())
                return;
            const auto selected = request.preferredMimeTypes.empty()
                                      ? mimeTypes.begin()
                                      : std::find_first_of(request.preferredMimeTypes.begin(),
                                                           request.preferredMimeTypes.end(), mimeTypes.begin(),
                                                           mimeTypes.end());
            if (selected == (request.preferredMimeTypes.empty() ? mimeTypes.end()
                                                                 : request.preferredMimeTypes.end()))
                return;
            int descriptors[2];
            if (pipe2(descriptors, O_CLOEXEC) != 0)
                return;
            FileDescriptor reader(descriptors[0]), writer(descriptors[1]);
            if (fcntl(reader.get(), F_SETFL, O_NONBLOCK) != 0)
                return;
            request.fd = std::move(reader);
            request.selectedMimeType = *selected;
            wl_data_offer_receive(selection.get(), request.selectedMimeType.c_str(), writer.get());
            writer.reset();
            wl_display_flush(platform.display());
        }
        static void target(void*, wl_data_source*, const char*) {}
        static void send(void* data, wl_data_source*, const char*, int32_t fd)
        {
            FileDescriptor descriptor(fd);
            auto& source = *static_cast<Source*>(data);
            const int flags = fcntl(fd, F_GETFL);
            if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
                return;
            source.owner->sends.push_back({std::move(descriptor), source.text, 0});
        }
        static void cancelled(void* data, wl_data_source* handle)
        {
            static_cast<Source*>(data)->owner->sources.erase(handle);
        }
        static void sourceDone(void*, wl_data_source*) {}
        static void sourceAction(void*, wl_data_source*, uint32_t) {}
        void process()
        {
            for (auto it = sends.begin(); it != sends.end();)
            {
                auto n = writePipe(it->fd.get(), it->text.data() + it->offset, it->text.size() - it->offset);
                if (n > 0)
                    it->offset += size_t(n);
                if (it->offset == it->text.size() || (n < 0 && errno != EAGAIN && errno != EINTR))
                {
                    it = sends.erase(it);
                }
                else
                    ++it;
            }
            // Complete callbacks after removing requests, so callbacks may enqueue more reads safely.
            std::vector<std::pair<std::unique_ptr<Request>, ClipboardResult>> completed;
            for (auto it = reads.begin(); it != reads.end();)
            {
                auto& r = **it;
                bool done = r.cancelled || !r.owner->IsCreated();
                auto result = r.failure;
                if (!done && !r.synchronization && r.fd.get() < 0)
                    done = true;
                if (!done && r.fd.get() >= 0)
                {
                    constexpr size_t textLimit = 16 * 1024 * 1024;
                    ssize_t count{};
                    try
                    {
                        count = r.dataCallback
                                    ? receivePipe(r.fd.get(), r.bytes, std::numeric_limits<size_t>::max(), 64 * 1024)
                                    : receivePipe(r.fd.get(), r.text, textLimit, 64 * 1024);
                    }
                    catch (const std::bad_alloc&)
                    {
                        done = true;
                        result = ClipboardResult::UnknownError;
                    }
                    catch (const std::length_error&)
                    {
                        done = true;
                        result = ClipboardResult::UnknownError;
                    }
                    const size_t received = r.dataCallback ? r.bytes.size() : r.text.size();
                    const size_t limit = r.dataCallback ? std::numeric_limits<size_t>::max() : textLimit;
                    if (!done && (received > limit || (count < 0 && errno != EAGAIN)))
                        done = true;
                    else if (!done && count == 0)
                    {
                        done = true;
                        result = r.dataCallback || IsValidText(r.text) ? ClipboardResult::Success
                                                                        : ClipboardResult::UnknownError;
                    }
                }
                if (std::chrono::steady_clock::now() - r.start >= std::chrono::seconds(5))
                    done = true;
                if (done)
                {
                    completed.emplace_back(std::move(*it), result);
                    completed.back().first->synchronization.reset();
                    completed.back().first->fd.reset();
                    if (result != ClipboardResult::Success)
                    {
                        completed.back().first->text.clear();
                        completed.back().first->bytes.clear();
                        completed.back().first->selectedMimeType.clear();
                    }
                    it = reads.erase(it);
                }
                else
                    ++it;
            }
            for (auto& [request, result] : completed)
            {
                if (!request->cancelled && platform.context().IsUsable() && request->owner->IsCreated())
                {
                    request->connection.Disconnect();
                    deliver(*request, result);
                }
            }
        }
    };

    WaylandTextClipboard::WaylandTextClipboard(WaylandPlatformState& platform)
        : state_(std::make_unique<State>(platform))
    {
    }
    WaylandTextClipboard::~WaylandTextClipboard() = default;
    void WaylandTextClipboard::setDevice(wl_data_device_manager* manager, wl_data_device* device)
    {
        reset();
        state_->manager = manager;
        state_->device = device;
    }
    void WaylandTextClipboard::setSelection(wl_data_offer* offer, std::vector<std::string> mimeTypes)
    {
        state_->selection.reset(offer);
        state_->mimeTypes = std::move(mimeTypes);
    }
    void WaylandTextClipboard::appendPollDescriptors(std::vector<pollfd>& descriptors, int& timeoutMilliseconds) const
    {
        for (const auto& transfer : state_->sends)
            descriptors.push_back({.fd = transfer.fd.get(), .events = POLLOUT, .revents = 0});
        const auto now = std::chrono::steady_clock::now();
        for (const auto& request : state_->reads)
        {
            if (request->fd.get() >= 0)
                descriptors.push_back({.fd = request->fd.get(), .events = POLLIN, .revents = 0});
            // A failed synchronization/receive or owner cancellation needs completion now.
            const bool complete = request->cancelled || (!request->synchronization && request->fd.get() < 0);
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(request->start +
                                                                                std::chrono::seconds(5) - now);
            const int deadline = complete || remaining.count() <= 0 ? 0 : static_cast<int>(remaining.count());
            if (timeoutMilliseconds < 0 || timeoutMilliseconds > deadline)
                timeoutMilliseconds = deadline;
        }
    }
    void WaylandTextClipboard::process()
    {
        state_->process();
    }
    void WaylandTextClipboard::reset()
    {
        state_->manager = nullptr;
        state_->device = nullptr;
        state_->selection.reset();
        state_->sources.clear();
        state_->sends.clear();
        state_->mimeTypes.clear();
        // Seat replacement fails outstanding reads on the next dispatch without invoking
        // user callbacks in the middle of protocol teardown. Owner destruction cancels them.
        for (auto& request : state_->reads)
        {
            request->synchronization.reset();
            request->fd.reset();
        }
    }
    ClipboardResult WaylandTextClipboard::setText(Window&, std::string_view text)
    {
        if (!IsValidText(text))
            return ClipboardResult::UnknownError;
        auto& state = *state_;
        if (!state.device || !state.platform.inputSerial())
            return ClipboardResult::AccessDenied;
        auto source = std::make_unique<State::Source>();
        source->text = text;
        source->owner = &state;
        source->handle = wl_data_device_manager_create_data_source(state.manager);
        if (!source->handle)
            return ClipboardResult::UnknownError;
        auto* handle = source->handle;
        auto entry = state.sources.emplace(handle, std::move(source)).first;
        static const wl_data_source_listener listener{State::target,     State::send,       State::cancelled,
                                                      State::sourceDone, State::sourceDone, State::sourceAction};
        wl_data_source_add_listener(handle, &listener, entry->second.get());
        wl_data_source_offer(handle, "text/plain;charset=utf-8");
        wl_data_source_offer(handle, "text/plain");
        wl_data_device_set_selection(state.device, handle, state.platform.inputSerial());
        wl_display_flush(state.platform.display());
        return ClipboardResult::Success;
    }
    void WaylandTextClipboard::requestText(Window& owner, ClipboardTextCallback callback)
    {
        auto& state = *state_;
        auto request = std::make_unique<State::Request>();
        request->owner = &owner;
        request->state = &state;
        request->callback = std::move(callback);
        request->preferredMimeTypes = {"text/plain;charset=utf-8", "text/plain"};
        state.enqueueRequest(std::move(request));
    }
    void WaylandTextClipboard::requestMimeData(Window& owner, std::vector<std::string> preferredMimeTypes,
                                                ClipboardMimeDataCallback callback)
    {
        auto& state = *state_;
        if (!callback)
            return;
        auto request = std::make_unique<State::Request>();
        request->owner = &owner;
        request->state = &state;
        request->dataCallback = std::move(callback);
        request->preferredMimeTypes = std::move(preferredMimeTypes);
        state.enqueueRequest(std::move(request));
    }
}  // namespace LWS::internal
namespace LWS
{
    ClipboardResult SetClipboardText(Window& owner, std::string_view text)
    {
        auto& context = owner.GetPlatformContext();
        if (!context.IsUsable() || !owner.IsCreated())
            return ClipboardResult::UnknownError;
        auto& platform = *static_cast<internal::WaylandPlatformState*>(
            internal::PlatformContextAccess::GetBackend(context));
        return platform.dataDevice().clipboard().setText(owner, text);
    }
    void RequestClipboardText(Window& owner, ClipboardTextCallback callback)
    {
        auto& context = owner.GetPlatformContext();
        if (!callback)
            return;
        if (context.IsUsable() && owner.IsCreated())
        {
            auto& platform = *static_cast<internal::WaylandPlatformState*>(
                internal::PlatformContextAccess::GetBackend(context));
            platform.dataDevice().clipboard().requestText(owner, std::move(callback));
            return;
        }
        internal::ClipboardDelivery{owner}(callback, ClipboardResult::UnknownError, {});
    }
    void RequestClipboardMimeData(Window& owner, std::vector<std::string> preferredMimeTypes,
                                  ClipboardMimeDataCallback callback)
    {
        if (!callback)
            return;
        auto& context = owner.GetPlatformContext();
        if (context.IsUsable() && owner.IsCreated())
        {
            auto& platform = *static_cast<internal::WaylandPlatformState*>(
                internal::PlatformContextAccess::GetBackend(context));
            platform.dataDevice().clipboard().requestMimeData(owner, std::move(preferredMimeTypes),
                                                               std::move(callback));
            return;
        }
        internal::ClipboardDelivery{owner}(callback, ClipboardResult::UnknownError, {}, {});
    }
}  // namespace LWS
#endif
