#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include "portal.h"
#include "log.h"
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>
#include <QPainter>
#include <QThread>
#include <QUuid>
#include <cerrno>
#include <stdexcept>
#include <unistd.h>

namespace flux {
// The protocol offers a fixed canvas before the compositor has picked a
// display. Copy the pixels before returning their buffer to PipeWire.
QImage fitPortalFrame(const QImage &source,QSize output) {
    if (source.isNull() || !supported(output)) return {};
    if (source.size()==output && source.format()==QImage::Format_RGB32) return source.copy();
    QImage result(output,QImage::Format_RGB32);
    if (result.isNull()) return {};
    result.fill(Qt::black);
    QRect target(QPoint(),source.size().scaled(output,Qt::KeepAspectRatio));
    target.moveCenter(result.rect().center());
    QPainter painter(&result);
    painter.drawImage(target,source);
    return result;
}
namespace {
const QString service="org.freedesktop.portal.Desktop";
const QString desktop="/org/freedesktop/portal/desktop";
const QString screencast="org.freedesktop.portal.ScreenCast";
const QString requestInterface="org.freedesktop.portal.Request";

// One sender thread owns the portal session, PipeWire loop and frames.
// Neither the picker nor a static screen can hold up session shutdown.
class PortalCapture final : public QObject,public Capture {
    Q_OBJECT
    enum Step { Create,Select,Start,Streaming } step=Create;
    QDBusConnection bus=QDBusConnection::sessionBus();
    QString session,request;
    QVariantMap response;
    bool received=false,ended=false,virtualOnly=false;
    qint64 deadline=micros()+90000000;
    QSize output;
    QImage image;
    QByteArray scratch;
    pw_loop *loop=nullptr;
    pw_context *context=nullptr;
    pw_core *core=nullptr;
    pw_stream *stream=nullptr;
    spa_hook listener{};
    pw_stream_events events{};
    spa_video_info_raw video{};

