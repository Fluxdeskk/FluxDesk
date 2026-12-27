#include "webcamshare.h"
#include "language.h"
#include "log.h"
#include <QTimer>

// The camera of a phone for programs on the computer it views. Android's own
// camera library here, AVFoundation in phonecamera.mm. Neither needs Qt
// Multimedia, which would make the app much larger.
namespace flux {
namespace {
std::function<QImage()> stand;
class StandSource final : public WebcamSource {public: QTimer timer;};
}
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
namespace phonecamera {
QList<WebcamSource::Camera> list();
std::unique_ptr<WebcamSource> open(const QByteArray &device,QObject *context,std::function<void(WebcamSender::Frame)> frames,
                                   std::function<void(QString)> trouble);
}
#endif
void WebcamSource::setStand(std::function<QImage()> pictures) {stand=std::move(pictures);}
bool WebcamSource::supported() {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return true;
#else
    return bool(stand);   // The test build of this app on a Mac.
#endif
}
QList<WebcamSource::Camera> WebcamSource::cameras() {
    if (stand) return {{"stand","Test camera"}};
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return phonecamera::list();
#else
    return {};
#endif
}
std::unique_ptr<WebcamSource> WebcamSource::open(const QByteArray &device,QObject *context,std::function<void(WebcamSender::Frame)> frames,
                                                 std::function<void(QString)> trouble) {
    if (stand) {
        auto source=std::make_unique<StandSource>();
        QObject::connect(&source->timer,&QTimer::timeout,context,[frames=std::move(frames),pictures=stand]{frames(pictures);});
        source->timer.start(1000/VirtualCamera::rate);
        return source;
    }
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return phonecamera::open(device,context,std::move(frames),std::move(trouble));
#else
    Q_UNUSED(device);Q_UNUSED(context);
    trouble(tr("No camera found here"));
    return {};
#endif
}
}
#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJniObject>
#include <QPermissions>
#include <QPointer>
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <camera/NdkCaptureRequest.h>
#include <media/NdkImageReader.h>
#include <cstring>

