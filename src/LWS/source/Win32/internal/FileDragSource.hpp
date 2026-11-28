#pragma once

#include <LWS/Bitmap.hpp>
#include <LWS/Result.hpp>
#include <LWS/WindowTypes.hpp>
#include <Windows.h>

#include <filesystem>

namespace LWS::internal
{
    class DragAndDropTarget;
    [[nodiscard]] Result beginFileDrag(HWND window, DragAndDropTarget* target, const std::filesystem::path& path,
                                       const BitmapBuffer* preview, Point hotspot);
}
