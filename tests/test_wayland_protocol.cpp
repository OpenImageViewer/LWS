#if defined(LWS_TEST_WAYLAND_SERVER)
    #include <catch2/catch_test_macros.hpp>
    #include <catch2/generators/catch_generators.hpp>
    #include <LWS/Platform.hpp>
    #include <LWS/Window.hpp>
    #ifdef LWS_TEST_UI
        #include <LWSUI/UIHost.hpp>
        #include <LWSUI/Containers.hpp>
        #include <LWSUI/Primitives.hpp>
        #include "source/MenuHost.hpp"
    #endif
    #include <LWS/source/internal/WindowBackendAccess.hpp>
    #include <LWS/source/Wayland/internal/PipeReceive.hpp>
    #include <LWS/source/Wayland/internal/WindowBackendWayland.hpp>
    #include <LWS/source/Wayland/internal/WindowFrame.hpp>
    #include <LWS/TextClipboard.hpp>
    #include <LWS/FileDialog.hpp>
    #include "PortalTestService.hpp"
    #include <condition_variable>
    #include <cstdio>
    #include <cstring>
    #include <LWS/Wayland/WindowExtensions.hpp>
    #include <wayland-server.h>
    #include <wayland-client.h>
    #include <test-XDG_SHELL-server.h>
    #include <test-FRACTIONAL_SCALE-server.h>
    #include <test-VIEWPORTER-server.h>
    #ifdef LWS_TEST_XDG_ACTIVATION
        #include <test-XDG_ACTIVATION-server.h>
    #endif
    #ifdef LWS_TEST_CURSOR_SHAPE
        #include <cursor-shape-v1-client-protocol.h>
    #endif
    #include <pointer-constraints-client-protocol.h>
    #include <relative-pointer-client-protocol.h>
    #include <algorithm>
    #include <array>
    #include <cstdlib>
    #include <functional>
    #include <future>
    #include <map>
    #include <memory>
    #include <mutex>
    #include <optional>
    #include <string>
    #include <thread>
    #include <vector>
    #include <sys/eventfd.h>
    #include <fcntl.h>
    #include <unistd.h>

namespace
{
    // All protocol objects are accessed on the server thread. Commands use the server event loop, not test-only
    // access to client internals; assertions observe public LWS state and actual requests sent over the socket.
    class ProtocolServer
    {
      public:

        struct Seat
        {
            ProtocolServer* server;
            wl_global* global{};
            std::vector<wl_resource*> bindings, pointers, keyboards;
            uint32_t capabilities{WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD};
            unsigned bindCount{};
        };
        struct Surface
        {
            ProtocolServer* server;
            wl_resource* surface{};
            wl_resource* shell{};
            wl_resource* toplevel{};
            wl_resource* fractional{};
            wl_resource* buffer{};
            wl_resource* lastCommittedBuffer{};
            int bufferScale{1};
            int32_t attachX{}, attachY{};
            bool configured{};
            bool holdBuffers{};
            bool synchronized{true};
            unsigned syncRequests{}, desyncRequests{};
            bool holdFrameCallbacks{};
            std::vector<wl_resource*> frameCallbacks;
            bool inputRegionPending{}, viewportDestinationPending{};
            unsigned commits{}, inputRegionRequests{}, viewportDestinationRequests{};
            unsigned commitsWithInputRegionAndViewport{};
            unsigned roleCreations{};
            std::string title, appId;
            LWS::Size minimum{}, maximum{};
            std::vector<wl_resource*> heldBuffers;
            std::vector<uint32_t> submittedBuffers;
            std::vector<std::string> stateRequests;
            uint32_t moveSerial{}, moveSeat{};
            uint32_t resizeSerial{}, resizeSeat{}, resizeEdge{};
            unsigned moves{}, resizes{}, restoreRequests{};
            wl_resource* popup{};
            wl_resource* popupParent{};
            LWS::Size popupSize{};
            int32_t popupAnchorRectX{}, popupAnchorRectY{}, popupAnchorRectWidth{}, popupAnchorRectHeight{};
            uint32_t popupAnchor{}, popupGravity{}, popupConstraintAdjustment{};
            int32_t popupOffsetX{}, popupOffsetY{};
            unsigned popupGrabs{};
            unsigned popupRepositionRequests{};
            uint32_t popupGrabSerial{}, popupGrabSeat{};
            uint32_t popupRepositionToken{};
            bool popupDestroyed{};
        };
        ProtocolServer(bool fractional = false, bool hostFrame = false, bool seatFeatures = false,
                       uint32_t shellVersion = 1, bool activation = false, bool cursorShape = false)
        {
            if (const auto* value = std::getenv("WAYLAND_DISPLAY"))
                oldDisplay_ = value;
            if (const auto* value = std::getenv("WAYLAND_SOCKET"))
                oldSocket_ = value;
            std::array<char, 64> path{};
            std::string pattern = "/tmp/lws-protocol-XXXXXX";
            std::copy(pattern.begin(), pattern.end(), path.begin());
            const char* directory = mkdtemp(path.data());
            if (!directory)
                throw std::runtime_error("mkdtemp");
            directory_ = directory;
            socket_ = directory_ + "/display";
            display_ = wl_display_create();
            if (!display_ || wl_display_add_socket(display_, socket_.c_str()) != 0)
                throw std::runtime_error("private Wayland display");
            wl_display_init_shm(display_);
            wl_global_create(display_, &wl_compositor_interface, 4, this, BindCompositor);
            wl_global_create(display_, &xdg_wm_base_interface, shellVersion, this, BindShell);
            wl_global_create(display_, &wl_output_interface, 2, this, BindOutput);
    #ifdef LWS_TEST_XDG_ACTIVATION
            if (activation)
                wl_global_create(display_, &xdg_activation_v1_interface, 1, this, BindActivation);
    #endif
    #ifdef LWS_TEST_CURSOR_SHAPE
            if (cursorShape)
                wl_global_create(display_, &wp_cursor_shape_manager_v1_interface, 1, this, BindCursorShapeManager);
    #endif
            if (seatFeatures)
            {
                wl_global_create(display_, &wl_data_device_manager_interface, 3, this, BindDataDeviceManager);
                wl_global_create(display_, &zwp_pointer_constraints_v1_interface, 1, this, BindPointerConstraints);
                wl_global_create(display_, &zwp_relative_pointer_manager_v1_interface, 1, this, BindRelativePointer);
            }
            if (hostFrame)
            {
                // LWS recognizes this advertised host-frame capability without binding the private interface.
                static const wl_interface hostInterface{"weston_rdprail_shell", 1, 0, nullptr, 0, nullptr};
                wl_global_create(display_, &hostInterface, 1, this, [](wl_client*, void*, uint32_t, uint32_t) {});
                wl_global_create(display_, &wl_subcompositor_interface, 1, this, BindSubcompositor);
            }
            if (fractional)
            {
                wl_global_create(display_, &wp_fractional_scale_manager_v1_interface, 1, this, BindFractional);
                wl_global_create(display_, &wp_viewporter_interface, 1, this, BindViewporter);
            }
            AddSeat();
            AddSeat();
            wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
            if (wake_ < 0)
                throw std::runtime_error("eventfd");
            source_ = wl_event_loop_add_fd(wl_display_get_event_loop(display_), wake_, WL_EVENT_READABLE, Commands,
                                           this);
            unsetenv("WAYLAND_SOCKET");
            setenv("WAYLAND_DISPLAY", socket_.c_str(), 1);
            thread_ = std::thread([this] { wl_display_run(display_); });
        }
        ~ProtocolServer()
        {
            Invoke([&] { wl_display_terminate(display_); });
            thread_.join();
            for (int descriptor : heldOfferReads)
                close(descriptor);
            wl_event_source_remove(source_);
            close(wake_);
            wl_display_destroy_clients(display_);
            wl_display_destroy(display_);
            if (oldDisplay_)
                setenv("WAYLAND_DISPLAY", oldDisplay_->c_str(), 1);
            else
                unsetenv("WAYLAND_DISPLAY");
            if (oldSocket_)
                setenv("WAYLAND_SOCKET", oldSocket_->c_str(), 1);
            else
                unsetenv("WAYLAND_SOCKET");
            rmdir(directory_.c_str());
        }
        void Invoke(std::function<void()> operation)
        {
            auto task = std::make_shared<std::packaged_task<void()>>(std::move(operation));
            auto done = task->get_future();
            {
                const std::scoped_lock lock(mutex_);
                commands_.push_back([task] { (*task)(); });
            }
            const uint64_t value = 1;
            if (write(wake_, &value, sizeof(value)) != sizeof(value))
                throw std::runtime_error("server wake");
            done.get();
        }
        void Settle(LWS::PlatformContext& context)
        {
            // Registry -> seat capabilities -> pointer/keyboard creation may require separate roundtrips.
            for (int i = 0; i < 3; ++i)
                REQUIRE(context.RefreshMonitors() == LWS::Result::Success);
            Invoke([] {});
        }
        void AddSeat()
        {
            auto seat = std::make_unique<Seat>();
            seat->server = this;
            seat->global = wl_global_create(display_, &wl_seat_interface, 5, seat.get(), BindSeat);
            seats.push_back(std::move(seat));
        }
        void Capabilities(size_t index, uint32_t capabilities)
        {
            auto& seat = *seats.at(index);
            seat.capabilities = capabilities;
            for (auto* resource : seat.bindings)
                wl_seat_send_capabilities(resource, capabilities);
        }
        void RemoveSeat(size_t index)
        {
            auto& seat = *seats.at(index);
            wl_global_destroy(seat.global);
            seat.global = nullptr;
        }
        void Enter(size_t seat, uint32_t surface, uint32_t serial)
        {
            wl_pointer_send_enter(seats.at(seat)->pointers.at(0), serial, surfaces.at(surface)->surface,
                                  wl_fixed_from_int(10), wl_fixed_from_int(12));
        }
        void Motion(size_t seat, int32_t x, int32_t y)
        {
            wl_pointer_send_motion(seats.at(seat)->pointers.at(0), 101, wl_fixed_from_int(x), wl_fixed_from_int(y));
        }
        void Leave(size_t seat, uint32_t surface, uint32_t serial)
        {
            wl_pointer_send_leave(seats.at(seat)->pointers.at(0), serial, surfaces.at(surface)->surface);
        }
        void Drop()
        {
            wl_data_device_send_drop(dataDevices.at(0));
            if (outgoingDragSource)
                wl_data_source_send_dnd_drop_performed(outgoingDragSource);
        }
        void CompleteFrameCallbacks(uint32_t surface)
        {
            auto& callbacks = surfaces.at(surface)->frameCallbacks;
            auto pending = std::exchange(callbacks, {});
            for (auto* callback : pending)
            {
                wl_callback_send_done(callback, 1);
                wl_resource_destroy(callback);
            }
        }
        void Button(size_t seat, uint32_t serial)
        {
            // A press without focus is enough to publish the serial a popup grab needs.
            wl_pointer_send_button(seats.at(seat)->pointers.at(0), serial, 100, 0x110 /* BTN_LEFT */,
                                   WL_POINTER_BUTTON_STATE_PRESSED);
        }
        void DismissPopup(uint32_t surface)
        {
            auto& popup = *surfaces.at(surface);
            if (popup.popup != nullptr)
                xdg_popup_send_popup_done(popup.popup);
        }
        void AddOutput() { wl_global_create(display_, &wl_output_interface, 2, this, BindOutput); }
        void EnterOutput(uint32_t surface, size_t output = 0)
        {
            wl_surface_send_enter(surfaces.at(surface)->surface, outputs_.at(output));
        }
        void Scale(int scale)
        {
            for (auto* output : outputs_)
            {
                wl_output_send_scale(output, scale);
                wl_output_send_done(output);
            }
        }
        void Mode(int width, int height)
        {
            for (auto* output : outputs_)
            {
                wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, width, height, 60000);
                wl_output_send_done(output);
            }
        }
        void Fractional(uint32_t surface, uint32_t scale)
        {
            wp_fractional_scale_v1_send_preferred_scale(surfaces.at(surface)->fractional, scale);
        }
        std::vector<std::unique_ptr<Seat>> seats;
        std::vector<wl_resource*> dataDevices;
        wl_resource* lockedSurface{};
        wl_resource* relativePointer{};
        wl_resource* clipboardSource{};
        uint32_t clipboardSerial{};
        wl_resource* outgoingDragSource{};
        wl_resource* outgoingDragOrigin{};
        wl_resource* outgoingDragIcon{};
        uint32_t outgoingDragSerial{};
        unsigned outgoingDragStarts{};
        bool outgoingDragIconCommittedAfterStart{};
        bool outgoingDragIconCommitHasBuffer{};
        bool holdOutgoingDragIconBuffers{};
        int32_t outgoingDragIconAttachX{}, outgoingDragIconAttachY{};
        unsigned destroyedOffers{};
        unsigned offerReceives{};
        bool holdOfferReads{};
        std::vector<int> heldOfferReads;
        void OfferText(std::string text, const char* mime, std::optional<uint32_t> dragSurface = {},
                       std::vector<std::string> additionalMimes = {},
                       std::map<std::string, std::string> additionalPayloads = {})
        {
            auto* device = dataDevices.at(0);
            auto* offer = wl_resource_create(wl_resource_get_client(device), &wl_data_offer_interface, 3, 0);
            struct Payload
            {
                ProtocolServer& server;
                std::string text;
                std::map<std::string, std::string> additionalPayloads;
                bool finishOutgoingDrag{};
            };
            auto* payload = new Payload{*this, std::move(text), std::move(additionalPayloads), dragSurface.has_value()};
            static const struct wl_data_offer_interface implementation{
                .accept = [](wl_client*, wl_resource*, uint32_t, const char*) {},
                .receive =
                    [](wl_client*, wl_resource* resource, const char* mimeType, int32_t fd)
                {
                    auto& payload = *static_cast<Payload*>(wl_resource_get_user_data(resource));
                        const auto alternate = payload.additionalPayloads.find(mimeType);
                        const std::string& data = alternate == payload.additionalPayloads.end() ? payload.text
                                                                                                : alternate->second;
                    ++payload.server.offerReceives;
                    if (payload.server.holdOfferReads)
                    {
                        payload.server.heldOfferReads.push_back(fd);
                        return;
                    }
                    size_t offset = 0;
                    while (offset < data.size())
                    {
                        const auto count = LWS::internal::writePipe(fd, data.data() + offset, data.size() - offset);
                        if (count <= 0)
                            break;
                        offset += static_cast<size_t>(count);
                    }
                    close(fd);
                },
                .destroy = Destroy,
                .finish = [](wl_client*, wl_resource* resource)
                {
                    auto& payload = *static_cast<Payload*>(wl_resource_get_user_data(resource));
                    if (payload.finishOutgoingDrag && payload.server.outgoingDragSource)
                        wl_data_source_send_dnd_finished(payload.server.outgoingDragSource);
                },
                .set_actions = [](wl_client*, wl_resource* resource, uint32_t actions, uint32_t)
                { wl_data_offer_send_action(resource, actions & WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY); }};
            wl_resource_set_implementation(offer, &implementation, payload,
                                           [](wl_resource* resource)
                                           {
                                               auto* payload = static_cast<Payload*>(
                                                   wl_resource_get_user_data(resource));
                                               ++payload->server.destroyedOffers;
                                               delete payload;
                                           });
            wl_data_device_send_data_offer(device, offer);
            wl_data_offer_send_offer(offer, mime);
            for (const auto& additionalMime : additionalMimes)
                wl_data_offer_send_offer(offer, additionalMime.c_str());
            if (dragSurface)
                wl_data_device_send_enter(device, 150, surfaces.at(*dragSurface)->surface, 0, 0, offer);
            else
                wl_data_device_send_selection(device, offer);
        }
        std::map<uint32_t, std::unique_ptr<Surface>> surfaces;
        bool configureOnCommit{true};
        std::optional<LWS::Size> popupConfigureSize;
        unsigned shellRoleOrderErrors{};
        unsigned cursorRequests{};
        uint32_t cursorSerial{};
        bool cursorHidden{};
        wl_resource* cursorSurface{};
        int32_t cursorHotspotX{}, cursorHotspotY{};
    #ifdef LWS_TEST_CURSOR_SHAPE
        unsigned cursorShapeRequests{};
        uint32_t cursorShapeSerial{}, cursorShape{};
    #endif
    #ifdef LWS_TEST_XDG_ACTIVATION
        unsigned activationTokenRequests{}, activationRequests{};
        uint32_t activationSerial{};
        wl_resource* activationSeat{};
        wl_resource* activationInputSurface{};
        wl_resource* activationTargetSurface{};
    #endif

      private:

        struct Positioner
        {
            int32_t width{}, height{};
            int32_t anchorX{}, anchorY{}, anchorWidth{}, anchorHeight{};
            uint32_t anchor{}, gravity{}, constraintAdjustment{};
            int32_t offsetX{}, offsetY{};
        };

