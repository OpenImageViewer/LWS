#ifdef LWS_PLATFORM_WAYLAND

    #include "WaylandDataDeviceController.hpp"

    #include "PlatformState.hpp"
    #include "UriList.hpp"
    #include "PipeReceive.hpp"
    #include "MappedShmBuffer.hpp"

    #include <LWS/source/internal/BitmapValidation.hpp>
    #include <LWS/source/Wayland/internal/WindowBackendWayland.hpp>

    #include <algorithm>
    #include <cerrno>
    #include <cstring>
    #include <fcntl.h>
    #include <poll.h>
    #include <limits>
    #include <memory>
    #include <utility>
    #include <unistd.h>
    #include <vector>

namespace LWS::internal
{
    struct WaylandDataDeviceController::FileDragSource
    {
        struct Transfer
        {
            Transfer(int descriptor, std::string value) : fd(descriptor), data(std::move(value)) {}
            FileDescriptor fd;
            std::string data;
            size_t offset = 0;
        };
        WaylandDataDeviceController* owner{};
        WindowBackendWayland* origin{};
        wl_data_source* source{};
        wl_surface* iconSurface{};
        std::unique_ptr<MappedShmBuffer> iconBuffer;
        std::vector<Transfer> transfers;
        bool sourceFinished = false;
        bool bufferReleased = false;
        bool hasIcon = false;
        bool iconDetached = false;

        ~FileDragSource()
        {
            if (source) wl_data_source_destroy(source);
            if (iconSurface) wl_surface_destroy(iconSurface);
        }
        static void target(void*, wl_data_source*, const char*) {}
        static void send(void* data, wl_data_source*, const char*, int32_t fd)
        {
            auto& drag = *static_cast<FileDragSource*>(data);
            const int flags = fcntl(fd, F_GETFL);
            if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
            {
                close(fd);
                return;
            }
            drag.transfers.emplace_back(fd, drag.uriList);
        }
        static void cancelled(void* data, wl_data_source*)
        {
            auto& drag = *static_cast<FileDragSource*>(data);
            drag.sourceFinished = true;
            drag.owner->finishFileDragSource(&drag);
        }
        static void dropped(void*, wl_data_source*) {}
        static void finished(void* data, wl_data_source*) { cancelled(data, nullptr); }
        static void action(void*, wl_data_source*, uint32_t) {}
        static void released(void* data, wl_buffer*)
        {
            auto& drag = *static_cast<FileDragSource*>(data);
            drag.bufferReleased = true;
            drag.owner->finishFileDragSource(&drag);
        }
        std::string uriList;
    };

    WaylandDataDeviceController::WaylandDataDeviceController(WaylandPlatformState& platform)
        : fPlatform(platform), fClipboard(platform)
    {
    }
    WaylandDataDeviceController::~WaylandDataDeviceController() = default;

