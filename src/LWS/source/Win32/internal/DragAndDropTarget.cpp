#include "DragAndDropTarget.hpp"

#include <LWS/StringDefs.hpp>

#include <vector>
#include <memory>
#include <utility>

namespace LWS::internal
{
    DragAndDropTarget::DragAndDropTarget(HWND hwnd, DragDropCallback callback)
        : fHwnd(hwnd), fCallback(std::move(callback))
    {
        fAttachResult = RegisterDragDrop(fHwnd, this);
    }

    DragAndDropTarget::~DragAndDropTarget()
    {
        detach();
    }

    void DragAndDropTarget::detach()
    {
        if (SUCCEEDED(fAttachResult) && fHwnd != nullptr)
        {
            const HWND window = std::exchange(fHwnd, nullptr);
            fAttachResult = E_UNEXPECTED;
            RevokeDragDrop(window);
        }
    }

    void DragAndDropTarget::setDragImageHelper(IDropTargetHelper* helper)
    {
        if (fDragImageHelper.Get() == helper)
            return;
        if (fDragImageActive && fDragImageHelper)
            fDragImageHelper->DragLeave();
        fDragImageActive = false;
        fDragImageHelper = helper;
    }

    HRESULT DragAndDropTarget::QueryInterface(REFIID riid, void** ppv)
    {
        if (ppv == nullptr)
        {
            return E_POINTER;
        }

        if (riid == IID_IUnknown || riid == IID_IDropTarget)
        {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }

        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG DragAndDropTarget::AddRef()
    {
        return static_cast<ULONG>(InterlockedIncrement(&mRefCount));
    }

    ULONG DragAndDropTarget::Release()
    {
        const LONG ref_count = InterlockedDecrement(&mRefCount);
        if (ref_count == 0)
            delete this;
        return static_cast<ULONG>(ref_count);
    }

    HRESULT DragAndDropTarget::DragEnter(IDataObject* data, DWORD, POINTL point, DWORD* pdwEffect)
    {
        if (pdwEffect != nullptr)
        {
            *pdwEffect = fVisualOnly || !fCallback ? DROPEFFECT_NONE : (*pdwEffect & DROPEFFECT_COPY);
        }
        if (fDragImageHelper)
        {
            POINT screen{point.x, point.y};
            const auto result = fDragImageHelper->DragEnter(fHwnd, data, &screen, DROPEFFECT_NONE);
            fDragImageActive = SUCCEEDED(result);
            return result;
        }
        return S_OK;
    }

    HRESULT DragAndDropTarget::DragOver(DWORD, POINTL point, DWORD* pdwEffect)
    {
        if (pdwEffect != nullptr)
        {
            *pdwEffect = fVisualOnly || !fCallback ? DROPEFFECT_NONE : (*pdwEffect & DROPEFFECT_COPY);
        }
        if (fDragImageHelper)
        {
            POINT screen{point.x, point.y};
            return fDragImageHelper->DragOver(&screen, DROPEFFECT_NONE);
        }
        return S_OK;
    }

    HRESULT DragAndDropTarget::DragLeave()
    {
        if (!fDragImageHelper || !fDragImageActive)
            return S_OK;
        fDragImageActive = false;
        return fDragImageHelper->DragLeave();
    }

    HRESULT DragAndDropTarget::Drop(IDataObject* pdto, DWORD, POINTL point, DWORD* pdwEffect)
    {
        // A file callback can destroy its window and revoke this target. Retain the COM object until Drop returns.
        AddRef();
        const auto release = [](DragAndDropTarget* target) { target->Release(); };
        const std::unique_ptr<DragAndDropTarget, decltype(release)> retained(this, release);
        if (fDragImageHelper)
        {
            POINT screen{point.x, point.y};
            fDragImageHelper->Drop(pdto, &screen, DROPEFFECT_NONE);
            fDragImageActive = false;
        }
        if (!fVisualOnly)
            openFilesFromDataObject(pdto);
        if (pdwEffect != nullptr)
        {
            *pdwEffect = fVisualOnly || !fCallback ? DROPEFFECT_NONE : (*pdwEffect & DROPEFFECT_COPY);
        }

        return S_OK;
    }

    void DragAndDropTarget::openFilesFromDataObject(IDataObject* pdto)
    {
        if (pdto == nullptr || !fCallback)
        {
            return;
        }

        FORMATETC format_etc{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM storage{};
        if (FAILED(pdto->GetData(&format_etc, &storage)))
        {
            return;
        }

        HDROP hdrop = static_cast<HDROP>(storage.hGlobal);
        UINT file_count = DragQueryFile(hdrop, 0xFFFFFFFF, nullptr, 0);
        for (UINT file_index = 0; file_index < file_count && fHwnd != nullptr; ++file_index)
        {
            UINT char_count = DragQueryFile(hdrop, file_index, nullptr, 0);
            if (char_count == 0)
            {
                continue;
            }

            LWS::string_type file_path(static_cast<size_t>(char_count), LWS::char_type{});
            if (DragQueryFile(hdrop, file_index, file_path.data(), char_count + 1U) > 0)
            {
                fCallback(std::filesystem::path(std::move(file_path)));
            }
        }

        ReleaseStgMedium(&storage);
    }
}  // namespace LWS::internal