        static void Destroy(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }
    #ifdef LWS_TEST_CURSOR_SHAPE
        static void BindCursorShapeManager(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto& server = *static_cast<ProtocolServer*>(data);
            auto* manager = wl_resource_create(client, &wp_cursor_shape_manager_v1_interface, std::min(version, 1U),
                                               id);
            struct ManagerImplementation
            {
                void (*destroy)(wl_client*, wl_resource*);
                void (*getPointer)(wl_client*, wl_resource*, uint32_t, wl_resource*);
            };
            static const ManagerImplementation managerImplementation{
                .destroy = Destroy,
                .getPointer = [](wl_client* client, wl_resource* manager, uint32_t id, wl_resource*)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(manager));
                    auto* device = wl_resource_create(client, &wp_cursor_shape_device_v1_interface, 1, id);
                    struct DeviceImplementation
                    {
                        void (*destroy)(wl_client*, wl_resource*);
                        void (*setShape)(wl_client*, wl_resource*, uint32_t, uint32_t);
                    };
                    static const DeviceImplementation deviceImplementation{
                        .destroy = Destroy,
                        .setShape = [](wl_client*, wl_resource* resource, uint32_t serial, uint32_t shape)
                        {
                            auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(resource));
                            ++server.cursorShapeRequests;
                            server.cursorShapeSerial = serial;
                            server.cursorShape = shape;
                        }};
                    wl_resource_set_implementation(device, &deviceImplementation, &server, nullptr);
                }};
            wl_resource_set_implementation(manager, &managerImplementation, &server, nullptr);
        }
    #endif
    #ifdef LWS_TEST_XDG_ACTIVATION
        static void BindActivation(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto& server = *static_cast<ProtocolServer*>(data);
            auto* manager = wl_resource_create(client, &xdg_activation_v1_interface, version, id);
            struct TokenState
            {
                ProtocolServer& server;
                uint32_t serial{};
                wl_resource* seat{};
                wl_resource* surface{};
            };
            static const struct xdg_activation_token_v1_interface token{
                .set_serial =
                    [](wl_client*, wl_resource* resource, uint32_t serial, wl_resource* seat)
                {
                    auto& state = *static_cast<TokenState*>(wl_resource_get_user_data(resource));
                    state.serial = serial;
                    state.seat = seat;
                },
                .set_app_id = [](wl_client*, wl_resource*, const char*) {},
                .set_surface = [](wl_client*, wl_resource* resource, wl_resource* surface)
                { static_cast<TokenState*>(wl_resource_get_user_data(resource))->surface = surface; },
                .commit =
                    [](wl_client*, wl_resource* resource)
                {
                    auto& state = *static_cast<TokenState*>(wl_resource_get_user_data(resource));
                    ++state.server.activationTokenRequests;
                    state.server.activationSerial = state.serial;
                    state.server.activationSeat = state.seat;
                    state.server.activationInputSurface = state.surface;
                    xdg_activation_token_v1_send_done(resource, "test-activation-token");
                },
                .destroy = Destroy,
            };
            static const struct xdg_activation_v1_interface implementation{
                .destroy = Destroy,
                .get_activation_token =
                    [](wl_client* client, wl_resource* resource, uint32_t tokenId)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(resource));
                    auto* tokenResource = wl_resource_create(client, &xdg_activation_token_v1_interface, 1, tokenId);
                    auto* state = new TokenState{server};
                    wl_resource_set_implementation(
                        tokenResource, &token, state, [](wl_resource* tokenResource)
                        { delete static_cast<TokenState*>(wl_resource_get_user_data(tokenResource)); });
                },
                .activate =
                    [](wl_client*, wl_resource* resource, const char*, wl_resource* surface)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(resource));
                    ++server.activationRequests;
                    server.activationTargetSurface = surface;
                },
            };
            wl_resource_set_implementation(manager, &implementation, &server, nullptr);
        }
    #endif
        static void BindPointerConstraints(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto* manager = wl_resource_create(client, &zwp_pointer_constraints_v1_interface, version, id);
            struct Implementation
            {
                void (*destroy)(wl_client*, wl_resource*);
                void (*lock)(wl_client*, wl_resource*, uint32_t, wl_resource*, wl_resource*, wl_resource*, uint32_t);
                void (*confine)(wl_client*, wl_resource*, uint32_t, wl_resource*, wl_resource*, wl_resource*, uint32_t);
            };
            static const Implementation implementation{
                Destroy,
                [](wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surface, wl_resource*,
                   wl_resource*, uint32_t)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(resource));
                    server.lockedSurface = surface;
                    auto* lock = wl_resource_create(client, &zwp_locked_pointer_v1_interface, 1, id);
                    struct LockRequests
                    {
                        void (*destroy)(wl_client*, wl_resource*);
                        void (*hint)(wl_client*, wl_resource*, wl_fixed_t, wl_fixed_t);
                        void (*region)(wl_client*, wl_resource*, wl_resource*);
                    };
                    static const LockRequests requests{Destroy, nullptr, nullptr};
                    wl_resource_set_implementation(lock, &requests, nullptr, nullptr);
                    wl_resource_post_event(lock, 0); // locked
                },
                [](wl_client*, wl_resource* resource, uint32_t, wl_resource*, wl_resource*, wl_resource*, uint32_t)
                { wl_resource_post_error(resource, 0, "unexpected pointer confinement"); }};
            wl_resource_set_implementation(manager, &implementation, data, nullptr);
        }
        static void BindRelativePointer(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto* manager = wl_resource_create(client, &zwp_relative_pointer_manager_v1_interface, version, id);
            struct Implementation
            {
                void (*destroy)(wl_client*, wl_resource*);
                void (*get)(wl_client*, wl_resource*, uint32_t, wl_resource*);
            };
            static const Implementation implementation{
                Destroy, [](wl_client* client, wl_resource* resource, uint32_t id, wl_resource*)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(resource));
                    server.relativePointer = wl_resource_create(client, &zwp_relative_pointer_v1_interface, 1, id);
                    static const decltype(&Destroy) destroy = Destroy;
                    wl_resource_set_implementation(server.relativePointer, &destroy, &server,
                        [](wl_resource* relative)
                        {
                            static_cast<ProtocolServer*>(wl_resource_get_user_data(relative))->relativePointer = nullptr;
                        });
                }};
            wl_resource_set_implementation(manager, &implementation, data, nullptr);
        }
        static void BindDataDeviceManager(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto* manager = wl_resource_create(client, &wl_data_device_manager_interface, version, id);
            static const struct wl_data_device_manager_interface implementation{
                .create_data_source =
                    [](wl_client* client, wl_resource* manager, uint32_t id)
                {
                    auto* source = wl_resource_create(client, &wl_data_source_interface, 3, id);
                    static const struct wl_data_source_interface sourceImplementation{
                        .offer = [](wl_client*, wl_resource*, const char*) {},
                        .destroy = Destroy,
                        .set_actions = [](wl_client*, wl_resource*, uint32_t) {}};
                    wl_resource_set_implementation(source, &sourceImplementation, wl_resource_get_user_data(manager),
                                                   [](wl_resource* resource)
                                                   {
                                                       auto& server = *static_cast<ProtocolServer*>(
                                                           wl_resource_get_user_data(resource));
                                                       if (server.clipboardSource == resource)
                                                           server.clipboardSource = nullptr;
                                                   });
                },
                .get_data_device =
                    [](wl_client* client, wl_resource* manager, uint32_t id, wl_resource*)
                {
                    auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(manager));
                    auto* device = wl_resource_create(client, &wl_data_device_interface, 3, id);
                    static const struct wl_data_device_interface deviceImplementation{
                        .start_drag =
                            [](wl_client*, wl_resource* device, wl_resource* source, wl_resource* origin,
                               wl_resource* icon, uint32_t serial)
                        {
                            auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(device));
                            server.outgoingDragSource = source;
                            server.outgoingDragOrigin = origin;
                            server.outgoingDragIcon = icon;
                            if (icon && server.holdOutgoingDragIconBuffers)
                                server.surfaces.at(wl_resource_get_id(icon))->holdBuffers = true;
                            server.outgoingDragSerial = serial;
                            ++server.outgoingDragStarts;
                        },
                        .set_selection =
                            [](wl_client*, wl_resource* device, wl_resource* source, uint32_t serial)
                        {
                            auto& server = *static_cast<ProtocolServer*>(wl_resource_get_user_data(device));
                            server.clipboardSource = source;
                            server.clipboardSerial = serial;
                        },
                        .release = Destroy};
                    server.dataDevices.push_back(device);
                    wl_resource_set_implementation(device, &deviceImplementation, &server,
                                                   [](wl_resource* resource)
                                                   {
                                                       auto& server = *static_cast<ProtocolServer*>(
                                                           wl_resource_get_user_data(resource));
                                                       std::erase(server.dataDevices, resource);
                                                   });
                }};
            wl_resource_set_implementation(manager, &implementation, data, nullptr);
        }
        static int Commands(int fd, uint32_t, void* data)
        {
            auto& self = *static_cast<ProtocolServer*>(data);
            uint64_t value{};
            std::ignore = read(fd, &value, sizeof(value));
            std::vector<std::function<void()>> work;
            {
                const std::scoped_lock lock(self.mutex_);
                work.swap(self.commands_);
            }
            for (auto& operation : work)
                operation();
            wl_display_flush_clients(self.display_);
            return 0;
        }
        static void BindSeat(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto& seat = *static_cast<Seat*>(data);
            auto* resource = wl_resource_create(client, &wl_seat_interface, version, id);
            static const struct wl_seat_interface implementation{
                .get_pointer =
                    [](wl_client* client, wl_resource* seatResource, uint32_t id)
                {
                    auto& seat = *static_cast<Seat*>(wl_resource_get_user_data(seatResource));
                    auto* pointer = wl_resource_create(client, &wl_pointer_interface,
                                                       wl_resource_get_version(seatResource), id);
                    static const struct wl_pointer_interface impl{
                        .set_cursor =
                            [](wl_client*, wl_resource* resource, uint32_t serial, wl_resource* surface,
                               int32_t hotspotX, int32_t hotspotY)
                        {
                            auto& server = *static_cast<Seat*>(wl_resource_get_user_data(resource))->server;
                            ++server.cursorRequests;
                            server.cursorSerial = serial;
                            server.cursorHidden = surface == nullptr;
                            server.cursorSurface = surface;
                            server.cursorHotspotX = hotspotX;
                            server.cursorHotspotY = hotspotY;
                        },
                        .release = Destroy};
                    seat.pointers.push_back(pointer);
                    wl_resource_set_implementation(pointer, &impl, &seat,
                                                   [](wl_resource* resource)
                                                   {
                                                       auto& seat = *static_cast<Seat*>(
                                                           wl_resource_get_user_data(resource));
                                                       std::erase(seat.pointers, resource);
                                                   });
                },
                .get_keyboard =
                    [](wl_client* client, wl_resource* seatResource, uint32_t id)
                {
                    auto& seat = *static_cast<Seat*>(wl_resource_get_user_data(seatResource));
                    auto* keyboard = wl_resource_create(client, &wl_keyboard_interface,
                                                        wl_resource_get_version(seatResource), id);
                    static const struct wl_keyboard_interface impl{.release = Destroy};
                    // LWS exposes physical key codes; advertise the protocol's valid no-keymap mode.
                    const int keymap = open("/dev/null", O_RDONLY | O_CLOEXEC);
                    if (keymap >= 0)
                    {
                        wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, keymap, 0);
                        close(keymap);
                    }
                    seat.keyboards.push_back(keyboard);
                    wl_resource_set_implementation(keyboard, &impl, &seat,
                                                   [](wl_resource* resource)
                                                   {
                                                       auto& seat = *static_cast<Seat*>(
                                                           wl_resource_get_user_data(resource));
                                                       std::erase(seat.keyboards, resource);
                                                   });
                },
                .get_touch = nullptr,
                .release = Destroy};
            seat.bindings.push_back(resource);
            ++seat.bindCount;
            wl_resource_set_implementation(resource, &implementation, &seat,
                                           [](wl_resource* resource)
                                           {
                                               auto& seat = *static_cast<Seat*>(wl_resource_get_user_data(resource));
                                               std::erase(seat.bindings, resource);
                                           });
            wl_seat_send_capabilities(resource, seat.capabilities);
            wl_seat_send_name(resource, "test-seat");
        }
        static void BindSubcompositor(wl_client* client, void*, uint32_t version, uint32_t id)
        {
            auto* resource = wl_resource_create(client, &wl_subcompositor_interface, version, id);
            static const struct wl_subcompositor_interface impl{
                .destroy = Destroy,
                .get_subsurface = [](wl_client* client, wl_resource*, uint32_t id, wl_resource* childResource,
                                     wl_resource*)
                {
                    auto* child = static_cast<Surface*>(wl_resource_get_user_data(childResource));
                    auto* resource = wl_resource_create(client, &wl_subsurface_interface, 1, id);
                    static const struct wl_subsurface_interface impl{
                        .destroy = Destroy,
                        .set_position = [](wl_client*, wl_resource*, int32_t, int32_t) {},
                        .place_above = [](wl_client*, wl_resource*, wl_resource*) {},
                        .place_below = [](wl_client*, wl_resource*, wl_resource*) {},
                        .set_sync = [](wl_client*, wl_resource* resource)
                        {
                            auto& child = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            child.synchronized = true;
                            ++child.syncRequests;
                        },
                        .set_desync = [](wl_client*, wl_resource* resource)
                        {
                            auto& child = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            child.synchronized = false;
                            ++child.desyncRequests;
                        }};
                    wl_resource_set_implementation(resource, &impl, child, nullptr);
                }};
            wl_resource_set_implementation(resource, &impl, nullptr, nullptr);
        }
        static void BindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto* resource = wl_resource_create(client, &wl_compositor_interface, version, id);
            static const struct wl_compositor_interface implementation{
                .create_surface =
                    [](wl_client* client, wl_resource* compositor, uint32_t id)
                {
                    auto& self = *static_cast<ProtocolServer*>(wl_resource_get_user_data(compositor));
                    auto surface = std::make_unique<Surface>();
                    surface->server = &self;
                    surface->surface = wl_resource_create(client, &wl_surface_interface,
                                                          wl_resource_get_version(compositor), id);
                    static const struct wl_surface_interface impl{
                        .destroy = Destroy,
                        .attach =
                            [](wl_client*, wl_resource* resource, wl_resource* buffer, int32_t x, int32_t y)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            surface.buffer = buffer;
                            surface.attachX = x;
                            surface.attachY = y;
                        },
                        .damage = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
                        .frame =
                            [](wl_client* client, wl_resource* surfaceResource, uint32_t id)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(surfaceResource));
                            auto* frame = wl_resource_create(client, &wl_callback_interface, 1, id);
                            if (surface.holdFrameCallbacks)
                                surface.frameCallbacks.push_back(frame);
                            else
                            {
                                wl_callback_send_done(frame, 1);
                                wl_resource_destroy(frame);
                            }
                        },
                        .set_opaque_region = [](wl_client*, wl_resource*, wl_resource*) {},
                        .set_input_region = [](wl_client*, wl_resource* resource, wl_resource*)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            ++surface.inputRegionRequests;
                            surface.inputRegionPending = true;
                        },
                        .commit =
                            [](wl_client*, wl_resource* resource)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            ++surface.commits;
                            if (surface.inputRegionPending && surface.viewportDestinationPending)
                                ++surface.commitsWithInputRegionAndViewport;
                            surface.inputRegionPending = false;
                            surface.viewportDestinationPending = false;
                            if (resource == surface.server->outgoingDragIcon)
                            {
                                surface.server->outgoingDragIconCommittedAfterStart = true;
                                surface.server->outgoingDragIconCommitHasBuffer = surface.buffer != nullptr;
                                surface.server->outgoingDragIconAttachX = surface.attachX;
                                surface.server->outgoingDragIconAttachY = surface.attachY;
                            }
                            if (surface.toplevel && !surface.configured && surface.server->configureOnCommit)
                            {
                                surface.configured = true;
                                wl_array states{};
                                xdg_toplevel_send_configure(surface.toplevel, 0, 0, &states);
                                xdg_surface_send_configure(surface.shell, 1);
                            }
                            if (surface.popup && !surface.configured && surface.server->configureOnCommit)
                            {
                                surface.configured = true;
                                const LWS::Size size = surface.server->popupConfigureSize.value_or(surface.popupSize);
                                xdg_popup_send_configure(surface.popup, surface.popupAnchorRectX,
                                                         surface.popupAnchorRectY, size.x, size.y);
                                xdg_surface_send_configure(surface.shell, 1);
                            }
                            if (surface.buffer)
                            {
                                surface.lastCommittedBuffer = surface.buffer;
                                surface.submittedBuffers.push_back(wl_resource_get_id(surface.buffer));
                                if (surface.holdBuffers)
                                    surface.heldBuffers.push_back(surface.buffer);
                                else
                                    wl_buffer_send_release(surface.buffer);
                                surface.buffer = nullptr;
                            }
                        },
                        .set_buffer_transform = [](wl_client*, wl_resource*, int32_t) {},
                        .set_buffer_scale = [](wl_client*, wl_resource* resource, int32_t scale)
                        { static_cast<Surface*>(wl_resource_get_user_data(resource))->bufferScale = scale; },
                        .damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {}};
                    wl_resource_set_implementation(surface->surface, &impl, surface.get(),
                                                   [](wl_resource* resource)
                                                   {
                                                       auto& surface = *static_cast<Surface*>(
                                                           wl_resource_get_user_data(resource));
                                                       surface.server->surfaces.erase(wl_resource_get_id(resource));
                                                   });
                    self.surfaces.emplace(id, std::move(surface));
                },
                .create_region =
                    [](wl_client* client, wl_resource*, uint32_t id)
                {
                    auto* region = wl_resource_create(client, &wl_region_interface, 1, id);
                    static const struct wl_region_interface impl{
                        .destroy = Destroy,
                        .add = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
                        .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {}};
                    wl_resource_set_implementation(region, &impl, nullptr, nullptr);
                }};
            wl_resource_set_implementation(resource, &implementation, data, nullptr);
        }
        static void BindShell(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto* resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
            static const struct xdg_wm_base_interface impl{
                .destroy = Destroy,
                .create_positioner =
                    [](wl_client* client, wl_resource* shell, uint32_t id)
                {
                    auto* positioner = wl_resource_create(
                        client, &xdg_positioner_interface,
                        std::min(wl_resource_get_version(shell), xdg_positioner_interface.version), id);
                    auto* state = new Positioner{};
                    static const struct xdg_positioner_interface placement{
                        .destroy = Destroy,
                        .set_size =
                            [](wl_client*, wl_resource* resource, int32_t width, int32_t height)
                        {
                            auto& state = *static_cast<Positioner*>(wl_resource_get_user_data(resource));
                            state.width = width;
                            state.height = height;
                        },
                        .set_anchor_rect =
                            [](wl_client*, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height)
                        {
                            auto& state = *static_cast<Positioner*>(wl_resource_get_user_data(resource));
                            state.anchorX = x;
                            state.anchorY = y;
                            state.anchorWidth = width;
                            state.anchorHeight = height;
                        },
                        .set_anchor = [](wl_client*, wl_resource* resource, uint32_t anchor)
                        { static_cast<Positioner*>(wl_resource_get_user_data(resource))->anchor = anchor; },
                        .set_gravity = [](wl_client*, wl_resource* resource, uint32_t gravity)
                        { static_cast<Positioner*>(wl_resource_get_user_data(resource))->gravity = gravity; },
                        .set_constraint_adjustment =
                            [](wl_client*, wl_resource* resource, uint32_t adjustment)
                        {
                            static_cast<Positioner*>(wl_resource_get_user_data(resource))->constraintAdjustment =
                                adjustment;
                        },
                        .set_offset =
                            [](wl_client*, wl_resource* resource, int32_t x, int32_t y)
                        {
                            auto& state = *static_cast<Positioner*>(wl_resource_get_user_data(resource));
                            state.offsetX = x;
                            state.offsetY = y;
                        },
                        .set_reactive = nullptr,
                        .set_parent_size = nullptr,
                        .set_parent_configure = nullptr};
                    wl_resource_set_implementation(
                        positioner, &placement, state, [](wl_resource* resource)
                        { delete static_cast<Positioner*>(wl_resource_get_user_data(resource)); });
                },
                .get_xdg_surface =
                    [](wl_client* client, wl_resource* base, uint32_t id, wl_resource* native)
                {
                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(native));
                    surface.shell = wl_resource_create(
                        client, &xdg_surface_interface,
                        std::min(wl_resource_get_version(base), xdg_surface_interface.version), id);
                    static const struct xdg_surface_interface shell{
                        .destroy =
                            [](wl_client*, wl_resource* resource)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            if (surface.toplevel || surface.popup)
                                ++surface.server->shellRoleOrderErrors;
                            surface.shell = nullptr;
                            wl_resource_destroy(resource);
                        },
                        .get_toplevel =
                            [](wl_client* client, wl_resource* resource, uint32_t id)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            ++surface.roleCreations;
                            surface.configured = false;
                            surface.title.clear();
                            surface.appId.clear();
                            surface.minimum = surface.maximum = {};
                            surface.toplevel = wl_resource_create(
                                client, &xdg_toplevel_interface,
                                std::min(wl_resource_get_version(resource), xdg_toplevel_interface.version), id);
                            static const struct xdg_toplevel_interface top{
                                .destroy =
                                    [](wl_client*, wl_resource* resource)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    surface.toplevel = nullptr;
                                    surface.configured = false;
                                    wl_resource_destroy(resource);
                                },
                                .set_parent = [](wl_client*, wl_resource*, wl_resource*) {},
                                .set_title = [](wl_client*, wl_resource* resource, const char* title)
                                { static_cast<Surface*>(wl_resource_get_user_data(resource))->title = title; },
                                .set_app_id = [](wl_client*, wl_resource* resource, const char* appId)
                                { static_cast<Surface*>(wl_resource_get_user_data(resource))->appId = appId; },
                                .show_window_menu = nullptr,
                                .move =
                                    [](wl_client*, wl_resource* resource, wl_resource* seat, uint32_t serial)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    surface.moveSerial = serial;
                                    surface.moveSeat = wl_resource_get_id(seat);
                                    ++surface.moves;
                                },
                                .resize =
                                    [](wl_client*, wl_resource* resource, wl_resource* seat, uint32_t serial,
                                       uint32_t edge)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    surface.resizeSerial = serial;
                                    surface.resizeSeat = wl_resource_get_id(seat);
                                    surface.resizeEdge = edge;
                                    ++surface.resizes;
                                },
                                .set_max_size = [](wl_client*, wl_resource* resource, int32_t x, int32_t y)
                                { static_cast<Surface*>(wl_resource_get_user_data(resource))->maximum = {x, y}; },
                                .set_min_size = [](wl_client*, wl_resource* resource, int32_t x, int32_t y)
                                { static_cast<Surface*>(wl_resource_get_user_data(resource))->minimum = {x, y}; },
                                .set_maximized =
                                    [](wl_client*, wl_resource* resource)
                                {
                                    static_cast<Surface*>(wl_resource_get_user_data(resource))
                                        ->stateRequests.push_back("maximized");
                                },
                                .unset_maximized = [](wl_client*, wl_resource* resource)
                                { ++static_cast<Surface*>(wl_resource_get_user_data(resource))->restoreRequests; },
                                .set_fullscreen =
                                    [](wl_client*, wl_resource* resource, wl_resource*)
                                {
                                    static_cast<Surface*>(wl_resource_get_user_data(resource))
                                        ->stateRequests.push_back("fullscreen");
                                },
                                .unset_fullscreen =
                                    [](wl_client*, wl_resource* resource)
                                {
                                    static_cast<Surface*>(wl_resource_get_user_data(resource))
                                        ->stateRequests.push_back("windowed");
                                },
                                .set_minimized =
                                    [](wl_client*, wl_resource* resource)
                                {
                                    static_cast<Surface*>(wl_resource_get_user_data(resource))
                                        ->stateRequests.push_back("minimized");
                                }};
                            wl_resource_set_implementation(surface.toplevel, &top, &surface, nullptr);
                        },
                        .get_popup =
                            [](wl_client* client, wl_resource* resource, uint32_t id, wl_resource* parent,
                               wl_resource* positioner)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            const auto& placement = *static_cast<Positioner*>(wl_resource_get_user_data(positioner));
                            surface.popupParent = parent;
                            surface.popupSize = {placement.width, placement.height};
                            surface.popupAnchorRectX = placement.anchorX;
                            surface.popupAnchorRectY = placement.anchorY;
                            surface.popupAnchorRectWidth = placement.anchorWidth;
                            surface.popupAnchorRectHeight = placement.anchorHeight;
                            surface.popupAnchor = placement.anchor;
                            surface.popupGravity = placement.gravity;
                            surface.popupConstraintAdjustment = placement.constraintAdjustment;
                            surface.popupOffsetX = placement.offsetX;
                            surface.popupOffsetY = placement.offsetY;
                            surface.configured = false;
                            surface.popup = wl_resource_create(
                                client, &xdg_popup_interface,
                                std::min(wl_resource_get_version(resource), xdg_popup_interface.version), id);
                            static const struct xdg_popup_interface popup{
                                .destroy =
                                    [](wl_client*, wl_resource* resource)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    surface.popup = nullptr;
                                    surface.popupDestroyed = true;
                                    surface.configured = false;
                                    wl_resource_destroy(resource);
                                },
                                .grab =
                                    [](wl_client*, wl_resource* resource, wl_resource* seat, uint32_t serial)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    ++surface.popupGrabs;
                                    surface.popupGrabSerial = serial;
                                    surface.popupGrabSeat = seat != nullptr ? wl_resource_get_id(seat) : 0;
                                },
                                .reposition =
                                    [](wl_client*, wl_resource* resource, wl_resource* positioner, uint32_t token)
                                {
                                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                                    const auto& placement = *static_cast<Positioner*>(
                                        wl_resource_get_user_data(positioner));
                                    surface.popupSize = {placement.width, placement.height};
                                    surface.popupAnchorRectX = placement.anchorX;
                                    surface.popupAnchorRectY = placement.anchorY;
                                    surface.popupAnchorRectWidth = placement.anchorWidth;
                                    surface.popupAnchorRectHeight = placement.anchorHeight;
                                    surface.popupAnchor = placement.anchor;
                                    surface.popupGravity = placement.gravity;
                                    surface.popupConstraintAdjustment = placement.constraintAdjustment;
                                    surface.popupOffsetX = placement.offsetX;
                                    surface.popupOffsetY = placement.offsetY;
                                    surface.popupRepositionToken = token;
                                    ++surface.popupRepositionRequests;
                                    xdg_popup_send_repositioned(resource, token);
                                    xdg_popup_send_configure(resource, 0, 0, placement.width, placement.height);
                                    xdg_surface_send_configure(surface.shell, 1000 + surface.popupRepositionRequests);
                                }};
                            wl_resource_set_implementation(surface.popup, &popup, &surface, nullptr);
                        },
                        .set_window_geometry = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
                        .ack_configure = [](wl_client*, wl_resource*, uint32_t) {}};
                    wl_resource_set_implementation(surface.shell, &shell, &surface, nullptr);
                },
                .pong = [](wl_client*, wl_resource*, uint32_t) {}};
            wl_resource_set_implementation(resource, &impl, data, nullptr);
        }
        static void BindOutput(wl_client* client, void* data, uint32_t version, uint32_t id)
        {
            auto& self = *static_cast<ProtocolServer*>(data);
            auto* output = wl_resource_create(client, &wl_output_interface, version, id);
            static const struct wl_output_interface impl{.release = Destroy};
            wl_resource_set_implementation(output, &impl, &self, nullptr);
            self.outputs_.push_back(output);
            wl_output_send_geometry(output, 0, 0, 300, 200, WL_OUTPUT_SUBPIXEL_UNKNOWN, "LWS", "test",
                                    WL_OUTPUT_TRANSFORM_NORMAL);
            wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, 1280, 720, 60000);
            wl_output_send_scale(output, 1);
            wl_output_send_done(output);
        }
        static void BindFractional(wl_client* client, void*, uint32_t version, uint32_t id)
        {
            auto* manager = wl_resource_create(client, &wp_fractional_scale_manager_v1_interface, version, id);
            static const struct wp_fractional_scale_manager_v1_interface impl{
                .destroy = Destroy,
                .get_fractional_scale = [](wl_client* client, wl_resource*, uint32_t id, wl_resource* resource)
                {
                    auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                    surface.fractional = wl_resource_create(client, &wp_fractional_scale_v1_interface, 1, id);
                    static const struct wp_fractional_scale_v1_interface scale{.destroy = Destroy};
                    wl_resource_set_implementation(surface.fractional, &scale, &surface, nullptr);
                }};
            wl_resource_set_implementation(manager, &impl, nullptr, nullptr);
        }
        static void BindViewporter(wl_client* client, void*, uint32_t version, uint32_t id)
        {
            auto* manager = wl_resource_create(client, &wp_viewporter_interface, version, id);
            static const struct wp_viewporter_interface impl{
                .destroy = Destroy,
                .get_viewport = [](wl_client* client, wl_resource*, uint32_t id, wl_resource* surfaceResource)
                {
                    auto* surface = static_cast<Surface*>(wl_resource_get_user_data(surfaceResource));
                    auto* viewport = wl_resource_create(client, &wp_viewport_interface, 1, id);
                    static const struct wp_viewport_interface viewportImpl{
                        .destroy = Destroy,
                        .set_source = [](wl_client*, wl_resource*, wl_fixed_t, wl_fixed_t, wl_fixed_t, wl_fixed_t) {},
                        .set_destination = [](wl_client*, wl_resource* resource, int32_t, int32_t)
                        {
                            auto& surface = *static_cast<Surface*>(wl_resource_get_user_data(resource));
                            ++surface.viewportDestinationRequests;
                            surface.viewportDestinationPending = true;
                        }};
                    wl_resource_set_implementation(viewport, &viewportImpl, surface, nullptr);
                }};
            wl_resource_set_implementation(manager, &impl, nullptr, nullptr);
        }
        std::optional<std::string> oldDisplay_, oldSocket_;
        std::string directory_, socket_;
        wl_display* display_{};
        std::vector<wl_resource*> outputs_;
        int wake_{-1};
        wl_event_source* source_{};
        std::mutex mutex_;
        std::vector<std::function<void()>> commands_;
        std::thread thread_;
    };

    LWS::WindowConfig Config()
    {
        return {.clientSize = {101, 51},
                .styles = LWS::WindowStyleFlags(LWS::WindowStyle::NoStyle),
                .eraseBackground = false};
    }
}  // namespace

