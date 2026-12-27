#include "linuxsound.h"
#include "log.h"
#include <QByteArray>
#include <QUuid>
#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <sys/time.h>
#include <type_traits>
#include <vector>

namespace flux {
namespace {
// From PulseAudio's headers. These have been the same since version 0.9, and
// PipeWire comes with the same library.
struct Loop;struct Api;struct Context;struct Stream;struct Operation;struct Timer;
struct Spec {int format;quint32 rate;quint8 channels;};
struct Map {quint8 channels;int map[32];};
struct Volume {quint8 channels;quint32 values[32];};
struct Buffers {quint32 most,wanted,before,least,piece;};
struct ServerInfo {const char *user,*host,*version,*name;Spec spec;const char *sink,*source;quint32 cookie;Map map;};
struct SinkInfo {const char *name;quint32 index;const char *description;Spec spec;Map map;quint32 module;Volume volume;int mute;quint32 monitor;const char *monitorName;};
struct InputInfo {quint32 index;const char *name;quint32 module,client,sink;};
struct MainloopApi {
    void *data;
    void *(*ioNew)(Api *,int,int,void *,void *);void (*ioEnable)(void *,int);void (*ioFree)(void *);void (*ioDestroy)(void *,void *);
    Timer *(*timeNew)(MainloopApi *,const timeval *,void (*)(MainloopApi *,Timer *,const timeval *,void *),void *);
    void (*timeRestart)(Timer *,const timeval *);
    void (*timeFree)(Timer *);
};
constexpr int s16=3,recording=2,contextReady=4,contextFailed=5,streamFailed=3,noAutospawn=1;
constexpr int dontMove=0x200,adjustLatency=0x2000;
constexpr int aboutSinks=1,aboutInputs=4,aboutServer=0x80;
constexpr quint32 nothing=~0u;
constexpr int rate=48000,frame=4,piece=rate/100*frame; // 10 ms.
struct Pulse {
    Loop *(*loop)()=nullptr;
    void (*loopFree)(Loop *)=nullptr;
    int (*loopStart)(Loop *)=nullptr;
    void (*loopStop)(Loop *)=nullptr;
    void (*lock)(Loop *)=nullptr;
    void (*unlock)(Loop *)=nullptr;
    void (*wait)(Loop *)=nullptr;
    void (*signal)(Loop *,int)=nullptr;
    MainloopApi *(*api)(Loop *)=nullptr;
    Context *(*context)(MainloopApi *,const char *)=nullptr;
    void (*contextUnref)(Context *)=nullptr;
    void (*contextState)(Context *,void (*)(Context *,void *),void *)=nullptr;
    int (*contextConnect)(Context *,const char *,int,const void *)=nullptr;
    void (*contextDisconnect)(Context *)=nullptr;
    int (*state)(const Context *)=nullptr;
    int (*error)(const Context *)=nullptr;
    const char *(*words)(int)=nullptr;
    Operation *(*server)(Context *,void (*)(Context *,const ServerInfo *,void *),void *)=nullptr;
    Operation *(*sink)(Context *,const char *,void (*)(Context *,const SinkInfo *,int,void *),void *)=nullptr;
    Operation *(*inputs)(Context *,void (*)(Context *,const InputInfo *,int,void *),void *)=nullptr;
    void (*onNews)(Context *,void (*)(Context *,int,quint32,void *),void *)=nullptr;
    Operation *(*subscribe)(Context *,int,void (*)(Context *,int,void *),void *)=nullptr;
    void (*done)(Operation *)=nullptr;
    Stream *(*stream)(Context *,const char *,const Spec *,const Map *)=nullptr;
    void (*streamUnref)(Stream *)=nullptr;
    void (*streamState)(Stream *,void (*)(Stream *,void *),void *)=nullptr;
    int (*stateOf)(const Stream *)=nullptr;
    int (*monitor)(Stream *,quint32)=nullptr;
    void (*onRead)(Stream *,void (*)(Stream *,size_t,void *),void *)=nullptr;
    int (*record)(Stream *,const char *,const Buffers *,int)=nullptr;
    int (*disconnect)(Stream *)=nullptr;
    int (*peek)(Stream *,const void **,size_t *)=nullptr;
    int (*drop)(Stream *)=nullptr;
    bool ready=false;
    Pulse() {
        auto *library=dlopen("libpulse.so.0",RTLD_NOW|RTLD_LOCAL);
        if (!library) return;
        const auto find=[library](const char *name,auto &to){to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(library,name));return to!=nullptr;};
        ready=find("pa_threaded_mainloop_new",loop) && find("pa_threaded_mainloop_free",loopFree) && find("pa_threaded_mainloop_start",loopStart) &&
              find("pa_threaded_mainloop_stop",loopStop) && find("pa_threaded_mainloop_lock",lock) && find("pa_threaded_mainloop_unlock",unlock) &&
              find("pa_threaded_mainloop_wait",wait) && find("pa_threaded_mainloop_signal",signal) && find("pa_threaded_mainloop_get_api",api) &&
              find("pa_context_new",context) && find("pa_context_unref",contextUnref) && find("pa_context_set_state_callback",contextState) &&
              find("pa_context_connect",contextConnect) && find("pa_context_disconnect",contextDisconnect) && find("pa_context_get_state",state) &&
              find("pa_context_errno",error) && find("pa_strerror",words) && find("pa_context_get_server_info",server) &&
              find("pa_context_get_sink_info_by_name",sink) && find("pa_context_get_sink_input_info_list",inputs) &&
              find("pa_context_set_subscribe_callback",onNews) && find("pa_context_subscribe",subscribe) && find("pa_operation_unref",done) &&
              find("pa_stream_new",stream) && find("pa_stream_unref",streamUnref) && find("pa_stream_set_state_callback",streamState) &&
              find("pa_stream_get_state",stateOf) && find("pa_stream_set_monitor_stream",monitor) && find("pa_stream_set_read_callback",onRead) &&
              find("pa_stream_connect_record",record) && find("pa_stream_disconnect",disconnect) && find("pa_stream_peek",peek) && find("pa_stream_drop",drop);
    }
};
const Pulse &pulse() {static const Pulse one;return one;}
}
// Everything here happens on the thread of PulseAudio's loop, or with its lock.
struct SystemSound::State {
    struct Tap {
        State *all=nullptr;
        Stream *stream=nullptr;
        quint32 input=nothing; // One program, or everything together.
        QByteArray waiting;
        qint64 heard=0;
    };
    const Pulse &p=pulse();
    Sound send;
    Loop *loop=nullptr;
    Context *context=nullptr;
    Timer *again=nullptr;
    bool answered=false,working=false,repeat=false,closing=false,told=false;
    QByteArray sink,monitor;
    quint32 sinkIndex=nothing;
    std::vector<quint32> others; // Programs that play there now, except for our own voice.
    bool own=false;
    std::vector<std::unique_ptr<Tap>> taps;

