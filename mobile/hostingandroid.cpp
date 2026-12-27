#include "hostingphone.h"
#include "language.h"
#include "log.h"
#include "phonevideo.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHash>
#include <QJniEnvironment>
#include <QJniObject>
#include <QOperatingSystemVersion>
#include <android/hardware_buffer.h>
#include <android/native_window_jni.h>
#include <media/NdkImageReader.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <vector>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

// The Android side of mobile/hosting.h. The service, the question to the owner
// and the accessibility service are in Sharing.java, Question.java and
// Control.java. The picture does not pass through Java: Android draws it into
// an image reader of ours.
namespace flux {
namespace {
constexpr auto sharing="io/github/fluxdeskk/FluxDesk/Sharing",controls="io/github/fluxdeskk/FluxDesk/Control";
QJniObject context() {return QJniObject(QNativeInterface::QAndroidApplication::context());}
QJniObject java(const QString &text) {return QJniObject::fromString(text);}

// The shape of the display as Java told it, for every thread.
std::mutex shapeGuard;
hosting::Shape shape;
QSize seen() {std::lock_guard lock(shapeGuard);return shape.seen(micros());}
std::atomic<bool> switchedOn{false}; // Its owner turned control on in the settings.
std::mutex phoneGuard;
HostPhone *phone=nullptr;       // Calls of Java come from its own threads.
template<class F> void tell(F f) {
    std::lock_guard lock(phoneGuard);
    if (phone) QMetaObject::invokeMethod(phone,[f,p=phone]{f(p);},Qt::QueuedConnection);
}

// Android's order is red first, that of the rest of the app is blue first.
void swapInto(uchar *to,const uchar *from,int pixels) {
    int i=0;
#ifdef __ARM_NEON
    for (;i+16<=pixels;i+=16) {
        auto p=vld4q_u8(from+4*i);
        std::swap(p.val[0],p.val[2]);p.val[3]=vdupq_n_u8(255);
        vst4q_u8(to+4*i,p);
    }
#endif
    for (;i<pixels;++i) {to[4*i]=from[4*i+2];to[4*i+1]=from[4*i+1];to[4*i+2]=from[4*i];to[4*i+3]=255;}
}
// The one picture that Android gives, for everyone who looks. Each viewer
// takes the newest one when its connection has room for it. It always has the
// shape of the display. Whoever comes with another one starts again, and
// disturbs nobody.
class Screen {
    struct Free {void operator()(AImageReader *r) const {AImageReader_delete(r);}};
    using Reader=std::unique_ptr<AImageReader,Free>;
    // Those that are over. To delete one waits for arrived(), which waits for
    // the lock, so this has to come before a lock and go after it.
    using Gone=std::vector<Reader>;
    std::mutex guard;
    std::condition_variable fresh;
    Reader reader;
    QSize size;
    int users=0;
    bool ready=false;
    quint64 number=0;
    QImage latest;
    static void arrived(void *self,AImageReader *) {
        auto &s=*static_cast<Screen *>(self);
        {std::lock_guard lock(s.guard);s.ready=true;}
        s.fresh.notify_all();
    }
    // With the lock held.
    void follow(QSize wanted,Gone &gone) {
        if (wanted!=hosting::pictureSize(seen())) throw std::runtime_error("The display of this phone changed.");
        if (reader && size==wanted) return;
        // Android draws into the old one until it has the next.
        if (reader) gone.push_back(std::move(reader));
        latest={};ready=false;size={};
        AImageReader *next=nullptr;
        ANativeWindow *window=nullptr;
        AImageReader_ImageListener listener{this,&Screen::arrived};
        bool good=AImageReader_newWithUsage(wanted.width(),wanted.height(),AIMAGE_FORMAT_RGBA_8888,AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,3,&next)==AMEDIA_OK &&
            AImageReader_setImageListener(next,&listener)==AMEDIA_OK && AImageReader_getWindow(next,&window)==AMEDIA_OK && window;
        if (next) gone.emplace_back(next);
        if (good) {
            QJniEnvironment env;
            const auto surface=QJniObject::fromLocalRef(ANativeWindow_toSurface(env.jniEnv(),window));
            good=surface.isValid() && QJniObject::callStaticMethod<jboolean>(sharing,"show","(Landroid/view/Surface;II)Z",surface.object(),jint(wanted.width()),jint(wanted.height()));
        }
        if (!good) throw std::runtime_error("Android gives no picture of this screen.");
        reader=std::move(gone.back());gone.pop_back();
        size=wanted;
        fresh.notify_all(); // Whoever has another shape starts again.
    }
    void take() {
        ready=false;
        AImage *image=nullptr;
        if (AImageReader_acquireLatestImage(reader.get(),&image)!=AMEDIA_OK || !image) return;
        const std::unique_ptr<AImage,decltype(&AImage_delete)> held(image,&AImage_delete);
        uint8_t *from=nullptr;int length=0,line=0,step=0;
        if (AImage_getPlaneData(image,0,&from,&length)!=AMEDIA_OK || AImage_getPlaneRowStride(image,0,&line)!=AMEDIA_OK ||
            AImage_getPlanePixelStride(image,0,&step)!=AMEDIA_OK || step!=4 || line<size.width()*4 ||
            qint64(line)*(size.height()-1)+size.width()*4>length) return;
        // Someone may still read the last one.
        if (latest.isNull() || !latest.isDetached()) latest=QImage(size,QImage::Format_RGB32);
        if (latest.isNull()) return;
        auto *to=latest.bits();
        for (int y=0;y<size.height();++y) swapInto(to+qsizetype(y)*latest.bytesPerLine(),from+qsizetype(y)*line,size.width());
        ++number;
    }
public:
    static Screen &shared() {static Screen s;return s;}
    void join(QSize wanted) {
        Gone gone;
        std::lock_guard lock(guard);
        follow(wanted,gone);
        ++users;
    }
    void leave() {
        Gone gone;
        std::lock_guard lock(guard);
        if (--users) return;
        QJniObject::callStaticMethod<void>(sharing,"hide");
        if (reader) gone.push_back(std::move(reader));
        latest={};size={};ready=false;
    }
    // The newest picture if it is another one than number `seen`.
    bool next(QSize wanted,quint64 &seen,QImage &image,int ms) {
        Gone gone;
        std::unique_lock lock(guard);
        fresh.wait_for(lock,std::chrono::milliseconds(ms),[&]{return ready || number!=seen || size!=wanted;});
        follow(wanted,gone);
        if (ready) take();
        if (number==seen || latest.isNull()) return false;
        seen=number;image=latest;
        return true;
    }
};
class ScreenCapture final : public Capture {
    const QSize size;
    quint64 seen=0;
    QImage image;
public:
    explicit ScreenCapture(QSize s) : size(s) {Screen::shared().join(size);}
    ~ScreenCapture() override {image={};Screen::shared().leave();}
    bool acquire(int ms) override {
        QImage next;
        if (Screen::shared().next(size,seen,next,ms)) {image=std::move(next);return true;}
        return !image.isNull() && PhoneEncoder::unfinished();
    }
    QImage pixels() override {return image;}
    void release() override {}
};

// The sound of other apps, for everyone who listens.
std::mutex soundGuard;
QHash<const void *,Sound> listeners;
class PhoneSound final : public Audio {
public:
    bool start(Sound send) override {
        if (!send) return false;
        {
            std::lock_guard lock(soundGuard);
            const bool first=listeners.isEmpty();
            listeners.insert(this,std::move(send));
            if (!first) return true;
        }
        if (QJniObject::callStaticMethod<jboolean>(sharing,"hear")) return true;
        std::lock_guard lock(soundGuard);
        listeners.remove(this);
        return false;
    }
    ~PhoneSound() override {
        {
            std::lock_guard lock(soundGuard);
            if (!listeners.remove(this) || !listeners.isEmpty()) return;
        }
        QJniObject::callStaticMethod<void>(sharing,"deaf");
    }
    void play(const QByteArray &) override {}
};

void nativeBegan(JNIEnv *,jclass) {tell([](HostPhone *p){emit p->began();});}
void nativeRefused(JNIEnv *,jclass,jint why) {tell([why]( HostPhone *p){emit p->refused(why==0?HostPhone::No::Refused:why==1?HostPhone::No::Silent:HostPhone::No::Failed);});}
void nativeEnded(JNIEnv *,jclass,jint why) {tell([why](HostPhone *p){emit p->ended(why==0?HostPhone::End::Stopped:why==2?HostPhone::End::Silent:HostPhone::End::System);});}
void nativeTurned(JNIEnv *,jclass,jint w,jint h,jint dpi) {
    if (w<1 || h<1 || w>16384 || h>16384) return;
    {std::lock_guard lock(shapeGuard);if (!shape.set({w,h},qMax(1,int(dpi)),micros())) return;}
    tell([](HostPhone *p){emit p->turned();});
}
void nativeControlled(JNIEnv *,jclass,jboolean on) {
    switchedOn=on;
    tell([](HostPhone *p){emit p->controlChanged();});
}
void nativePlayed(JNIEnv *,jclass,jboolean well) {
    std::lock_guard lock(phoneGuard);
    if (phone) emit phone->played(well); // The thread of the input takes it from here.
}
void nativeTyped(JNIEnv *,jclass) {std::lock_guard lock(phoneGuard);if (phone) emit phone->typed();}
void nativeStill(JNIEnv *,jclass,jint number) {std::lock_guard lock(phoneGuard);if (phone) emit phone->still(number);}
void nativeHeard(JNIEnv *env,jclass,jobject block,jint size) {
    const auto *data=static_cast<const char *>(env->GetDirectBufferAddress(block));
    if (!data || size<4 || size>env->GetDirectBufferCapacity(block)) return;
    const QByteArray pcm(data,size/4*4);
    std::lock_guard lock(soundGuard);
    for (const auto &send:std::as_const(listeners)) send(pcm);
}
QString text(JNIEnv *env,jstring from) {
    if (!from) return {};
    const auto size=env->GetStringLength(from);
    QString result(size,Qt::Uninitialized);
    env->GetStringRegion(from,0,size,reinterpret_cast<jchar *>(result.data()));
    return result;
}
jstring nativeEdited(JNIEnv *env,jclass,jstring now,jint from,jint to,jboolean lines,jstring typed,jint key,jint meta) {
    hosting::Field field{text(env,now),from,to,bool(lines)};
    if (!hosting::edit(field,key?hosting::KeyAct::press(key,meta):hosting::KeyAct::write(text(env,typed)))) return nullptr;
    const auto result=QString("%1 %2 ").arg(field.from).arg(field.to)+field.text;
    return env->NewString(reinterpret_cast<const jchar *>(result.utf16()),jsize(result.size()));
}

class AndroidPhone final : public HostPhone {
public:
    AndroidPhone() {
        const JNINativeMethod calls[]{
            {"began","()V",reinterpret_cast<void *>(nativeBegan)},{"refused","(I)V",reinterpret_cast<void *>(nativeRefused)},
            {"ended","(I)V",reinterpret_cast<void *>(nativeEnded)},{"turned","(III)V",reinterpret_cast<void *>(nativeTurned)},
            {"controlled","(Z)V",reinterpret_cast<void *>(nativeControlled)},{"played","(Z)V",reinterpret_cast<void *>(nativePlayed)},
            {"typed","()V",reinterpret_cast<void *>(nativeTyped)},{"still","(I)V",reinterpret_cast<void *>(nativeStill)},
            {"heard","(Ljava/nio/ByteBuffer;I)V",reinterpret_cast<void *>(nativeHeard)},
            {"edited","(Ljava/lang/String;IIZLjava/lang/String;II)Ljava/lang/String;",reinterpret_cast<void *>(nativeEdited)}};
        QJniEnvironment env;
        if (!env.registerNativeMethods(sharing,calls,int(std::size(calls)))) throw std::runtime_error("no native methods");
        {std::lock_guard lock(phoneGuard);phone=this;}
        const QStringList words{tr("This phone is shared"),tr("Stop sharing"),tr("Screen sharing"),tr("Requests to connect")};
        const auto list=QJniObject::fromLocalRef(env->NewObjectArray(jsize(words.size()),env->FindClass("java/lang/String"),nullptr));
        for (int i=0;i<words.size();++i) env->SetObjectArrayElement(list.object<jobjectArray>(),i,java(words[i]).object());
        QJniObject::callStaticMethod<void>(sharing,"link","([Ljava/lang/String;)V",list.object<jobjectArray>());
        switchedOn=QJniObject::callStaticMethod<jboolean>(controls,"on");
        measure();
    }
    ~AndroidPhone() override {std::lock_guard lock(phoneGuard);phone=nullptr;}
    void begin(bool sound) override {
        measure();
        QJniObject::callStaticMethod<void>(sharing,"ask","(Landroid/content/Context;Z)V",context().object(),jboolean(sound));
    }
    void end() override {QJniObject::callStaticMethod<void>(sharing,"end","(Landroid/content/Context;)V",context().object());}
    void tell(const QString &text) override {QJniObject::callStaticMethod<void>(sharing,"tell","(Ljava/lang/String;)V",java(text).object<jstring>());}
    void call(const QString &title,const QString &text) override {
        QJniObject::callStaticMethod<void>(sharing,"knock","(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Z)V",
            context().object(),java(title).object<jstring>(),java(text).object<jstring>(),jboolean(QGuiApplication::applicationState()==Qt::ApplicationActive));
    }
    QVector<Display> displays() const override {
        const auto size=seen();
        const auto picture=hosting::pictureSize(size);
        if (!supported(picture)) return {};
        return {{"phone","Screen",QRect(QPoint(),size),picture}};
    }
    QSize held() const override {std::lock_guard lock(shapeGuard);return shape.held();}
    double density() const override {std::lock_guard lock(shapeGuard);return shape.density();}
    bool controllable() const override {return switchedOn;}
    CaptureFactory capture() const override {
        return +[](const Display &d,int,Sound){return std::unique_ptr<Capture>(std::make_unique<ScreenCapture>(d.pixels));};
    }
    // Before Android 12 a secret window hides only what Android draws, and Qt draws on a surface of its own in it.
    bool leaks() const override {return QNativeInterface::QAndroidApplication::sdkVersion()<31;}
    bool hearable() const override {return QNativeInterface::QAndroidApplication::sdkVersion()>=29;}
    std::unique_ptr<Audio> sound() override {return std::make_unique<PhoneSound>();}
    int buttons() const override {return (1<<phoneActs)-1;}
    void openSettings() override {open(0);}
    void openAppInfo() override {open(1);}
    void openNotifications() override {open(2);}
    void occupied(bool on) override {QJniObject::callStaticMethod<void>(sharing,"occupied","(Z)V",jboolean(on));}
    void play(const hosting::Piece &piece) override {
        QJniEnvironment env;
        const auto points=[&](const QList<QPointF> &path) {
            QList<jfloat> flat;
            for (const auto &p:path) flat<<jfloat(p.x())<<jfloat(p.y());
            auto list=QJniObject::fromLocalRef(env->NewFloatArray(jsize(flat.size())));
            if (!flat.isEmpty()) env->SetFloatArrayRegion(list.object<jfloatArray>(),0,jsize(flat.size()),flat.constData());
            return list;
        };
        const auto one=points(piece.path),two=points(piece.other);
        QJniObject::callStaticMethod<void>(controls,"play","([F[FIZZ)V",one.object<jfloatArray>(),two.object<jfloatArray>(),
                                           jint(piece.ms),jboolean(piece.begins),jboolean(piece.goesOn));
    }
    void type(const hosting::KeyAct &act) override {
        using What=hosting::KeyAct::What;
        if (act.what==What::Text) QJniObject::callStaticMethod<void>(controls,"write","(Ljava/lang/String;)V",java(act.text).object<jstring>());
        else if (act.what==What::Key) QJniObject::callStaticMethod<void>(controls,"press","(II)V",jint(act.key),jint(act.meta));
        else QJniObject::callStaticMethod<void>(controls,"act","(I)V",jint(act.button));
    }
    void halt(int number) override {QJniObject::callStaticMethod<void>(controls,"halt","(I)V",jint(number));}
private:
    static void open(int what) {QJniObject::callStaticMethod<void>(sharing,"open","(Landroid/content/Context;I)V",context().object(),jint(what));}
    static void measure() {
        QJniEnvironment env;
        const auto now=QJniObject::callStaticObjectMethod(sharing,"screen","(Landroid/content/Context;)[I",context().object());
        if (!now.isValid()) return;
        jint v[3]{};
        env->GetIntArrayRegion(now.object<jintArray>(),0,3,v);
        nativeTurned(nullptr,nullptr,v[0],v[1],v[2]);
    }
};
}
std::unique_ptr<HostPhone> HostPhone::here() {
    try {return std::make_unique<AndroidPhone>();}
    catch (const std::exception &e) {qCWarning(lcCapture)<<"This phone cannot be shared:"<<e.what();return {};}
}
}
