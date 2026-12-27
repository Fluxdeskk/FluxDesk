#include "dropfolder.h"
#include "log.h"
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QStandardPaths>
#include <QStringList>
#include <QUrl>
#ifdef Q_OS_WIN
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <uiautomationclient.h>
#include <wrl/client.h>
#elif defined(Q_OS_MACOS)
#include <QFile>
#include <ApplicationServices/ApplicationServices.h>
#include <climits>
#include <libproc.h>
#include <unistd.h>
#include <utility>
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "x11.h"
#include <QScreen>
#include <cstring>
#include <memory>
#ifndef FLUX_X11_ONLY
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#endif
#include <X11/Xlib.h>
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
bool ownWindowAt(QPoint) {return true;}
#elif defined(Q_OS_MACOS)
namespace {
// What a Create or Copy function returned.
template<class T>
class Owned {
public:
    explicit Owned(T ref=nullptr):ref(ref) {}
    Owned(Owned &&other) noexcept:ref(std::exchange(other.ref,nullptr)) {}
    Owned &operator=(Owned &&other) noexcept {std::swap(ref,other.ref);return *this;}
    ~Owned() {if (ref) CFRelease(ref);}
    operator T() const {return ref;}
    T ref;
};
using Element=Owned<AXUIElementRef>;
QString words(CFTypeRef value) {
    return value && CFGetTypeID(value)==CFStringGetTypeID()?QString::fromCFString(CFStringRef(value)):QString();
}
// The Finder gives some addresses in parts, which only the system puts together.
QString localPath(CFTypeRef value) {
    char path[PATH_MAX]{};
    if (!value || CFGetTypeID(value)!=CFURLGetTypeID() ||
        !CFURLGetFileSystemRepresentation(CFURLRef(value),true,reinterpret_cast<UInt8 *>(path),sizeof path)) return {};
    return QDir::cleanPath(QFile::decodeName(path));
}
Owned<CFTypeRef> detail(AXUIElementRef element,CFStringRef name) {
    CFTypeRef value=nullptr;
    AXUIElementCopyAttributeValue(element,name,&value);
    return Owned<CFTypeRef>(value);
}
Element above(AXUIElementRef element) {
    auto value=detail(element,kAXParentAttribute);
    if (!value || CFGetTypeID(value)!=AXUIElementGetTypeID()) return Element();
    return Element(AXUIElementRef(std::exchange(value.ref,nullptr)));
}
// The file behind this element or, if it is a row or the frame of an icon, the
// one in it. `most` bounds the questions, as each one goes to the Finder.
QString fileOf(AXUIElementRef element,int depth,int &most) {
    if (--most<0) return {};
    const auto path=localPath(detail(element,kAXURLAttribute));
    if (!path.isEmpty() || !depth) return path;
    const auto parts=detail(element,kAXChildrenAttribute);
    if (!parts || CFGetTypeID(parts)!=CFArrayGetTypeID()) return {};
    const auto list=CFArrayRef(parts.ref);
    for (CFIndex i=0;i<CFArrayGetCount(list) && most>0;++i) {
        const auto inside=fileOf(AXUIElementRef(CFArrayGetValueAtIndex(list,i)),depth-1,most);
        if (!inside.isEmpty()) return inside;
    }
    return {};
}
// As the Finder shows it, which can be a translation such as "Schreibtisch".
QString shownName(const QString &path) {
    const Owned<CFURLRef> url(QUrl::fromLocalFile(path).toCFURL());
    CFTypeRef name=nullptr;
    if (url) CFURLCopyResourcePropertyForKey(url,kCFURLLocalizedNameKey,&name,nullptr);
    const Owned<CFTypeRef> held(name);
    return words(name);
}
bool folder(const QString &path) {
    const QFileInfo info(path);
    return !path.isEmpty() && info.isDir() && !info.isBundle();
}
// The Finder tells the path of every item, but not the one of the window. An
// empty folder has no items, so look among the folders opened last. `empty`
// says that the one in question shows nothing.
QString recentFolder(const QString &title,bool empty) {
    const Owned<CFPropertyListRef> recent(CFPreferencesCopyAppValue(CFSTR("FXRecentFolders"),CFSTR("com.apple.finder")));
    if (!recent || CFGetTypeID(recent)!=CFArrayGetTypeID()) return {};
    const auto list=CFArrayRef(recent.ref);
    QStringList found;
    for (CFIndex i=0;i<CFArrayGetCount(list);++i) {
        const auto entry=CFArrayGetValueAtIndex(list,i);
        if (CFGetTypeID(entry)!=CFDictionaryGetTypeID() || words(CFDictionaryGetValue(CFDictionaryRef(entry),CFSTR("name")))!=title) continue;
        const auto mark=CFDictionaryGetValue(CFDictionaryRef(entry),CFSTR("file-bookmark"));
        if (!mark || CFGetTypeID(mark)!=CFDataGetTypeID()) continue;
        const Owned<CFURLRef> url(CFURLCreateByResolvingBookmarkData(nullptr,CFDataRef(mark),
            kCFBookmarkResolutionWithoutUIMask|kCFBookmarkResolutionWithoutMountingMask,nullptr,nullptr,nullptr,nullptr));
        const auto path=localPath(url.ref);
        if (folder(path) && !found.contains(path) && (!empty || QDir(path).isEmpty(QDir::AllEntries|QDir::NoDotAndDotDot))) found.append(path);
    }
    // Two folders of the same name are too few hints to choose one.
    return found.size()==1?found.first():QString();
}
// The part of a window that shows files as icons, as a list or as a gallery.
Element filesIn(AXUIElementRef element,int depth,int &most) {
    if (--most<0) return Element();
    const auto name=words(detail(element,kAXIdentifierAttribute));
    if (name=="IconView" || name=="ListView" || name=="GalleryView") return Element(AXUIElementRef(CFRetain(element)));
    const auto parts=depth?detail(element,kAXChildrenAttribute):Owned<CFTypeRef>();
    if (!parts || CFGetTypeID(parts)!=CFArrayGetTypeID()) return Element();
    const auto list=CFArrayRef(parts.ref);
    for (CFIndex i=0;i<CFArrayGetCount(list) && most>0;++i)
        if (auto inside=filesIn(AXUIElementRef(CFArrayGetValueAtIndex(list,i)),depth-1,most)) return inside;
    return Element();
}
bool isFinder(pid_t pid) {
    char path[PROC_PIDPATHINFO_MAXSIZE]{};
    return proc_pidpath(pid,path,sizeof path)>0 && QByteArrayView(path).endsWith("/Finder.app/Contents/MacOS/Finder");
}
// The window at this point: who owns it, whether it is the desktop, and the
// Finder behind it.
struct Found {pid_t owner=0,finder=0;bool desktop=false;};
Found windowAt(CGPoint at) {
    const Owned<CFArrayRef> list(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly,kCGNullWindowID));
    const auto number=[](CFDictionaryRef from,CFStringRef key){
        double value=0;
        if (const auto entry=CFDictionaryGetValue(from,key)) CFNumberGetValue(CFNumberRef(entry),kCFNumberDoubleType,&value);
        return value;
    };
    Found found;
    for (CFIndex i=0;list && i<CFArrayGetCount(list);++i) {
        const auto window=CFDictionaryRef(CFArrayGetValueAtIndex(list,i));
        const auto layer=int(number(window,kCGWindowLayer));
        CGRect area{};
        const auto bounds=CFDictionaryGetValue(window,kCGWindowBounds);
        // Menus, the Dock and hints lie over all the screen and take no files.
        if (layer>=CGWindowLevelForKey(kCGDockWindowLevelKey) || number(window,kCGWindowAlpha)<=.02 || !bounds ||
            !CGRectMakeWithDictionaryRepresentation(CFDictionaryRef(bounds),&area) || !CGRectContainsPoint(area,at)) continue;
        const auto owner=pid_t(number(window,kCGWindowOwnerPID));
        if (!found.owner) found={owner,layer<0?0:owner,layer<0};
        if (!found.desktop) break;
        // Widgets lie on the desktop. The Finder draws its icons.
        if (layer==CGWindowLevelForKey(kCGDesktopIconWindowLevelKey) && isFinder(owner)) {found.finder=owner;break;}
    }
    return found;
}
}
QString folderAt(QPoint desktop) {
    const auto at=CGPointMake(desktop.x(),desktop.y());
    const auto found=windowAt(at);
    const auto files=QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (!found.owner || (!found.desktop && !isFinder(found.owner))) return {};
    // What a window shows takes the permission for accessibility, which a
    // computer that is controlled has. The desktop itself needs none. Without
    // it even a question opens a prompt, so look first.
    if (!found.finder || !AXIsProcessTrusted()) return found.desktop?files:QString();
    AXUIElementRef hit=nullptr;
    const Element finder(AXUIElementCreateApplication(found.finder));
    AXUIElementSetMessagingTimeout(finder,1.5f);
    if (AXUIElementCopyElementAtPosition(finder,float(at.x),float(at.y),&hit)!=kAXErrorSuccess || !hit)
        return found.desktop?files:QString();
    Element element(hit),list,window;
    QString file;
    int columns=0;
    for (int level=0;element && level<16;++level) {
        const auto role=words(detail(element,kAXRoleAttribute));
        if (role=="AXWindow") {window=std::move(element);break;}
        if (role=="AXBrowser") {
            const auto all=detail(element,kAXColumnsAttribute);
            if (all && CFGetTypeID(all)==CFArrayGetTypeID()) columns=int(CFArrayGetCount(CFArrayRef(all.ref)));
        }
        const bool items=role=="AXList" || role=="AXOutline";
        if (items && !list) list=Element(AXUIElementRef(CFRetain(element)));
        // An icon or a row. On the desktop the icons share one frame.
        if (!items && !list && file.isEmpty() && role!="AXScrollArea") {
            int most=12;
            file=fileOf(element,found.desktop?0:2,most);
        }
        element=above(element);
    }
    if (folder(file)) return file;
    if (found.desktop) return files;
    const auto title=words(detail(window,kAXTitleAttribute));
    if (title.startsWith('/') && folder(title)) return title; // As some people set it up.
    int most=60;
    if (file.isEmpty() && list) file=fileOf(list,4,most);
    // Beside the files, such as on the title bar, means the open folder too.
    if (file.isEmpty() && window && !columns) {
        most=60;
        list=filesIn(window,5,most);
        most=60;
        if (list) file=fileOf(list,4,most);
    }
    if (file.isEmpty()) return recentFolder(title,bool(list) && !columns);
    // Recents, tags and search results show files from many folders under a
    // name of their own. Each column beside another one is a folder.
    const auto parent=QFileInfo(file).path();
    bool inside=columns>1;
    QDir up(parent);
    for (int level=0;!inside && level<8;++level) {
        inside=shownName(up.path())==title;
        if (!up.cdUp()) break;
    }
    return inside && folder(parent)?parent:QString();
}
bool ownWindowAt(QPoint desktop) {
    // Tests draw their windows into memory, where nothing else lies over them.
    if (QGuiApplication::platformName()!="cocoa") return true;
    const auto found=windowAt(CGPointMake(desktop.x(),desktop.y()));
    return found.owner==getpid();
}
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
namespace {
QByteArray property(Display *x,Window window,const char *name) {
    Atom type=None;
    int format=0;
    unsigned long count=0,left=0;
    unsigned char *data=nullptr;
    QByteArray result;
    if (XGetWindowProperty(x,window,XInternAtom(x,name,False),0,1024,False,AnyPropertyType,&type,&format,&count,&left,&data)==Success && data)
        result=QByteArray(reinterpret_cast<const char *>(data),qsizetype(count)*(format==32?qsizetype(sizeof(long)):format/8));
    if (data) XFree(data);
    return result;
}
bool holds(Display *x,const QByteArray &atoms,const char *name) {
    const auto wanted=XInternAtom(x,name,False);
    for (qsizetype i=0;i+qsizetype(sizeof(long))<=atoms.size();i+=sizeof(long)) {
        unsigned long atom=0;
        memcpy(&atom,atoms.constData()+i,sizeof atom);
        if (atom==wanted) return true;
    }
    return false;
}
// The folders open in each window of the file manager, as Files (Nautilus)
// tells anyone who asks. Others tell nothing.
QStringList openFolders(const QString &window) {
#ifndef FLUX_X11_ONLY
    auto ask=QDBusMessage::createMethodCall("org.freedesktop.FileManager1","/org/freedesktop/FileManager1","org.freedesktop.DBus.Properties","Get");
    ask.setAutoStartService(false);
    ask<<QString("org.freedesktop.FileManager1")<<QString("OpenWindowsWithLocations");
    const auto answer=QDBusConnection::sessionBus().call(ask,QDBus::Block,1500);
    if (answer.type()!=QDBusMessage::ReplyMessage || answer.arguments().isEmpty()) return {};
    const auto inner=answer.arguments().constFirst().value<QDBusVariant>().variant();
    if (!inner.canConvert<QDBusArgument>()) return {};
    const auto all=inner.value<QDBusArgument>();
    if (all.currentSignature()!="a{sas}") return {};
    QMap<QString,QStringList> places;
    all>>places;
    return places.value(window);
#else
    Q_UNUSED(window);
    return {};
#endif
}
}
QString folderAt(QPoint desktop) {
    const std::unique_ptr<Display,void (*)(Display *)> x(openX11(),[](Display *d){if (d) XCloseDisplay(d);});
    if (!x) return {};
    // A window may close meanwhile. Without this, that would end the program.
    const std::lock_guard errors(x11Errors());
    const auto before=XSetErrorHandler([](Display *,XErrorEvent *){return 0;});
    const auto restore=qScopeGuard([&]{XSync(x.get(),False);XSetErrorHandler(before);});
    const auto files=QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const Window root=DefaultRootWindow(x.get());
    // Down from the root to the window of a program, past the frame that the
    // window manager put around it.
    Window at=root,client=None;
    for (int level=0;level<16 && !client;++level) {
        Window next=None;
        int left=0,top=0;
        if (!XTranslateCoordinates(x.get(),root,at,desktop.x(),desktop.y(),&left,&top,&next) || next==None) break;
        at=next;
        if (!property(x.get(),at,"WM_STATE").isEmpty() || !property(x.get(),at,"_NET_WM_WINDOW_TYPE").isEmpty()) client=at;
    }
    if (at==root) return files;
    if (!client) return {};
    if (holds(x.get(),property(x.get(),client,"_NET_WM_WINDOW_TYPE"),"_NET_WM_WINDOW_TYPE_DESKTOP")) return files;
    const auto name=QString::fromUtf8(property(x.get(),client,"_NET_WM_NAME"));
    if (const auto window=QString::fromUtf8(property(x.get(),client,"_GTK_WINDOW_OBJECT_PATH"));!window.isEmpty()) {
        QStringList folders;
        for (const auto &place:openFolders(window))
            if (const auto path=QUrl(place).toLocalFile();QFileInfo(path).isDir()) folders.append(path);
        // Each tab is a folder. The title names the one in front.
        for (const auto &path:std::as_const(folders)) if (QDir(path).dirName()==name) return path;
        if (folders.size()==1) return folders.first();
    }
    return {};
}
bool ownWindowAt(QPoint) {return true;}
#else
QString folderAt(QPoint) {return {};}
bool ownWindowAt(QPoint) {return true;}
#endif
QStringList localPaths(const QMimeData *data) {
    const auto urls=data->urls();
    if (urls.isEmpty() || urls.size()>mostPaths) return {};
    QStringList paths;
    for (const auto &url:urls) {
        if (!url.isLocalFile() || !url.host().isEmpty()) return {};
        const auto path=QDir::cleanPath(QDir::fromNativeSeparators(url.toLocalFile()));
        if (!QDir::isAbsolutePath(path) || path.startsWith("//") || path.contains(QChar::Null)) return {};
        paths.append(path);
    }
    return paths;
}
QPoint desktopPoint(QPoint global) {
#ifdef Q_OS_WIN
    // Windows knows it in the pixels that folderAt() needs. A test has no real pointer.
    POINT at{};
    if (QGuiApplication::platformName()=="windows" && GetCursorPos(&at)) return {int(at.x),int(at.y)};
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    // Qt scales inside of each monitor, whose corner stays where it is.
    if (const auto *screen=QGuiApplication::screenAt(global)) {
        const auto corner=screen->geometry().topLeft();
        return corner+(QPointF(global-corner)*screen->devicePixelRatio()).toPoint();
    }
#endif
    return global;
}
}
