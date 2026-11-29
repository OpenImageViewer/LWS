#include "FileDragSource.hpp"

#include "DragAndDropTarget.hpp"
#include "../../internal/BitmapValidation.hpp"

#include <Windows.h>
#include <ShlObj.h>
#include <ShObjIdl.h>
#include <wrl/client.h>

#include <algorithm>
#include <limits>
#include <new>
#include <optional>

namespace LWS::internal
{
    namespace
    {
        class FileDropSource final : public IDropSource
        {
          public:
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override
            {
                if (!object) return E_POINTER;
                *object = nullptr;
                if (id != IID_IUnknown && id != IID_IDropSource) return E_NOINTERFACE;
                *object = static_cast<IDropSource*>(this);
                AddRef();
                return S_OK;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references_); }
            ULONG STDMETHODCALLTYPE Release() override
            {
                const auto count = InterlockedDecrement(&references_);
                if (!count) delete this;
                return count;
            }
            HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override
            {
                if (escape) return DRAGDROP_S_CANCEL;
                return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
            }
            HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

          private:
            LONG references_{1};
        };

        struct OleScope
        {
            HRESULT result{OleInitialize(nullptr)};
            ~OleScope() { if (SUCCEEDED(result)) OleUninitialize(); }
        };
    }

    Result beginFileDrag(HWND nativeWindow, DragAndDropTarget* registeredTarget, const std::filesystem::path& path,
                         const BitmapBuffer* preview, Point hotspot)
    {
        if (!nativeWindow || path.empty()) return Result::InvalidArgument;
        std::optional<BitmapLayout> layout;
        if (preview)
            layout = validateBitmapBuffer(*preview);
        if (preview && (!layout || preview->width > static_cast<uint32_t>(LONG_MAX) || preview->height > static_cast<uint32_t>(LONG_MAX) ||
            hotspot.x < 0 || hotspot.y < 0 || static_cast<uint32_t>(hotspot.x) >= preview->width ||
            static_cast<uint32_t>(hotspot.y) >= preview->height))
            return Result::InvalidArgument;

        OleScope ole;
        if (FAILED(ole.result)) return Result::Failure;

        PIDLIST_ABSOLUTE item{};
        if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr))) return Result::Failure;
        struct PidlCleanup { PIDLIST_ABSOLUTE value; ~PidlCleanup() { CoTaskMemFree(value); } } itemCleanup{item};
        PIDLIST_ABSOLUTE parent = ILCloneFull(item);
        if (!parent) return Result::Failure;
        PidlCleanup parentCleanup{parent};
        if (!ILRemoveLastID(parent)) return Result::Failure;
        LPCITEMIDLIST child = ILFindLastID(item);
        Microsoft::WRL::ComPtr<IDataObject> data;
        if (FAILED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(data.GetAddressOf()))))
            return Result::Failure;

        const auto name = path.native();
        const SIZE_T bytes = sizeof(DROPFILES) + (name.size() + 2) * sizeof(wchar_t);
        HGLOBAL files = GlobalAlloc(GHND, bytes);
        if (!files) return Result::Failure;
        auto* drop = static_cast<DROPFILES*>(GlobalLock(files));
        if (!drop) { GlobalFree(files); return Result::Failure; }
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        auto* out = reinterpret_cast<wchar_t*>(reinterpret_cast<std::byte*>(drop) + sizeof(DROPFILES));
        std::copy(name.begin(), name.end(), out);
        out[name.size()] = out[name.size() + 1] = L'\0';
        GlobalUnlock(files);
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        medium.tymed = TYMED_HGLOBAL;
        medium.hGlobal = files;
        if (FAILED(data->SetData(&format, &medium, TRUE))) { GlobalFree(files); return Result::Failure; }

        if (!preview)
        {
            // OLE supplies the system drag image when no preview was requested.
            Microsoft::WRL::ComPtr<IDropSource> source;
            source.Attach(new (std::nothrow) FileDropSource());
            if (!source) return Result::Failure;
            DWORD effect{};
            const HRESULT result = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY, &effect);
            return result == DRAGDROP_S_DROP || result == DRAGDROP_S_CANCEL ? Result::Success : Result::Failure;
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = static_cast<LONG>(preview->width);
        info.bmiHeader.biHeight = -static_cast<LONG>(preview->height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* dibPixels{};
        HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &dibPixels, nullptr, 0);
        if (!dib || !dibPixels) { if (dib) DeleteObject(dib); return Result::Failure; }
        struct BitmapCleanup { HBITMAP value; ~BitmapCleanup() { DeleteObject(value); } } bitmapCleanup{dib};
        const auto* pixels = reinterpret_cast<const uint8_t*>(preview->pixels.data());
        auto* destination = static_cast<uint8_t*>(dibPixels);
        for (uint32_t y = 0; y < preview->height; ++y)
        {
            const uint32_t sourceY = preview->rowOrder == BitmapRowOrder::TopDown ? y : preview->height - y - 1;
            const auto* source = pixels + static_cast<size_t>(sourceY) * layout->rowPitch;
            auto* row = destination + static_cast<size_t>(y) * preview->width * 4;
            for (uint32_t x = 0; x < preview->width; ++x)
            {
                const size_t offset = static_cast<size_t>(x) * layout->bytesPerPixel;
                const uint8_t alpha = layout->bytesPerPixel == 3 ? 255 : source[offset + 3];
                for (size_t channel = 0; channel < 3; ++channel)
                {
                    uint8_t value = std::to_integer<uint8_t>(static_cast<std::byte>(source[offset + channel]));
                    if (preview->format == BitmapPixelFormat::Bgra8Premultiplied && alpha)
                        value = static_cast<uint8_t>(std::min(255U, (value * 255U + alpha / 2U) / alpha));
                    row[x * 4 + channel] = alpha ? value : 0;
                }
                row[x * 4 + 3] = alpha;
            }
        }

        Microsoft::WRL::ComPtr<IDragSourceHelper> sourceHelper;
        if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(sourceHelper.GetAddressOf())))) return Result::Failure;
        SHDRAGIMAGE image{};
        image.sizeDragImage = {static_cast<LONG>(preview->width), static_cast<LONG>(preview->height)};
        image.ptOffset = {hotspot.x, hotspot.y};
        image.hbmpDragImage = dib;
        image.crColorKey = CLR_NONE;
        if (FAILED(sourceHelper->InitializeFromBitmap(&image, data.Get()))) return Result::Failure;

        // RegisterDragDrop owns a COM ref, so revoke the temporary target before releasing ours.
        const auto releaseTemporary = [](DragAndDropTarget* target) {
            if (!target) return;
            target->detach();
            target->Release();
        };
        std::unique_ptr<DragAndDropTarget, decltype(releaseTemporary)> temporary(nullptr, releaseTemporary);
        Microsoft::WRL::ComPtr<IDropTargetHelper> targetHelper;
        if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(targetHelper.GetAddressOf()))))
        {
            if (!registeredTarget)
            {
                temporary.reset(new (std::nothrow) DragAndDropTarget(nativeWindow, {}));
                if (temporary && SUCCEEDED(temporary->getAttachResult())) registeredTarget = temporary.get();
            }
            if (registeredTarget) registeredTarget->setDragImageHelper(targetHelper.Get());
        }
        if (registeredTarget) registeredTarget->AddRef();
        const auto releaseTarget = [](DragAndDropTarget* target) { if (target) target->Release(); };
        std::unique_ptr<DragAndDropTarget, decltype(releaseTarget)> targetLifetime(registeredTarget, releaseTarget);
        if (registeredTarget) registeredTarget->setVisualOnly(true);
        struct TargetReset
        {
            DragAndDropTarget* target;
            ~TargetReset() { if (target) { target->setDragImageHelper(nullptr); target->setVisualOnly(false); } }
        } targetReset{registeredTarget};

        Microsoft::WRL::ComPtr<IDropSource> source;
        source.Attach(new (std::nothrow) FileDropSource());
        if (!source) return Result::Failure;
        DWORD effect{};
        const HRESULT result = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY, &effect);
        return result == DRAGDROP_S_DROP ? Result::Success : result == DRAGDROP_S_CANCEL ? Result::Success : Result::Failure;
    }
}
