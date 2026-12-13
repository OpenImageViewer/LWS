#ifdef LWS_PLATFORM_WAYLAND

    #include "WaylandOutputManager.hpp"
    #include "PlatformState.hpp"

    #include <algorithm>
    #include <ranges>
    #include <utility>

namespace LWS::internal
{
    namespace
    {
        bool SameRect(const Rect& left, const Rect& right)
        {
            return left.GetCorner(LLUtils::TopLeft) == right.GetCorner(LLUtils::TopLeft) &&
                   left.GetCorner(LLUtils::BottomRight) == right.GetCorner(LLUtils::BottomRight);
        }

        bool SameMonitor(const MonitorDesc& left, const MonitorDesc& right)
        {
            return left.handle == right.handle && left.deviceName == right.deviceName &&
                   SameRect(left.monitorRect, right.monitorRect) && SameRect(left.workRect, right.workRect) &&
                   left.contentScale == right.contentScale && left.pixelSize.x == right.pixelSize.x &&
                   left.pixelSize.y == right.pixelSize.y && left.displayFrequency == right.displayFrequency &&
                   left.primary == right.primary;
        }
    }  // namespace

    WaylandOutputGeometry CalculateWaylandOutputGeometry(Size pixelSize, int32_t scale, bool rotated, Point position,
                                                         std::optional<Point> logicalPosition,
                                                         std::optional<Size> logicalSize)
    {
        Size orientedPixelSize = pixelSize;
        if (rotated)
            std::swap(orientedPixelSize.x, orientedPixelSize.y);

        Size size;
        if (logicalSize)
            size = *logicalSize;
        else
        {
            const int32_t fallbackScale = std::max(scale, 1);
            size = {orientedPixelSize.x / fallbackScale, orientedPixelSize.y / fallbackScale};
        }

        const double integerScale = static_cast<double>(std::max(scale, 1));
        ContentScale contentScale{integerScale, integerScale};
        // The compositor's logical size gives the effective scale; wl_output.scale is only an integer buffer scale.
        if (logicalSize && logicalSize->x > 0 && logicalSize->y > 0 && orientedPixelSize.x > 0 &&
            orientedPixelSize.y > 0)
        {
            contentScale = {static_cast<double>(orientedPixelSize.x) / logicalSize->x,
                            static_cast<double>(orientedPixelSize.y) / logicalSize->y};
        }

        const Point origin = logicalPosition.value_or(position);
        return {.bounds = {origin, {origin.x + size.x, origin.y + size.y}}, .contentScale = contentScale};
    }

    bool IsAuthoritativeWaylandOutputCompletion(bool hasLogicalOutput, uint32_t managerVersion,
                                                WaylandOutputCompletion completion) noexcept
    {
        if (!hasLogicalOutput)
            return completion == WaylandOutputCompletion::Core;
        return completion == (managerVersion >= 3 ? WaylandOutputCompletion::Core : WaylandOutputCompletion::Logical);
    }

    void WaylandOutputManager::Output::updateBounds()
    {
        // The compositor's logical size accounts for fractional scaling and output rotation.
        // The wl_output integer scale is a buffer scale and only provides a fallback.
        const auto geometry = CalculateWaylandOutputGeometry(description.pixelSize, scale, rotated, position,
                                                             logicalPosition, logicalSize);
        description.monitorRect = geometry.bounds;
        // Wayland provides no portable work-area protocol; expose the full bounds as the documented fallback.
        description.workRect = description.monitorRect;
        description.contentScale = geometry.contentScale;
    }