    Result WaylandDataDeviceController::beginFileDrag(WindowBackendWayland& window,
                                                       const std::filesystem::path& path,
                                                       const BitmapBuffer* preview, Point hotspot)
    {
        if (!fDataDevice || !fDataDeviceManager || !fPlatform.pointerButtonSerial() || !window.fClientPointerButtons)
            return Result::InvalidState;
        if (fFileDragSource)
            return Result::InvalidState;

        auto drag = std::make_unique<FileDragSource>();
        drag->owner = this;
        drag->origin = &window;
        auto uriList = fileUriListFromPath(path);
        if (!uriList)
            return Result::InvalidArgument;
        drag->uriList = std::move(*uriList);

        if (preview)
        {
            const auto layout = validateBitmapBuffer(*preview);
            if (!layout || preview->width > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
                preview->height > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) || hotspot.x < 0 ||
                hotspot.y < 0 || static_cast<uint32_t>(hotspot.x) >= preview->width ||
                static_cast<uint32_t>(hotspot.y) >= preview->height)
                return Result::InvalidArgument;
            drag->iconSurface = wl_compositor_create_surface(fPlatform.compositor());
            drag->iconBuffer = std::make_unique<MappedShmBuffer>();
            if (!drag->iconSurface || !drag->iconBuffer->create(fPlatform.sharedMemory(), preview->width, preview->height))
                return Result::Failure;
            auto* destination = static_cast<uint8_t*>(drag->iconBuffer->mapping);
            const auto* source = reinterpret_cast<const uint8_t*>(preview->pixels.data());
            for (uint32_t y = 0; y < preview->height; ++y)
            {
                const uint32_t sourceY = preview->rowOrder == BitmapRowOrder::TopDown ? y : preview->height - y - 1;
                const auto* sourceRow = source + static_cast<size_t>(sourceY) * layout->rowPitch;
                auto* destinationRow = destination + static_cast<size_t>(y) * preview->width * 4;
                for (uint32_t x = 0; x < preview->width; ++x)
                {
                    const auto offset = static_cast<size_t>(x) * layout->bytesPerPixel;
                    const uint8_t alpha = layout->bytesPerPixel == 3 ? 255 : sourceRow[offset + 3];
                    for (size_t channel = 0; channel < 3; ++channel)
                    {
                        uint8_t value = sourceRow[offset + channel];
                        if (preview->format != BitmapPixelFormat::Bgra8Premultiplied)
                            value = static_cast<uint8_t>((static_cast<unsigned>(value) * alpha + 127) / 255);
                        destinationRow[x * 4 + channel] = value;
                    }
                    destinationRow[x * 4 + 3] = alpha;
                }
            }
            static constexpr wl_buffer_listener bufferListener{.release = FileDragSource::released};
            wl_buffer_add_listener(drag->iconBuffer->buffer, &bufferListener, drag.get());
            drag->hasIcon = true;
        }

        drag->source = wl_data_device_manager_create_data_source(fDataDeviceManager);
        if (!drag->source)
            return Result::Failure;
        static constexpr wl_data_source_listener sourceListener{FileDragSource::target, FileDragSource::send,
            FileDragSource::cancelled, FileDragSource::dropped, FileDragSource::finished, FileDragSource::action};
        wl_data_source_add_listener(drag->source, &sourceListener, drag.get());
        wl_data_source_offer(drag->source, "text/uri-list");
        if (wl_data_source_get_version(drag->source) >= WL_DATA_SOURCE_SET_ACTIONS_SINCE_VERSION)
            wl_data_source_set_actions(drag->source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        auto* source = drag->source;
        auto* icon = drag->iconSurface;
        fFileDragSource = std::move(drag);
        wl_data_device_start_drag(fDataDevice, source, static_cast<wl_surface*>(window.surface()), icon,
                                  fPlatform.pointerButtonSerial());
        if (fFileDragSource->hasIcon)
        {
            auto* iconSurface = fFileDragSource->iconSurface;
            const bool supportsOffset = wl_surface_get_version(iconSurface) >= WL_SURFACE_OFFSET_SINCE_VERSION;
            if (supportsOffset)
                wl_surface_offset(iconSurface, -hotspot.x, -hotspot.y);
            wl_surface_attach(iconSurface, fFileDragSource->iconBuffer->buffer,
                              supportsOffset ? 0 : -hotspot.x, supportsOffset ? 0 : -hotspot.y);
            wl_surface_commit(iconSurface);
        }
        wl_display_flush(fPlatform.display());
        return Result::Success;
    }

    void WaylandDataDeviceController::appendPollDescriptors(std::vector<pollfd>& descriptors) const
    {
        const auto append = [&](const FileDragSource* drag)
        {
            if (!drag) return;
            for (const auto& transfer : drag->transfers)
                descriptors.push_back({.fd = transfer.fd.get(), .events = POLLOUT, .revents = 0});
        };
        append(fFileDragSource.get());
        for (const auto& drag : fRetiredFileDragSources)
            append(drag.get());
    }