TEST_CASE("Wayland portal dialogs preserve selection, cancellation and owner lifetime", "[wayland][protocol][portal]")
{
    if (!std::getenv("LWS_TEST_PORTAL_BUS"))
        SKIP("Run on the private portal-session.conf bus with LWS_TEST_PORTAL_BUS=1");
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window owner(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(owner.Create(config) == LWS::Result::Success);
    server.Settle(context);
    // A missing protocol response must fail the test rather than stall CI indefinitely.
    std::mutex mutex;
    std::condition_variable_any condition;
    std::jthread deadline(
        [&](std::stop_token stop)
        {
            std::unique_lock lock(mutex);
            condition.wait_for(lock, stop, std::chrono::seconds(15), [] { return false; });
            if (!stop.stop_requested())
            {
                std::fputs("Portal regression timed out\n", stderr);
                std::_Exit(EXIT_FAILURE);
            }
        });
    const LWS::ListFileDialogFilters filters{{"Images", {"*.png", "*.jpg"}}, {"All", {"*.*"}}};
    {
        PortalTestService portal;
        std::string output = "unchanged";
        REQUIRE(LWS::FileDialog::Show(LWS::FileDialogType::OpenFile, filters, "Pick an image", owner, "png", 2, "/tmp",
                                      output) == LWS::FileDialogResult::Success);
        CHECK(output == "/tmp/lws portal.png");
        auto request = portal.LastRequest();
        CHECK(request.method == "OpenFile");
        CHECK(request.title == "Pick an image");
        CHECK(request.filters == 2);
        CHECK(request.selectedFilter == "All");
        // The portal must receive the glob that includes extensionless files.
        CHECK(request.selectedPatterns == std::vector<std::string>{"*"});
        CHECK_FALSE(request.multiple);
        LWS::ListFileDialogFileNames outputs{"unchanged"};
        REQUIRE(LWS::FileDialog::Show(LWS::FileDialogType::OpenFile, filters, "Multiple", owner, "png", 1, "/tmp",
                                      outputs) == LWS::FileDialogResult::Success);
        CHECK(outputs == LWS::ListFileDialogFileNames{"/tmp/lws portal.png", "/tmp/lws-portal-second.jpg"});
        CHECK(portal.LastRequest().multiple);
        CHECK(portal.LastRequest().selectedPatterns == std::vector<std::string>{"*.png", "*.jpg"});
        REQUIRE(LWS::FileDialog::Show(LWS::FileDialogType::SaveFile, filters, "Save", owner, "png", 1, "/tmp/suggested",
                                      output) == LWS::FileDialogResult::Success);
        CHECK(output == "/tmp/lws-portal-saved.png");
        CHECK(portal.LastRequest().currentName == "suggested.png");
        for (const auto response : {PortalTestService::Response::Cancel, PortalTestService::Response::Error})
        {
            portal.SetResponse(response);
            outputs = {"unchanged"};
            const auto expected = response == PortalTestService::Response::Cancel ? LWS::FileDialogResult::UserCanceled
                                                                                  : LWS::FileDialogResult::UnknownError;
            CHECK(LWS::FileDialog::Show(LWS::FileDialogType::OpenFile, filters, "Cancel", owner, "", 0, "", outputs) ==
                  expected);
            CHECK(outputs == LWS::ListFileDialogFileNames{"unchanged"});
        }
        portal.SetResponse(PortalTestService::Response::OwnerClose);
        REQUIRE(context.PostTask([&] { std::ignore = owner.Destroy(); }) == LWS::Result::Success);
        output = "unchanged";
        CHECK(LWS::FileDialog::Show(LWS::FileDialogType::OpenFile, filters, "Close", owner, "", 0, "", output) ==
              LWS::FileDialogResult::UserCanceled);
        CHECK(output == "unchanged");
    }
    // A desktop without the required portal returns an error, never a successful empty selection.
    LWS::Window replacement(context);
    REQUIRE(replacement.Create(config) == LWS::Result::Success);
    server.Settle(context);
    std::string output = "unchanged";
    CHECK(LWS::FileDialog::Show(LWS::FileDialogType::OpenFile, {}, "Unavailable", replacement, "", 0, "", output) ==
          LWS::FileDialogResult::UnknownError);
    CHECK(output == "unchanged");
}

TEST_CASE("Wayland shell roles are released before their shared surface", "[wayland][protocol][lifetime]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context), popup(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(popup.Create({.parent = &window,
                          .visible = true,
                          .popupPlacement = LWS::PopupPlacement{.anchor = {1, 1}, .size = {50, 50}}}) ==
            LWS::Result::Success);
    server.Settle(context);
    REQUIRE(window.Destroy() == LWS::Result::Success);
    server.Settle(context);
    unsigned errors{};
    server.Invoke([&] { errors = server.shellRoleOrderErrors; });
    REQUIRE(errors == 0);
    REQUIRE_FALSE(popup.IsCreated());
}

TEST_CASE("Wayland configure callbacks may destroy their window", "[wayland][protocol][lifetime]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventClientAreaSizeChanged>(event))
                REQUIRE(window.Destroy() == LWS::Result::Success);
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    server.Settle(context);
    REQUIRE_FALSE(window.IsCreated());
    REQUIRE(context.IsUsable());
}

