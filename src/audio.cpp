#include "model.h"
#include "log.h"
#include "playout.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include "linuxsound.h"
#endif
#include <QSemaphore>
#include <mutex>
#include <thread>
#define MA_NO_ENGINE
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_GENERATION
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#ifdef _WIN32
#define MA_ENABLE_WASAPI
#elif defined(__APPLE__)
#define MA_ENABLE_COREAUDIO
#elif defined(__ANDROID__)
#define MA_ENABLE_AAUDIO
#define MA_ENABLE_OPENSL
#else
#define MA_ENABLE_PULSEAUDIO
#define MA_ENABLE_ALSA
#endif
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace flux {
namespace {
// How the log names an output that is not open: the identifier the system
// gave it, which is text on every backend here.
QString describe(const QByteArray &outputId) {
    if (outputId.isEmpty()) return "the default device";
    if (outputId.startsWith("pulse:") && outputId.size()!=qsizetype(sizeof(ma_device_id))) return "\""+QString::fromUtf8(outputId.mid(6))+"\"";
    if (outputId.size()!=qsizetype(sizeof(ma_device_id))) return "a device of another version";
    ma_device_id id;
    memcpy(&id,outputId.constData(),sizeof(id));
#ifdef _WIN32
    const auto end=std::find(std::begin(id.wasapi),std::end(id.wasapi),0);
    return "\""+QString::fromUtf16(reinterpret_cast<const char16_t *>(id.wasapi),end-std::begin(id.wasapi))+"\"";
#else
    return "\""+QString::fromUtf8(id.coreaudio,int(qstrnlen(id.coreaudio,sizeof(id.coreaudio))))+"\"";
#endif
}
// One physical capture, even when several independently approved sessions
// use it. Initialize and uninitialize on the same thread (including COM).
class MicrophoneInput {
    std::mutex lifecycle, subscribers;
    QList<Sound *> sinks;
    QSemaphore initialized, finish;
    std::thread worker;
    bool started=false;
    static void callback(ma_device *d,void *,const void *in,ma_uint32 frames) {
        if (!in || !frames || frames>2048) return;
        auto &mic=*static_cast<MicrophoneInput *>(d->pUserData);
        std::unique_lock lock(mic.subscribers,std::try_to_lock);
        if (!lock || mic.sinks.empty()) return;
        const QByteArray pcm(static_cast<const char *>(in),frames*2);
        for (auto *send:std::as_const(mic.sinks)) (*send)(pcm);
    }
    void run() {
        ma_device d{};
        auto cfg=ma_device_config_init(ma_device_type_capture);
        cfg.sampleRate=48000;cfg.periodSizeInMilliseconds=10;
        cfg.capture.format=ma_format_s16;cfg.capture.channels=1;
        cfg.dataCallback=callback;cfg.pUserData=this;
        auto result=ma_device_init(nullptr,&cfg,&d);
        const bool ready=result==MA_SUCCESS;
        if (ready) result=ma_device_start(&d);
        started=ready && result==MA_SUCCESS;
        if (started) qCInfo(lcAudio).noquote()<<QString("The microphone is \"%1\".").arg(QString::fromUtf8(d.capture.name));
        else qCWarning(lcAudio).noquote()<<QString("Could not %1: %2 (ma_result %3).")
            .arg(ready?"start the microphone \""+QString::fromUtf8(d.capture.name)+"\"":QString("open the default microphone"),
                 ma_result_description(result)).arg(int(result));
        initialized.release();
        if (started) finish.acquire();
        if (ready) ma_device_uninit(&d);
    }
public:
    bool add(Sound *send) {
        std::lock_guard guard(lifecycle);
        if (!worker.joinable()) {
            try {worker=std::thread(&MicrophoneInput::run,this);}
            catch (const std::system_error &) {return false;}
            initialized.acquire();
            if (!started) {worker.join();return false;}
        }
        std::lock_guard lock(subscribers);
        sinks.append(send);
        return true;
    }
    void remove(Sound *send) {
        std::lock_guard guard(lifecycle);
        {
            std::lock_guard lock(subscribers);
            sinks.removeOne(send);
            if (!sinks.empty()) return;
        }
        finish.release();worker.join();
    }
};
MicrophoneInput input;
}
struct Audio::Impl {
#ifdef MA_ENABLE_PULSEAUDIO
    std::unique_ptr<SystemSound> system; // What this computer plays, instead of the device below.
#endif
    ma_device device{};
    bool ready = false, subscribed = false;
    int stride=4;
    Sound send;
    std::mutex mutex;
    std::unique_ptr<Playout> queue=std::make_unique<Playout>(2);
    static void callback(ma_device *device, void *out, const void *in, ma_uint32 frames) {
        auto &a = *static_cast<Impl *>(device->pUserData);
        if (in && a.send) {
            a.send(QByteArray(static_cast<const char *>(in), frames * 4));
        } else if (out) {
            std::lock_guard lock(a.mutex);
            a.queue->take(static_cast<char *>(out),int(frames));
        }
    }
    ~Impl() {
        if (subscribed) input.remove(&send);
        if (ready) ma_device_uninit(&device);
    }
    bool open(const QByteArray &outputId={}) {
        ma_device_id id{};
        auto cfg=ma_device_config_init(send ? ma_device_type_loopback : ma_device_type_playback);
        if (outputId.startsWith("pulse:") && outputId.size()!=qsizetype(sizeof id)) {
#ifdef MA_ENABLE_PULSEAUDIO
            // A PulseAudio sink by name, such as the virtual microphone's.
            const auto name=outputId.mid(6);
            if (name.isEmpty() || name.size()>=qsizetype(sizeof id.pulse)) return false;
            memcpy(id.pulse,name.constData(),size_t(name.size()));
            cfg.playback.pDeviceID=&id;
#else
            return false;
#endif
        } else if (!outputId.isEmpty()) {
            if (outputId.size()!=sizeof(id)) return false;
            memcpy(&id,outputId.constData(),sizeof(id));
            cfg.playback.pDeviceID=&id;
        }
        cfg.sampleRate=48000;
        cfg.periodSizeInMilliseconds=5;
        cfg.capture.format=cfg.playback.format=ma_format_s16;
        cfg.capture.channels=cfg.playback.channels=stride/2;
        cfg.dataCallback=callback;
        cfg.pUserData=this;
#ifdef MA_ENABLE_PULSEAUDIO
        // Whoever hears this computer does not need to hear themselves.
        if (stride==2 && !send) cfg.pulse.pStreamNamePlayback=SystemSound::voice();
#endif
        // System sound here, the other computer's sound, or its microphone.
        const char *use=send?"system sound capture":stride==2?"received microphone":"sound output";
        if (const auto r=ma_device_init(nullptr,&cfg,&device);r!=MA_SUCCESS) {
            qCWarning(lcAudio).noquote()<<QString("Could not open the %1 on %2: %3 (ma_result %4).")
                .arg(use,describe(send?QByteArray():outputId),ma_result_description(r)).arg(int(r));
            return false;
        }
        ready=true;
        const auto name=QString::fromUtf8(send?device.capture.name:device.playback.name);
        if (const auto r=ma_device_start(&device);r!=MA_SUCCESS) {
            qCWarning(lcAudio).noquote()<<QString("Could not start the %1 on \"%2\": %3 (ma_result %4).")
                .arg(use,name,ma_result_description(r)).arg(int(r));
            return false;
        }
        qCInfo(lcAudio).noquote()<<QString("The %1 uses \"%2\".").arg(use,name);
        return true;
    }
};
bool soundSupported() {
#ifdef MA_ENABLE_PULSEAUDIO
    return SystemSound::possible();
#else
    return true;
#endif
}
Audio::Audio() : p(std::make_unique<Impl>()) {}
Audio::~Audio() = default;
bool Audio::start(Sound send) {
#ifdef MA_ENABLE_PULSEAUDIO
    if (send) {
        p->system=std::make_unique<SystemSound>(std::move(send));
        return p->system->start();
    }
#endif
    p->send = std::move(send);
    return p->open();
}
bool Audio::microphone(Sound send) {
    p->send=std::move(send);
    p->subscribed=input.add(&p->send);
    return p->subscribed;
}
bool Audio::output(const QByteArray &id) {
    p->stride=2;
    p->queue=std::make_unique<Playout>(1);
    return p->open(id);
}
QList<Audio::Output> Audio::outputs() {
    QList<Output> devices;
    ma_context context{};
    if (const auto r=ma_context_init(nullptr,0,nullptr,&context);r!=MA_SUCCESS) {
        qCWarning(lcAudio).noquote()<<QString("Could not list the audio outputs: %1 (ma_result %2).").arg(ma_result_description(r)).arg(int(r));
        return devices;
    }
    ma_device_info *list=nullptr;
    ma_uint32 count=0;
    if (const auto r=ma_context_get_devices(&context,&list,&count,nullptr,nullptr);r==MA_SUCCESS)
        for (ma_uint32 i=0;i<count;++i)
            devices.append({QString::fromUtf8(list[i].name),
                QByteArray(reinterpret_cast<const char *>(&list[i].id),sizeof(ma_device_id))});
    else qCWarning(lcAudio).noquote()<<QString("Could not list the audio outputs: %1 (ma_result %2).").arg(ma_result_description(r)).arg(int(r));
    ma_context_uninit(&context);
    return devices;
}
void Audio::play(const QByteArray &pcm) {
    std::lock_guard lock(p->mutex);
    p->queue->add(pcm.constData(),size_t(pcm.size()));
}
}
