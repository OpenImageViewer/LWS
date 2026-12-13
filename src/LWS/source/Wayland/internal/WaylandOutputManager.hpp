#pragma once

#ifdef LWS_PLATFORM_WAYLAND

    #include <LWS/Platform.hpp>

    #include <cstdint>
    #include <optional>
    #include <vector>

    #include <wayland-client.h>
    #include <xdg-output-client-protocol.h>

namespace LWS::internal
{
    class WaylandPlatformState;

    struct WaylandOutputGeometry
    {
        Rect bounds;
        ContentScale contentScale;
    };

    enum class WaylandOutputCompletion
    {
        Core,
        Logical
    };

    [[nodiscard]] WaylandOutputGeometry CalculateWaylandOutputGeometry(Size pixelSize, int32_t scale, bool rotated,
                                                                       Point position,
                                                                       std::optional<Point> logicalPosition,
                                                                       std::optional<Size> logicalSize);
    [[nodiscard]] bool IsAuthoritativeWaylandOutputCompletion(bool hasLogicalOutput, uint32_t managerVersion,
                                                              WaylandOutputCompletion completion) noexcept;

    class WaylandOutputManager
    {
      public:

        explicit WaylandOutputManager(WaylandPlatformState& platform) : fPlatform(platform) {}

        void bindManager(wl_registry* registry, uint32_t name, uint32_t version);
        void bindOutput(wl_registry* registry, uint32_t name, uint32_t version);
        void removeGlobal(uint32_t name);
        [[nodiscard]] std::vector<MonitorDesc> monitors() const;
        [[nodiscard]] MonitorDesc monitorInfo(Handle handle) const;
        [[nodiscard]] MonitorDesc primaryMonitor() const;
        [[nodiscard]] Rect boundingMonitorArea() const;
        [[nodiscard]] int32_t scale(wl_output* output) const;
        void reset();

      private:

        struct Output
        {
            uint32_t registryName = 0;
            wl_output* object = nullptr;
            zxdg_output_v1* logicalOutput = nullptr;
            MonitorDesc description;
            int32_t scale = 1;
            Point position{};
            std::optional<Point> logicalPosition;
            std::optional<Size> logicalSize;
            std::optional<MonitorDesc> publishedDescription;
            bool rotated = false;
            void updateBounds();
        };

        static void outputGeometry(void* data, wl_output* output, int32_t x, int32_t y, int32_t physicalWidth,
                                   int32_t physicalHeight, int32_t subpixel, const char* make, const char* model,
                                   int32_t transform);
        static void outputMode(void* data, wl_output* output, uint32_t flags, int32_t width, int32_t height,
                               int32_t refresh);
        static void outputDone(void* data, wl_output* output);
        static void outputScale(void* data, wl_output* output, int32_t factor);
        static void outputName(void* data, wl_output* output, const char* name);
        static void outputDescription(void* data, wl_output* output, const char* description);

        [[nodiscard]] Output* findOutput(wl_output* output);
        void bindLogicalOutput(Output& output);
        void publishIfChanged(Output& output);

        WaylandPlatformState& fPlatform;
        zxdg_output_manager_v1* fLogicalOutputManager = nullptr;
        uint32_t fLogicalOutputManagerName = 0;
        uint32_t fLogicalOutputManagerVersion = 0;
        std::vector<Output> fOutputs;
    };
}  // namespace LWS::internal

#endif
