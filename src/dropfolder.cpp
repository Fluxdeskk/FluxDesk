#include "dropfolder.h"
#include "log.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>
#ifdef Q_OS_WIN
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <uiautomationclient.h>
#include <wrl/client.h>
#endif

namespace flux {
#ifdef Q_OS_WIN
using Microsoft::WRL::ComPtr;
namespace {
struct Com {
    // Explorer rejects IShellBrowser::GetWindow from a multithreaded caller.
    const HRESULT result=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    Com() {if (FAILED(result)) qCWarning(lcFiles).noquote()<<"Could not prepare COM to find the drop folder:"<<Log::systemError(result);}
    ~Com() {if (SUCCEEDED(result)) CoUninitialize();}
};
// Every Explorer tab is a separate browser in one window. Pick the one that
// owns the window under the pointer, or the visible tab for its title bar.
ComPtr<IShellBrowser> browserAt(HWND hit,HWND top) {
    ComPtr<IShellWindows> windows;
    ComPtr<IShellBrowser> visible;
    long count=0;
    const HRESULT made=CoCreateInstance(CLSID_ShellWindows,nullptr,CLSCTX_ALL,IID_PPV_ARGS(&windows));
    if (FAILED(made)) qCWarning(lcFiles).noquote()<<"Could not reach the Explorer windows to find the drop folder:"<<Log::systemError(made);
    if (FAILED(made) || FAILED(windows->get_Count(&count))) return {};
    for (long i=0;i<count;++i) {
        VARIANT index{};
        index.vt=VT_I4;index.lVal=i;
        ComPtr<IDispatch> item;
        ComPtr<IServiceProvider> services;
        ComPtr<IShellBrowser> browser;
        HWND tab=nullptr;
        if (windows->Item(index,&item)!=S_OK || !item || FAILED(item.As(&services)) ||
            FAILED(services->QueryService(SID_STopLevelBrowser,IID_PPV_ARGS(&browser))) ||
            FAILED(browser->GetWindow(&tab)) || !tab) continue;
        if (tab==hit || IsChild(tab,hit)) return browser;
        if (GetAncestor(tab,GA_ROOT)==top && IsWindowVisible(tab)) visible=browser;
    }
    return visible;
}
// The name of the icon at this point. In a details list only the name counts,
// as in Explorer, so the rest of a row still means the open folder.
QString iconAt(POINT point,bool details) {
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomation2> limits;
    ComPtr<IUIAutomationElement> element;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation)))) return {};
    if (SUCCEEDED(automation.As(&limits))) {limits->put_ConnectionTimeout(1500);limits->put_TransactionTimeout(1500);}
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->ElementFromPoint(point,&element)) || !element ||
        FAILED(automation->get_ControlViewWalker(&walker))) return {};
    bool named=!details;
    for (int level=0;element && level<4;++level) {
        CONTROLTYPEID type=0;
        BSTR text=nullptr;
        element->get_CurrentControlType(&type);
        if (type==UIA_ListItemControlTypeId) {
            if (!named || FAILED(element->get_CurrentName(&text))) return {};
            const auto name=QString::fromWCharArray(text);
            SysFreeString(text);
            return name;
        }
        if (SUCCEEDED(element->get_CurrentAutomationId(&text))) {
            named|=QString::fromWCharArray(text)=="System.ItemNameDisplay";
            SysFreeString(text);
        }
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(element.Get(),&parent))) return {};
        element=parent;
    }
    return {};
}
}
QString folderAt(QPoint desktop) {
    const Com com;
    const POINT point{desktop.x(),desktop.y()};
    const HWND hit=WindowFromPoint(point);
    const HWND top=hit?GetAncestor(hit,GA_ROOT):nullptr;
    if (!top) return {};
    wchar_t type[64]{};
    GetClassNameW(top,type,64);
    QStringList folders;
    bool details=false;
    if (!wcscmp(type,L"Progman") || !wcscmp(type,L"WorkerW")) {
        folders.append(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
        // Icons shared by all users appear on the same desktop.
        PWSTR shared=nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDesktop,0,nullptr,&shared)))
            folders.append(QDir::fromNativeSeparators(QString::fromWCharArray(shared)));
        CoTaskMemFree(shared);
    } else {
        const auto browser=browserAt(hit,top);
        ComPtr<IShellView> view;
        ComPtr<IFolderView> items;
        ComPtr<IPersistFolder2> location;
        PIDLIST_ABSOLUTE id=nullptr;
        if (!browser || FAILED(browser->QueryActiveShellView(&view)) || !view || FAILED(view.As(&items)) ||
            FAILED(items->GetFolder(IID_PPV_ARGS(&location))) || FAILED(location->GetCurFolder(&id))) return {};
        std::wstring path(32768,L'\0');
        // Fails for places without a path, such as This PC or Home.
        if (SHGetPathFromIDListEx(id,path.data(),DWORD(path.size()),GPFIDL_DEFAULT))
            folders.append(QDir::fromNativeSeparators(QString::fromWCharArray(path.c_str())));
        CoTaskMemFree(id);
        UINT mode=0;
        details=SUCCEEDED(items->GetCurrentViewMode(&mode)) && mode==FVM_DETAILS;
        HWND list=nullptr;
        // Beside the file list, such as the address bar, means the open folder.
        if (folders.isEmpty() || FAILED(view->GetWindow(&list)) || (list!=hit && !IsChild(list,hit)))
            return folders.isEmpty() || !QFileInfo(folders.first()).isDir() ? QString() : folders.first();
    }
    const auto icon=iconAt(point,details);
    if (!icon.isEmpty() && !icon.contains('/') && !icon.contains('\\') && icon!="." && icon!="..")
        for (const auto &folder:folders) {
            const QFileInfo inside(QDir(folder).filePath(icon));
            if (inside.isDir()) return inside.absoluteFilePath();
        }
    return QFileInfo(folders.first()).isDir() ? folders.first() : QString();
}
#else
QString folderAt(QPoint) {return {};}
#endif
}
