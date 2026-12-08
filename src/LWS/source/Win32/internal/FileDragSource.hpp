#pragma once

#include <LWS/Bitmap.hpp>
#include <LWS/Result.hpp>
#include <LWS/WindowTypes.hpp>
#include <Windows.h>

#include <filesystem>

namespace LWS::internal
{
    struct DragPreview;
    class DragAndDropTarget;
    [[nodiscard]] Result beginFileDrag(HWND window, DragAndDropTarget* target, const std::filesystem::path& path,
                                       const internal::DragPreview* preview);
}