TEST_CASE("Wayland seat capability loss and deterministic promotion use real protocol events",
          "[wayland][protocol][seat]")
{
    ProtocolServer server(false, false, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    server.Settle(context);
    size_t firstPointers{}, secondBindings{};
    server.Invoke(
        [&]
        {
            firstPointers = server.seats[0]->pointers.size();
            secondBindings = server.seats[1]->bindings.size();
        });
    REQUIRE(firstPointers == 1);
    REQUIRE(secondBindings == 0);
    REQUIRE(context.Supports(LWS::PlatformFeature::PointerLock).value());
    LWS::Window clipboardWindow(context);
    auto config = Config();
    config.dragAndDropEnabled = true;
    REQUIRE(clipboardWindow.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = *LWS::Wayland::GetSurface(clipboardWindow);
    const uint32_t surfaceId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(surface));
    size_t dataDevices{};
    server.Invoke([&] { dataDevices = server.dataDevices.size(); });
    REQUIRE(dataDevices == 1);  // Clipboard and URI drops share exactly one seat data device.
    server.Invoke(
        [&]
        {
            server.Enter(0, surfaceId, 100);
            wl_pointer_send_button(server.seats[0]->pointers.at(0), 101, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            wl_array keys{};
            wl_keyboard_send_enter(server.seats[0]->keyboards.at(0), 102, server.surfaces.at(surfaceId)->surface,
                                   &keys);
        });
    server.Settle(context);
    SECTION("Existing seat and clipboard lifecycle transitions") {}
    SECTION("Clipboard MIME receive preserves binary payload and MIME type")
    {
        const std::string payload("\x89PNG\r\n\x1a\n\0\xff", 10);
        server.Invoke([&] { server.OfferText(payload, "text/plain", {}, {"image/png"}); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::UnknownError;
        std::string mimeType;
        std::vector<std::byte> received;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/jpeg", "image/png", "text/plain"},
            [&](auto result, std::string mime, std::vector<std::byte> data)
            {
                outcome = result;
                mimeType = std::move(mime);
                received = std::move(data);
                context.RequestQuit();
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(outcome == LWS::ClipboardResult::Success);
        REQUIRE(mimeType == "image/png");
        REQUIRE(received.size() == payload.size());
        REQUIRE(std::memcmp(received.data(), payload.data(), payload.size()) == 0);
        return;
    }
    SECTION("Malformed clipboard image data permits a text fallback request")
    {
        server.Invoke([&]
                      { server.OfferText("not a PNG", "image/png", {}, {"text/plain"},
                                         {{"text/plain", "fallback text"}}); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::UnknownError;
        bool imageWasMalformed = false;
        bool textFallbackReceived = false;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto imageResult, std::string, std::vector<std::byte> imageData)
            {
                imageWasMalformed = imageResult == LWS::ClipboardResult::Success &&
                                    std::string(reinterpret_cast<const char*>(imageData.data()), imageData.size()) ==
                                        "not a PNG";
                LWS::RequestClipboardMimeData(
                    clipboardWindow, {"text/plain;charset=utf-8", "text/plain"},
                    [&](auto textResult, std::string mime, std::vector<std::byte> textData)
                    {
                        outcome = textResult;
                        textFallbackReceived = mime == "text/plain" &&
                                               std::string(reinterpret_cast<const char*>(textData.data()),
                                                           textData.size()) == "fallback text";
                        context.RequestQuit();
                    });
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(imageWasMalformed);
        REQUIRE(outcome == LWS::ClipboardResult::Success);
        REQUIRE(textFallbackReceived);
        return;
    }
    SECTION("Clipboard MIME request is cancelled with its owner")
    {
        server.Invoke([&] { server.OfferText("pending image", "image/png"); });
        server.Settle(context);
        bool called = false;
        LWS::RequestClipboardMimeData(clipboardWindow, {"image/png"}, [&](auto, auto, auto) { called = true; });
        REQUIRE(clipboardWindow.Destroy() == LWS::Result::Success);
        server.Settle(context);
        std::ignore = context.ProcessMessages();
        REQUIRE_FALSE(called);
        return;
    }
    SECTION("Clipboard MIME receive supports payloads larger than the former transfer cap")
    {
        std::string payload(32 * 1024 * 1024 + 1, 'x');
        server.Invoke([&] { server.OfferText(std::move(payload), "image/png"); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::UnknownError;
        std::vector<std::byte> received;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto result, std::string, std::vector<std::byte> data)
            {
                outcome = result;
                received = std::move(data);
                context.RequestQuit();
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(outcome == LWS::ClipboardResult::Success);
        REQUIRE(received.size() == 32 * 1024 * 1024 + 1);
        REQUIRE(std::ranges::all_of(received, [](std::byte value) { return value == std::byte{'x'}; }));
        return;
    }
    SECTION("Clipboard MIME receive preserves empty payload completion")
    {
        server.Invoke([&] { server.OfferText({}, "image/png"); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::UnknownError;
        bool called = false;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto result, std::string mime, std::vector<std::byte> data)
            {
                outcome = result;
                called = mime == "image/png" && data.empty();
                context.RequestQuit();
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(outcome == LWS::ClipboardResult::Success);
        REQUIRE(called);
        return;
    }
    SECTION("Clipboard MIME receive rejects an unsupported offered type")
    {
        server.Invoke([&] { server.OfferText("plain text", "text/plain"); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::Success;
        bool called = false;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto result, std::string mime, std::vector<std::byte> data)
            {
                outcome = result;
                called = mime.empty() && data.empty();
                context.RequestQuit();
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(outcome == LWS::ClipboardResult::UnknownError);
        REQUIRE(called);
        return;
    }
    SECTION("Clipboard MIME receive denies reads without keyboard focus")
    {
        server.Invoke(
            [&] { wl_keyboard_send_leave(server.seats[0]->keyboards.at(0), 170, server.surfaces.at(surfaceId)->surface); });
        server.Settle(context);
        bool called = false;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto result, std::string mime, std::vector<std::byte> data)
            {
                called = result == LWS::ClipboardResult::AccessDenied && mime.empty() && data.empty();
            });
        REQUIRE(called);
        return;
    }
    SECTION("Clipboard MIME receive times out if its provider does not send data")
    {
        server.Invoke(
            [&]
            {
                server.holdOfferReads = true;
                server.OfferText("withheld image", "image/png");
            });
        server.Settle(context);
        bool failed = false;
        LWS::RequestClipboardMimeData(
            clipboardWindow, {"image/png"},
            [&](auto result, std::string mime, std::vector<std::byte> data)
            {
                failed = result == LWS::ClipboardResult::UnknownError && mime.empty() && data.empty();
                context.RequestQuit();
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(failed);
        return;
    }
    SECTION("Blocking clipboard receive wakes for a transfer larger than a pipe")
    {
        const std::string payload(256 * 1024, 'x');
        server.Invoke([&] { server.OfferText(payload, "text/plain;charset=utf-8"); });
        server.Settle(context);
        LWS::ClipboardResult outcome = LWS::ClipboardResult::UnknownError;
        std::string received;
        LWS::RequestClipboardText(clipboardWindow,
                                  [&](auto result, std::string text)
                                  {
                                      outcome = result;
                                      received = std::move(text);
                                      context.RequestQuit();
                                  });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(outcome == LWS::ClipboardResult::Success);
        REQUIRE(received == payload);
        return;
    }
    SECTION("Blocking clipboard send resumes after pipe backpressure")
    {
        const std::string payload(256 * 1024, 'y');
        REQUIRE(LWS::SetClipboardText(clipboardWindow, payload) == LWS::ClipboardResult::Success);
        server.Settle(context);
        int pipeDescriptors[2];
        REQUIRE(pipe2(pipeDescriptors, O_CLOEXEC) == 0);
        server.Invoke(
            [&] { wl_data_source_send_send(server.clipboardSource, "text/plain;charset=utf-8", pipeDescriptors[1]); });
        close(pipeDescriptors[1]);
        std::string received;
        LWS::Result posted = LWS::Result::Failure;
        std::jthread reader(
            [&]
            {
                char buffer[4096];
                for (;;)
                {
                    const auto count = read(pipeDescriptors[0], buffer, sizeof(buffer));
                    if (count <= 0)
                        break;
                    received.append(buffer, static_cast<size_t>(count));
                }
                close(pipeDescriptors[0]);
                posted = context.PostTask([&] { context.RequestQuit(); });
            });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        reader.join();
        REQUIRE(posted == LWS::Result::Success);
        REQUIRE(received == payload);
        return;
    }
    SECTION("Blocking clipboard read expires at its deadline without other events")
    {
        server.Invoke(
            [&]
            {
                server.holdOfferReads = true;
                server.OfferText("withheld", "text/plain;charset=utf-8");
            });
        server.Settle(context);
        bool failed = false;
        const auto start = std::chrono::steady_clock::now();
        LWS::RequestClipboardText(clipboardWindow,
                                  [&](auto result, std::string text)
                                  {
                                      failed = result == LWS::ClipboardResult::UnknownError && text.empty();
                                      context.RequestQuit();
                                  });
        REQUIRE(context.RunMessageLoop() == LWS::LoopResult::Quit);
        REQUIRE(failed);
        REQUIRE(std::chrono::steady_clock::now() - start >= std::chrono::seconds(5));
        return;
    }
    REQUIRE(LWS::SetClipboardText(clipboardWindow, "copied") == LWS::ClipboardResult::Success);
    server.Settle(context);
    uint32_t serial{};
    int descriptors[2];
    REQUIRE(pipe2(descriptors, O_NONBLOCK | O_CLOEXEC) == 0);
    server.Invoke(
        [&]
        {
            serial = server.clipboardSerial;
            REQUIRE(server.clipboardSource);
            wl_data_source_send_send(server.clipboardSource, "text/plain;charset=utf-8", descriptors[1]);
        });
    close(descriptors[1]);
    server.Settle(context);
    std::ignore = context.ProcessMessages();
    char copied[32]{};
    REQUIRE(read(descriptors[0], copied, sizeof(copied)) == 6);
    close(descriptors[0]);
    REQUIRE(std::string(copied, 6) == "copied");
    REQUIRE(serial == 101);

    auto receive = [&](std::string payload, bool valid)
    {
        server.Invoke([&] { server.OfferText(payload, "text/plain;charset=utf-8"); });
        server.Settle(context);
        bool called = false;
        LWS::RequestClipboardText(clipboardWindow,
                                  [&](LWS::ClipboardResult result, std::string text)
                                  {
                                      called = true;
                                      REQUIRE(result == (valid ? LWS::ClipboardResult::Success
                                                               : LWS::ClipboardResult::UnknownError));
                                      REQUIRE(text == (valid ? payload : std::string{}));
                                  });
        server.Settle(context);
        std::ignore = context.ProcessMessages();
        REQUIRE(called);
    };
    receive("pasted", true);
    receive(std::string("\xc0\xaf", 2), false);
    receive(std::string("a\0b", 3), false);
    receive("retained selection", true);

    std::vector<std::filesystem::path> dropped;
    auto dropConnection = clipboardWindow.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* value = std::get_if<LWS::EventDragDropFile>(&event))
                dropped.push_back(value->fileName);
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(dropConnection.has_value());
    server.Invoke([&] { server.OfferText("file:///tmp/lws-drop.txt\r\n", "text/uri-list", surfaceId); });
    server.Settle(context);
    server.Invoke([&] { wl_data_device_send_drop(server.dataDevices.at(0)); });
    server.Settle(context);
    std::ignore = context.ProcessMessages();
    REQUIRE(dropped == std::vector<std::filesystem::path>{"/tmp/lws-drop.txt"});
    bool retained = false;
    LWS::RequestClipboardText(clipboardWindow, [&](auto result, std::string text)
                              { retained = result == LWS::ClipboardResult::Success && text == "retained selection"; });
    server.Settle(context);
    std::ignore = context.ProcessMessages();
    REQUIRE(retained);

    unsigned completionErrors = 0;
    context.SetUnhandledExceptionHandler(
        [&](std::exception_ptr error) noexcept
        {
            if (error)
                ++completionErrors;
        });
    bool laterCompletion = false;
    LWS::RequestClipboardText(clipboardWindow, [](auto, auto) { throw std::runtime_error("clipboard callback"); });
    LWS::RequestClipboardText(
        clipboardWindow, [&](auto result, std::string text)
        { laterCompletion = result == LWS::ClipboardResult::Success && text == "retained selection"; });
    server.Settle(context);
    REQUIRE_NOTHROW(std::ignore = context.ProcessMessages());
    REQUIRE(completionErrors == 1);
    REQUIRE(laterCompletion);
    context.SetUnhandledExceptionHandler({});

    {
        LWS::Window otherFocus(context);
        REQUIRE(otherFocus.Create(Config()) == LWS::Result::Success);
        server.Settle(context);
        const auto otherId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(otherFocus)));
        server.Invoke(
            [&]
            {
                auto* keyboard = server.seats[0]->keyboards.at(0);
                wl_keyboard_send_leave(keyboard, 160, server.surfaces.at(surfaceId)->surface);
                wl_array keys{};
                wl_keyboard_send_enter(keyboard, 161, server.surfaces.at(otherId)->surface, &keys);
            });
        server.Settle(context);
        bool sameClient = false;
        LWS::RequestClipboardText(
            clipboardWindow, [&](auto result, std::string text)
            { sameClient = result == LWS::ClipboardResult::Success && text == "retained selection"; });
        server.Settle(context);
        std::ignore = context.ProcessMessages();
        REQUIRE(sameClient);
        server.Invoke(
            [&]
            { wl_keyboard_send_leave(server.seats[0]->keyboards.at(0), 162, server.surfaces.at(otherId)->surface); });
        server.Settle(context);
        unsigned before{}, after{};
        server.Invoke([&] { before = server.offerReceives; });
        bool denied = false;
        LWS::RequestClipboardText(clipboardWindow, [&](auto result, std::string text)
                                  { denied = result == LWS::ClipboardResult::AccessDenied && text.empty(); });
        server.Settle(context);
        REQUIRE(denied);
        server.Invoke([&] { after = server.offerReceives; });
        REQUIRE(after == before);

        bool regained = false;
        auto focusRead = clipboardWindow.Listen(
            [&](const LWS::AnyEvent& event)
            {
                if (std::holds_alternative<LWS::EventFocusGained>(event))
                    LWS::RequestClipboardText(
                        clipboardWindow, [&](auto result, std::string text)
                        { regained = result == LWS::ClipboardResult::Success && text == "fresh selection"; });
                return LWS::EventResponse::Unhandled;
            });
        REQUIRE(focusRead.has_value());
        server.Invoke(
            [&]
            {
                wl_array keys{};
                auto* keyboard = server.seats[0]->keyboards.at(0);
                // WSLg can queue the replacement selection after the focus event.
                wl_keyboard_send_enter(keyboard, 163, server.surfaces.at(surfaceId)->surface, &keys);
                server.OfferText("fresh selection", "text/plain;charset=utf-8");
            });
        server.Settle(context);
        std::ignore = context.ProcessMessages();
        REQUIRE(regained);
    }

    {
        LWS::Window secondOwner(context);
        REQUIRE(secondOwner.Create(Config()) == LWS::Result::Success);
        auto teardown = secondOwner.Listen(
            [&](const LWS::AnyEvent& event)
            {
                if (std::holds_alternative<LWS::EventWindowDestroying>(event))
                {
                    // Earlier user cleanup may pump before a pending read's cancellation listener.
                    std::ignore = context.ProcessMessages();
                    return LWS::EventResponse::Handled;
                }
                return LWS::EventResponse::Unhandled;
            });
        REQUIRE(teardown.has_value());
        bool firstCalled = false, secondCalled = false;
        LWS::RequestClipboardText(clipboardWindow,
                                  [&](auto result, auto)
                                  {
                                      REQUIRE(result == LWS::ClipboardResult::Success);
                                      firstCalled = true;
                                      REQUIRE(secondOwner.Destroy() == LWS::Result::Success);
                                  });
        LWS::RequestClipboardText(secondOwner, [&](auto, auto) { secondCalled = true; });
        server.Settle(context);
        std::ignore = context.ProcessMessages();
        REQUIRE(firstCalled);
        REQUIRE_FALSE(secondCalled);
    }

    bool cancelledCalled = false;
    LWS::RequestClipboardText(clipboardWindow, [&](auto, auto) { cancelledCalled = true; });
    REQUIRE(clipboardWindow.Destroy() == LWS::Result::Success);
    server.Settle(context);
    std::ignore = context.ProcessMessages();
    REQUIRE_FALSE(cancelledCalled);
    server.Invoke([&] { server.Capabilities(0, 0); });
    server.Settle(context);
    size_t devices{};
    server.Invoke([&] { devices = server.seats[0]->pointers.size() + server.seats[0]->keyboards.size(); });
    REQUIRE(devices == 0);
    REQUIRE(context.IsUsable());
    REQUIRE_FALSE(context.Supports(LWS::PlatformFeature::PointerLock).value());
    {
        LWS::Window lockWindow(context);
        REQUIRE(lockWindow.Create(Config()) == LWS::Result::Success);
        REQUIRE(lockWindow.SetPointerLocked(true) == LWS::Result::NotSupported);
    }
    server.Invoke([&] { server.Capabilities(0, WL_SEAT_CAPABILITY_POINTER); });
    server.Settle(context);
    server.Invoke([&] { devices = server.seats[0]->pointers.size(); });
    REQUIRE(devices == 1);
    REQUIRE(context.Supports(LWS::PlatformFeature::PointerLock).value());
    server.Invoke([&] { server.RemoveSeat(0); });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            devices = server.seats[1]->pointers.size();
            secondBindings = server.seats[1]->bindCount;
        });
    REQUIRE(devices == 1);
    REQUIRE(secondBindings == 1);
    server.Invoke([&] { dataDevices = server.dataDevices.size(); });
    REQUIRE(dataDevices == 1);
    server.Invoke([&] { server.RemoveSeat(1); });
    server.Settle(context);
    REQUIRE(context.IsUsable());
    REQUIRE_FALSE(context.IsKeyPressed(LWS::KeyCode::A).value());
    REQUIRE_FALSE(context.Supports(LWS::PlatformFeature::PointerLock).value());
    server.Invoke([&] { server.AddSeat(); });
    server.Settle(context);
    server.Invoke([&] { devices = server.seats[2]->pointers.size(); });
    REQUIRE(devices == 1);
    LWS::Window decorated(context);
    auto framed = Config();
    framed.styles = LWS::WindowStyle::Caption | LWS::WindowStyle::ResizableBorder;
    framed.visible = true;
    REQUIRE(decorated.Create(framed) == LWS::Result::Success);
    server.Settle(context);
    auto* backend = static_cast<LWS::WindowBackendWayland*>(LWS::internal::WindowBackendAccess::Get(decorated));
    using Role = LWS::internal::WaylandSurfaceRole;
    std::vector<LWS::EventMouseButton> buttons;
    std::vector<LWS::EventMouseMove> moves;
    std::vector<LWS::EventMouseWheel> wheels;
    unsigned captureLost = 0, leaves = 0;
    auto input = decorated.Listen(
        [&](const LWS::AnyEvent& e)
        {
            if (auto* b = std::get_if<LWS::EventMouseButton>(&e))
                buttons.push_back(*b);
            if (auto* m = std::get_if<LWS::EventMouseMove>(&e))
                moves.push_back(*m);
            if (auto* w = std::get_if<LWS::EventMouseWheel>(&e))
                wheels.push_back(*w);
            if (std::holds_alternative<LWS::EventMouseCaptureLost>(e))
                ++captureLost;
            if (std::holds_alternative<LWS::EventMouseLeave>(e))
                ++leaves;
            return LWS::EventResponse::Unhandled;
        });
    backend->handlePointerEnter({30, 42}, Role::Content);
    backend->handlePointerWheel(120, {30, 42}, Role::Content);
    REQUIRE(wheels.size() == 1);
    REQUIRE(wheels[0].position == LWS::Point{30, 10});
    backend->handlePointerWheel(120, {30, 10}, Role::Content);
    backend->handlePointerWheel(120, {30, 10}, Role::Caption);
    REQUIRE(wheels.size() == 1);
    backend->handlePointerButton(LWS::MouseButton::Left, true, {30, 42}, Role::Content, 1);
    backend->handlePointerMotion({30, 10}, {0, -32}, Role::Content);
    backend->handlePointerButton(LWS::MouseButton::Left, false, {30, 10}, Role::Content, 2);
    REQUIRE(buttons.size() == 2);
    REQUIRE_FALSE(buttons.back().pressed);
    REQUIRE(buttons.back().position == LWS::Point{30, -22});
    REQUIRE(moves.size() == 1);
    REQUIRE(leaves == 1);  // Releasing over decorations also retires the captured control's hover.
    backend->handlePointerMotion({30, 10}, {}, Role::Content);
    REQUIRE(moves.size() == 1);
    backend->handlePointerEnter({30, 42}, Role::Content);
    backend->handlePointerMotion({30, 10}, {}, Role::Content);
    REQUIRE(leaves == 2);
    backend->handlePointerButton(LWS::MouseButton::Left, true, {30, 42}, Role::Content, 3);
    backend->handlePointerLeave();
    REQUIRE(captureLost == 1);
    auto destroyOnLoss = decorated.Listen(
        [&](const LWS::AnyEvent& e)
        {
            if (std::holds_alternative<LWS::EventMouseCaptureLost>(e))
                REQUIRE(decorated.Destroy() == LWS::Result::Success);
            return LWS::EventResponse::Unhandled;
        });
    backend->handlePointerEnter({30, 42}, Role::Content);
    backend->handlePointerButton(LWS::MouseButton::Left, true, {30, 42}, Role::Content, 4);
    backend->handlePointerLeave();
    REQUIRE_FALSE(decorated.IsCreated());
}

TEST_CASE("Wayland outgoing file drag exports a URI list and preview surface", "[wayland][protocol][drag-drop]")
{
    ProtocolServer server(false, false, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = *LWS::Wayland::GetSurface(window);
    const uint32_t surfaceId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(surface));
    server.Invoke(
        [&]
        {
            server.Enter(0, surfaceId, 100);
            wl_pointer_send_button(server.seats[0]->pointers.at(0), 101, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
        });
    server.Settle(context);

    const std::array<std::byte, 16> previewPixels{};
    const LWS::BitmapBuffer preview{
        previewPixels, LWS::BitmapPixelFormat::Bgra8Premultiplied, LWS::BitmapRowOrder::TopDown, 2, 2, 8};
    const bool withPreview = GENERATE(true, false);
    REQUIRE(window.BeginFileDrag("/tmp/a b.txt", withPreview ? &preview : nullptr,
                                 withPreview ? LWS::Point{1, 1} : LWS::Point{}) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(server.outgoingDragStarts == 1);
    REQUIRE(server.outgoingDragOrigin == server.surfaces.at(surfaceId)->surface);
    CHECK((server.outgoingDragIcon != nullptr) == withPreview);
    if (withPreview)
    {
        CHECK(server.outgoingDragIconCommittedAfterStart);
        CHECK(server.outgoingDragIconCommitHasBuffer);
        CHECK(server.outgoingDragIconAttachX == -1);
        CHECK(server.outgoingDragIconAttachY == -1);
    }
    REQUIRE(server.outgoingDragSerial == 101);

    int pipeDescriptors[2];
    REQUIRE(pipe2(pipeDescriptors, O_NONBLOCK | O_CLOEXEC) == 0);
    server.Invoke([&] { wl_data_source_send_send(server.outgoingDragSource, "text/uri-list", pipeDescriptors[1]); });
    close(pipeDescriptors[1]);
    server.Settle(context);
    std::ignore = context.ProcessMessages();
    std::array<char, 128> data{};
    const auto count = read(pipeDescriptors[0], data.data(), data.size());
    close(pipeDescriptors[0]);
    REQUIRE(count == static_cast<ssize_t>(std::string_view("file:///tmp/a%20b.txt\r\n").size()));
    REQUIRE(std::string_view(data.data(), static_cast<size_t>(count)) == "file:///tmp/a%20b.txt\r\n");
}

TEST_CASE("Wayland same-window thumbnail drop releases mouse drag state", "[wayland][protocol][drag-drop][input]")
{
    ProtocolServer server(false, false, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    config.dragAndDropEnabled = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    unsigned captureLost{}, presses{}, releases{}, drops{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseCaptureLost>(event))
                ++captureLost;
            else if (const auto* button = std::get_if<LWS::EventMouseButton>(&event))
                button->pressed ? ++presses : ++releases;
            else if (std::holds_alternative<LWS::EventDragDropFile>(event))
                ++drops;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());

    server.Invoke(
        [&]
        {
            server.Enter(0, surface, 110);
            server.Button(0, 111);
        });
    server.Settle(context);
    const std::array<std::byte, 16> previewPixels{};
    const LWS::BitmapBuffer preview{
        previewPixels, LWS::BitmapPixelFormat::Bgra8Premultiplied, LWS::BitmapRowOrder::TopDown, 2, 2, 8};
    REQUIRE(window.BeginFileDrag("/tmp/thumbnail.png", &preview, {1, 1}) == LWS::Result::Success);
    server.Settle(context);

    server.Invoke([&] { server.Leave(0, surface, 112); });
    server.Settle(context);
    server.Invoke([&] { server.OfferText("file:///tmp/thumbnail.png\r\n", "text/uri-list", surface); });
    server.Settle(context);
    server.Invoke([&] { server.Drop(); });
    server.Settle(context);
    // The source must release pointer state on physical drop, before the destination finishes reading the URI list.
    REQUIRE(captureLost == 1);
    for (int attempt = 0; attempt < 4 && drops == 0; ++attempt)
    {
        REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
        server.Settle(context);
    }
    REQUIRE(drops == 1);
    REQUIRE(captureLost == 1);

    server.Invoke(
        [&]
        {
            server.Enter(0, surface, 120);
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_button(pointer, 121, 3, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            wl_pointer_send_button(pointer, 122, 4, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
        });
    server.Settle(context);
    REQUIRE(presses == 2);
    REQUIRE(releases == 1);
    REQUIRE(captureLost == 1);
}

TEST_CASE("Wayland file drag completion releases pointer capture before preview buffer release",
          "[wayland][protocol][drag-drop]")
{
    ProtocolServer server(false, false, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = *LWS::Wayland::GetSurface(window);
    const auto surfaceId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(surface));
    unsigned captureLost{}, presses{}, releases{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseCaptureLost>(event))
                ++captureLost;
            else if (const auto* button = std::get_if<LWS::EventMouseButton>(&event))
                button->pressed ? ++presses : ++releases;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    server.Invoke(
        [&]
        {
            server.holdOutgoingDragIconBuffers = true;
            server.Enter(0, surfaceId, 100);
            server.Button(0, 101);
        });
    server.Settle(context);

    const std::array<std::byte, 16> previewPixels{};
    const LWS::BitmapBuffer preview{
        previewPixels, LWS::BitmapPixelFormat::Bgra8Premultiplied, LWS::BitmapRowOrder::TopDown, 2, 2, 8};
    REQUIRE(window.BeginFileDrag("/tmp/first.txt", &preview, {1, 1}) == LWS::Result::Success);
    server.Settle(context);
    const auto firstSource = server.outgoingDragSource;
    const auto firstIcon = wl_resource_get_id(server.outgoingDragIcon);
    const int completion = GENERATE(0, 1, 2);
    REQUIRE(firstSource);
    REQUIRE(server.surfaces.at(firstIcon)->heldBuffers.size() == 1);

    server.Invoke(
        [&]
        {
            if (completion != 0)
            {
                wl_data_source_send_dnd_drop_performed(firstSource);
                if (completion == 1)
                    wl_data_source_send_dnd_finished(firstSource);
            }
            else
                wl_data_source_send_cancelled(firstSource);
        });
    server.Settle(context);
    REQUIRE(captureLost == 1);
    REQUIRE(server.surfaces.at(firstIcon)->heldBuffers.size() == 1);
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            server.Enter(0, surfaceId, 102);
            wl_pointer_send_button(pointer, 103, 3, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            // A destination can cancel the transfer after the pointer has started its next gesture.
            if (completion == 2)
                wl_data_source_send_cancelled(firstSource);
            wl_pointer_send_button(pointer, 104, 4, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
        });
    server.Settle(context);
    REQUIRE(presses == 2);
    REQUIRE(releases == 1);
    REQUIRE(captureLost == 1);
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_button(pointer, 105, 5, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
        });
    server.Settle(context);

    const auto retry = window.BeginFileDrag("/tmp/second.txt", &preview, {1, 1});
    if (retry == LWS::Result::Success)
    {
        server.Settle(context);
        REQUIRE(server.outgoingDragStarts == 2);
        const auto secondSource = server.outgoingDragSource;
        const auto secondIcon = wl_resource_get_id(server.outgoingDragIcon);
        REQUIRE(secondIcon != firstIcon);
        CHECK(server.surfaces.at(secondIcon)->heldBuffers.size() == 1);
        server.Invoke([&] { wl_data_source_send_cancelled(secondSource); });
        server.Settle(context);
        server.Invoke(
            [&]
            {
                for (const auto icon : {firstIcon, secondIcon})
                {
                    auto& held = server.surfaces.at(icon)->heldBuffers;
                    for (auto* buffer : held)
                        wl_buffer_send_release(buffer);
                    held.clear();
                }
            });
        server.Settle(context);
    }
    else
    {
        server.Invoke(
            [&]
            {
                auto& held = server.surfaces.at(firstIcon)->heldBuffers;
                for (auto* buffer : held)
                    wl_buffer_send_release(buffer);
                held.clear();
            });
        server.Settle(context);
    }
    CHECK(retry == LWS::Result::Success);
}

TEST_CASE("Wayland cursor selection stays local through focus and capability transitions",
          "[wayland][protocol][cursor]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window first(context), second(context);
    REQUIRE(first.Create(Config()) == LWS::Result::Success);
    REQUIRE(second.Create(Config()) == LWS::Result::Success);
    server.Settle(context);
    const auto a = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(first)));
    const auto b = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(second)));
    const auto cursor = LWS::Cursor::FromShape(LWS::CursorShape::Hand);
    REQUIRE(first.SetMouseCursor(cursor) == LWS::Result::Success);
    REQUIRE(second.SetMouseCursor(cursor) == LWS::Result::Success);
    bool nestedLeave = false;
    unsigned motions = 0;
    auto leaveListener = first.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseLeave>(event) && !nestedLeave)
            {
                nestedLeave = true;
                std::ignore = context.ProcessMessages();
            }
            return LWS::EventResponse::Unhandled;
        });
    auto motionListener = second.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseMove>(event))
                ++motions;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(leaveListener.has_value());
    REQUIRE(motionListener.has_value());
    server.Invoke([&] { server.Enter(0, a, 11); });
    server.Settle(context);
    REQUIRE(first.IsMouseInClientRect());
    server.Invoke(
        [&]
        {
            server.Leave(0, a, 12);
            server.Enter(0, b, 13);
        });
    server.Settle(context);
    REQUIRE_FALSE(first.IsMouseInClientRect());
    REQUIRE(second.IsMouseInClientRect());
    REQUIRE(nestedLeave);
    server.Invoke(
        [&]
        { wl_pointer_send_motion(server.seats[0]->pointers.at(0), 1, wl_fixed_from_int(25), wl_fixed_from_int(33)); });
    server.Settle(context);
    REQUIRE(motions == 1);
    server.Invoke(
        [&]
        {
            auto* keyboard = server.seats[0]->keyboards.at(0);
            wl_array keys{};
            wl_keyboard_send_enter(keyboard, 14, server.surfaces.at(b)->surface, &keys);
            wl_keyboard_send_key(keyboard, 15, 1, 30, WL_KEYBOARD_KEY_STATE_PRESSED);
        });
    server.Settle(context);
    REQUIRE(second.HasKeyboardFocus());
    REQUIRE(context.IsKeyPressed(LWS::KeyCode::A).value());
    unsigned before{}, after{};
    bool hidden{};
    uint32_t serial{};
    server.Invoke([&] { before = server.cursorRequests; });
    REQUIRE(first.SetMouseCursorVisible(false) == LWS::Result::Success);
    server.Settle(context);
    server.Invoke([&] { after = server.cursorRequests; });
    REQUIRE(after == before);
    REQUIRE(second.SetMouseCursorVisible(false) == LWS::Result::Success);
    server.Settle(context);
    server.Invoke(
        [&]
        {
            hidden = server.cursorHidden;
            serial = server.cursorSerial;
        });
    REQUIRE(hidden);
    REQUIRE(serial == 13);
    server.Invoke([&] { server.Capabilities(0, 0); });
    server.Settle(context);
    REQUIRE_FALSE(second.IsMouseInClientRect());
    REQUIRE_FALSE(second.HasKeyboardFocus());
    REQUIRE_FALSE(context.IsKeyPressed(LWS::KeyCode::A).value());
    server.Invoke([&] { before = server.cursorRequests; });
    REQUIRE(second.SetMouseCursorVisible(true) == LWS::Result::Success);
    server.Settle(context);
    server.Invoke([&] { after = server.cursorRequests; });
    REQUIRE(after == before);
    server.Invoke([&] { server.Capabilities(0, WL_SEAT_CAPABILITY_POINTER); });
    server.Settle(context);
    server.Invoke([&] { server.Enter(0, b, 99); });
    server.Settle(context);
    REQUIRE(second.IsMouseInClientRect());
    constexpr std::array<std::byte, 4> cursorPixel{std::byte{0x33}, std::byte{0x22}, std::byte{0x11}, std::byte{0xff}};
    const auto customCursor = LWS::Cursor::FromBitmap({.pixels = cursorPixel, .width = 1, .height = 1, .rowPitch = 4},
                                                      {0, 0});
    REQUIRE(customCursor.has_value());
    unsigned cursorRequestsBeforeCustom{}, cursorRequestsAfterCustom{};
    server.Invoke([&] { cursorRequestsBeforeCustom = server.cursorRequests; });
    REQUIRE(second.SetMouseCursor(*customCursor) == LWS::Result::Success);
    server.Settle(context);
    bool customBufferAttached = false;
    bool customCursorSelected = false;
    bool cursorHasSharedBuffer = false;
    int cursorBufferWidth = 0, cursorBufferHeight = 0;
    std::array<uint8_t, 4> cursorBufferPixel{};
    server.Invoke(
        [&]
        {
            cursorRequestsAfterCustom = server.cursorRequests;
            customCursorSelected = server.cursorSurface != nullptr && !server.cursorHidden;
            if (server.cursorSurface != nullptr)
            {
                const auto& cursorSurface = *static_cast<ProtocolServer::Surface*>(
                    wl_resource_get_user_data(server.cursorSurface));
                if (wl_shm_buffer* buffer = wl_shm_buffer_get(cursorSurface.lastCommittedBuffer); buffer != nullptr)
                {
                    cursorHasSharedBuffer = true;
                    wl_shm_buffer_begin_access(buffer);
                    const auto* pixel = static_cast<const uint8_t*>(wl_shm_buffer_get_data(buffer));
                    cursorBufferWidth = wl_shm_buffer_get_width(buffer);
                    cursorBufferHeight = wl_shm_buffer_get_height(buffer);
                    std::copy_n(pixel, cursorBufferPixel.size(), cursorBufferPixel.begin());
                    customBufferAttached = cursorBufferWidth == 1 && cursorBufferHeight == 1 &&
                                           cursorBufferPixel == std::array<uint8_t, 4>{0x33, 0x22, 0x11, 0xff};
                    wl_shm_buffer_end_access(buffer);
                }
            }
        });
    REQUIRE(cursorRequestsAfterCustom > cursorRequestsBeforeCustom);
    REQUIRE(customCursorSelected);
    INFO("shm=" << cursorHasSharedBuffer << ", size=" << cursorBufferWidth << "x" << cursorBufferHeight
                << ", rgba=" << int(cursorBufferPixel[0]) << "," << int(cursorBufferPixel[1]) << ","
                << int(cursorBufferPixel[2]) << "," << int(cursorBufferPixel[3]));
    REQUIRE(customBufferAttached);
    REQUIRE(second.SetMouseCursor(LWS::Cursor::FromShape(LWS::CursorShape::Arrow)) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(second.SetMouseCursorVisible(false) == LWS::Result::Success);
    server.Settle(context);
    server.Invoke([&] { serial = server.cursorSerial; });
    REQUIRE(serial == 99);
    bool removedDuringLeave = false;
    auto removalListener = second.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseLeave>(event) && !removedDuringLeave)
            {
                removedDuringLeave = true;
                server.Invoke([&] { server.RemoveSeat(0); });
                server.Invoke([] {});  // Ensure global_remove is flushed before nested dispatch.
                std::ignore = context.ProcessMessages();
            }
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(removalListener.has_value());
    server.Invoke([&] { server.Capabilities(0, 0); });
    server.Settle(context);
    REQUIRE(removedDuringLeave);
    REQUIRE_FALSE(second.IsMouseInClientRect());
    size_t promotedPointers{};
    server.Invoke([&] { promotedPointers = server.seats[1]->pointers.size(); });
    REQUIRE(promotedPointers == 1);
    server.Invoke(
        [&]
        {
            server.Enter(1, b, 120);
            wl_pointer_send_motion(server.seats[1]->pointers.at(0), 2, wl_fixed_from_int(40), wl_fixed_from_int(50));
        });
    server.Settle(context);
    REQUIRE(second.IsMouseInClientRect());
    REQUIRE(motions == 2);
}

TEST_CASE("Wayland border hover overrides the viewer canvas cursor with a resize cursor",
          "[wayland][protocol][cursor][resize]")
{
    #ifdef LWS_TEST_CURSOR_SHAPE
    const bool useCursorShapeManager = GENERATE(false, true);
    #else
    constexpr bool useCursorShapeManager = false;
    #endif
    const bool compositorConsumesRelease = GENERATE(false, true);
    ProtocolServer server(false, true, false, 1, false, useCursorShapeManager);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.styles = LWS::WindowStyle::ResizableBorder;
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    LWS::Window canvas(context);
    auto canvasConfig = Config();
    canvasConfig.parent = &window;
    canvasConfig.position = LWS::Point{0, 32};
    canvasConfig.clientSize = LWS::LogicalSize{101, 19};
    canvasConfig.visible = true;
    REQUIRE(canvas.Create(canvasConfig) == LWS::Result::Success);
    constexpr std::array<std::byte, 4> clientCursorPixel{std::byte{0x33}, std::byte{0x22}, std::byte{0x11},
                                                         std::byte{0xff}};
    const auto clientCursor = LWS::Cursor::FromBitmap(
        {.pixels = clientCursorPixel, .width = 1, .height = 1, .rowPitch = 4}, {0, 0});
    REQUIRE(clientCursor.has_value());
    REQUIRE(window.SetMouseCursor(*clientCursor) == LWS::Result::Success);
    REQUIRE(canvas.SetMouseCursor(*clientCursor) == LWS::Result::Success);
    server.Settle(context);

    const uint32_t surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    const uint32_t canvasSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(canvas)));
    wl_resource* clientCursorBuffer{};
    bool clientCursorSurfaceCreated{};
    int clientCursorWidth{}, clientCursorHeight{};
    server.Invoke([&] { server.Enter(0, canvasSurface, 700); });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            clientCursorSurfaceCreated = server.cursorSurface != nullptr;
            if (clientCursorSurfaceCreated)
            {
                clientCursorBuffer = static_cast<ProtocolServer::Surface*>(
                                         wl_resource_get_user_data(server.cursorSurface))
                                         ->lastCommittedBuffer;
                if (wl_shm_buffer* buffer = wl_shm_buffer_get(clientCursorBuffer); buffer != nullptr)
                {
                    clientCursorWidth = wl_shm_buffer_get_width(buffer);
                    clientCursorHeight = wl_shm_buffer_get_height(buffer);
                }
            }
        });
    REQUIRE(clientCursorSurfaceCreated);
    REQUIRE(clientCursorBuffer != nullptr);

    unsigned cursorRequestsBefore{}, cursorRequestsAfter{};
    int resizeCursorWidth{}, resizeCursorHeight{};
    unsigned shapeRequestsBefore{}, shapeRequestsAfter{};
    uint32_t shapeSerial{}, shape{};
    server.Invoke(
        [&]
        {
            cursorRequestsBefore = server.cursorRequests;
    #ifdef LWS_TEST_CURSOR_SHAPE
            shapeRequestsBefore = server.cursorShapeRequests;
    #endif
        });
    server.Invoke(
        [&]
        {
            server.Leave(0, canvasSurface, 701);
            wl_pointer_send_enter(server.seats[0]->pointers.at(0), 702, server.surfaces.at(surface)->surface,
                                  wl_fixed_from_int(0), wl_fixed_from_int(40));
        });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            cursorRequestsAfter = server.cursorRequests;
    #ifdef LWS_TEST_CURSOR_SHAPE
            shapeRequestsAfter = server.cursorShapeRequests;
            shapeSerial = server.cursorShapeSerial;
            shape = server.cursorShape;
    #endif
            if (server.cursorSurface != nullptr)
            {
                const auto* cursorSurface = static_cast<ProtocolServer::Surface*>(
                    wl_resource_get_user_data(server.cursorSurface));
                if (wl_shm_buffer* buffer = wl_shm_buffer_get(cursorSurface->lastCommittedBuffer); buffer != nullptr)
                {
                    resizeCursorWidth = wl_shm_buffer_get_width(buffer);
                    resizeCursorHeight = wl_shm_buffer_get_height(buffer);
                }
            }
        });

    INFO("client cursor=" << clientCursorWidth << "x" << clientCursorHeight << " resize cursor=" << resizeCursorWidth
                          << "x" << resizeCursorHeight << " requests=" << cursorRequestsBefore << "->"
                          << cursorRequestsAfter);
    if (useCursorShapeManager)
    {
        REQUIRE(shapeRequestsAfter > shapeRequestsBefore);
        REQUIRE(shapeSerial == 702);
        REQUIRE(shape == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
    }
    else
    {
        REQUIRE(cursorRequestsAfter > cursorRequestsBefore);
        REQUIRE((resizeCursorWidth != clientCursorWidth || resizeCursorHeight != clientCursorHeight));
    }

    server.Invoke([&] { server.Button(0, 703); });
    server.Settle(context);
    unsigned resizeRequests{};
    uint32_t resizeEdge{};
    server.Invoke(
        [&]
        {
            const auto& native = *server.surfaces.at(surface);
            resizeRequests = native.resizes;
            resizeEdge = native.resizeEdge;
        });
    REQUIRE(resizeRequests == 1);
    REQUIRE(resizeEdge == XDG_TOPLEVEL_RESIZE_EDGE_LEFT);

    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            xdg_toplevel_send_configure(native.toplevel, 121, 71, &states);
            xdg_surface_send_configure(native.shell, 704);
        });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            cursorRequestsBefore = server.cursorRequests;
