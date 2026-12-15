#pragma once
#ifdef _WIN32
#include "download.hpp"
#include <shlobj.h>
#include <shlwapi.h>
#include <atomic>
#pragma comment(lib, "shlwapi.lib")

// Explorer asks for the descriptor list during drag and an indexed stream on drop.
// Keep only the selected names and device snapshot, never a reference to the UI.
class PhoneFiles final : public IDataObject {
    std::atomic<ULONG> refs{1};
    files::Task task;
    std::filesystem::path stage;
    std::vector<std::filesystem::path> paths;
    FORMATETC formats[2] = {
        {CLIPFORMAT(RegisterClipboardFormatW(L"FileGroupDescriptorW")), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CLIPFORMAT(RegisterClipboardFormatW(L"FileContents")), nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM}
    };
    ~PhoneFiles() {
        if (!stage.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(stage, ec);
        }
    }
public:
    explicit PhoneFiles(const files::Task &source) : task(source) {}
    void prepare() {
        stage = files::temporary_folder(std::filesystem::temp_directory_path());
        std::set<std::wstring> seen;
        for (const auto &name : task.names) {
            auto path = files::local_child(stage, name);
            auto key = path.filename().wstring();
            if (key.size() >= MAX_PATH) throw std::runtime_error("filename too long");
            CharUpperBuffW(key.data(), DWORD(key.size()));
            if (!seen.insert(key).second) throw std::runtime_error("duplicate Windows filename");
            paths.push_back(path);
        }
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDataObject) return E_NOINTERFACE;
        *out = static_cast<IDataObject *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto count = --refs;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *f) override {
        if (!f) return E_POINTER;
        if (f->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        for (auto &fmt : formats)
            if (fmt.cfFormat == f->cfFormat) return (fmt.tymed & f->tymed) ? S_OK : DV_E_TYMED;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC *f, STGMEDIUM *out) override {
        if (!out) return E_POINTER;
        *out = {};
        auto hr = QueryGetData(f);
        if (FAILED(hr)) return hr;
        if (f->cfFormat == formats[0].cfFormat) {
            auto bytes = offsetof(FILEGROUPDESCRIPTORW, fgd) + paths.size() * sizeof(FILEDESCRIPTORW);
            auto handle = GlobalAlloc(GHND, bytes);
            if (!handle) return E_OUTOFMEMORY;
            auto group = static_cast<FILEGROUPDESCRIPTORW *>(GlobalLock(handle));
            if (!group) { GlobalFree(handle); return E_OUTOFMEMORY; }
            group->cItems = UINT(paths.size());
            for (size_t i=0; i<paths.size(); ++i) {
                auto &d = group->fgd[i];
                d.dwFlags = FD_ATTRIBUTES | FD_PROGRESSUI | FD_UNICODE;
                d.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
                wcscpy_s(d.cFileName, PathFindFileNameW(paths[i].c_str()));
            }
            GlobalUnlock(handle);
            out->tymed = TYMED_HGLOBAL;
            out->hGlobal = handle;
            return S_OK;
        }
        auto i = size_t(f->lindex);
        if (i >= paths.size()) return DV_E_LINDEX;
        try {
            const auto &path = paths[i];
            if (!std::filesystem::exists(path)) {
                auto partial = files::temporary_folder(stage);
                auto payload = partial / L"payload";
                files::fetch(task.device, files::child(task.folder,task.names[i]), payload);
                if (!std::filesystem::is_regular_file(payload)) return STG_E_READFAULT;
                std::filesystem::rename(payload,path);
            }
            hr = SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE,
                                        FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &out->pstm);
            if (SUCCEEDED(hr)) out->tymed = TYMED_ISTREAM;
            return hr;
        } catch (...) { return STG_E_READFAULT; }
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC **out) override {
        return dir == DATADIR_GET ? SHCreateStdEnumFmtEtc(2, formats, out) : E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *, FORMATETC *out) override {
        if (out) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC *, STGMEDIUM *, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *, DWORD, IAdviseSink *, DWORD *) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **) override { return OLE_E_ADVISENOTSUPPORTED; }
};
#endif