    void WaylandDataDeviceController::processFileDragSends()
    {
        const auto process = [](FileDragSource& drag)
        {
            for (auto it = drag.transfers.begin(); it != drag.transfers.end();)
            {
                const auto count = writePipe(it->fd.get(), it->data.data() + it->offset, it->data.size() - it->offset);
                if (count > 0)
                    it->offset += static_cast<size_t>(count);
                if (it->offset == it->data.size() || (count < 0 && errno != EAGAIN && errno != EINTR))
                    it = drag.transfers.erase(it);
                else
                    ++it;
            }
        };
        if (fFileDragSource) process(*fFileDragSource);
        for (const auto& drag : fRetiredFileDragSources)
            process(*drag);
    }

    void WaylandDataDeviceController::finishFileDragSource(FileDragSource* drag)
    {
        if (!drag || !drag->sourceFinished)
            return;
        if (drag->source)
        {
            wl_data_source_destroy(std::exchange(drag->source, nullptr));
        }
        if (drag->hasIcon && !drag->iconDetached)
        {
            wl_surface_attach(drag->iconSurface, nullptr, 0, 0);
            wl_surface_commit(drag->iconSurface);
            drag->iconDetached = true;
        }
        if (!drag->hasIcon || drag->bufferReleased)
        {
            if (fFileDragSource.get() == drag)
                fFileDragSource.reset();
            else
                std::erase_if(fRetiredFileDragSources,
                              [drag](const auto& retired) { return retired.get() == drag; });
        }
        else if (fFileDragSource.get() == drag)
        {
            // A cancelled drag can finish before the compositor releases its preview buffer.
            fRetiredFileDragSources.push_back(std::move(fFileDragSource));
        }
    }

    void WaylandDataDeviceController::bindManager(wl_registry* registry, uint32_t name, uint32_t version)
    {
        if (fDataDeviceManager != nullptr)
            return;
        fDataDeviceManager = static_cast<wl_data_device_manager*>(
            wl_registry_bind(registry, name, &wl_data_device_manager_interface,
                             std::min(version, uint32_t{WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION})));
        createDataDevice();
    }

    void WaylandDataDeviceController::setSeat(wl_seat* seat)
    {
        if (fSeat == seat)
            return;
        releaseDataDevice();
        fSeat = seat;
        createDataDevice();
    }