#ifdef LWS_TEST_CURSOR_SHAPE
            shapeRequestsBefore = server.cursorShapeRequests;
#endif
        });
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            if (compositorConsumesRelease)
            {
                server.Leave(0, surface, 705);
                wl_pointer_send_enter(pointer, 706, server.surfaces.at(surface)->surface,
                                      wl_fixed_from_int(0), wl_fixed_from_int(40));
            }
            else
                wl_pointer_send_button(pointer, 705, 101, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
        });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            cursorRequestsAfter = server.cursorRequests;
#ifdef LWS_TEST_CURSOR_SHAPE
            shapeRequestsAfter = server.cursorShapeRequests;
            shapeSerial = server.cursorShapeSerial;
            shape = server.cursorShape;
#endif
        });
    if (useCursorShapeManager)
    {
        REQUIRE(shapeRequestsAfter > shapeRequestsBefore);
        REQUIRE(shapeSerial == (compositorConsumesRelease ? 706 : 702));
        REQUIRE(shape == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE);
    }
    else
        REQUIRE(cursorRequestsAfter > cursorRequestsBefore);
}

    #ifdef LWS_TEST_XDG_ACTIVATION
TEST_CASE("Wayland activation forwards the matching input serial and source surface", "[wayland][protocol][activation]")
{
    ProtocolServer server(false, false, true, 1, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window source(context);
    LWS::Window target(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(source.Create(config) == LWS::Result::Success);
    REQUIRE(target.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto sourceSurface = LWS::Wayland::GetSurface(source);
    const auto targetSurface = LWS::Wayland::GetSurface(target);
    REQUIRE(sourceSurface.has_value());
    REQUIRE(targetSurface.has_value());
    const auto sourceId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*sourceSurface));
    const auto targetId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*targetSurface));
    server.Invoke(
        [&]
        {
            server.Enter(0, sourceId, 900);
            server.Button(0, 901);
        });
    server.Settle(context);

    REQUIRE(context.Supports(LWS::PlatformFeature::ProgrammaticActivation).value());
    REQUIRE(target.RequestActivation() == LWS::Result::Success);
    server.Settle(context);

    unsigned tokenRequests{}, activationRequests{};
    uint32_t serial{};
    wl_resource* activationSeat{};
    wl_resource* inputSurface{};
    wl_resource* sourceSurfaceResource{};
    wl_resource* targetSurfaceResource{};
    wl_resource* activatedSurface{};
    server.Invoke(
        [&]
        {
            tokenRequests = server.activationTokenRequests;
            activationRequests = server.activationRequests;
            serial = server.activationSerial;
            activationSeat = server.activationSeat;
            inputSurface = server.activationInputSurface;
            sourceSurfaceResource = server.surfaces.at(sourceId)->surface;
            targetSurfaceResource = server.surfaces.at(targetId)->surface;
            activatedSurface = server.activationTargetSurface;
        });
    REQUIRE(tokenRequests == 1);
    REQUIRE(activationRequests == 1);
    REQUIRE(serial == 901);
    REQUIRE(activationSeat != nullptr);
    REQUIRE(inputSurface == sourceSurfaceResource);
    REQUIRE(activatedSurface == targetSurfaceResource);
}
    #endif

TEST_CASE("Wayland current monitor follows the surface output association", "[wayland][protocol][monitor]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    REQUIRE(window.Create(Config()) == LWS::Result::Success);
    server.Settle(context);
    unsigned monitorChanges{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            monitorChanges += std::holds_alternative<LWS::EventMonitorConfigurationChanged>(event);
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    server.Invoke([&] { server.AddOutput(); });
    server.Settle(context);
    REQUIRE(context.RefreshMonitors() == LWS::Result::Success);
    auto monitors = context.GetMonitors();
    REQUIRE(monitors.has_value());
    REQUIRE(monitors->size() == 2);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    monitorChanges = 0;
    server.Invoke([&] { server.EnterOutput(surface, 1); });
    server.Settle(context);
    CHECK(monitorChanges > 0);
    monitorChanges = 0;
    const auto current = window.GetCurrentMonitorInfo();
    REQUIRE(current.has_value());
    REQUIRE(current->handle == monitors->at(1).handle);

    server.Invoke([&] { server.Scale(2); });
    server.Settle(context);
    CHECK(monitorChanges > 0);
    const auto updated = window.GetCurrentMonitorInfo();
    REQUIRE(updated.has_value());
    CHECK(updated->contentScale.x == 2.0);

    monitorChanges = 0;
    server.Invoke([&] { server.Scale(2); });
    server.Settle(context);
    CHECK(monitorChanges == 0);

    monitorChanges = 0;
    server.Invoke([&] { server.Mode(1920, 1080); });
    server.Settle(context);
    CHECK(monitorChanges > 0);
    const auto resized = window.GetCurrentMonitorInfo();
    REQUIRE(resized.has_value());
    CHECK(resized->pixelSize.x == 1920);
    CHECK(resized->pixelSize.y == 1080);
    CHECK(resized->monitorRect.GetWidth() == 960);
    CHECK(resized->monitorRect.GetHeight() == 540);
}

TEST_CASE("Wayland resize and scale wait for native configuration", "[wayland][protocol][metrics]")
{
    bool fractional = false;
    SECTION("integer") {}
    SECTION("fractional")
    {
        fractional = true;
    }
    ProtocolServer server(fractional);
    server.Invoke([&] { server.configureOnCommit = false; });
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    unsigned updates{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* metrics = std::get_if<LWS::EventClientAreaSizeChanged>(&event))
            {
                ++updates;
                REQUIRE(window.IsConfigured());
                REQUIRE(metrics->size.pixels.has_value());
                REQUIRE(window.GetClientAreaMetrics() == metrics->size);
            }
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Settle(context);
    for (int phase = 0; phase < 2; ++phase)
    {
        CAPTURE(phase);
        if (phase != 0)
            REQUIRE(window.SetVisible(false) == LWS::Result::Success);
        const auto before = updates;
        REQUIRE_FALSE(window.IsConfigured());
        REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
        const LWS::LogicalSize requested{200 + phase * 100, 100 + phase * 100};
        REQUIRE(window.RequestPlacement({.clientSize = requested}) == LWS::Result::Success);
        REQUIRE(window.GetClientAreaMetrics().logical == requested);
        REQUIRE_FALSE(window.IsConfigured());
        REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
        server.Invoke(
            [&]
            {
                server.EnterOutput(id);
                if (fractional)
                    server.Fractional(id, phase == 0 ? 150 : 240);
                else
                    server.Scale(phase + 2);
            });
        server.Settle(context);
        REQUIRE_FALSE(window.IsConfigured());
        REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
        REQUIRE(updates == before);
        if (phase != 0)
        {
            REQUIRE(window.SetVisible(true) == LWS::Result::Success);
            server.Settle(context);
            REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
        }
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(id);
                wl_array states{};
                xdg_toplevel_send_configure(native.toplevel, 0, 0, &states);
                xdg_surface_send_configure(native.shell, phase + 1);
            });
        server.Settle(context);
        REQUIRE(window.IsConfigured());
        REQUIRE(window.GetClientAreaMetrics().logical == requested);
        const double scale = fractional ? (phase == 0 ? 1.25 : 2.0) : phase + 2;
        REQUIRE(window.GetClientAreaMetrics().pixels ==
                LWS::PixelSize{static_cast<int32_t>(requested.x * scale), static_cast<int32_t>(requested.y * scale)});
        REQUIRE(updates == before + 1);
    }
}

TEST_CASE("Wayland child resize commits viewport and input region together", "[wayland][protocol][resize]")
{
    ProtocolServer server(true, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);

    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);

    LWS::Window child(context);
    auto childConfig = Config();
    childConfig.parent = &parent;
    childConfig.position = LWS::Point{12, 16};
    childConfig.clientSize = LWS::LogicalSize{40, 24};
    childConfig.visible = true;
    REQUIRE(child.Create(childConfig) == LWS::Result::Success);
    server.Settle(context);

    const auto nativeSurface = LWS::Wayland::GetSurface(child);
    REQUIRE(nativeSurface.has_value());
    const auto surfaceId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*nativeSurface));
    unsigned commitsBefore{}, inputRegionsBefore{}, viewportDestinationsBefore{}, coherentCommitsBefore{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(surfaceId);
            commitsBefore = surface.commits;
            inputRegionsBefore = surface.inputRegionRequests;
            viewportDestinationsBefore = surface.viewportDestinationRequests;
            coherentCommitsBefore = surface.commitsWithInputRegionAndViewport;
        });

    REQUIRE(child.RequestPlacement({.clientSize = LWS::LogicalSize{80, 48}}) == LWS::Result::Success);
    server.Settle(context);

    unsigned commitsAfter{}, inputRegionsAfter{}, viewportDestinationsAfter{}, coherentCommitsAfter{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(surfaceId);
            commitsAfter = surface.commits;
            inputRegionsAfter = surface.inputRegionRequests;
            viewportDestinationsAfter = surface.viewportDestinationRequests;
            coherentCommitsAfter = surface.commitsWithInputRegionAndViewport;
        });

    REQUIRE(inputRegionsAfter == inputRegionsBefore + 1);
    REQUIRE(viewportDestinationsAfter == viewportDestinationsBefore + 1);
    REQUIRE(commitsAfter == commitsBefore + 1);
    REQUIRE(coherentCommitsAfter == coherentCommitsBefore + 1);
}

TEST_CASE("Wayland unchanged configure skips redundant child repaint", "[wayland][protocol][resize]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    unsigned paints{}, sizeChanges{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventPaint>(event))
                ++paints;
            if (std::holds_alternative<LWS::EventClientAreaSizeChanged>(event))
                ++sizeChanges;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    const auto initialMetrics = window.GetClientAreaMetrics();
    REQUIRE(initialMetrics.logical.x > 0);
    REQUIRE(initialMetrics.logical.y > 0);

    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            xdg_toplevel_send_configure(native.toplevel, initialMetrics.logical.x, initialMetrics.logical.y, &states);
            xdg_surface_send_configure(native.shell, 900);
        });
    server.Settle(context);

    REQUIRE(paints == 0);
    REQUIRE(sizeChanges == 0);
}

TEST_CASE("Wayland show-state listeners observe the last published metrics", "[wayland][protocol][metrics]")
{
    bool hideFromState = false;
    SECTION("published metrics") {}
    SECTION("hide before metrics")
    {
        hideFromState = true;
    }
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto previous = window.GetClientAreaMetrics();
    bool stateObserved = false;
    bool metricsObserved = false;
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* state = std::get_if<LWS::EventShowStateChanged>(&event))
            {
                REQUIRE(state->state == LWS::WindowShowState::Maximized);
                REQUIRE(window.GetClientAreaMetrics() == previous);
                REQUIRE_FALSE(metricsObserved);
                stateObserved = true;
                if (hideFromState)
                    REQUIRE(window.SetVisible(false) == LWS::Result::Success);
            }
            if (const auto* metrics = std::get_if<LWS::EventClientAreaSizeChanged>(&event))
            {
                REQUIRE(stateObserved);
                REQUIRE(window.GetClientAreaMetrics() == metrics->size);
                metricsObserved = true;
            }
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(id);
            uint32_t maximized = XDG_TOPLEVEL_STATE_MAXIMIZED;
            wl_array states{sizeof(maximized), sizeof(maximized), &maximized};
            xdg_toplevel_send_configure(native.toplevel, 640, 480, &states);
            xdg_surface_send_configure(native.shell, 2);
        });
    server.Settle(context);
    REQUIRE(stateObserved);
    if (hideFromState)
    {
        REQUIRE_FALSE(metricsObserved);
        REQUIRE_FALSE(window.IsConfigured());
        REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
    }
    else
    {
        REQUIRE(metricsObserved);
        REQUIRE(window.GetClientAreaMetrics() != previous);
    }
}