    void close(const QString &path,const QString &interface) {
        if (!path.isEmpty()) bus.send(QDBusMessage::createMethodCall(service,path,interface,"Close"));
    }
    QDBusMessage call(const QString &method,QVariantList args) {
        auto message=QDBusMessage::createMethodCall(service,desktop,screencast,method);
        message.setArguments(args);
        return bus.call(message,QDBus::Block,3000);
    }
    void ask(const QString &method,QVariantList args,QVariantMap options) {
        // Subscribe before the method call. Only the request handle is
        // returned synchronously. The user's decision arrives in Response.
        const auto token="fluxdesk_"+QUuid::createUuid().toString(QUuid::Id128);
        options.insert("handle_token",token);
        if (step==Create) options.insert("session_handle_token",token);
        request=desktop+"/request/"+bus.baseService().mid(1).replace('.','_')+"/"+token;
        if (!bus.connect(service,request,requestInterface,"Response",this,SLOT(answer(uint,QVariantMap)))) {
            qCWarning(lcCapture).noquote()<<"Cannot listen to the screen sharing portal:"
                                          <<(bus.isConnected() ? bus.lastError().message() : QString("there is no session bus"));
            throw std::runtime_error("The screen sharing portal is unavailable.");
        }
        args.append(options);
        QDBusReply<QDBusObjectPath> reply=call(method,args);
        if (!reply.isValid() || reply.value().path()!=request) {
            qCWarning(lcCapture).noquote()<<"The screen sharing portal refused"<<method+":"<<(reply.isValid() ?
                "it answered with "+reply.value().path()+" instead of "+request : reply.error().message()+" ("+reply.error().name()+")");
            throw std::runtime_error("Cannot open the Wayland screen picker. Check your desktop portal.");
        }
    }
    void advance() {
        received=false;
        auto result=std::exchange(response,{});
        auto handle=[this]{return QVariant::fromValue(QDBusObjectPath(session));};
        if (step==Create) {
            session=result.value("session_handle").toString();
            if (!session.startsWith(desktop+"/session/") ||
                !bus.connect(service,session,"org.freedesktop.portal.Session","Closed",this,SLOT(closed(QVariantMap))))
                throw std::runtime_error("Invalid screen sharing session.");
            step=Select;
            ask("SelectSources",{handle()},{{"types",virtualOnly ? 4u : 1u},{"multiple",false},{"cursor_mode",2u}});
        } else if (step==Select) {
            step=Start;
            ask("Start",{handle(),QString()},{});
        } else if (step==Start) {
            const auto streams=result.value("streams").value<QDBusArgument>();
            if (streams.currentSignature()!="a(ua{sv})")
                throw std::runtime_error("No screen returned by the desktop portal.");
            uint node=PW_ID_ANY;
            QVariantMap properties;
            streams.beginArray();
            if (!streams.atEnd()) {
                streams.beginStructure();
                streams >> node >> properties;
                streams.endStructure();
            }
            streams.endArray();
            if (node==PW_ID_ANY) throw std::runtime_error("No screen selected.");
            if (virtualOnly && properties.value("source_type").toUInt()!=4u)
                throw std::runtime_error("The desktop portal did not return a virtual monitor.");
            QDBusReply<QDBusUnixFileDescriptor> remote=call("OpenPipeWireRemote",{handle(),QVariantMap{}});
            if (!remote.isValid() || !remote.value().isValid()) {
                qCWarning(lcCapture).noquote()<<"The screen sharing portal gave no PipeWire connection:"<<(remote.isValid() ?
                    QString("its file descriptor is invalid") : remote.error().message()+" ("+remote.error().name()+")");
                throw std::runtime_error("Cannot open the PipeWire connection granted by the desktop portal.");
            }
            step=Streaming;
            connectStream(remote.value(),node);
        }
    }
    void connectStream(QDBusUnixFileDescriptor remote,uint node) {
        loop=pw_loop_new(nullptr);
        if (!loop) {
            qCWarning(lcCapture).noquote()<<"Cannot create a PipeWire loop:"<<Log::systemError(errno);
            throw std::runtime_error("Cannot create a PipeWire loop.");
        }
        pw_loop_enter(loop);
        context=pw_context_new(loop,nullptr,0);
        if (context) core=pw_context_connect_fd(context,remote.takeFileDescriptor(),nullptr,0);
        if (core) stream=pw_stream_new(core,"FluxDesk",nullptr);
        if (!stream) {
            const int error=errno;
            qCWarning(lcCapture).noquote()<<QString("PipeWire could not %1 for screen node %2: %3.")
                .arg(QString(!context ? "make a context" : !core ? "connect through the portal" : "make a stream")).arg(node).arg(Log::systemError(error));
            throw std::runtime_error("Cannot open the selected screen stream.");
        }
        events.version=PW_VERSION_STREAM_EVENTS;
        events.state_changed=[](void *data,pw_stream_state,pw_stream_state state,const char *error){
            if (state==PW_STREAM_STATE_ERROR || state==PW_STREAM_STATE_UNCONNECTED) {
                auto *capture=static_cast<PortalCapture *>(data);
                if (!capture->ended) qCWarning(lcCapture).noquote()<<QString(state==PW_STREAM_STATE_ERROR ? "PipeWire reported an error on the screen stream:" :
                    "PipeWire disconnected the screen stream:")<<(error ? QString::fromUtf8(error) : QString("no reason given"));
                capture->stop();
            }
        };
        events.param_changed=[](void *data,uint32_t id,const spa_pod *param){
            auto *capture=static_cast<PortalCapture *>(data);
            if (id!=SPA_PARAM_Format || !param) return;
            if (const int result=spa_format_video_raw_parse(param,&capture->video);result<0) {
                qCWarning(lcCapture).noquote()<<"PipeWire offered a screen format that cannot be read:"<<Log::systemError(-result);
                capture->stop();
            } else qCInfo(lcCapture).noquote()<<QString("PipeWire sends the screen as %1x%2 in SPA video format %3.")
                .arg(capture->video.size.width).arg(capture->video.size.height).arg(int(capture->video.format));
        };
        events.process=[](void *data){static_cast<PortalCapture *>(data)->readFrame();};
        pw_stream_add_listener(stream,&listener,&events,this);
        // A virtual monitor has no size of its own. The compositor creates it
        // from what the first consumer prefers. Real screens keep their size.
        const auto preferred=SPA_RECTANGLE(uint32_t(output.width()),uint32_t(output.height()));
        const auto smallest=SPA_RECTANGLE(1,1),largest=SPA_RECTANGLE(16384,16384);
        uint8_t storage[1024];
        spa_pod_builder b=SPA_POD_BUILDER_INIT(storage,sizeof(storage));
        const auto *format=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,
            SPA_TYPE_OBJECT_Format,SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType,SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype,SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format,SPA_POD_CHOICE_ENUM_Id(5,SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx,SPA_VIDEO_FORMAT_BGRA,SPA_VIDEO_FORMAT_RGBx,SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size,SPA_POD_CHOICE_RANGE_Rectangle(&preferred,&smallest,&largest)));
        auto flags=pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_DONT_RECONNECT);
        if (const int result=pw_stream_connect(stream,PW_DIRECTION_INPUT,node,flags,&format,1);result<0) {
            qCWarning(lcCapture).noquote()<<QString("PipeWire cannot connect to screen node %1: %2.").arg(node).arg(Log::systemError(-result));
            throw std::runtime_error("PipeWire cannot connect to the selected display.");
        }
    }
    void readFrame() {
        auto *buffer=pw_stream_dequeue_buffer(stream);
        if (!buffer) return;
        auto *raw=buffer->buffer;
        if (raw && raw->n_datas) {
            const auto &plane=raw->datas[0];
            const auto *chunk=plane.chunk;
            if (chunk && chunk->size && !chunk->flags) {
                int w=int(video.size.width),h=int(video.size.height),pitch=chunk->stride;
                auto length=(qint64(h)-1)*pitch+qint64(w)*4;
                if (supported({w,h}) && pitch>=w*4 && length<=maxVideoBytes &&
                    length<=chunk->size && qint64(chunk->offset)+length<=plane.maxsize) {
                    auto rgb=video.format==SPA_VIDEO_FORMAT_RGBx || video.format==SPA_VIDEO_FORMAT_RGBA;
                    const uchar *data=nullptr;
                    if (plane.data && (plane.flags & SPA_DATA_FLAG_READABLE)) {
                        data=static_cast<const uchar *>(plane.data)+chunk->offset;
                    } else if (plane.type==SPA_DATA_MemFd && plane.fd>=0) {
                        // Some compositors provide a mappable fd with a non-readable
                        // automatic mapping. Never dereference that pointer.
                        scratch.resize(length);
                        if (pread(plane.fd,scratch.data(),length,qint64(plane.mapoffset)+chunk->offset)==length)
                            data=reinterpret_cast<const uchar *>(scratch.constData());
                    }
                    if (data) {
                        QImage frame(data,w,h,pitch,rgb?QImage::Format_RGBX8888:QImage::Format_RGB32);
                        image=fitPortalFrame(frame,output);
                    } else broken(QString("its buffer of type %1 cannot be read").arg(plane.type));
                } else broken(QString("a picture of %1x%2 with %3 bytes per row does not fit its buffer of %4 bytes")
                              .arg(w).arg(h).arg(pitch).arg(chunk->size));
            }
        }
        pw_stream_queue_buffer(stream,buffer);
    }
private slots:
    void answer(uint code,const QVariantMap &result) {
        request.clear();
        if (code) {
            const char *steps[]{"creating the session","choosing what to share","starting"};
            // 1 is someone who cancelled the dialog, 2 anything else.
            if (code==1) qCInfo(lcCapture).noquote()<<"The screen sharing dialog was cancelled while"<<steps[qMin(int(step),2)]+QString(".");
            else qCWarning(lcCapture).noquote()<<"The screen sharing portal failed while"<<steps[qMin(int(step),2)]<<"with response"<<code;
            stop();
        }
        else {response=result;received=true;}
    }
    void closed(const QVariantMap &) {
        if (!ended) qCInfo(lcCapture)<<"The desktop ended the screen sharing session.";
        stop();
    }
private:
    void stop() {ended=true;}
    // Once, as more frames may follow in the same turn of the loop.
    void broken(const QString &why) {
        if (!ended) qCWarning(lcCapture).noquote()<<"The screen stream from PipeWire is unusable:"<<why+".";
        stop();
    }
public:
    explicit PortalCapture(QSize size,bool only):virtualOnly(only),output(size) {
        ask("CreateSession",{},{});
        pw_init(nullptr,nullptr);
    }
    ~PortalCapture() override {
        close(request,requestInterface);
        close(session,"org.freedesktop.portal.Session");
        if (stream) pw_stream_destroy(stream);
        if (core) pw_core_disconnect(core);
        if (context) pw_context_destroy(context);
        if (loop) {pw_loop_leave(loop);pw_loop_destroy(loop);}
        pw_deinit();
    }
    bool acquire(int timeout) override {
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        if (received && !ended) advance();
        if (ended || (deadline && micros()>deadline)) {
            if (!ended) qCWarning(lcCapture)<<"No picture came through the screen sharing portal within 90 s.";
            throw std::runtime_error("Screen sharing stopped. Check the Wayland picker and PipeWire.");
        }
        if (!loop) {QThread::msleep(qMin(timeout,20));return false;}
        if (const int result=pw_loop_iterate(loop,timeout);result<0 || ended) {
            if (result<0) qCWarning(lcCapture).noquote()<<"The PipeWire loop failed:"<<Log::systemError(-result);
            throw std::runtime_error("The selected screen is no longer available.");
        }
        if (image.isNull()) return false;
        deadline=0;
        return true;
    }
    QImage pixels() override {return image;}
    void release() override {image={};}
};
}
bool portalVirtualAvailable() {
    auto message=QDBusMessage::createMethodCall(service,desktop,"org.freedesktop.DBus.Properties","Get");
    message<<screencast<<QStringLiteral("AvailableSourceTypes");
    QDBusReply<QDBusVariant> reply=QDBusConnection::sessionBus().call(message,QDBus::Block,3000);
    if (!reply.isValid()) qCInfo(lcCapture).noquote()<<"The screen sharing portal does not tell its source types:"<<reply.error().message();
    return reply.isValid() && (reply.value().variant().toUInt()&4u);
}
std::unique_ptr<Capture> portalCapture(QSize output,bool only) {return std::make_unique<PortalCapture>(output,only);}
}
#include "portal.moc"