namespace flux {
namespace {
struct Lens {QByteArray id;bool front=false;int turned=0;int width=0,height=0;};
// The first front camera and the first back camera, with the size of picture closest to what the host shows.
QList<Lens> lenses() {
    QList<Lens> result;
    std::unique_ptr<ACameraManager,decltype(&ACameraManager_delete)> manager(ACameraManager_create(),ACameraManager_delete);
    ACameraIdList *ids=nullptr;
    if (!manager || ACameraManager_getCameraIdList(manager.get(),&ids)!=ACAMERA_OK) return result;
    for (int i=0;i<ids->numCameras;++i) {
        ACameraMetadata *about=nullptr;
        if (ACameraManager_getCameraCharacteristics(manager.get(),ids->cameraIds[i],&about)!=ACAMERA_OK) continue;
        Lens lens;
        lens.id=ids->cameraIds[i];
        ACameraMetadata_const_entry entry{};
        if (ACameraMetadata_getConstEntry(about,ACAMERA_LENS_FACING,&entry)==ACAMERA_OK && entry.count)
            lens.front=entry.data.u8[0]==ACAMERA_LENS_FACING_FRONT;
        if (ACameraMetadata_getConstEntry(about,ACAMERA_SENSOR_ORIENTATION,&entry)==ACAMERA_OK && entry.count) lens.turned=entry.data.i32[0];
        if (ACameraMetadata_getConstEntry(about,ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,&entry)==ACAMERA_OK) {
            qint64 best=-1;
            for (uint32_t k=0;k+3<entry.count;k+=4) {
                const auto *c=entry.data.i32+k;
                if (c[0]!=AIMAGE_FORMAT_YUV_420_888 || c[3]==ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_INPUT ||
                    c[1]>1920 || c[2]>1440 || c[1]<320 || (c[1]|c[2])&1) continue;
                const qint64 off=std::abs(c[1]-VirtualCamera::width)+std::abs(c[2]-VirtualCamera::height);
                if (best<0 || off<best) {best=off;lens.width=c[1];lens.height=c[2];}
            }
        }
        ACameraMetadata_free(about);
        const bool known=std::any_of(result.begin(),result.end(),[&](const Lens &l){return l.front==lens.front;});
        if (lens.width && !known) result.append(lens);
    }
    ACameraManager_deleteCameraIdList(ids);
    // A call shows the person, so the front camera comes first.
    std::stable_sort(result.begin(),result.end(),[](const Lens &a,const Lens &b){return a.front>b.front;});
    return result;
}
int displayRotation() {
    const QJniObject activity=QNativeInterface::QAndroidApplication::context();
    const auto windows=activity.callObjectMethod("getSystemService","(Ljava/lang/String;)Ljava/lang/Object;",QJniObject::fromString("window").object());
    const auto display=windows.isValid()?windows.callObjectMethod("getDefaultDisplay","()Landroid/view/Display;"):QJniObject();
    return display.isValid()?display.callMethod<jint>("getRotation")*90:0;
}
// Light in full and color in quarters, as the phone gives them.
struct Planes {
    int width=0,height=0,turn=0;
    std::vector<uchar> light,blue,red;
    QImage image() const {
        const bool side=turn%180;
        QImage out(side?height:width,side?width:height,QImage::Format_RGB32);
        const auto limit=[](int v){return v<0?0:v>255?255:v;};
        const qsizetype step=out.bytesPerLine()/4;
        auto *to=reinterpret_cast<QRgb *>(out.bits());
        for (int y=0;y<height;++y) {
            const auto *l=light.data()+qsizetype(y)*width,*b=blue.data()+qsizetype(y/2)*(width/2),*r=red.data()+qsizetype(y/2)*(width/2);
            // Where the row starts in the upright picture, and which way it runs.
            QRgb *at=nullptr;
            qsizetype by=0;
            switch (turn) {
            case 90:at=to+(height-1-y);by=step;break;
            case 180:at=to+(height-1-y)*step+width-1;by=-1;break;
            case 270:at=to+(width-1)*step+y;by=-step;break;
            default:at=to+y*step;by=1;
            }
            for (int x=0;x<width;++x,at+=by) {
                // Full range, as cameras of phones give it.
                const int c=l[x]<<8,u=b[x/2]-128,v=r[x/2]-128;
                *at=qRgb(limit((c+359*v+128)>>8),limit((c-88*u-183*v+128)>>8),limit((c+454*u+128)>>8));
            }
        }
        return out;
    }
};
class AndroidSource final : public QObject,public WebcamSource {
public:
    AndroidSource(QByteArray device,std::function<void(WebcamSender::Frame)> to,std::function<void(QString)> why)
        : wanted(std::move(device)),frames(std::move(to)),trouble(std::move(why)) {
        // Android takes the camera from an app nobody sees. Nor should it be on then.
        connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState now){
            if (now==Qt::ApplicationActive) begin();
            else if (now==Qt::ApplicationSuspended || now==Qt::ApplicationHidden) end();
        });
        connect(&turning,&QTimer::timeout,this,[this]{rotation=displayRotation();});
        turning.start(500);
        qApp->requestPermission(QCameraPermission{},this,[this](const QPermission &answer){
            allowed=answer.status()==Qt::PermissionStatus::Granted;
            if (allowed) begin();
            else trouble(tr("Allow camera access for this app in the system settings"));
        });
    }
    ~AndroidSource() override {end();}
private:
    void begin() {
        if (!allowed || device) return;
        const auto all=lenses();
        if (all.isEmpty()) return trouble(tr("No camera found here"));
        lens=all.first();
        for (const auto &l:all) if (l.id==wanted) lens=l;
        rotation=displayRotation();
        ACameraDevice_StateCallbacks states{};
        states.context=this;
        states.onDisconnected=[](void *me,ACameraDevice *){static_cast<AndroidSource *>(me)->fail();};
        states.onError=[](void *me,ACameraDevice *,int){static_cast<AndroidSource *>(me)->fail();};
        ACameraCaptureSession_stateCallbacks quiet{};
        quiet.context=this;
        quiet.onClosed=quiet.onReady=quiet.onActive=[](void *,ACameraCaptureSession *){};
        AImageReader_ImageListener pictures{this,[](void *me,AImageReader *from){static_cast<AndroidSource *>(me)->take(from);}};
        ACameraOutputTarget *target=nullptr;
        ANativeWindow *window=nullptr;
        manager=ACameraManager_create();
        const bool ok=manager && AImageReader_new(lens.width,lens.height,AIMAGE_FORMAT_YUV_420_888,4,&reader)==AMEDIA_OK &&
            AImageReader_setImageListener(reader,&pictures)==AMEDIA_OK && AImageReader_getWindow(reader,&window)==AMEDIA_OK &&
            ACameraManager_openCamera(manager,lens.id.constData(),&states,&device)==ACAMERA_OK &&
            ACameraDevice_createCaptureRequest(device,TEMPLATE_RECORD,&request)==ACAMERA_OK &&
            ACameraOutputTarget_create(window,&target)==ACAMERA_OK && ACaptureRequest_addTarget(request,target)==ACAMERA_OK &&
            ACaptureSessionOutputContainer_create(&outputs)==ACAMERA_OK && ACaptureSessionOutput_create(window,&output)==ACAMERA_OK &&
            ACaptureSessionOutputContainer_add(outputs,output)==ACAMERA_OK &&
            ACameraDevice_createCaptureSession(device,outputs,&quiet,&session)==ACAMERA_OK &&
            ACameraCaptureSession_setRepeatingRequest(session,nullptr,1,&request,nullptr)==ACAMERA_OK;
        aim=target;
        if (ok) {trouble({});qCInfo(lcVideo).noquote()<<QString("The camera gives %1x%2, turned by %3.").arg(lens.width).arg(lens.height).arg(lens.turned);}
        else fail();
    }
    void end() {
        if (session) {ACameraCaptureSession_stopRepeating(session);ACameraCaptureSession_close(session);session=nullptr;}
        if (device) {ACameraDevice_close(device);device=nullptr;}
        // Returns once no picture is being handed over any more.
        if (reader) {AImageReader_setImageListener(reader,nullptr);AImageReader_delete(reader);reader=nullptr;}
        if (request) {ACaptureRequest_free(request);request=nullptr;}
        if (aim) {ACameraOutputTarget_free(aim);aim=nullptr;}
        if (output) {ACaptureSessionOutput_free(output);output=nullptr;}
        if (outputs) {ACaptureSessionOutputContainer_free(outputs);outputs=nullptr;}
        if (manager) {ACameraManager_delete(manager);manager=nullptr;}
    }
    // From a thread of the system. Another app took the camera, or it broke.
    void fail() {
        QMetaObject::invokeMethod(this,[this]{
            end();
            trouble(tr("Another program here uses the camera"));
            QTimer::singleShot(3000,this,[this]{if (qApp->applicationState()==Qt::ApplicationActive) begin();});
        },Qt::QueuedConnection);
    }
    void take(AImageReader *from) {
        AImage *image=nullptr;
        if (AImageReader_acquireLatestImage(from,&image)!=AMEDIA_OK || !image) return;
        auto planes=std::make_shared<Planes>();
        planes->width=lens.width;planes->height=lens.height;
        // How far the picture has to turn to stand upright, for how the phone is held.
        const int held=rotation;
        planes->turn=((lens.turned+(lens.front?held:-held))%360+360)%360;
        bool ok=true;
        for (int i=0;i<3 && ok;++i) {
            auto &to=i?i==1?planes->blue:planes->red:planes->light;
            const int w=i?lens.width/2:lens.width,h=i?lens.height/2:lens.height;
            uint8_t *data=nullptr;
            int size=0,row=0,pixel=0;
            ok=AImage_getPlaneData(image,i,&data,&size)==AMEDIA_OK && AImage_getPlaneRowStride(image,i,&row)==AMEDIA_OK &&
               AImage_getPlanePixelStride(image,i,&pixel)==AMEDIA_OK && qint64(h-1)*row+qint64(w-1)*pixel<size;
            if (!ok) break;
            to.resize(std::size_t(w)*std::size_t(h));
            for (int y=0;y<h;++y) {
                const auto *line=data+qsizetype(y)*row;
                auto *out=to.data()+qsizetype(y)*w;
                if (pixel==1) memcpy(out,line,std::size_t(w));
                else for (int x=0;x<w;++x) out[x]=line[x*pixel];
            }
        }
        AImage_delete(image);
        if (ok) frames([planes]{return planes->image();});
    }
    const QByteArray wanted;
    std::function<void(WebcamSender::Frame)> frames;
    std::function<void(QString)> trouble;
    QTimer turning;
    Lens lens;
    std::atomic<int> rotation{0};
    bool allowed=false;
    ACameraManager *manager=nullptr;
    ACameraDevice *device=nullptr;
    AImageReader *reader=nullptr;
    ACaptureRequest *request=nullptr;
    ACameraOutputTarget *aim=nullptr;
    ACaptureSessionOutput *output=nullptr;
    ACaptureSessionOutputContainer *outputs=nullptr;
    ACameraCaptureSession *session=nullptr;
};
}
QList<WebcamSource::Camera> phonecamera::list() {
    QList<WebcamSource::Camera> result;
    for (const auto &l:lenses()) result.append({l.id,l.front?tr("Front camera"):tr("Back camera")});
    return result;
}
std::unique_ptr<WebcamSource> phonecamera::open(const QByteArray &device,QObject *,std::function<void(WebcamSender::Frame)> frames,
                                                std::function<void(QString)> trouble) {
    return std::make_unique<AndroidSource>(device,std::move(frames),std::move(trouble));
}
}
#endif