TEST_CASE("Wayland metrics retain logical size while native dimensions are unavailable", "[wayland][protocol][metrics]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    {
        LWS::Window initiallyHidden(context);
        REQUIRE(initiallyHidden.Create(Config()) == LWS::Result::Success);
        server.Settle(context);
        REQUIRE(initiallyHidden.IsConfigured());
        const auto metrics = initiallyHidden.GetClientAreaMetrics();
        REQUIRE(initiallyHidden.SetVisible(true) == LWS::Result::Success);
        REQUIRE(initiallyHidden.IsConfigured());
        REQUIRE(initiallyHidden.GetClientAreaMetrics() == metrics);
        server.Settle(context);
        REQUIRE(initiallyHidden.IsConfigured());
    }
    LWS::Window window(context);
    REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
    auto config = Config();
    config.visible = true;
    config.title = "Remap title";
    REQUIRE(LWS::Wayland::SetAppId(window, "lws.remap.test") == LWS::Result::Success);
    REQUIRE(window.Create(config) == LWS::Result::Success);
    const auto originalSurface = LWS::Wayland::GetSurface(window);
    REQUIRE(originalSurface.has_value());
    REQUIRE(window.SetClientSizeLimits({.minimum = {40, 30}, .maximum = {800, 600}}) == LWS::Result::Success);
    REQUIRE(window.GetClientAreaMetrics().logical == config.clientSize);
    REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
    REQUIRE(window.RequestPlacement({.position = LWS::Point{10, 20}, .clientSize = LWS::LogicalSize{300, 200}}) ==
            LWS::Result::NotSupported);
    REQUIRE(window.GetClientAreaMetrics().logical == config.clientSize);
    REQUIRE_FALSE(window.GetPlacement().position.has_value());
    server.Settle(context);
    const auto metrics = window.GetClientAreaMetrics();
    REQUIRE(metrics.pixels.has_value());
    REQUIRE(window.SetVisible(false) == LWS::Result::Success);
    REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
    REQUIRE(window.GetClientAreaMetrics().logical == metrics.logical);
    REQUIRE(window.SetTitle("Hidden title") == LWS::Result::Success);
    REQUIRE(window.SetVisible(true) == LWS::Result::Success);
    REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    REQUIRE(surface == originalSurface);
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    // A real new-role initial commit drives configuration; the test does not inject a configure manually.
    server.Settle(context);
    unsigned roles{};
    std::string title, appId;
    LWS::Size minimum{}, maximum{};
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(id);
            roles = native.roleCreations;
            title = native.title;
            appId = native.appId;
            minimum = native.minimum;
            maximum = native.maximum;
        });
    REQUIRE(roles == 2);
    REQUIRE(title == "Hidden title");
    REQUIRE(appId == "lws.remap.test");
    REQUIRE(minimum == LWS::Size{40, 30});
    REQUIRE(maximum == LWS::Size{800, 600});
    REQUIRE(window.IsConfigured());
    REQUIRE(window.GetClientAreaMetrics() == metrics);
    REQUIRE(window.Destroy() == LWS::Result::Success);
    REQUIRE(window.GetClientAreaMetrics().logical == metrics.logical);
    REQUIRE_FALSE(window.GetClientAreaMetrics().pixels.has_value());
}

TEST_CASE("Wayland maximization submits the complete target before configuration", "[wayland][protocol][maximize]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    REQUIRE(window.Create(Config()) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke([&] { server.surfaces.at(id)->stateRequests.clear(); });
    REQUIRE(window.SetWindowMode(LWS::WindowMode::Fullscreen) == LWS::Result::Success);
    REQUIRE(window.RequestShowState(LWS::WindowShowState::Maximized) == LWS::Result::Success);
    REQUIRE(window.RequestShowState(LWS::WindowShowState::Maximized) == LWS::Result::Success);
    server.Settle(context);
    std::vector<std::string> requests;
    server.Invoke([&] { requests = server.surfaces.at(id)->stateRequests; });
    REQUIRE(requests == std::vector<std::string>{"fullscreen", "windowed", "maximized", "windowed", "maximized"});
}

TEST_CASE("Wayland startup maximization restores the saved client size", "[wayland][protocol][maximize]")
{
    ProtocolServer server;
    server.Invoke([&] { server.configureOnCommit = false; });
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.showState = LWS::WindowShowState::Maximized;
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Settle(context);

    const auto configure = [&](int32_t width, int32_t height, bool maximized, uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(id);
                uint32_t state = XDG_TOPLEVEL_STATE_MAXIMIZED;
                wl_array states{maximized ? sizeof(state) : 0, maximized ? sizeof(state) : 0,
                                maximized ? &state : nullptr};
                xdg_toplevel_send_configure(native.toplevel, width, height, &states);
                xdg_surface_send_configure(native.shell, serial);
            });
        server.Settle(context);
    };

    configure(1920, 1080, true, 1);
    REQUIRE(window.GetReportedShowState() == LWS::WindowShowState::Maximized);
    REQUIRE(window.GetClientAreaMetrics().logical == LWS::LogicalSize{1920, 1080});
    configure(0, 0, false, 2);
    CHECK(window.GetReportedShowState() == LWS::WindowShowState::Restored);
    CHECK(window.GetClientAreaMetrics().logical == config.clientSize);
}

TEST_CASE("Wayland minimization submits the xdg-toplevel request", "[wayland][protocol][minimize]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    REQUIRE(window.Create(Config()) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke([&] { server.surfaces.at(id)->stateRequests.clear(); });

    REQUIRE(window.RequestShowState(LWS::WindowShowState::Minimized) == LWS::Result::Success);
    server.Settle(context);

    std::vector<std::string> requests;
    server.Invoke([&] { requests = server.surfaces.at(id)->stateRequests; });
    REQUIRE(requests == std::vector<std::string>{"minimized"});
}

TEST_CASE("Wayland keeps routing a pressed pointer grab after pointer leave", "[wayland][protocol][input]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context), nextWindow(context);
    REQUIRE(window.Create(Config()) == LWS::Result::Success);
    REQUIRE(nextWindow.Create(Config()) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    const auto nextSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(nextWindow)));
    unsigned presses{}, releases{}, motions{}, leaves{}, captureLosses{};
    double nextWheelSteps{}, firstWheelSteps{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event))
                button->pressed ? ++presses : ++releases;
            else if (std::holds_alternative<LWS::EventMouseMove>(event))
                ++motions;
            else if (std::holds_alternative<LWS::EventMouseLeave>(event))
                ++leaves;
            else if (std::holds_alternative<LWS::EventMouseCaptureLost>(event))
                ++captureLosses;
            else if (const auto* wheel = std::get_if<LWS::EventMouseWheel>(&event))
                firstWheelSteps += wheel->steps();
            return LWS::EventResponse::Unhandled;
        });
    auto nextListener = nextWindow.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* wheel = std::get_if<LWS::EventMouseWheel>(&event))
                nextWheelSteps += wheel->steps();
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    REQUIRE(nextListener.has_value());

    server.Invoke([&] { server.Enter(0, surface, 11); });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_button(pointer, 12, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
        });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            server.Leave(0, surface, 13);
            server.Enter(0, nextSurface, 14);
            wl_pointer_send_motion(pointer, 2, wl_fixed_from_int(18), wl_fixed_from_int(20));
            wl_pointer_send_button(pointer, 14, 3, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);

    REQUIRE(presses == 1);
    REQUIRE(releases == 1);
    REQUIRE(motions == 1);
    REQUIRE(captureLosses == 0);
    REQUIRE(nextWheelSteps == -1.0);

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_button(pointer, 15, 4, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            server.Leave(0, nextSurface, 16);
            server.Enter(0, surface, 17);
            server.Leave(0, surface, 18);
            wl_pointer_send_button(pointer, 19, 5, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);
    REQUIRE(firstWheelSteps == 0.0);
    REQUIRE(nextWheelSteps == -1.0);

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            server.Enter(0, surface, 20);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);
    REQUIRE(firstWheelSteps == -1.0);

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_button(pointer, 21, 6, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            server.Leave(0, surface, 22);
            wl_pointer_send_motion(pointer, 7, wl_fixed_from_int(500), wl_fixed_from_int(500));
            wl_pointer_send_button(pointer, 23, 8, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
        });
    server.Settle(context);
    REQUIRE(leaves == 2);
}

TEST_CASE("Wayland delivers wheel and click input after the surface receives pointer focus",
          "[wayland][protocol][input]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    unsigned presses{}, releases{};
    double wheelSteps{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event))
                button->pressed ? ++presses : ++releases;
            else if (const auto* wheel = std::get_if<LWS::EventMouseWheel>(&event))
                wheelSteps += wheel->steps();
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            server.Enter(0, surface, 21);
            wl_pointer_send_button(pointer, 22, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            wl_pointer_send_button(pointer, 23, 2, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);

    REQUIRE(presses == 1);
    REQUIRE(releases == 1);
    REQUIRE(wheelSteps == -1.0);
}

#ifdef LWS_TEST_UI
TEST_CASE("Wayland divider follows the pointer across a canvas subsurface", "[ui][wayland][protocol][input]")
{
    ProtocolServer server(true, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context), canvas(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    auto childConfig = config;
    childConfig.parent = &window;
    childConfig.position = LWS::Point{0, 12};
    childConfig.clientSize = LWS::LogicalSize{101, 20};
    REQUIRE(canvas.Create(childConfig) == LWS::Result::Success);
    server.Settle(context);

    LWSUI::UIHost host(window);
    auto root = std::make_unique<LWSUI::SplitPanel>(std::make_unique<LWSUI::Label>("Image"),
                                                   std::make_unique<LWSUI::Label>("Thumbnails"));
    auto& split = *root;
    host.SetRoot(std::move(root));
    host.Update();
    const auto start = split.Divider().Bounds().y;
    const auto parentId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    const auto canvasId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(canvas)));
    const auto enter = [&](uint32_t id, uint32_t serial, int y)
    {
        wl_pointer_send_enter(server.seats[0]->pointers.at(0), serial, server.surfaces.at(id)->surface,
                              wl_fixed_from_int(40), wl_fixed_from_int(y));
    };
    server.Invoke(
        [&]
        {
            enter(parentId, 40, int(start) + 2);
            server.Button(0, 41);
        });
    server.Settle(context);
    REQUIRE(split.Dragging());

    // KWin can enter the canvas during a divider drag. Its next motion uses canvas coordinates.
    server.Invoke(
        [&]
        {
            server.Leave(0, parentId, 42);
            enter(canvasId, 42, int(start) - 14);
            server.Motion(0, 40, int(start) - 14);
        });
    server.Settle(context);
    host.Update();
    REQUIRE(split.Divider().Bounds().y == start - 4);

    server.Invoke(
        [&]
        {
            server.Leave(0, canvasId, 43);
            enter(parentId, 43, int(start));
            server.Motion(0, 40, int(start));
        });
    server.Settle(context);
    host.Update();
    REQUIRE(split.Divider().Bounds().y == start - 2);
    server.Invoke([&] {
        wl_pointer_send_button(server.seats[0]->pointers.at(0), 44, 102, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
    });
    server.Settle(context);
    REQUIRE_FALSE(split.Dragging());
}
#endif

TEST_CASE("Wayland pointer lock pans from relative motion beyond desktop edges", "[wayland][protocol][input][pointer-lock]")
{
    ProtocolServer server(true, true, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context), canvas(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    auto canvasConfig = Config();
    canvasConfig.parent = &window;
    canvasConfig.clientSize = LWS::LogicalSize{80, 45};
    canvasConfig.visible = true;
    REQUIRE(canvas.Create(canvasConfig) == LWS::Result::Success);
    server.Settle(context);
    const auto canvasSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(canvas)));
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Invoke(
        [&]
        {
            wl_pointer_send_enter(server.seats[0]->pointers.at(0), 40, server.surfaces.at(canvasSurface)->surface,
                                  wl_fixed_from_int(20), wl_fixed_from_int(30));
        });
    server.Settle(context);

    std::vector<LWS::EventMouseMove> moves;
    std::vector<LWS::Result> lockResults;
    auto listener = canvas.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* move = std::get_if<LWS::EventMouseMove>(&event))
                moves.push_back(*move);
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event);
                button && button->button == LWS::MouseButton::Right)
                lockResults.push_back(canvas.SetPointerLocked(button->pressed));
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    const auto panButton = [&](uint32_t serial, uint32_t state)
    {
        server.Invoke([&] { wl_pointer_send_button(server.seats[0]->pointers.at(0), serial, serial, 0x111, state); });
        server.Settle(context);
    };
    panButton(41, WL_POINTER_BUTTON_STATE_PRESSED);
    REQUIRE(lockResults == std::vector{LWS::Result::Success});
    server.Invoke(
        [&]
        {
            REQUIRE(server.lockedSurface == server.surfaces.at(surface)->surface);
            REQUIRE(server.relativePointer != nullptr);
            const auto relative = [&](double dx, double dy)
            {
                // relative_motion sends accelerated and unaccelerated deltas.
                wl_resource_post_event(server.relativePointer, 0, 0U, 1U, wl_fixed_from_double(dx),
                                       wl_fixed_from_double(dy), wl_fixed_from_double(dx), wl_fixed_from_double(dy));
            };
            relative(25.5, -14.25);
            relative(0.5, -0.75);
            server.Motion(0, 790, 590);
        });
    server.Settle(context);

    REQUIRE(moves.size() == 2);
    CHECK(moves[0].delta == LWS::Point{25, -14});
    CHECK(moves[1].delta == LWS::Point{1, -1});
    CHECK(moves[0].position == LWS::Point{20, 30});
    CHECK(moves[1].position == LWS::Point{20, 30});
    panButton(42, WL_POINTER_BUTTON_STATE_RELEASED);
    REQUIRE(lockResults == std::vector{LWS::Result::Success, LWS::Result::Success});
    server.Invoke(
        [&]
        {
            REQUIRE(server.relativePointer == nullptr);
            server.Motion(0, 22, 32);
        });
    server.Settle(context);
    REQUIRE(moves.size() == 3);
    CHECK(moves.back().position == LWS::Point{22, 32});
}

TEST_CASE("Wayland wheel dispatch uses current hit testing after maximize changes cached pointer state",
          "[wayland][protocol][input]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.styles = LWS::WindowStyle::ResizableBorder;
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    double wheelSteps{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* wheel = std::get_if<LWS::EventMouseWheel>(&event))
                wheelSteps += wheel->steps();
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());

    server.Invoke(
        [&]
        {
            wl_pointer_send_enter(server.seats[0]->pointers.at(0), 31, server.surfaces.at(surface)->surface,
                                  wl_fixed_from_int(5), wl_fixed_from_int(5));
        });
    server.Settle(context);
    REQUIRE_FALSE(window.IsMouseInClientRect());  // Initial pointer location is in the resize border.
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            auto* state = static_cast<uint32_t*>(wl_array_add(&states, sizeof(uint32_t)));
            REQUIRE(state != nullptr);
            *state = XDG_TOPLEVEL_STATE_MAXIMIZED;
            xdg_toplevel_send_configure(native.toplevel, 0, 0, &states);
            xdg_surface_send_configure(native.shell, 901);
            wl_array_release(&states);
        });
    server.Settle(context);
    REQUIRE_FALSE(window.IsMouseInClientRect());  // No pointer motion refreshed the cached value.

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);
    REQUIRE(wheelSteps == -1.0);
}

TEST_CASE("Wayland UI button clicks remain responsive across a toplevel resize", "[ui][wayland][protocol][input]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);

    LWSUI::UIHost host(window);
    auto button = std::make_unique<LWSUI::Button>("thumbnail");
    unsigned clicks{};
    auto click = button->OnClick.Connect([&] { ++clicks; });
    host.SetRoot(std::move(button));
    host.SetRedrawOnResize(true);
    host.Update();
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));

    const auto clickButton = [&](uint32_t serial, bool enter)
    {
        server.Invoke(
            [&]
            {
                auto* pointer = server.seats[0]->pointers.at(0);
                if (enter)
                    server.Enter(0, surface, serial);
                wl_pointer_send_button(pointer, serial + 1, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
                wl_pointer_send_button(pointer, serial + 2, 2, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            });
        server.Settle(context);
    };
    clickButton(40, true);
    REQUIRE(clicks == 1);

    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            xdg_toplevel_send_configure(native.toplevel, 200, 100, &states);
            xdg_surface_send_configure(native.shell, 902);
        });
    server.Settle(context);
    // A resize configure must not require a synthetic pointer re-enter before the next client click.
    clickButton(50, false);
    REQUIRE(clicks == 2);
}

TEST_CASE("Wayland accepts a native move drag after resize without a new pointer enter",
          "[wayland][protocol][input][resize]")
{
    ProtocolServer server(true, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context), canvas(context);
    auto config = Config();
    config.styles = LWS::WindowStyle::ResizableBorder;
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    auto canvasConfig = Config();
    canvasConfig.parent = &window;
    canvasConfig.position = LWS::Point{12, 12};
    canvasConfig.clientSize = LWS::LogicalSize{40, 30};
    canvasConfig.visible = true;
    REQUIRE(canvas.Create(canvasConfig) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    const auto canvasSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(canvas)));
    unsigned canvasPresses{};
    auto listener = canvas.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event); button && button->pressed)
                ++canvasPresses;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    server.Enter(0, canvasSurface, 70);
    server.Settle(context);

    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            xdg_toplevel_send_configure(native.toplevel, 210, 110, &states);
            xdg_surface_send_configure(native.shell, 904);
        });
    server.Settle(context);

    server.Invoke(
        [&]
        {
            wl_pointer_send_button(server.seats[0]->pointers.at(0), 71, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
        });
    server.Settle(context);
    REQUIRE(canvasPresses == 1);
    REQUIRE(window.BeginWindowDrag(LWS::WindowDragOperation::Move) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(server.surfaces.at(surface)->moves == 1);
    REQUIRE(server.surfaces.at(surface)->moveSerial == 71);
    server.Invoke(
        [&]
        {
            wl_pointer_send_button(server.seats[0]->pointers.at(0), 72, 2, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
        });
    server.Settle(context);
}

TEST_CASE("Wayland resize and native window drags restore pointer focus without a button release",
          "[wayland][protocol][input][resize]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.styles = LWS::WindowStyle::ResizableBorder;
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));

    unsigned movesSeen{}, pressesSeen{};
    std::vector<LWS::Result> dragResults;
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventMouseMove>(event))
                ++movesSeen;
            else if (const auto* button = std::get_if<LWS::EventMouseButton>(&event); button && button->pressed)
            {
                ++pressesSeen;
                dragResults.push_back(window.BeginWindowDrag(LWS::WindowDragOperation::Move));
            }
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());

    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_enter(pointer, 700, server.surfaces.at(surface)->surface,
                                  wl_fixed_from_int(0), wl_fixed_from_int(40));
            wl_pointer_send_button(pointer, 701, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
        });
    server.Settle(context);
    REQUIRE(server.surfaces.at(surface)->resizes == 1);

    server.Invoke([&] { server.Leave(0, surface, 702); });
    server.Settle(context);
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            wl_array states{};
            xdg_toplevel_send_configure(native.toplevel, 220, 120, &states);
            xdg_surface_send_configure(native.shell, 703);
            // The compositor handles button-up itself and returns pointer focus to the client.
            server.Enter(0, surface, 704);
        });
    server.Settle(context);

    const auto motion = [&](int x, int y)
    {
        server.Invoke(
            [&]
            {
                wl_pointer_send_motion(server.seats[0]->pointers.at(0), 705, wl_fixed_from_int(x),
                                       wl_fixed_from_int(y));
            });
        server.Settle(context);
    };
    const auto press = [&](uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                wl_pointer_send_button(server.seats[0]->pointers.at(0), serial, serial, 0x110,
                                       WL_POINTER_BUTTON_STATE_PRESSED);
            });
        server.Settle(context);
    };
    const auto returnFocusAfterMove = [&](uint32_t leaveSerial, uint32_t enterSerial)
    {
        server.Invoke(
            [&]
            {
                server.Leave(0, surface, leaveSerial);
                server.Enter(0, surface, enterSerial);
            });
        server.Settle(context);
    };

    motion(50, 60);
    REQUIRE(movesSeen == 1);
    press(706);
    REQUIRE(pressesSeen == 1);
    REQUIRE(dragResults.back() == LWS::Result::Success);
    REQUIRE(server.surfaces.at(surface)->moves == 1);
    returnFocusAfterMove(707, 708);

    motion(55, 62);
    REQUIRE(movesSeen == 2);
    press(709);
    REQUIRE(pressesSeen == 2);
    REQUIRE(dragResults.back() == LWS::Result::Success);
    REQUIRE(server.surfaces.at(surface)->moves == 2);
}