    void WaylandOutputManager::bindManager(wl_registry* registry, uint32_t name, uint32_t version)
    {
        if (fLogicalOutputManager != nullptr)
            return;
        fLogicalOutputManagerVersion = std::min(version, 3U);
        fLogicalOutputManager = static_cast<zxdg_output_manager_v1*>(
            wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, fLogicalOutputManagerVersion));
        fLogicalOutputManagerName = name;
        for (auto& output : fOutputs)
            bindLogicalOutput(output);
    }

    void WaylandOutputManager::bindLogicalOutput(Output& output)
    {
        if (fLogicalOutputManager == nullptr || output.logicalOutput != nullptr)
            return;
        output.logicalOutput = zxdg_output_manager_v1_get_xdg_output(fLogicalOutputManager, output.object);
        static constexpr zxdg_output_v1_listener listener{
            .logical_position =
                [](void* data, zxdg_output_v1* object, int32_t x, int32_t y)
            {
                auto& outputs = static_cast<WaylandOutputManager*>(data)->fOutputs;
                if (const auto it = std::ranges::find(outputs, object, &Output::logicalOutput); it != outputs.end())
                {
                    it->logicalPosition = Point{x, y};
                    it->updateBounds();
                }
            },
            .logical_size =
                [](void* data, zxdg_output_v1* object, int32_t width, int32_t height)
            {
                auto& outputs = static_cast<WaylandOutputManager*>(data)->fOutputs;
                if (const auto it = std::ranges::find(outputs, object, &Output::logicalOutput); it != outputs.end())
                {
                    if (width > 0 && height > 0)
                        it->logicalSize = Size{width, height};
                    else
                        it->logicalSize.reset();
                    it->updateBounds();
                }
            },
            .done =
                [](void* data, zxdg_output_v1* object)
            {
                auto& manager = *static_cast<WaylandOutputManager*>(data);
                if (const auto it = std::ranges::find(manager.fOutputs, object, &Output::logicalOutput);
                    it != manager.fOutputs.end())
                    if (IsAuthoritativeWaylandOutputCompletion(true, manager.fLogicalOutputManagerVersion,
                                                               WaylandOutputCompletion::Logical))
                        manager.publishIfChanged(*it);
            },
            .name = [](void*, zxdg_output_v1*, const char*) {},
            .description = [](void*, zxdg_output_v1*, const char*) {},
        };
        zxdg_output_v1_add_listener(output.logicalOutput, &listener, this);
    }

    void WaylandOutputManager::bindOutput(wl_registry* registry, uint32_t name, uint32_t version)
    {
        Output output;
        output.registryName = name;
        output.object = static_cast<wl_output*>(
            wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4U)));
        output.description.handle = reinterpret_cast<Handle>(output.object);
        output.description.primary = fOutputs.empty();
        fOutputs.push_back(std::move(output));
        static constexpr wl_output_listener outputListener{
            .geometry = outputGeometry,
            .mode = outputMode,
            .done = outputDone,
            .scale = outputScale,
            .name = outputName,
            .description = outputDescription,
        };
        wl_output_add_listener(fOutputs.back().object, &outputListener, this);
        bindLogicalOutput(fOutputs.back());
    }

    void WaylandOutputManager::removeGlobal(uint32_t name)
    {
        if (name == fLogicalOutputManagerName && fLogicalOutputManager != nullptr)
        {
            for (Output& output : fOutputs)
            {
                if (output.logicalOutput != nullptr)
                    zxdg_output_v1_destroy(output.logicalOutput);
                output.logicalOutput = nullptr;
                output.logicalPosition.reset();
                output.logicalSize.reset();
                output.updateBounds();
                publishIfChanged(output);
            }
            zxdg_output_manager_v1_destroy(fLogicalOutputManager);
            fLogicalOutputManager = nullptr;
            fLogicalOutputManagerName = 0;
            fLogicalOutputManagerVersion = 0;
            return;
        }
        const auto it = std::ranges::find(fOutputs, name, &Output::registryName);
        if (it == fOutputs.end())
            return;
        wl_output* output = it->object;
        if (it->logicalOutput != nullptr)
            zxdg_output_v1_destroy(it->logicalOutput);
        fOutputs.erase(it);
        if (!fOutputs.empty())
            fOutputs.front().description.primary = true;
        for (Output& remaining : fOutputs)
            publishIfChanged(remaining);
        fPlatform.outputChanged(output, true);
        wl_output_destroy(output);
    }

    std::vector<MonitorDesc> WaylandOutputManager::monitors() const
    {
        std::vector<MonitorDesc> result;
        result.reserve(fOutputs.size());
        for (const auto& output : fOutputs)
            result.push_back(output.description);
        return result;
    }

    MonitorDesc WaylandOutputManager::monitorInfo(Handle handle) const
    {
        const auto it = std::ranges::find_if(fOutputs, [handle](const Output& output)
                                             { return output.description.handle == handle; });
        return it != fOutputs.end() ? it->description : MonitorDesc{};
    }

    MonitorDesc WaylandOutputManager::primaryMonitor() const
    {
        return fOutputs.empty() ? MonitorDesc{} : fOutputs.front().description;
    }

    Rect WaylandOutputManager::boundingMonitorArea() const
    {
        if (fOutputs.empty())
            return {};

        Point topLeft = fOutputs.front().description.monitorRect.GetCorner(LLUtils::TopLeft);
        Point bottomRight = fOutputs.front().description.monitorRect.GetCorner(LLUtils::BottomRight);
        for (const Output& output : fOutputs | std::views::drop(1))
        {
            const Point outputTopLeft = output.description.monitorRect.GetCorner(LLUtils::TopLeft);
            const Point outputBottomRight = output.description.monitorRect.GetCorner(LLUtils::BottomRight);
            topLeft.x = std::min(topLeft.x, outputTopLeft.x);
            topLeft.y = std::min(topLeft.y, outputTopLeft.y);
            bottomRight.x = std::max(bottomRight.x, outputBottomRight.x);
            bottomRight.y = std::max(bottomRight.y, outputBottomRight.y);
        }
        return {topLeft, bottomRight};
    }

    int32_t WaylandOutputManager::scale(wl_output* output) const
    {
        const auto it = std::ranges::find(fOutputs, output, &Output::object);
        return it != fOutputs.end() ? it->scale : 1;
    }

    WaylandOutputManager::Output* WaylandOutputManager::findOutput(wl_output* output)
    {
        const auto it = std::ranges::find(fOutputs, output, &Output::object);
        return it != fOutputs.end() ? &*it : nullptr;
    }

    void WaylandOutputManager::outputGeometry(void* data, wl_output* output, int32_t x, int32_t y, int32_t, int32_t,
                                              int32_t, const char*, const char*, int32_t transform)
    {
        auto& manager = *static_cast<WaylandOutputManager*>(data);
        if (Output* item = manager.findOutput(output); item != nullptr)
        {
            item->position = {x, y};
            item->rotated = transform == WL_OUTPUT_TRANSFORM_90 || transform == WL_OUTPUT_TRANSFORM_270 ||
                            transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 || transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
            item->updateBounds();
        }
    }

    void WaylandOutputManager::outputMode(void* data, wl_output* output, uint32_t flags, int32_t width, int32_t height,
                                          int32_t refresh)
    {
        auto& manager = *static_cast<WaylandOutputManager*>(data);
        if ((flags & WL_OUTPUT_MODE_CURRENT) != 0)
        {
            if (Output* item = manager.findOutput(output); item != nullptr)
            {
                item->description.pixelSize = {width, height};
                item->updateBounds();
                item->description.displayFrequency = refresh > 0 ? static_cast<uint32_t>(refresh / 1000) : 0;
            }
        }
    }

    void WaylandOutputManager::outputDone(void* data, wl_output* output)
    {
        auto& manager = *static_cast<WaylandOutputManager*>(data);
        if (Output* item = manager.findOutput(output); item != nullptr)
        {
            if (IsAuthoritativeWaylandOutputCompletion(item->logicalOutput != nullptr,
                                                       manager.fLogicalOutputManagerVersion,
                                                       WaylandOutputCompletion::Core))
                manager.publishIfChanged(*item);
        }
    }

    void WaylandOutputManager::publishIfChanged(Output& output)
    {
        if (output.publishedDescription && SameMonitor(*output.publishedDescription, output.description))
            return;
        output.publishedDescription = output.description;
        fPlatform.outputChanged(output.object, false);
    }

    void WaylandOutputManager::outputScale(void* data, wl_output* output, int32_t factor)
    {
        auto& manager = *static_cast<WaylandOutputManager*>(data);
        if (Output* item = manager.findOutput(output); item != nullptr)
        {
            item->scale = std::max(factor, 1);
            item->updateBounds();
        }
    }

    void WaylandOutputManager::outputName(void* data, wl_output* output, const char* name)
    {
        auto& manager = *static_cast<WaylandOutputManager*>(data);
        if (Output* item = manager.findOutput(output); item != nullptr && name != nullptr)
            item->description.deviceName = name;
    }

    void WaylandOutputManager::outputDescription(void*, wl_output*, const char*) {}

    void WaylandOutputManager::reset()
    {
        for (Output& output : fOutputs)
        {
            if (output.logicalOutput != nullptr)
                zxdg_output_v1_destroy(output.logicalOutput);
            wl_output_destroy(output.object);
        }
        fOutputs.clear();
        if (fLogicalOutputManager != nullptr)
            zxdg_output_manager_v1_destroy(fLogicalOutputManager);
        fLogicalOutputManager = nullptr;
        fLogicalOutputManagerName = 0;
        fLogicalOutputManagerVersion = 0;
    }
}  // namespace LWS::internal

#endif