    void end(Tap &tap) {
        if (!tap.stream) return;
        p.onRead(tap.stream,nullptr,nullptr);p.streamState(tap.stream,nullptr,nullptr);
        p.disconnect(tap.stream);p.streamUnref(tap.stream);
        tap.stream=nullptr;
    }
    void forget(Operation *o) {if (o) p.done(o);}
    void open(quint32 input) {
        const Spec spec{s16,rate,2};
        auto tap=std::make_unique<Tap>();
        tap->all=this;tap->input=input;
        tap->stream=p.stream(context,"What this computer plays",&spec,nullptr);
        if (!tap->stream) return;
        if (input!=nothing) p.monitor(tap->stream,input);
        p.streamState(tap->stream,[](Stream *stream,void *data){
            auto &t=*static_cast<Tap *>(data);
            // The program stopped, or the output went away. A look at what is there now follows.
            if (t.all->p.stateOf(stream)==streamFailed) t.all->look();
        },tap.get());
        p.onRead(tap->stream,[](Stream *,size_t,void *data){auto &t=*static_cast<Tap *>(data);t.all->read(t);},tap.get());
        const Buffers buffers{nothing,nothing,nothing,nothing,quint32(piece)};
        if (p.record(tap->stream,monitor.constData(),&buffers,adjustLatency|dontMove)<0) return end(*tap);
        taps.push_back(std::move(tap));
    }
    void read(Tap &tap) {
        const void *data=nullptr;
        size_t size=0;
        while (p.peek(tap.stream,&data,&size)>=0 && size) {
            // A hole has a length and nothing in it.
            if (data) tap.waiting.append(static_cast<const char *>(data),qsizetype(size));
            else tap.waiting.append(qsizetype(size),'\0');
            p.drop(tap.stream);
        }
        tap.heard=micros();
        if (tap.waiting.size()>rate*frame/2) tap.waiting.clear(); // Half a second behind helps nobody.
        if (tap.input==nothing) {
            const auto whole=tap.waiting.size()/frame*frame;
            for (qsizetype at=0;at<whole;at+=piece) send(tap.waiting.mid(at,qMin<qsizetype>(piece,whole-at)));
            tap.waiting.remove(0,whole);
        } else mix();
    }
    // Several programs, 10 ms at a time. One that is late gets 30 ms.
    void mix() {
        for (;;) {
            const auto now=micros();
            qsizetype most=0;
            bool late=false;
            for (const auto &t:taps) {
                most=std::max(most,t->waiting.size());
                late|=t->waiting.size()<piece && now-t->heard<100000;
            }
            if (most<piece || (late && most<3*piece)) return;
            QByteArray sum(piece,'\0');
            auto *to=reinterpret_cast<qint16 *>(sum.data());
            for (const auto &t:taps) {
                const auto size=std::min<qsizetype>(piece,t->waiting.size())/2;
                const auto *from=reinterpret_cast<const qint16 *>(t->waiting.constData());
                for (qsizetype i=0;i<size;++i) to[i]=qint16(qBound(-32768,int(to[i])+from[i],32767));
                t->waiting.remove(0,size*2);
            }
            send(sum);
        }
    }
    // Records what there is now: everything together, or every program for
    // itself while our own voice plays among them.
    void settle() {
        std::vector<quint32> wanted;
        if (!monitor.isEmpty()) wanted=own?others:std::vector<quint32>{nothing};
        for (auto it=taps.begin();it!=taps.end();) {
            const bool stays=(*it)->stream && p.stateOf((*it)->stream)<streamFailed && std::find(wanted.begin(),wanted.end(),(*it)->input)!=wanted.end();
            if (stays) {++it;continue;}
            end(**it);it=taps.erase(it);
        }
        for (const auto input:wanted)
            if (std::none_of(taps.begin(),taps.end(),[input](const auto &t){return t->input==input;})) open(input);
        answered=true;
        p.signal(loop,0);
    }
    void look() {
        if (closing || !context || p.state(context)!=contextReady) return;
        if (std::exchange(working,true)) {repeat=true;return;}
        forget(p.server(context,[](Context *c,const ServerInfo *info,void *data){
            auto &s=*static_cast<State *>(data);
            const QByteArray name=info && info->sink?info->sink:"";
            if (name.isEmpty()) return s.looked({},nothing);
            s.forget(s.p.sink(c,name.constData(),[](Context *,const SinkInfo *sink,int over,void *data){
                auto &s=*static_cast<State *>(data);
                if (sink) {
                    s.found=sink->monitorName?sink->monitorName:"";s.foundIndex=sink->index;s.foundName=sink->name;
                    return;
                }
                s.looked(over<0?QByteArray():std::exchange(s.found,{}),s.foundIndex);
            },data));
        },this));
    }
    QByteArray found,foundName;
    quint32 foundIndex=nothing;
    void looked(const QByteArray &from,quint32 index) {
        if (from!=monitor || index!=sinkIndex) {
            // Another output is the default now.
            for (auto &t:taps) end(*t);
            taps.clear();
            monitor=from;sinkIndex=index;
            qCInfo(lcAudio).noquote()<<(from.isEmpty()?QString("This computer has no output to listen to at the moment."):
                                        QString("The system sound capture listens to \"%1\".").arg(QString::fromUtf8(foundName)));
        }
        next.clear();nextOwn=false;
        forget(p.inputs(context,[](Context *,const InputInfo *info,int over,void *data){
            auto &s=*static_cast<State *>(data);
            if (info) {
                if (info->sink!=s.sinkIndex) return;
                if (info->name && !std::strcmp(info->name,voice())) s.nextOwn=true;
                else s.next.push_back(info->index);
                return;
            }
            if (over>=0) {s.others=s.next;s.own=s.nextOwn;}
            s.settle();
            s.working=false;
            if (std::exchange(s.repeat,false)) s.look();
        },this));
    }
    std::vector<quint32> next;
    bool nextOwn=false;
    void connect() {
        context=p.context(p.api(loop),"FluxDesk");
        if (!context) return;
        p.contextState(context,[](Context *c,void *data){
            auto &s=*static_cast<State *>(data);
            const int now=s.p.state(c);
            if (now==contextReady) {
                s.p.onNews(c,[](Context *,int,quint32,void *data){static_cast<State *>(data)->look();},data);
                s.forget(s.p.subscribe(c,aboutSinks|aboutInputs|aboutServer,nullptr,nullptr));
                s.working=s.repeat=false;
                s.look();
            } else if (now>=contextFailed && !s.closing) s.lost();
        },this);
        // It answers later, or says right away that there is none.
        if (p.contextConnect(context,nullptr,noAutospawn,nullptr)<0) lost();
    }
    // Sound servers start again after an update or a crash.
    void lost() {
        if (!std::exchange(told,true)) qCWarning(lcAudio).noquote()<<"PulseAudio does not answer:"<<QString::fromUtf8(p.words(p.error(context)));
        answered=true;
        p.signal(loop,0);
        if (again) return;
        timeval when{};
        gettimeofday(&when,nullptr);
        when.tv_sec+=2;
        auto *api=p.api(loop);
        again=api->timeNew(api,&when,[](MainloopApi *api,Timer *timer,const timeval *,void *data){
            auto &s=*static_cast<State *>(data);
            api->timeFree(timer);s.again=nullptr;
            s.drop();
            s.connect();
        },this);
    }
    void drop() {
        for (auto &t:taps) end(*t);
        taps.clear();monitor.clear();sinkIndex=nothing;
        if (!context) return;
        p.contextState(context,nullptr,nullptr);p.onNews(context,nullptr,nullptr);
        p.contextDisconnect(context);p.contextUnref(context);
        context=nullptr;
    }
    ~State() {
        if (!loop) return;
        p.lock(loop);
        closing=true;
        if (again) p.api(loop)->timeFree(std::exchange(again,nullptr));
        drop();
        p.unlock(loop);
        p.loopStop(loop);p.loopFree(loop);
    }
};
bool SystemSound::possible() {return pulse().ready;}
const char *SystemSound::voice() {
    static const QByteArray name="FluxDesk voice "+QUuid::createUuid().toByteArray(QUuid::Id128);
    return name.constData();
}
SystemSound::SystemSound(Sound send):s(std::make_unique<State>()) {s->send=std::move(send);}
SystemSound::~SystemSound()=default;
bool SystemSound::start() {
    if (!possible()) {
        qCWarning(lcAudio)<<"The system sound capture needs PulseAudio, or PipeWire in its place. Its library is missing.";
        return false;
    }
    s->loop=s->p.loop();
    if (!s->loop || s->p.loopStart(s->loop)<0) {
        qCWarning(lcAudio)<<"Could not start the system sound capture.";
        return false;
    }
    s->p.lock(s->loop);
    s->connect();
    // A server on this computer answers within milliseconds.
    while (!s->answered) s->p.wait(s->loop);
    const bool well=s->context && s->p.state(s->context)==contextReady;
    s->p.unlock(s->loop);
    return well;
}
}