TEST_CASE("Wayland routes child mouse input while resize synchronization is active",
          "[wayland][protocol][input][resize]")
{
    ProtocolServer server(true, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.styles = LWS::WindowStyle::ResizableBorder;
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);

    LWS::Window child(context);
    auto childConfig = Config();
    childConfig.parent = &parent;
    childConfig.position = LWS::Point{12, 12};
    childConfig.clientSize = LWS::LogicalSize{40, 30};
    childConfig.visible = true;
    REQUIRE(child.Create(childConfig) == LWS::Result::Success);
    server.Settle(context);
    const auto parentSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(parent)));
    const auto childSurface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(child)));

    unsigned starts{}, ends{}, sizeChanges{};
    auto lifecycle = parent.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventResizeStarted>(event))
                ++starts;
            else if (std::holds_alternative<LWS::EventResizeEnded>(event))
                ++ends;
            else if (std::holds_alternative<LWS::EventClientAreaSizeChanged>(event))
                ++sizeChanges;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(lifecycle.has_value());
    const auto configure = [&](int width, int height, bool resizing, uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(parentSurface);
                uint32_t resizeState = XDG_TOPLEVEL_STATE_RESIZING;
                wl_array states{resizing ? sizeof(resizeState) : 0, sizeof(resizeState), &resizeState};
                xdg_toplevel_send_configure(native.toplevel, width, height, &states);
                xdg_surface_send_configure(native.shell, serial);
            });
        server.Settle(context);
    };

    configure(200, 100, false, 902);
    REQUIRE(sizeChanges == 1);
    REQUIRE(starts == 0);
    server.Invoke([&] { REQUIRE_FALSE(server.surfaces.at(childSurface)->synchronized); });

    // The state can start or end with no geometry change.
    configure(200, 100, true, 903);
    REQUIRE(starts == 1);
    REQUIRE(sizeChanges == 1);
    configure(210, 100, true, 904);
    REQUIRE(starts == 1);
    REQUIRE(sizeChanges == 2);
    bool synchronized{};
    unsigned syncRequests{};
    server.Invoke(
        [&]
        {
            synchronized = server.surfaces.at(childSurface)->synchronized;
            syncRequests = server.surfaces.at(childSurface)->syncRequests;
        });
    REQUIRE(synchronized);
    REQUIRE(syncRequests > 0);

    unsigned presses{}, releases{}, wheels{};
    auto listener = child.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event))
                button->pressed ? ++presses : ++releases;
            else if (std::holds_alternative<LWS::EventMouseWheel>(event))
                ++wheels;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());

    // Synchronized subsurfaces defer visual commits; pointer events must still reach the child immediately.
    server.Invoke(
        [&]
        {
            auto* pointer = server.seats[0]->pointers.at(0);
            wl_pointer_send_enter(pointer, 60, server.surfaces.at(childSurface)->surface,
                                  wl_fixed_from_int(10), wl_fixed_from_int(10));
            wl_pointer_send_button(pointer, 61, 1, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
            wl_pointer_send_button(pointer, 62, 2, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
            wl_pointer_send_frame(pointer);
        });
    server.Settle(context);
    REQUIRE(presses == 1);
    REQUIRE(releases == 1);
    REQUIRE(wheels == 1);

    configure(210, 100, false, 905);
    REQUIRE(ends == 1);
    REQUIRE(sizeChanges == 2);
    server.Invoke([&] { REQUIRE_FALSE(server.surfaces.at(childSurface)->synchronized); });

    configure(210, 100, true, 906);
    REQUIRE(starts == 2);
    REQUIRE(parent.SetVisible(false) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(ends == 2);
    server.Invoke([&] { REQUIRE_FALSE(server.surfaces.at(childSurface)->synchronized); });
}

TEST_CASE("Wayland nearest resize uses the closest corner and current pointer serial", "[wayland][protocol][resize]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.styles = LWS::WindowStyle::ResizableBorder;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke(
        [&]
        {
            server.Enter(0, id, 700);
            server.Motion(0, 10, 12);
            server.Button(0, 701);
        });
    server.Settle(context);

    REQUIRE(window.BeginWindowDrag(LWS::WindowDragOperation::ResizeNearest) == LWS::Result::Success);
    server.Settle(context);
    uint32_t serial{}, seat{}, edge{};
    unsigned resizes{};
    server.Invoke(
        [&]
        {
            const auto& native = *server.surfaces.at(id);
            serial = native.resizeSerial;
            seat = native.resizeSeat;
            edge = native.resizeEdge;
            resizes = native.resizes;
        });
    REQUIRE(resizes == 1);
    REQUIRE(serial == 701);
    REQUIRE(seat != 0);
    REQUIRE(edge == XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT);
}

TEST_CASE("Wayland integer and fractional scaling preserve handles and coherent metrics", "[wayland][protocol][scale]")
{
    bool fractional = false;
    SECTION("integer") {}
    SECTION("fractional")
    {
        fractional = true;
    }
    ProtocolServer server(fractional);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    unsigned events{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventClientAreaSizeChanged>(event))
                ++events;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener);
    REQUIRE(window.Create(Config()) == LWS::Result::Success);
    const auto surface = LWS::Wayland::GetSurface(window);
    server.Settle(context);
    REQUIRE(window.IsConfigured());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke(
        [&]
        {
            server.EnterOutput(id);
            server.Scale(2);
            if (fractional)
                server.Fractional(id, 240);
        });
    server.Settle(context);
    REQUIRE(window.GetClientAreaMetrics().logical == LWS::LogicalSize{101, 51});
    REQUIRE(window.GetClientAreaMetrics().pixels == LWS::PixelSize{202, 102});
    const auto before = events;
    server.Invoke([&] { server.Scale(2); });
    server.Settle(context);
    REQUIRE(events == before);
    if (fractional)
    {
        server.Invoke([&] { server.Fractional(id, 150); });
        server.Settle(context);
        REQUIRE(window.GetClientAreaMetrics().pixels == LWS::PixelSize{127, 64});
        const auto scaled = events;
        server.Invoke(
            [&]
            {
                server.Fractional(id, 150);
                server.Scale(3);
            });
        server.Settle(context);
        REQUIRE(events == scaled);
        REQUIRE(window.GetClientAreaMetrics().pixels == LWS::PixelSize{127, 64});
    }
    REQUIRE(LWS::Wayland::GetSurface(window) == surface);
    int bufferScale{};
    server.Invoke([&] { bufferScale = server.surfaces.at(id)->bufferScale; });
    REQUIRE(bufferScale == (fractional ? 1 : 2));
}
TEST_CASE("Wayland bitmap staging preserves borrowed pixels and compositor ownership",
          "[wayland][protocol][presentation]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(window.IsConfigured());
    const auto surface = LWS::Wayland::GetSurface(window);
    REQUIRE(surface);
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*surface));
    server.Invoke([&] { server.surfaces.at(id)->holdBuffers = true; });

    const auto present = [&](uint32_t color)
    {
        const auto metrics = window.GetClientAreaMetrics();
        REQUIRE(metrics.pixels.has_value());
        const auto size = *metrics.pixels;
        std::vector<uint32_t> pixels(static_cast<size_t>(size.x) * size.y, color);
        REQUIRE(window.PresentBitmap({.pixels = std::as_bytes(std::span(pixels)),
                                      .width = static_cast<uint32_t>(size.x),
                                      .height = static_cast<uint32_t>(size.y)}) == LWS::Result::Success);
        // Both submitted and pending frames must survive immediate source modification and destruction.
        std::ranges::fill(pixels, 0);
        server.Settle(context);
    };
    const auto release = [&]
    {
        server.Invoke(
            [&]
            {
                auto& held = server.surfaces.at(id)->heldBuffers;
                wl_buffer_send_release(held.at(0));
                held.erase(held.begin());
            });
        server.Settle(context);
    };
    const auto check = [&](std::vector<uint32_t> colors, int width = 101, int height = 51)
    {
        bool matches = true;
        server.Invoke(
            [&]
            {
                const auto& held = server.surfaces.at(id)->heldBuffers;
                matches = held.size() == colors.size() && held.size() <= 3;
                for (size_t i = 0; matches && i < held.size(); ++i)
                {
                    auto* buffer = wl_shm_buffer_get(held[i]);
                    matches = buffer && wl_shm_buffer_get_width(buffer) == width &&
                              wl_shm_buffer_get_height(buffer) == height;
                    if (!matches)
                        break;
                    wl_shm_buffer_begin_access(buffer);
                    const auto* pixels = static_cast<const uint32_t*>(wl_shm_buffer_get_data(buffer));
                    matches = std::all_of(pixels, pixels + static_cast<size_t>(width) * height,
                                          [&](uint32_t pixel) { return pixel == colors[i]; });
                    wl_shm_buffer_end_access(buffer);
                }
            });
        REQUIRE(matches);
    };
    present(0xff000001);
    present(0xff000002);
    present(0xff000003);
    present(0xff000004);
    present(0xff000005);
    check({0xff000001, 0xff000002, 0xff000003});

    SECTION("release submits only the newest pending frame and reuses released buffers")
    {
        // Rejection must not replace the previously accepted pending frame.
        REQUIRE(window.PresentBitmap({.width = 101, .height = 51}) == LWS::Result::Failure);
        release();
        check({0xff000002, 0xff000003, 0xff000005});
        std::vector<uint32_t> expected{0xff000002, 0xff000003, 0xff000005};
        for (uint32_t color = 0xff000006; color < 0xff00000c; ++color)
        {
            present(color);
            check(expected);
            release();
            expected.erase(expected.begin());
            expected.push_back(color);
            check(expected);
        }
        size_t uniqueBuffers{};
        server.Invoke(
            [&]
            {
                auto ids = server.surfaces.at(id)->submittedBuffers;
                std::ranges::sort(ids);
                uniqueBuffers = static_cast<size_t>(std::unique(ids.begin(), ids.end()) - ids.begin());
            });
        REQUIRE(uniqueBuffers == 4);
    }
    SECTION("scale change discards a pending frame with obsolete dimensions")
    {
        server.Invoke(
            [&]
            {
                server.EnterOutput(id);
                server.Scale(2);
            });
        server.Settle(context);
        REQUIRE(window.GetClientAreaMetrics().pixels == LWS::PixelSize{202, 102});
        release();
        check({0xff000002, 0xff000003});
        release();
        release();
        present(0xff000006);
        check({0xff000006}, 202, 102);
    }
    SECTION("hide discards pending pixels before buffers are released")
    {
        REQUIRE(window.SetVisible(false) == LWS::Result::Success);
        server.Settle(context);
        release();
        check({0xff000002, 0xff000003});
    }
    SECTION("destruction releases a pending frame without submitting it") {}
    REQUIRE(window.Destroy() == LWS::Result::Success);
    server.Settle(context);
    bool removed{};
    server.Invoke([&] { removed = !server.surfaces.contains(id); });
    REQUIRE(removed);
    REQUIRE(context.IsUsable());
}

TEST_CASE("Wayland acquired bitmap storage presents directly and reports compositor frames",
          "[wayland][protocol][presentation]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Invoke([&] { server.surfaces.at(surface)->holdBuffers = true; });

    unsigned presentedFrames{};
    auto listener = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventFramePresented>(event))
                ++presentedFrames;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    const auto pixels = window.GetClientAreaMetrics().pixels;
    REQUIRE(pixels.has_value());
    auto acquired = window.AcquireBitmapBuffer({pixels->x, pixels->y});
    REQUIRE(acquired.has_value());
    REQUIRE(acquired->Pixels().size() == static_cast<size_t>(pixels->x) * pixels->y * 4U);
    std::ranges::fill(acquired->Pixels(), std::byte{0x6d});
    REQUIRE(window.PresentBitmap({.pixels = acquired->Pixels(),
                                  .width = static_cast<uint32_t>(pixels->x),
                                  .height = static_cast<uint32_t>(pixels->y)}) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(presentedFrames == 1);

    bool pixelsPresented = false;
    server.Invoke(
        [&]
        {
            auto* buffer = wl_shm_buffer_get(server.surfaces.at(surface)->heldBuffers.back());
            pixelsPresented = buffer != nullptr &&
                              wl_shm_buffer_get_width(buffer) == pixels->x &&
                              wl_shm_buffer_get_height(buffer) == pixels->y;
            if (pixelsPresented)
            {
                wl_shm_buffer_begin_access(buffer);
                const auto* data = static_cast<const std::byte*>(wl_shm_buffer_get_data(buffer));
                pixelsPresented = data[0] == std::byte{0x6d} &&
                                  data[static_cast<size_t>(pixels->x) * pixels->y * 4U - 1] ==
                                      std::byte{0x6d};
                wl_shm_buffer_end_access(buffer);
            }
        });
    REQUIRE(pixelsPresented);

    // A synchronized canvas can change while the parent's UI bitmap stays the same.
    unsigned bitmapSubmissions{};
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(surface);
            native.holdFrameCallbacks = true;
            bitmapSubmissions = native.submittedBuffers.size();
        });
    REQUIRE(LWS::Wayland::RequestFrame(window) == LWS::Result::Success);
    REQUIRE(LWS::Wayland::RequestFrame(window) == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(presentedFrames == 1);
    server.Invoke(
        [&]
        {
            const auto& native = *server.surfaces.at(surface);
            REQUIRE(native.frameCallbacks.size() == 1);
            REQUIRE(native.submittedBuffers.size() == bitmapSubmissions);
            server.CompleteFrameCallbacks(surface);
        });
    server.Settle(context);
    REQUIRE(presentedFrames == 2);
    REQUIRE(LWS::Wayland::RequestFrame(window) == LWS::Result::Success);
    REQUIRE(LWS::Wayland::HasPendingFrame(window));
    REQUIRE(window.SetVisible(false) == LWS::Result::Success);
    REQUIRE_FALSE(LWS::Wayland::HasPendingFrame(window));
}

TEST_CASE("Wayland background and caption paints reuse only released buffers", "[wayland][protocol][reuse]")
{
    bool caption = false;
    SECTION("background") {}
    SECTION("detached caption")
    {
        caption = true;
    }
    ProtocolServer server(false, caption);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    config.eraseBackground = !caption;
    if (caption)
        config.styles = LWS::WindowStyleFlags(LWS::WindowStyle::Caption);
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto mainId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    uint32_t id = mainId;
    server.Invoke(
        [&]
        {
            if (caption)
                for (auto& [candidate, surface] : server.surfaces)
                    if (candidate != mainId)
                        id = candidate;
            server.surfaces.at(id)->holdBuffers = true;
            server.surfaces.at(id)->submittedBuffers.clear();
        });
    REQUIRE((id != mainId) == caption);
    const auto paint = [&](unsigned value)
    {
        if (caption)
            REQUIRE(window.SetTitle(std::to_string(value)) == LWS::Result::Success);
        else
            REQUIRE(window.SetBackgroundColor({static_cast<int>(value), 0, 0, 255}) == LWS::Result::Success);
        server.Settle(context);
    };
    const auto release = [&]
    {
        server.Invoke(
            [&]
            {
                auto& held = server.surfaces.at(id)->heldBuffers;
                wl_buffer_send_release(held.at(0));
                held.erase(held.begin());
            });
        server.Settle(context);
    };
    const auto snapshot = [&]
    {
        std::vector<uint64_t> hashes;
        server.Invoke(
            [&]
            {
                for (auto* resource : server.surfaces.at(id)->heldBuffers)
                {
                    auto* buffer = wl_shm_buffer_get(resource);
                    wl_shm_buffer_begin_access(buffer);
                    const auto* pixels = static_cast<const uint8_t*>(wl_shm_buffer_get_data(buffer));
                    uint64_t hash = 14695981039346656037ULL;
                    const auto bytes = static_cast<size_t>(wl_shm_buffer_get_stride(buffer)) *
                                       wl_shm_buffer_get_height(buffer);
                    for (size_t i = 0; i < bytes; ++i)
                        hash = (hash ^ pixels[i]) * 1099511628211ULL;
                    hashes.push_back(hash);
                    wl_shm_buffer_end_access(buffer);
                }
            });
        return hashes;
    };
    paint(1);
    if (caption)
        paint(2);
    const auto held = snapshot();
    REQUIRE(held.size() == (caption ? 2 : 1));
    paint(3);
    paint(4);
    REQUIRE(snapshot() == held);
    release();
    const auto latest = snapshot();
    REQUIRE(latest.size() == held.size());
    REQUIRE(latest.back() != held.back());
    if (caption)
        REQUIRE(latest.front() == held.back());
    // Repeat the same coalesced result, ensuring no old paint is published after the latest one.
    paint(3);
    paint(4);
    release();
    REQUIRE(snapshot().back() == latest.back());
    size_t uniqueBuffers{};
    server.Invoke(
        [&]
        {
            auto ids = server.surfaces.at(id)->submittedBuffers;
            std::ranges::sort(ids);
            uniqueBuffers = static_cast<size_t>(std::unique(ids.begin(), ids.end()) - ids.begin());
        });
    REQUIRE(uniqueBuffers == held.size());
    server.Invoke(
        [&]
        {
            server.EnterOutput(mainId);
            server.Scale(2);
        });
    server.Settle(context);
    release();
    int width{};
    server.Invoke([&]
                  { width = wl_shm_buffer_get_width(wl_shm_buffer_get(server.surfaces.at(id)->heldBuffers.back())); });
    REQUIRE(width == 202);
    paint(5);
    REQUIRE(window.SetVisible(false) == LWS::Result::Success);
    server.Settle(context);
    const auto beforeRelease = snapshot().size();
    release();
    REQUIRE(snapshot().size() == beforeRelease - 1);
    REQUIRE(window.Destroy() == LWS::Result::Success);
    server.Settle(context);
    REQUIRE(context.IsUsable());
}

TEST_CASE("Wayland popup positioner maps gravity, anchor, and offset", "[wayland][protocol][popup]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    const auto parentSurface = LWS::Wayland::GetSurface(parent);
    REQUIRE(parentSurface.has_value());
    const auto parentId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*parentSurface));
    server.Settle(context);
    LWS::Window popup(context);
    auto config = Config();
    config.parent = &parent;
    config.visible = true;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {40, 30},
                                                .gravity = LWS::PopupGravity::DownLeft,
                                                .offset = {5, -7},
                                                .size = {200, 150}};
    REQUIRE(popup.Create(config) == LWS::Result::Success);
    REQUIRE(popup.IsPopup());
    const auto popupSurface = LWS::Wayland::GetSurface(popup);
    REQUIRE(popupSurface.has_value());
    const auto popupId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*popupSurface));
    server.Settle(context);
    wl_resource* popupParent{};
    wl_resource* parentShell{};
    LWS::Size popupSize{};
    int32_t anchorX{}, anchorY{}, anchorWidth{}, anchorHeight{};
    uint32_t anchor{}, gravity{}, adjustment{};
    int32_t offsetX{}, offsetY{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(popupId);
            popupParent = surface.popupParent;
            parentShell = server.surfaces.at(parentId)->shell;
            popupSize = surface.popupSize;
            anchorX = surface.popupAnchorRectX;
            anchorY = surface.popupAnchorRectY;
            anchorWidth = surface.popupAnchorRectWidth;
            anchorHeight = surface.popupAnchorRectHeight;
            anchor = surface.popupAnchor;
            gravity = surface.popupGravity;
            adjustment = surface.popupConstraintAdjustment;
            offsetX = surface.popupOffsetX;
            offsetY = surface.popupOffsetY;
        });
    REQUIRE(popupParent == parentShell);
    REQUIRE(popupSize == LWS::Size{200, 150});
    REQUIRE(anchorX == 40);
    REQUIRE(anchorY == 30);
    REQUIRE(anchorWidth == 1);
    REQUIRE(anchorHeight == 1);
    REQUIRE(anchor == XDG_POSITIONER_ANCHOR_TOP_LEFT);
    REQUIRE(gravity == XDG_POSITIONER_GRAVITY_BOTTOM_LEFT);
    REQUIRE(offsetX == 5);
    REQUIRE(offsetY == -7);
    REQUIRE(adjustment == (XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                           XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y));
    REQUIRE(popup.IsConfigured());
    REQUIRE(popup.GetClientAreaMetrics().logical == LWS::LogicalSize{200, 150});
    REQUIRE(popup.GetClientAreaMetrics().pixels == LWS::PixelSize{200, 150});
    REQUIRE(popup.RequestPlacement({.clientSize = LWS::LogicalSize{300, 200}}) == LWS::Result::NotSupported);
    REQUIRE(popup.GetClientAreaMetrics().logical == LWS::LogicalSize{200, 150});
}

TEST_CASE("Wayland repositions mapped popups through xdg-shell v3", "[wayland][protocol][popup][reposition]")
{
    ProtocolServer server(false, false, false, 6);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);

    LWS::Window popup(context);
    auto config = Config();
    config.parent = &parent;
    config.visible = true;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {40, 30},
                                                .gravity = LWS::PopupGravity::DownLeft,
                                                .offset = {5, -7},
                                                .size = {200, 150}};
    REQUIRE(popup.Create(config) == LWS::Result::Success);
    const auto popupSurface = LWS::Wayland::GetSurface(popup);
    REQUIRE(popupSurface.has_value());
    const auto popupId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*popupSurface));
    server.Settle(context);

    REQUIRE(popup.RequestPlacement({.position = LWS::Point{75, 44}, .clientSize = LWS::LogicalSize{260, 180}}) ==
            LWS::Result::Success);
    server.Settle(context);

    unsigned repositionRequests{};
    uint32_t token{}, gravity{};
    LWS::Size requestedSize{};
    int32_t anchorX{}, anchorY{}, offsetX{}, offsetY{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(popupId);
            repositionRequests = surface.popupRepositionRequests;
            token = surface.popupRepositionToken;
            requestedSize = surface.popupSize;
            gravity = surface.popupGravity;
            anchorX = surface.popupAnchorRectX;
            anchorY = surface.popupAnchorRectY;
            offsetX = surface.popupOffsetX;
            offsetY = surface.popupOffsetY;
        });
    REQUIRE(repositionRequests == 1);
    REQUIRE(token != 0);
    REQUIRE(requestedSize == LWS::Size{260, 180});
    REQUIRE(anchorX == 75);
    REQUIRE(anchorY == 44);
    REQUIRE(gravity == XDG_POSITIONER_GRAVITY_BOTTOM_LEFT);
    REQUIRE(offsetX == 5);
    REQUIRE(offsetY == -7);
    REQUIRE(popup.GetClientAreaMetrics().logical == LWS::LogicalSize{260, 180});
}

