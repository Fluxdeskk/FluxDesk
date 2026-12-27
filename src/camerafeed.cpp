#include "camerafeed.h"
#include "log.h"
#include <QCamera>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPermissions>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <dshow.h>
#endif

namespace flux {
namespace {
constexpr int patience=6000;     // Milliseconds without a picture until something is wrong. Some cameras take three to start.
constexpr int again=4000;        // Until the next try.
qint64 now() {static QElapsedTimer t=[]{QElapsedTimer e;e.start();return e;}();return t.elapsed();}
// The format that costs least for these wishes. Compressed pictures cost time
// to unpack, and larger ones to copy.
QCameraFormat formatFor(const QCameraDevice &device,QSize size,double rate) {
    QCameraFormat best;
    double least=1e9;
    const double wanted=double(size.width())*size.height();
    for (const auto &f:device.videoFormats()) {
        const auto r=f.resolution();
        const double area=double(r.width())*r.height(),fast=f.maxFrameRate();
        double cost=fast<rate-1?(rate-fast)*8:(fast-rate)*.1;
        cost+=area<wanted?(1-area/wanted)*60:(area/wanted-1)*6;
        switch (f.pixelFormat()) {
        case QVideoFrameFormat::Format_NV12: case QVideoFrameFormat::Format_NV21: break;
        case QVideoFrameFormat::Format_YUYV: case QVideoFrameFormat::Format_UYVY: case QVideoFrameFormat::Format_YUV420P: case QVideoFrameFormat::Format_YV12: cost+=.5;break;
        case QVideoFrameFormat::Format_Jpeg: cost+=25;break;
        default: cost+=8;
        }
        if (cost<least) {least=cost;best=f;}
    }
    return best;
}
}
// The device while it is open. Qt hands every picture to the thread where its
// camera was made. That must not be the one of the windows, where a picture
// waits whenever something is drawn, and later all of them come at once.
struct Eye final : public QObject {
    std::unique_ptr<QCamera> camera;
    std::unique_ptr<QMediaCaptureSession> session;
    std::unique_ptr<QVideoSink> sink;
    void open(const QCameraDevice &device,const QCameraFormat &format,std::function<void(const QVideoFrame &)> frames,std::function<void(const QString &)> failed) {
#ifdef Q_OS_WIN
        joined=SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
#endif
        session=std::make_unique<QMediaCaptureSession>();sink=std::make_unique<QVideoSink>();camera=std::make_unique<QCamera>(device);
        if (!format.isNull()) camera->setCameraFormat(format);
        connect(camera.get(),&QCamera::errorOccurred,this,[failed=std::move(failed)](QCamera::Error,const QString &reason){failed(reason);});
        connect(sink.get(),&QVideoSink::videoFrameChanged,sink.get(),[frames=std::move(frames)](const QVideoFrame &frame){if (frame.isValid()) frames(frame);},Qt::DirectConnection);
        session->setVideoSink(sink.get());session->setCamera(camera.get());
        camera->start();
    }
    void close() {
        if (!camera) return;
        sink->disconnect();camera->disconnect(this);camera->stop();
        session->setCamera(nullptr);session->setVideoSink(nullptr);
        camera.reset();session.reset();sink.reset();
#ifdef Q_OS_WIN
        if (std::exchange(joined,false)) CoUninitialize();
#endif
    }
    bool joined=false;
};
struct OpenCamera final : public QObject {
    CameraFeed *feed;
    QByteArray wanted;                       // As wished, empty for the preferred one.
    std::vector<CameraFeed::Watch *> watches; // Changes on the GUI thread, under the lock.
    std::mutex lock;
    QThread thread;
    Eye *eye=nullptr;
    QString name;
    QByteArray open;
    QCameraFormat format;
    bool aside=true;                         // On the thread above. A camera that gives nothing there gets a try without.
    QTimer check;
    std::atomic<qint64> seen{0};             // When the last picture came.
    std::atomic<bool> gave{false};           // One has come since it opened.
    qint64 begun=0,closed=-1;
    bool held=false,asking=false;
    CameraFeed::State state=CameraFeed::State::Off;
    QString detail;
    OpenCamera(CameraFeed *f,QByteArray id) : feed(f),wanted(std::move(id)) {
        check.setInterval(500);
        connect(&check,&QTimer::timeout,this,&OpenCamera::look);
    }
    ~OpenCamera() override {stop();}
    void tell(CameraFeed::State s,const QString &text={}) {
        if (s==state && text==detail) return;
        state=s;detail=text;
        const auto all=watches;
        for (auto *w:all) if (std::find(watches.begin(),watches.end(),w)!=watches.end() && w->told) {
            const auto told=w->told; // The watch may end in there.
            told(s,text);
        }
    }
    void fit() {
        if (watches.empty()) {check.stop();stop();state=CameraFeed::State::Off;return;}
        check.start();
#ifdef Q_OS_MACOS
        const QCameraPermission permission;
        const auto allowed=qApp->checkPermission(permission);
        if (allowed==Qt::PermissionStatus::Undetermined) {
            tell(CameraFeed::State::Starting);
            if (!std::exchange(asking,true)) qApp->requestPermission(permission,this,[this]{asking=false;fit();});
            return;
        }
        if (allowed!=Qt::PermissionStatus::Granted) {stop();return tell(CameraFeed::State::Denied);}
#endif
        QCameraDevice device;
        if (wanted.isEmpty()) device=QMediaDevices::defaultVideoInput();
        else for (const auto &d:QMediaDevices::videoInputs()) if (d.id()==wanted) device=d;
        if (device.isNull()) {stop();return tell(CameraFeed::State::Missing);}
        QSize size;
        double rate=0;
        bool light=false;
        for (const auto *w:watches) {size=size.expandedTo(w->wish.size);rate=std::max(rate,w->wish.rate);light|=w->wish.light;}
        const auto best=formatFor(device,size,rate);
        if (eye && open==device.id() && best==format) {hold(light,rate);return;}
        stop();
        if (closed>=0 && now()-closed<250) {QTimer::singleShot(300,this,&OpenCamera::fit);return;} // Drivers need a moment to let go.
        open=device.id();format=best;name=device.description();
        qCInfo(lcVideo).noquote()<<QString("Opening the camera \"%1\" with %2x%3 at %4 pictures a second.").arg(name)
            .arg(best.resolution().width()).arg(best.resolution().height()).arg(best.maxFrameRate());
        tell(CameraFeed::State::Starting,name);
        begun=now();seen=-1;gave=false;
        eye=new Eye;
        const auto frames=[this](const QVideoFrame &frame){
            seen=now();gave=true;
            std::lock_guard guard(lock);
            for (auto *w:watches) if (w->frames) w->frames(frame);
        };
        const auto failed=[this,which=eye](const QString &reason){
            qCWarning(lcVideo).noquote()<<"The camera stopped:"<<reason;
            QMetaObject::invokeMethod(this,[this,which]{if (eye==which) begun=seen=-patience;},Qt::QueuedConnection); // Closes and tries again with the next look.
        };
        if (aside) {
            thread.setObjectName("camera");
            if (!thread.isRunning()) thread.start(QThread::HighPriority);
            eye->moveToThread(&thread);
            QMetaObject::invokeMethod(eye,[e=eye,device,best,frames,failed]{e->open(device,best,frames,failed);},Qt::QueuedConnection);
        } else eye->open(device,best,frames,failed);
        hold(light,rate);
    }
    void hold(bool on,double rate) {
        if (on==held) return;
        held=on;
        // Some drivers take long to answer.
        std::thread([id=open,rate,on]{holdCameraRate(id,rate,on);}).detach();
    }
    void stop() {
        if (!eye) return;
        hold(false,0);
        // No picture comes any more after this.
        if (eye->thread()==&thread) {
            QMetaObject::invokeMethod(eye,[e=eye]{e->close();},Qt::BlockingQueuedConnection);
            thread.quit();thread.wait();
        } else eye->close();
        delete eye;eye=nullptr;
        open.clear();closed=now();
    }
    void look() {
        if (!eye) {
            // Nothing opened yet, or it was busy.
            if (state!=CameraFeed::State::Denied && !asking && now()-closed>again) fit();
#ifdef Q_OS_MACOS
            else if (state==CameraFeed::State::Denied && qApp->checkPermission(QCameraPermission{})==Qt::PermissionStatus::Granted) fit();
#endif
            return;
        }
        if (seen>=0 && now()-seen<patience) return tell(CameraFeed::State::Running,name);
        if (now()-std::max(begun,qint64(seen))<patience) return;
        qCWarning(lcVideo).noquote()<<QString("The camera \"%1\" gives no pictures.").arg(name);
        if (!gave) aside=!aside;
        stop();tell(CameraFeed::State::Busy,name);
    }
};
CameraFeed::CameraFeed() {
    auto *inputs=new QMediaDevices(this);
    connect(inputs,&QMediaDevices::videoInputsChanged,this,[this]{
        for (auto &d:devices) if (!d->watches.empty()) d->fit();
        emit camerasChanged();
    });
    // Later nothing reaches the camera's thread any more.
    connect(qApp,&QCoreApplication::aboutToQuit,this,[this]{for (auto &d:devices) d->stop();});
}
CameraFeed::~CameraFeed()=default;
CameraFeed &CameraFeed::shared() {
    static QPointer<CameraFeed> feed;
    if (!feed) {feed=new CameraFeed;feed->setParent(qApp);}
    return *feed;
}
std::unique_ptr<CameraFeed::Watch> CameraFeed::watch(const Wish &wish,QObject *context,Frames frames,Told told) {
    std::unique_ptr<Watch> w(new Watch);
    w->wish=wish;w->context=context;w->frames=std::move(frames);w->told=std::move(told);
    OpenCamera *device=nullptr;
    // The preferred camera and the same one by its name are one device.
    const auto real=[](const QByteArray &id){return id.isEmpty()?QMediaDevices::defaultVideoInput().id():id;};
    for (auto &d:devices) if (d->wanted==wish.device || (!d->watches.empty() && real(d->wanted)==real(wish.device))) device=d.get();
    if (!device) {devices.push_back(std::make_unique<OpenCamera>(this,wish.device));device=devices.back().get();}
    w->device=device;
    {std::lock_guard guard(device->lock);device->watches.push_back(w.get());}
    // The caller has the watch before it hears anything.
    QTimer::singleShot(0,device,[device,watch=w.get()]{
        if (std::find(device->watches.begin(),device->watches.end(),watch)==device->watches.end()) return;
        const auto was=device->state;
        device->fit();
        if (device->state==was && watch->told) {const auto told=watch->told;told(device->state,device->detail);}
    });
    return w;
}
CameraFeed::Watch::~Watch() {
    {std::lock_guard guard(device->lock);std::erase(device->watches,this);}
    QTimer::singleShot(0,device,[d=device]{d->fit();});
}
QList<CameraFeed::Camera> CameraFeed::cameras() {
    QList<Camera> all;
    for (const auto &d:QMediaDevices::videoInputs()) all.append({d.id(),d.description()});
    return all;
}
bool CameraFeed::canOpenSettings() {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}
void CameraFeed::openSettings() {
#ifdef Q_OS_MACOS
    QDesktopServices::openUrl(QUrl("x-apple.systempreferences:com.apple.preference.security?Privacy_Camera"));
#elif defined(Q_OS_WIN)
    QDesktopServices::openUrl(QUrl("ms-settings:privacy-webcam"));
#endif
}
#ifdef Q_OS_LINUX
bool holdCameraRate(const QByteArray &device,double,bool hold) {
    static std::mutex one;
    static QHash<QByteArray,int> before;
    std::lock_guard guard(one);
    if (!hold && !before.contains(device)) return true;
    const int file=::open(device.constData(),O_RDWR|O_NONBLOCK|O_CLOEXEC);
    if (file<0) return false;
    v4l2_control c{};
    c.id=V4L2_CID_EXPOSURE_AUTO_PRIORITY;
    bool done=::ioctl(file,VIDIOC_G_CTRL,&c)==0;
    if (done) {
        const int was=c.value;
        c.value=hold?0:before.value(device);
        done=::ioctl(file,VIDIOC_S_CTRL,&c)==0;
        if (hold && !before.contains(device)) before.insert(device,was);else if (!hold) before.remove(device);
    }
    ::close(file);
    return done;
}
#elif defined(Q_OS_WIN)
bool holdCameraRate(const QByteArray &device,double,bool hold) {
    // Drivers know this as "low light compensation". DirectShow reaches it
    // while Media Foundation has the camera open.
    constexpr long autoExposurePriority=19;
    static std::mutex one;
    static QHash<QByteArray,long> before;
    std::lock_guard guard(one);
    if (!hold && !before.contains(device)) return true;
    const bool ours=SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
    bool done=false;
    // Both name the device alike, up to the interface at the end.
    const auto stem=[](QString s){return s.left(s.lastIndexOf('#')).toLower();};
    const auto wanted=stem(QString::fromUtf8(device));
    ICreateDevEnum *list=nullptr;
    IEnumMoniker *all=nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum,nullptr,CLSCTX_INPROC_SERVER,IID_ICreateDevEnum,reinterpret_cast<void **>(&list))) &&
        list->CreateClassEnumerator(CLSID_VideoInputDeviceCategory,&all,0)==S_OK) {
        IMoniker *next=nullptr;
        while (!done && all->Next(1,&next,nullptr)==S_OK) {
            IPropertyBag *bag=nullptr;
            VARIANT path;VariantInit(&path);
            if (SUCCEEDED(next->BindToStorage(nullptr,nullptr,IID_IPropertyBag,reinterpret_cast<void **>(&bag))) &&
                SUCCEEDED(bag->Read(L"DevicePath",&path,nullptr)) && path.vt==VT_BSTR && stem(QString::fromWCharArray(path.bstrVal))==wanted) {
                IAMCameraControl *control=nullptr;
                if (SUCCEEDED(next->BindToObject(nullptr,nullptr,IID_IAMCameraControl,reinterpret_cast<void **>(&control)))) {
                    long value=0,flags=0;
                    if (SUCCEEDED(control->Get(autoExposurePriority,&value,&flags))) {
                        done=SUCCEEDED(control->Set(autoExposurePriority,hold?0:before.value(device),CameraControl_Flags_Manual));
                        if (hold && !before.contains(device)) before.insert(device,value);else if (!hold) before.remove(device);
                    }
                    control->Release();
                }
            }
            VariantClear(&path);
            if (bag) bag->Release();
            next->Release();
        }
        all->Release();
    }
    if (list) list->Release();
    if (ours) CoUninitialize();
    return done;
}
#endif
}
