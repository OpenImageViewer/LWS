#pragma once
#include <LWS/Platform.hpp>
#include <LWSUI/UIHost.hpp>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace LWSUI::demo
{
    class PresentedFrameWaiter
    {
      public:
        PresentedFrameWaiter(LWS::Window& window, LWS::PlatformContext& platform, UIHost& host)
            : platform_(platform), host_(host)
        {
            auto listener = window.Listen(
                [this](const LWS::AnyEvent& event)
                {
                    if (std::holds_alternative<LWS::EventFramePresented>(event))
                        ++presentedFrames_;
                    return LWS::EventResponse::Unhandled;
                });
            if (!listener)
                throw std::runtime_error("Cannot register frame listener");
            connection_ = std::move(*listener);
        }

        void SettleLayout()
        {
#ifndef LWS_HAS_WIN32_BACKEND
            const size_t frameAtStart = presentedFrames_;
            host_.Update();
            for (int i = 0; i < 500 && presentedFrames_ == frameAtStart; ++i)
            {
                if (platform_.ProcessMessages() != LWS::LoopResult::Continue)
                    throw std::runtime_error("Platform event loop failed while waiting for a presented frame");
                host_.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (presentedFrames_ == frameAtStart)
                throw std::runtime_error("Timed out waiting for the layout frame");
            if (platform_.ProcessMessages() != LWS::LoopResult::Continue)
                throw std::runtime_error("Platform event loop failed while completing the layout frame");
            host_.Update();
#else
            host_.Update();
#endif
        }

      private:
        LWS::PlatformContext& platform_;
        UIHost& host_;
        size_t presentedFrames_{};
        LWS::EventConnection connection_;
    };
}