TEST_CASE("Wayland popup adopts compositor configure sizes and restates them on reopen", "[wayland][protocol][popup]")
{
    ProtocolServer server;
    server.Invoke([&] { server.popupConfigureSize = LWS::Size{260, 190}; });
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window popup(context);
    auto config = Config();
    config.parent = &parent;
    config.visible = true;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {10, 12}, .size = {200, 150}};
    REQUIRE(popup.Create(config) == LWS::Result::Success);
    const auto popupSurface = LWS::Wayland::GetSurface(popup);
    REQUIRE(popupSurface.has_value());
    const auto popupId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*popupSurface));
    server.Settle(context);
    LWS::Size requested{};
    server.Invoke([&] { requested = server.surfaces.at(popupId)->popupSize; });
    REQUIRE(requested == LWS::Size{200, 150});
    REQUIRE(popup.IsConfigured());
    REQUIRE(popup.GetClientAreaMetrics().logical == LWS::LogicalSize{260, 190});
    REQUIRE(popup.GetClientAreaMetrics().pixels == LWS::PixelSize{260, 190});
    // Closing releases the role; reopening rebuilds the positioner from the adopted size.
    REQUIRE(popup.SetVisible(false) == LWS::Result::Success);
    server.Settle(context);
    bool released{};
    server.Invoke([&] { released = server.surfaces.at(popupId)->popupDestroyed; });
    REQUIRE(released);
    REQUIRE(popup.SetVisible(true) == LWS::Result::Success);
    server.Settle(context);
    LWS::Size reopened{};
    server.Invoke([&] { reopened = server.surfaces.at(popupId)->popupSize; });
    REQUIRE(reopened == LWS::Size{260, 190});
    REQUIRE(popup.IsConfigured());
}

TEST_CASE("Wayland popup grabs the seat only after a pointer button", "[wayland][protocol][popup]")
{
    bool buttoned = false;
    SECTION("button serial present")
    {
        buttoned = true;
    }
    SECTION("no button serial") {}
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window popup(context);
    auto config = Config();
    config.parent = &parent;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {5, 6}, .size = {120, 90}};
    REQUIRE(popup.Create(config) == LWS::Result::Success);
    const auto popupSurface = LWS::Wayland::GetSurface(popup);
    REQUIRE(popupSurface.has_value());
    const auto popupId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*popupSurface));
    if (buttoned)
    {
        server.Invoke([&] { server.Button(0, 777); });
        server.Settle(context);
    }
    REQUIRE(popup.SetVisible(true) == LWS::Result::Success);
    server.Settle(context);
    unsigned grabs{};
    uint32_t serial{}, grabSeat{}, boundSeat{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(popupId);
            grabs = surface.popupGrabs;
            serial = surface.popupGrabSerial;
            grabSeat = surface.popupGrabSeat;
            boundSeat = wl_resource_get_id(server.seats.at(0)->bindings.at(0));
        });
    REQUIRE(grabs == (buttoned ? 1u : 0u));
    if (buttoned)
    {
        REQUIRE(serial == 777u);
        REQUIRE(grabSeat == boundSeat);
    }
}

TEST_CASE("Wayland popup dismissal destroys the window and releases native resources", "[wayland][protocol][popup]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window popup(context);
    auto config = Config();
    config.parent = &parent;
    config.visible = true;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {5, 6}, .size = {120, 90}};
    REQUIRE(popup.Create(config) == LWS::Result::Success);
    const auto popupSurface = LWS::Wayland::GetSurface(popup);
    REQUIRE(popupSurface.has_value());
    const auto popupId = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*popupSurface));
    server.Settle(context);
    REQUIRE(popup.IsConfigured());
    unsigned dismissed{}, destroyed{};
    auto listener = popup.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (std::holds_alternative<LWS::EventPopupDismissed>(event))
                ++dismissed;
            if (std::holds_alternative<LWS::EventWindowDestroyed>(event))
                ++destroyed;
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(listener.has_value());
    server.Invoke([&] { server.DismissPopup(popupId); });
    server.Settle(context);
    REQUIRE(dismissed == 1u);
    REQUIRE(destroyed == 1u);
    REQUIRE_FALSE(popup.IsCreated());
    REQUIRE(parent.IsCreated());
    bool registered{};
    server.Invoke([&] { registered = server.surfaces.contains(popupId); });
    REQUIRE_FALSE(registered);
}

TEST_CASE("Wayland popup requires a toplevel parent", "[wayland][protocol][popup]")
{
    ProtocolServer server(false, true);
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    server.Settle(context);
    LWS::Window parent(context);
    auto parentConfig = Config();
    parentConfig.visible = true;
    REQUIRE(parent.Create(parentConfig) == LWS::Result::Success);
    LWS::Window child(context);
    auto childConfig = Config();
    childConfig.parent = &parent;
    childConfig.visible = true;
    REQUIRE(child.Create(childConfig) == LWS::Result::Success);
    REQUIRE(child.RequestShowState(LWS::WindowShowState::Minimized) == LWS::Result::NotSupported);
    server.Settle(context);
    LWS::Window popup(context);
    auto config = Config();
    config.parent = &child;
    config.popupPlacement = LWS::PopupPlacement{.anchor = {0, 0}, .size = {100, 80}};
    REQUIRE(popup.Create(config) == LWS::Result::NotSupported);
    REQUIRE_FALSE(popup.IsCreated());
}
    #ifdef LWS_TEST_UI
TEST_CASE("Menu popup hosts repaint keyboard selection and retain their focus chain", "[ui][menu][wayland][protocol]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    LWSUI::UIHost host(window);
    host.SetMainMenu(std::make_unique<LWSUI::MenuBar>(
        std::vector<LWSUI::MenuBarItem>{{"File", {{"First", "", [] {}}, {"Second", "", [] {}}}}}));
    host.Update();
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Invoke(
        [&]
        {
            wl_array keys{};
            wl_keyboard_send_enter(server.seats[0]->keyboards.at(0), 500, server.surfaces.at(id)->surface, &keys);
            server.Enter(0, id, 501);
            server.Button(0, 502);
        });
    server.Settle(context);
    auto& session = LWSUI::internal::MenuSessionAccess::Get(host);
    REQUIRE(session.LevelCount() == 1);
    const auto popupId = wl_proxy_get_id(
        reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(*session.LevelWindow(0))));
    server.Invoke(
        [&]
        {
            auto* keyboard = server.seats[0]->keyboards.at(0);
            wl_array keys{};
            wl_keyboard_send_leave(keyboard, 503, server.surfaces.at(id)->surface);
            wl_keyboard_send_enter(keyboard, 504, server.surfaces.at(popupId)->surface, &keys);
        });
    server.Settle(context);
    host.Update();
    REQUIRE(session.LevelCount() == 1);
    REQUIRE(session.LevelWindow(0)->HasKeyboardFocus());
    server.Settle(context);
    size_t before{}, after{};
    server.Invoke([&] { before = server.surfaces.at(popupId)->submittedBuffers.size(); });
    REQUIRE(before > 0);
    // Mouse-opened menus leave selection to the pointer until keyboard navigation starts.
    REQUIRE_FALSE(session.Panel(0)->Active());
    REQUIRE(host.Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Down}));
    REQUIRE(session.Panel(0)->Active() == 0);
    REQUIRE(host.Route({.kind = LWSUI::InputKind::KeyDown, .key = LWS::KeyCode::Down}));
    host.Update();
    server.Settle(context);
    REQUIRE(session.Panel(0)->Active() == 1);
    server.Invoke([&] { after = server.surfaces.at(popupId)->submittedBuffers.size(); });
    REQUIRE(after > before);
    // Leaving the entire focus group still dismisses a keyboard-opened or grabbed menu.
    server.Invoke(
        [&] { wl_keyboard_send_leave(server.seats[0]->keyboards.at(0), 505, server.surfaces.at(popupId)->surface); });
    server.Settle(context);
    host.Update();
    REQUIRE_FALSE(host.HasOpenMenu());
}

TEST_CASE("Wayland context menus remain open while focus enters their popup", "[ui][menu][wayland][protocol]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);

    LWSUI::UIHost host(window);
    auto owner = std::make_unique<LWSUI::Label>("owner");
    auto* ownerPtr = owner.get();
    host.SetRoot(std::move(owner));
    host.Update();

    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Invoke(
        [&]
        {
            wl_array keys{};
            wl_keyboard_send_enter(server.seats[0]->keyboards.at(0), 600, server.surfaces.at(id)->surface, &keys);
            server.Enter(0, id, 601);
            server.Button(0, 602);
        });
    server.Settle(context);

    REQUIRE(host.ShowContextMenuPopup(*ownerPtr, {{"Open", "", [] {}}}, {20, 20}));
    auto& session = LWSUI::internal::MenuSessionAccess::Get(host);
    REQUIRE(session.LevelCount() == 1);
    const auto popupId = wl_proxy_get_id(
        reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(*session.LevelWindow(0))));
    server.Settle(context);

    server.Invoke(
        [&]
        {
            auto* keyboard = server.seats[0]->keyboards.at(0);
            wl_array keys{};
            wl_keyboard_send_leave(keyboard, 603, server.surfaces.at(id)->surface);
            wl_keyboard_send_enter(keyboard, 604, server.surfaces.at(popupId)->surface, &keys);
        });
    server.Settle(context);
    host.Update();

    REQUIRE(host.HasContextMenu());
    REQUIRE(session.LevelCount() == 1);
    REQUIRE(session.LevelWindow(0)->HasKeyboardFocus());

    server.Invoke(
        [&] { wl_keyboard_send_leave(server.seats[0]->keyboards.at(0), 605, server.surfaces.at(popupId)->surface); });
    server.Settle(context);
    host.Update();
    REQUIRE_FALSE(host.HasContextMenu());
    REQUIRE_FALSE(host.HasOpenMenu());
}

TEST_CASE("Wayland menu double-click metadata uses native timing and distance",
          "[ui][menu][double-click][wayland][protocol]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    std::vector<unsigned> clicks;
    auto observer = window.Listen(
        [&](const LWS::AnyEvent& event)
        {
            if (const auto* button = std::get_if<LWS::EventMouseButton>(&event); button && button->pressed)
                clicks.push_back(button->clickCount);
            return LWS::EventResponse::Unhandled;
        });
    REQUIRE(observer.has_value());
    LWSUI::UIHost host(window);
    host.SetMainMenu(std::make_unique<LWSUI::MenuBar>());
    host.MainMenu()->SetWindowControls({.doubleClickMaximize = true});
    host.Update();
    server.Invoke([&] { server.Enter(0, id, 600); });
    server.Settle(context);
    uint32_t serial = 601;
    const auto click = [&](uint32_t time, int x)
    {
        server.Invoke(
            [&]
            {
                auto* pointer = server.seats[0]->pointers.at(0);
                wl_pointer_send_motion(pointer, time, wl_fixed_from_int(x), wl_fixed_from_int(12));
                wl_pointer_send_button(pointer, serial++, time, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
                wl_pointer_send_button(pointer, serial++, time + 1, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
            });
        server.Settle(context);
        REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
        server.Settle(context);
    };
    click(100, 10);
    click(200, 10);
    REQUIRE(clicks == std::vector<unsigned>{1, 2});
    size_t requests = 0;
    server.Invoke([&] { requests = server.surfaces.at(id)->stateRequests.size(); });
    // Initial creation requests Restored; the double-click adds exactly one maximize request.
    REQUIRE(requests == 2);
    server.Invoke(
        [&]
        {
            auto& native = *server.surfaces.at(id);
            uint32_t value = XDG_TOPLEVEL_STATE_MAXIMIZED;
            wl_array states{sizeof(value), sizeof(value), &value};
            xdg_toplevel_send_configure(native.toplevel, 101, 51, &states);
            xdg_surface_send_configure(native.shell, serial++);
        });
    server.Settle(context);
    click(1000, 10);
    click(1700, 10);
    click(1800, 30);
    click(1900, 30);
    REQUIRE(clicks == std::vector<unsigned>{1, 2, 1, 1, 1, 2});
    unsigned restores = 0;
    server.Invoke([&] { restores = server.surfaces.at(id)->restoreRequests; });
    REQUIRE(restores == 2);  // Creation and the second recognized double-click.
    server.Invoke([&] { requests = server.surfaces.at(id)->stateRequests.size(); });
    host.MainMenu()->SetWindowControls({});
    click(2000, 10);
    click(2100, 10);
    size_t unchanged = 0;
    server.Invoke([&] { unchanged = server.surfaces.at(id)->stateRequests.size(); });
    REQUIRE(unchanged == requests);
}

TEST_CASE("Wayland configure redraw uses current size and scale without draining posts",
          "[ui][resize][wayland][protocol]")
{
    struct Probe : LWSUI::Control
    {
        unsigned paints = 0;
        LWSUI::Rect painted;
        LWS::ContentScale scale;
        void OnRender(LWSUI::Canvas& canvas) override
        {
            ++paints;
            painted = Bounds();
            scale = canvas.Scale();
            canvas.Fill(0, 0, painted.width, painted.height, Style().surface);
        }
    };
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    LWSUI::UIHost host(window);
    auto root = std::make_unique<Probe>();
    auto* probe = root.get();
    host.SetRoot(std::move(root));
    host.Update();
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    const auto resize = [&](int width, int height, uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(id);
                wl_array states{};
                xdg_toplevel_send_configure(native.toplevel, width, height, &states);
                xdg_surface_send_configure(native.shell, serial);
            });
        server.Settle(context);
    };
    const auto before = probe->paints;
    resize(200, 100, 700);
    REQUIRE(probe->paints == before);
    host.SetRedrawOnResize(true);
    bool posted = false;
    host.Post(probe->Handle(), [&](auto&) { posted = true; });
    resize(240, 120, 701);
    REQUIRE(probe->paints > before);
    REQUIRE(probe->painted.width == 240);
    REQUIRE_FALSE(posted);
    server.Invoke(
        [&]
        {
            server.EnterOutput(id);
            server.Scale(2);
        });
    server.Settle(context);
    REQUIRE(probe->scale.x == 2);
    REQUIRE(probe->painted.width == 240);
    REQUIRE_FALSE(posted);
    host.Update();
    REQUIRE(posted);
}

TEST_CASE("Wayland live resize coalesces configures until the compositor frame", "[ui][resize][wayland][protocol]")
{
    struct Probe : LWSUI::Control
    {
        unsigned paints{};
        LWSUI::Rect painted;
        void OnRender(LWSUI::Canvas& canvas) override
        {
            ++paints;
            painted = Bounds();
            canvas.Fill(0, 0, painted.width, painted.height, Style().surface);
        }
    };
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    LWSUI::UIHost host(window);
    auto root = std::make_unique<Probe>();
    auto* probe = root.get();
    host.SetRoot(std::move(root));
    REQUIRE(host.SetWindowRenderTarget());
    host.Update();
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Settle(context);
    server.Invoke(
        [&]
        {
            server.surfaces.at(surface)->holdBuffers = true;
            server.surfaces.at(surface)->holdFrameCallbacks = true;
        });
    host.SetRedrawOnResize(true);

    const auto configure = [&](int width, int height, uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(surface);
                wl_array states{};
                xdg_toplevel_send_configure(native.toplevel, width, height, &states);
                xdg_surface_send_configure(native.shell, serial);
            });
        server.Settle(context);
    };

    const auto initialPaints = probe->paints;
    configure(200, 100, 710);
    REQUIRE(probe->paints == initialPaints + 1);
    REQUIRE(probe->painted.width == 200);
    configure(240, 120, 711);
    REQUIRE(probe->paints == initialPaints + 1);

    bool deferredRan = false;
    host.Invalidate(true);
    host.Post(probe->Handle(), [&](auto&) { deferredRan = true; });
    REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
    REQUIRE(deferredRan);
    REQUIRE(probe->paints == initialPaints + 1);

    // Another normal update is already queued when the compositor releases the frame.
    // The resumed resize paint must run after frame listeners and still paint only once.
    host.Invalidate(true);
    server.Invoke([&] { server.CompleteFrameCallbacks(surface); });
    server.Settle(context);
    host.Update();
    REQUIRE(probe->paints == initialPaints + 1);
    REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
    REQUIRE(probe->paints == initialPaints + 2);
    REQUIRE(probe->painted.width == 240);
}

TEST_CASE("Wayland canvas keeps its drawing buffer alive during window destruction", "[ui][wayland][protocol][lifetime]")
{
    struct Probe : LWSUI::Control
    {
        void OnRender(LWSUI::Canvas& canvas) override
        {
            REQUIRE(Host()->Window().Destroy() == LWS::Result::Success);
            canvas.Fill(0, 0, 30, 30, Style().accent);
        }
    };
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    LWSUI::UIHost host(window);
    host.SetRoot(std::make_unique<Probe>());
    host.Update();
    REQUIRE_FALSE(window.IsCreated());
}

TEST_CASE("Wayland frame notifications reach the UI after an earlier listener handles them", "[ui][resize][wayland][protocol]")
{
    struct Probe : LWSUI::Control
    {
        unsigned paints{};
        void OnRender(LWSUI::Canvas&) override { ++paints; }
    };
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    auto listener = window.Listen([](const LWS::AnyEvent& event)
    {
        return std::holds_alternative<LWS::EventFramePresented>(event)
            ? LWS::EventResponse::Handled : LWS::EventResponse::Unhandled;
    });
    REQUIRE(listener.has_value());
    LWSUI::UIHost host(window);
    host.SetRedrawOnResize(true);
    const auto surface = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*LWS::Wayland::GetSurface(window)));
    server.Invoke([&] { server.surfaces.at(surface)->holdFrameCallbacks = true; });
    auto root = std::make_unique<Probe>();
    auto* control = root.get();
    host.SetRoot(std::move(root));
    host.Update();
    server.Settle(context);
    REQUIRE(LWS::Wayland::HasPendingFrame(window));
    host.Invalidate(true);
    REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
    REQUIRE(control->paints == 1);
    server.Invoke([&] { server.CompleteFrameCallbacks(surface); });
    server.Settle(context);
    REQUIRE_FALSE(LWS::Wayland::HasPendingFrame(window));
    REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
    REQUIRE(control->paints == 2);
    REQUIRE(LWS::Wayland::HasPendingFrame(window));
}

TEST_CASE("Menu bar dragging sends the Wayland move request with the pointer serial",
          "[ui][menu][window-controls][wayland][protocol]")
{
    ProtocolServer server;
    LWS::PlatformContext context;
    REQUIRE(context.Init({.backend = LWS::BackendId::Wayland}) == LWS::Result::Success);
    LWS::Window window(context);
    auto config = Config();
    config.visible = true;
    REQUIRE(window.Create(config) == LWS::Result::Success);
    server.Settle(context);
    LWSUI::UIHost host(window);
    host.SetMainMenu(std::make_unique<LWSUI::MenuBar>());
    host.MainMenu()->SetWindowControls({.draggable = true});
    host.Update();
    const auto native = LWS::Wayland::GetSurface(window);
    REQUIRE(native.has_value());
    const auto id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(*native));
    unsigned errors = 0;
    auto error = host.OnError.Connect([&](const std::string&) { ++errors; });
    server.Invoke(
        [&]
        {
            server.Enter(0, id, 400);
            server.Button(0, 401);
        });
    server.Settle(context);
    unsigned moves{};
    uint32_t serial{}, seat{}, expectedSeat{};
    server.Invoke(
        [&]
        {
            const auto& surface = *server.surfaces.at(id);
            moves = surface.moves;
            serial = surface.moveSerial;
            seat = surface.moveSeat;
            expectedSeat = wl_resource_get_id(server.seats.at(0)->bindings.at(0));
        });
    REQUIRE(moves == 1);
    REQUIRE(serial == 401);
    REQUIRE(seat == expectedSeat);
    REQUIRE(errors == 0);
    using Access = LWSUI::internal::MenuSessionAccess;
    using Action = LWSUI::internal::MenuWindowAction;
    host.MainMenu()->SetWindowControls({.maximize = true});
    host.Update();
    const auto clickMaximize = [&]
    {
        const auto b = Access::WindowButtonBounds(*host.MainMenu(), Action::Maximize);
        REQUIRE(host.Route({.kind = LWSUI::InputKind::Down, .x = b.x + 2, .y = b.y + 2}));
        REQUIRE(host.Route({.kind = LWSUI::InputKind::Up, .x = b.x + 2, .y = b.y + 2}));
        REQUIRE(context.ProcessMessages() == LWS::LoopResult::Continue);
        server.Settle(context);
    };
    const auto configure = [&](bool maximized, uint32_t serial)
    {
        server.Invoke(
            [&]
            {
                auto& native = *server.surfaces.at(id);
                uint32_t value = XDG_TOPLEVEL_STATE_MAXIMIZED;
                wl_array states{maximized ? sizeof(value) : 0, sizeof(value), &value};
                xdg_toplevel_send_configure(native.toplevel, 101, 51, &states);
                xdg_surface_send_configure(native.shell, serial);
            });
        server.Settle(context);
        host.Update();
    };
    clickMaximize();
    // A compositor may decline the request. Its next configure must win over the request.
    configure(false, 410);
    REQUIRE(window.GetReportedShowState() == LWS::WindowShowState::Restored);
    clickMaximize();
    configure(true, 411);
    REQUIRE(window.GetReportedShowState() == LWS::WindowShowState::Maximized);
    unsigned before{}, after{};
    server.Invoke([&] { before = server.surfaces.at(id)->restoreRequests; });
    clickMaximize();
    server.Invoke([&] { after = server.surfaces.at(id)->restoreRequests; });
    REQUIRE(after == before + 1);
    configure(false, 412);
    REQUIRE(window.GetReportedShowState() == LWS::WindowShowState::Restored);
    REQUIRE(errors == 0);
}
    #endif
#endif
