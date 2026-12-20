#pragma once
#ifdef _WIN32
#include <shellapi.h>
#include <shlobj.h>
#include "phone_files.hpp"
#include <vector>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#include <commctrl.h>
#include <functional>
#include <filesystem>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")

// Slint's in-window drags and Explorer's file drops use different event sources.
class FileDrop {
    using Handler = std::function<void(int, int, std::vector<std::filesystem::path>)>;
    HWND window;
    Handler handler;
    NOTIFYICONDATAW icon{};
    bool tray=false,shown=false;
    void restore(){
        if(shown)Shell_NotifyIconW(NIM_DELETE,&icon);
        shown=false;
        if(window){ShowWindow(window,SW_RESTORE);SetForegroundWindow(window);}
    }
    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
        auto self=reinterpret_cast<FileDrop *>(data);
        if(msg==WM_SIZE && w==SIZE_MINIMIZED && self->tray && !self->shown) {
            auto &n=self->icon;n.cbSize=sizeof(n);n.hWnd=hwnd;n.uID=71;n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;
            n.uCallbackMessage=WM_APP+471;
            n.hIcon=(HICON)SendMessageW(hwnd,WM_GETICON,ICON_SMALL,0);
            if(!n.hIcon)n.hIcon=LoadIconW(nullptr,MAKEINTRESOURCEW(32512));
            wcscpy_s(n.szTip,L"Dny Manager");
            if(Shell_NotifyIconW(NIM_ADD,&n)){self->shown=true;ShowWindow(hwnd,SW_HIDE);}
        }
        if(msg==WM_APP+471 && (l==WM_LBUTTONUP||l==WM_RBUTTONUP)){self->restore();return 0;}
        if(msg==WM_DROPFILES) {
            auto drop = reinterpret_cast<HDROP>(w);
            POINT point{};
            std::vector<std::filesystem::path> paths;
            auto count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
            if (DragQueryPoint(drop, &point)) for (UINT i=0; i<count; ++i) {
                std::wstring path(DragQueryFileW(drop,i,nullptr,0)+1, L'\0');
                auto n = DragQueryFileW(drop,i,path.data(),UINT(path.size()));
                if (n) { path.resize(n); paths.emplace_back(path); }
            }
            DragFinish(drop);
            reinterpret_cast<FileDrop *>(data)->handler(point.x, point.y, std::move(paths));
            return 0;
        }
        if (msg == WM_NCDESTROY) {
            reinterpret_cast<FileDrop *>(data)->window = nullptr;
            RemoveWindowSubclass(hwnd, dispatch, id);
        }
        return DefSubclassProc(hwnd, msg, w, l);
    }
public:
    FileDrop(HWND hwnd, Handler callback) : window(hwnd), handler(std::move(callback)) {
        if (window && SetWindowSubclass(window, dispatch, 1, reinterpret_cast<DWORD_PTR>(this)))
        {
            DragAcceptFiles(window, TRUE);
            ChangeWindowMessageFilterEx(window,WM_DROPFILES,MSGFLT_ALLOW,nullptr);
            ChangeWindowMessageFilterEx(window,WM_COPYDATA,MSGFLT_ALLOW,nullptr);
            ChangeWindowMessageFilterEx(window,0x0049,MSGFLT_ALLOW,nullptr);
        }
    }
    bool drag_files(const files::Task &task) {
        if (!window || task.names.empty() ||
            !((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000)) return false;
        if (FAILED(OleInitialize(nullptr))) return false;
        PhoneFiles *data = nullptr;
        bool copied = false;
        try {
            data = new PhoneFiles(task);
            data->prepare();
            DWORD effect = 0;
            copied = SHDoDragDrop(window, data, nullptr, DROPEFFECT_COPY, &effect) == DRAGDROP_S_DROP &&
                     effect == DROPEFFECT_COPY;
        } catch (const std::exception &e) { std::cerr << e.what() << '\n'; }
        if (data) data->Release();
        OleUninitialize();
        return copied;
    }
    bool drag(const std::vector<std::filesystem::path> &paths) {
        if (!window || paths.empty() ||
            !((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000)) return false;
        if (FAILED(OleInitialize(nullptr))) return false;
        std::vector<PCIDLIST_ABSOLUTE> ids;
        for (const auto &path : paths) {
            auto id = ILCreateFromPathW(path.c_str());
            if (id) ids.push_back(id);
        }
        IShellItemArray *items = nullptr;
        bool copied = false;
        if (ids.size() == paths.size() && SUCCEEDED(SHCreateShellItemArrayFromIDLists(UINT(ids.size()),ids.data(),&items))) {
            IDataObject *data = nullptr;
            if (SUCCEEDED(items->BindToHandler(nullptr,BHID_DataObject,IID_PPV_ARGS(&data)))) {
                DWORD effect = 0;
                copied = SHDoDragDrop(window,data,nullptr,DROPEFFECT_COPY,&effect) == DRAGDROP_S_DROP && effect == DROPEFFECT_COPY;
                data->Release();
            }
            items->Release();
        }
        for (auto id : ids) CoTaskMemFree(const_cast<PIDLIST_ABSOLUTE>(id));
        OleUninitialize();
        return copied;
    }
    void enable_tray(bool on){tray=on;if(!on&&shown)restore();}
    ~FileDrop() {
        if(shown)Shell_NotifyIconW(NIM_DELETE,&icon);
        if (window) {
            DragAcceptFiles(window, FALSE);
            RemoveWindowSubclass(window, dispatch, 1);
        }
    }
};
#endif