    void WaylandDataDeviceController::dataOffer(void* data, wl_data_device*, wl_data_offer* offer)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        if (controller.fPendingDataOffer != nullptr)
            wl_data_offer_destroy(controller.fPendingDataOffer);
        controller.fPendingDataOffer = offer;
        controller.fPendingOfferHasUriList = false;
        controller.fPendingOfferHasUtf8 = false;
        controller.fPendingOfferHasPlain = false;
        static constexpr wl_data_offer_listener offerListener{
            .offer = dataOfferMimeType,
            .source_actions = dataOfferSourceActions,
            .action = dataOfferAction,
        };
        wl_data_offer_add_listener(offer, &offerListener, &controller);
    }

    void WaylandDataDeviceController::dataOfferMimeType(void* data, wl_data_offer* offer, const char* mimeType)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        if (offer == controller.fPendingDataOffer)
        {
            controller.fPendingOfferHasUriList |= std::strcmp(mimeType, "text/uri-list") == 0;
            controller.fPendingOfferHasUtf8 |= std::strcmp(mimeType, "text/plain;charset=utf-8") == 0;
            controller.fPendingOfferHasPlain |= std::strcmp(mimeType, "text/plain") == 0;
        }
    }

    void WaylandDataDeviceController::dataOfferSourceActions(void*, wl_data_offer*, uint32_t) {}

    void WaylandDataDeviceController::dataOfferAction(void* data, wl_data_offer* offer, uint32_t action)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        if (offer == controller.fDragDataOffer)
            controller.fDragAction = action;
    }

    void WaylandDataDeviceController::dataDeviceEnter(void* data, wl_data_device*, uint32_t serial, wl_surface* surface,
                                                      wl_fixed_t, wl_fixed_t, wl_data_offer* offer)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        controller.clearDragOffer();
        controller.fDragDataOffer = offer;
        controller.fDragOfferHasUriList = offer == controller.fPendingDataOffer && controller.fPendingOfferHasUriList;
        controller.fPendingDataOffer = nullptr;
        controller.fPendingOfferHasUriList = false;
        if (WindowBackendWayland* window = controller.fPlatform.findWindow(surface); window != nullptr)
            controller.fDragWindow = window->dragDropTarget();

        if (offer == nullptr)
            return;

        const bool accepted = controller.fDropDescriptor < 0 && controller.fDragWindow != nullptr &&
                              controller.fDragOfferHasUriList;
        wl_data_offer_accept(offer, serial, accepted ? "text/uri-list" : nullptr);
        if (!accepted)
            controller.fDragWindow = nullptr;
        controller.fDragAction = wl_data_offer_get_version(offer) >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION
                                     ? WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE
                                     : WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
        if (accepted && wl_data_offer_get_version(offer) >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION)
        {
            wl_data_offer_set_actions(offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                                      WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
    }

    void WaylandDataDeviceController::dataDeviceLeave(void* data, wl_data_device*)
    {
        static_cast<WaylandDataDeviceController*>(data)->clearDragOffer();
    }

    void WaylandDataDeviceController::dataDeviceMotion(void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {}

    void WaylandDataDeviceController::dataDeviceDrop(void* data, wl_data_device*)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        const bool accepted = controller.fDragDataOffer != nullptr && controller.fDragWindow != nullptr &&
                              controller.fDragOfferHasUriList &&
                              controller.fDragAction == WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
        if (!accepted)
        {
            controller.clearDragOffer();
            return;
        }

        int descriptors[2]{-1, -1};
        if (pipe2(descriptors, O_CLOEXEC) != 0 || fcntl(descriptors[0], F_SETFL, O_NONBLOCK) != 0)
        {
            if (descriptors[0] >= 0)
                close(descriptors[0]);
            if (descriptors[1] >= 0)
                close(descriptors[1]);
            controller.clearDragOffer();
            return;
        }

        wl_data_offer_receive(controller.fDragDataOffer, "text/uri-list", descriptors[1]);
        close(descriptors[1]);
        controller.fDropDescriptor = descriptors[0];
        controller.fTransferDataOffer = std::exchange(controller.fDragDataOffer, nullptr);
        controller.fTransferWindow = std::exchange(controller.fDragWindow, nullptr);
        controller.fDragOfferHasUriList = false;
    }

    void WaylandDataDeviceController::dataDeviceSelection(void* data, wl_data_device*, wl_data_offer* offer)
    {
        auto& controller = *static_cast<WaylandDataDeviceController*>(data);
        controller.fClipboard.setSelection(offer,
                                           offer == controller.fPendingDataOffer && controller.fPendingOfferHasUtf8,
                                           offer == controller.fPendingDataOffer && controller.fPendingOfferHasPlain);
        if (offer == controller.fPendingDataOffer)
        {
            controller.fPendingDataOffer = nullptr;
            controller.fPendingOfferHasUriList = false;
        }
    }

    void WaylandDataDeviceController::createDataDevice()
    {
        if (fDataDevice == nullptr && fDataDeviceManager != nullptr && fSeat != nullptr)
        {
            fDataDevice = wl_data_device_manager_get_data_device(fDataDeviceManager, fSeat);
            static constexpr wl_data_device_listener deviceListener{
                .data_offer = dataOffer,
                .enter = dataDeviceEnter,
                .leave = dataDeviceLeave,
                .motion = dataDeviceMotion,
                .drop = dataDeviceDrop,
                .selection = dataDeviceSelection,
            };
            wl_data_device_add_listener(fDataDevice, &deviceListener, this);
            fClipboard.setDevice(fDataDeviceManager, fDataDevice);
        }
    }

    void WaylandDataDeviceController::clearDragOffer()
    {
        if (fDragDataOffer != nullptr)
            wl_data_offer_destroy(fDragDataOffer);
        fDragDataOffer = nullptr;
        fDragWindow = nullptr;
        fDragOfferHasUriList = false;
        fDragAction = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    }

    void WaylandDataDeviceController::releaseDataDevice()
    {
        fClipboard.reset();
        if (fFileDragSource)
        {
            fFileDragSource->sourceFinished = true;
            finishFileDragSource(fFileDragSource.get());
        }
        clearDragOffer();
        clearDropTransfer();
        if (fPendingDataOffer != nullptr)
            wl_data_offer_destroy(fPendingDataOffer);
        if (fDataDevice != nullptr)
        {
            if (wl_data_device_get_version(fDataDevice) >= WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
                wl_data_device_release(fDataDevice);
            else
                wl_data_device_destroy(fDataDevice);
        }
        fPendingDataOffer = nullptr;
        fDataDevice = nullptr;
        fSeat = nullptr;
        fPendingOfferHasUriList = false;
        fPendingOfferHasUtf8 = false;
        fPendingOfferHasPlain = false;
    }

    void WaylandDataDeviceController::clearDropTransfer()
    {
        if (fDropDescriptor >= 0)
            close(fDropDescriptor);
        if (fTransferDataOffer != nullptr)
            wl_data_offer_destroy(fTransferDataOffer);
        fDropDescriptor = -1;
        fTransferDataOffer = nullptr;
        fTransferWindow = nullptr;
        fDropData.clear();
    }

    void WaylandDataDeviceController::processEvents(short events)
    {
        processFileDragSends();
        constexpr size_t MaxDropDataSize = 1024 * 1024;
        constexpr size_t MaxReadPerDispatch = 64 * 1024;
        if (fDropDescriptor < 0 || (events & (POLLIN | POLLHUP | POLLERR)) == 0)
            return;

        const auto readSize = receivePipe(fDropDescriptor, fDropData, MaxDropDataSize, MaxReadPerDispatch);

        if (fDropData.size() > MaxDropDataSize)
        {
            clearDropTransfer();
            return;
        }
        if (readSize > 0)
            return;
        if (readSize < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && (events & (POLLHUP | POLLERR)) == 0)
            return;

        WindowBackendWayland* window = fTransferWindow;
        const std::vector<std::filesystem::path> paths = readSize == 0 ? parseUriList(fDropData)
                                                                       : std::vector<std::filesystem::path>{};
        if (readSize == 0 && wl_data_offer_get_version(fTransferDataOffer) >= WL_DATA_OFFER_FINISH_SINCE_VERSION)
            wl_data_offer_finish(fTransferDataOffer);
        clearDropTransfer();
        if (window != nullptr && window->fDragAndDropEnabled)
        {
            for (const std::filesystem::path& path : paths)
            {
                if (window->surface() == nullptr || !window->fDragAndDropEnabled)
                    break;
                window->dispatchEvent(EventDragDropFile{path});
            }
        }
    }

    void WaylandDataDeviceController::windowRemoved(WindowBackendWayland& window)
    {
        if (fFileDragSource && fFileDragSource->origin == &window)
        {
            fFileDragSource->sourceFinished = true;
            finishFileDragSource(fFileDragSource.get());
        }
        if (fDragWindow == &window)
            clearDragOffer();
        if (fTransferWindow == &window)
            clearDropTransfer();
    }

    void WaylandDataDeviceController::reset()
    {
        releaseDataDevice();
        if (fDataDeviceManager != nullptr)
            wl_data_device_manager_destroy(fDataDeviceManager);
        fDataDeviceManager = nullptr;
    }
}  // namespace LWS::internal

#endif
