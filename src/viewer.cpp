#include "viewer.h"
#include "shortcuts.h"
#include "language.h"
#include "systemkeys.h"
#include "design.h"
#include "sessionmenu.h"
#include "foresight.h"
#include "pointerlock.h"
#include "pointershape.h"
#ifndef FLUX_MOBILE
#include "screenmap.h"
#include "tabwindow.h"
#endif
#include "touch.h"
#include "shrink.h"
#include "colorprofile.h"
#include "log.h"
#include <QApplication>
#include <QHash>
#include <QActionGroup>
#include <QMenu>
#include <QMessageBox>
#include <QCloseEvent>
#include <QCursor>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QInputMethod>
#if !defined(FLUX_LITE) && !defined(QT_OPENGL_ES_2) && !defined(FLUX_RASTER)
#define FLUX_DESKTOP_GL
#include <QOpenGLWidget>
#include <QOpenGLFunctions_3_2_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#endif
#include <QBoxLayout>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QTabletEvent>
#include <QTimer>
#include <QToolTip>
#include <QWheelEvent>
#include <QWindow>
#include <cmath>
#ifdef FLUX_DESKTOP_GL
extern "C" {
#include <libavutil/pixfmt.h>
}
#endif
#ifdef FLUX_PHONE_VIDEO
#include "phoneplanes.h"
#endif
#ifdef FLUX_MOBILE
#include "quickkeys.h"
#include "sheet.h"
#endif
#if defined(Q_OS_WIN) && !defined(FLUX_LITE)
#define FLUX_HDR_WINDOW
#include "hdrwindow.h"
#endif

namespace flux {
namespace {
#ifdef FLUX_DESKTOP_GL
class Planes final : public QOpenGLWidget, protected QOpenGLFunctions_3_2_Core {
    QOpenGLShaderProgram shader;
    QOpenGLVertexArrayObject vao;
    GLuint tex[3]{};
    QSize allocated[3];
    bool ready=false,dirty=false,wide=false;
    std::shared_ptr<AVFrame> video;
public:
    bool failed=false;
    explicit Planes(QWidget *p) : QOpenGLWidget(p) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
    }
    ~Planes() override {
        if (ready) { makeCurrent(); glDeleteTextures(3,tex); vao.destroy(); shader.removeAllShaders(); doneCurrent(); }
    }
    void submit(std::shared_ptr<AVFrame> f) { video=std::move(f); dirty=true; update(); }
    void initializeGL() override {
        if (!initializeOpenGLFunctions()) {
            const auto format=context()->format();
            qCWarning(lcVideo).noquote()<<QString("OpenGL %1.%2 lacks the 3.2 core functions. Pictures are drawn by the processor.")
                .arg(format.majorVersion()).arg(format.minorVersion());
            failed=true; return;
        }
        const char *vertex=R"(#version 150
out vec2 uv;
void main() {
    vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
    uv=vec2(p.x,1.0-p.y);
    gl_Position=vec4(p*2.0-1.0,0,1);
})";
        const char *fragment=R"(#version 150
uniform sampler2D planeY;
uniform sampler2D planeU;
uniform sampler2D planeV;
uniform int nv;
uniform int fullRange;
uniform int deep;
uniform int older;
in vec2 uv;
out vec4 color;
// HDR on a display without it. The same steps as in Picture::image().
vec3 light(vec3 c) {
    vec3 e=pow(clamp(c,0.,1.),vec3(1./78.84375));
    return pow(max(e-0.8359375,0.)/(18.8515625-18.6875*e),vec3(1./0.1593017578125))*(10000./203.);
}
vec3 ordinary() {
    float scale=65535./(nv==1 ? 64. : 1.);
    // Chroma belongs to the left one of two columns.
    vec2 at=uv+vec2(0.25/float(textureSize(planeU,0).x),0.);
    vec2 c=((nv==1 ? texture(planeU,at).rg : vec2(texture(planeU,at).r,texture(planeV,at).r))*scale-512.)/896.;
    float y=(texture(planeY,uv).r*scale-64.)/876.;
    vec3 l=light(vec3(y+1.4746*c.y,y-0.164553*c.x-0.571353*c.y,y+1.8814*c.x));
    l=max(vec3(dot(l,vec3(1.660491,-0.587641,-0.072850)),dot(l,vec3(-0.124550,1.132900,-0.008349)),
               dot(l,vec3(-0.018151,-0.100579,1.118730))),0.);
    float peak=max(l.r,max(l.g,l.b));
    if (peak>1.) l=mix(l/peak,vec3(1.),1.-1./(1.+0.12*(peak-1.)));
    return mix(12.92*l,1.055*pow(max(l,1e-6),vec3(1./2.4))-0.055,step(vec3(0.0031308),l));
}
void main() {
    if (deep==1) {color=vec4(ordinary(),1.);return;}
    float y=texture(planeY,uv).r;
    vec2 c=(nv==1 ? texture(planeU,uv).rg : vec2(texture(planeU,uv).r,texture(planeV,uv).r))-vec2(128./255.);
    if (fullRange==0) { y=(y-16./255.)*(255./219.); c*=255./224.; }
    // NVIDIA's encoder turns the desktop into video the way of standard definition.
    if (older==1) color=vec4(y+1.402*c.y,y-0.344136*c.x-0.714136*c.y,y+1.772*c.x,1.);
    else color=vec4(y+1.5748*c.y,y-0.187324*c.x-0.468124*c.y,y+1.8556*c.x,1.);
})";
        if (!shader.addShaderFromSourceCode(QOpenGLShader::Vertex,vertex) ||
            !shader.addShaderFromSourceCode(QOpenGLShader::Fragment,fragment) || !shader.link() || !vao.create()) {
            const auto why=shader.log().trimmed();
            qCWarning(lcVideo).noquote()<<"Could not prepare OpenGL drawing on"
                <<QString::fromLatin1(reinterpret_cast<const char *>(glGetString(GL_RENDERER)))+":"
                <<(why.isEmpty()?QString("no vertex array object."):why)<<"Pictures are drawn by the processor.";
            failed=true; return;
        }
        glGenTextures(3,tex);
        ready=true; dirty=true;
    }
    void paintGL() override {
        if (!ready || !video) return;
        auto &f=*video;
        const bool deep=f.format==AV_PIX_FMT_P010 || f.format==AV_PIX_FMT_YUV420P10;
        bool nv=f.format==AV_PIX_FMT_NV12 || f.format==AV_PIX_FMT_P010,sub=f.format!=AV_PIX_FMT_YUV444P;
        if (deep!=wide) {wide=deep;for (auto &size:allocated) size={};}
        const int bytes=deep ? 2 : 1;
        const GLenum type=deep ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
        shader.bind(); vao.bind();
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);
        for (int i=0;i<(nv ? 2 : 3);++i) {
            glActiveTexture(GL_TEXTURE0+i); glBindTexture(GL_TEXTURE_2D,tex[i]);
            if (!dirty) continue;
            int scale=i && sub ? 2 : 1;
            QSize s(f.width/scale,f.height/scale);
            bool two=nv && i;
            glPixelStorei(GL_UNPACK_ROW_LENGTH,f.linesize[i]/(two ? 2 : 1)/bytes);
            if (allocated[i]!=s) {
                glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
                glTexImage2D(GL_TEXTURE_2D,0,deep ? (two ? GL_RG16 : GL_R16) : two ? GL_RG8 : GL_R8,s.width(),s.height(),0,
                             two ? GL_RG : GL_RED,type,nullptr);
                allocated[i]=s;
            }
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,s.width(),s.height(),two ? GL_RG : GL_RED,type,f.data[i]);
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        shader.setUniformValue("planeY",0); shader.setUniformValue("planeU",1); shader.setUniformValue("planeV",2);
        shader.setUniformValue("deep",int(deep));
        shader.setUniformValue("older",int(f.colorspace==AVCOL_SPC_BT470BG || f.colorspace==AVCOL_SPC_SMPTE170M));
        shader.setUniformValue("nv",int(nv)); shader.setUniformValue("fullRange",int(f.color_range==AVCOL_RANGE_JPEG));
        glDrawArrays(GL_TRIANGLES,0,3);
        glActiveTexture(GL_TEXTURE0); vao.release(); shader.release();
        dirty=false;
    }
};
#endif
class Pointer final : public QWidget {
public:
    explicit Pointer(QWidget *parent) : QWidget(parent) {
        setObjectName("hostPointer");
        setAttribute(Qt::WA_TransparentForMouseEvents); resize(20,25); hide();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this); p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(Qt::black); p.setPen(QPen(Qt::white,1.5));
        p.drawPolygon(arrow());
    }
    static QPolygon arrow() {return {{1,1},{1,19},{6,14},{10,22},{14,20},{10,12},{17,12}};}
    static QRegion shape() {
        const QRegion inside(arrow());
        return inside|inside.translated(-1,0)|inside.translated(1,0)|inside.translated(0,-1)|inside.translated(0,1);
    }
};
}
class Canvas final : public QWidget, public TouchView {
    Viewer *owner;
    QSize source;
    QRect dest,raster;
    QImage image,reduced;
    QRect outdated;             // What `reduced` does not show yet, in the large picture.
    std::shared_ptr<Surface> surface;
#ifdef FLUX_DESKTOP_GL
    Planes *planes=nullptr;
    Picture last;               // What they or the HDR window show, for new ones.
#elif defined(FLUX_PHONE_VIDEO)
    PhonePlanes *planes=nullptr;
#else
    QWidget *planes=nullptr;
#endif
#ifdef FLUX_HDR_WINDOW
    std::unique_ptr<HdrWindow> hdr; // In front of the rest while it exists.
    qint64 hdrAfter=0;
    bool hdrFailed=false; // Said once, until HDR works again.
    bool showHdr(const Picture &p) {
        if (p.codec!=Codec::Deep || !p.yuv) {if (hdr) {hdr.reset();settleOverlay();}return false;}
        bool fresh=false;
        if (!hdr) {
            if (micros()<hdrAfter) return false;
            hdrAfter=micros()+2000000;
            if (QGuiApplication::platformName()!="windows" || !HdrWindow::possible(this)) return false;
            hdr=std::make_unique<HdrWindow>(this);fresh=true;
#ifdef FLUX_DESKTOP_GL
            delete std::exchange(planes,nullptr);
#endif
            settleOverlay();
            hdr->place(raster);
        }
        if (hdr->show(p.yuv)) {
            if (fresh) {hdrFailed=false;qCInfo(lcVideo)<<"Display"<<owner->displayIndex()+1<<"shows HDR video in a window of its own.";}
            return true;
        }
        // Later on it stops when the window moves to another monitor, which is no failure.
        if (fresh && !std::exchange(hdrFailed,true))
            qCWarning(lcVideo)<<"Could not show HDR video on display"<<owner->displayIndex()+1<<"on its HDR monitor. It is tone mapped instead.";
        hdr.reset();settleOverlay();
        return false;
    }
    // Widgets in front of that window need windows of their own, cut to shape.
    void settleOverlay() {
        if (hdr) {
            pointer->winId();
            pointer->setMask(Pointer::shape());
        } else pointer->clearMask();
    }
#endif
    Pointer *pointer;
    // While colors are matched, the picture as this display shows the host's.
    ColorMatch colors;
    QImage matched;
    const Surface *matchedFrom=nullptr;
    QColorSpace hostColors;
    bool matchColors=false,deep=false;
    const QScreen *colorScreen=nullptr;
    qint64 colorsAt=0;
    QMetaObject::Connection screenMoved;
    const QImage &shown() const {return colors.active() && !matched.isNull() ? matched : surface->image;}
    // Converts what changed, or all of it after the colors changed. The
    // surface is locked. Its own pixels stay, since the decoder builds on them.
    void matchSurface(QRect change) {
        const auto &from=surface->image;
        if (!colors.active() || from.depth()!=32) {matched={};matchedFrom=nullptr;return;}
        if (matchedFrom!=surface.get() || matched.size()!=from.size() || matched.format()!=from.format()) {
            matched=from.copy();matchedFrom=surface.get();
            return colors.apply(matched);
        }
        change&=from.rect();
        if (change.isEmpty()) return;
        for (int y=change.top();y<=change.bottom();++y)
            memcpy(matched.scanLine(y)+4*change.x(),from.constScanLine(y)+4*change.x(),size_t(change.width())*4);
        colors.apply(matched,change);
    }
    // HDR keeps its own way to ordinary color.
    void matchImage() {
        matched=colors.active() && !deep ? image.copy() : QImage();
        matchedFrom=nullptr;
        colors.apply(matched);
    }
    QPoint cursor{-1,-1};
    bool control, canGL=true, pan=false, dragging=false;
    QPointF offset;         // Fractions of a pixel add up while fingers move slowly.
    QPoint anchor;
    double zoom=1;          // Pinched on a touch screen, on top of the scale.
    TouchControl *touch=nullptr;
    int ink=0;
    bool drawing=false;
    int pressed=0;          // Buttons that went down in the picture, as bits.
    MouseFeel feel=MouseFeel::saved();
    double restX=0,restY=0; // Of the wheel, too little to send yet.
    QHash<Qt::MouseButton,int> sentAs;
    qint64 sent=0;
    int scale=0;
    QCursor remote{Qt::ArrowCursor};
    bool shaped=false;          // `remote` came from the host.
    QImage shape;               // Its picture in pixels of the host, unless it is a standard one.
    QPoint hot;
    std::pair<double,double> sized{0,0}; // What `remote` was made for: points for each of them, and pixels here for each point.
    bool pictured=false;        // The host draws its pointer into its pictures, and has sent no shape.
    bool away=false;            // Its pointer is hidden there, as while someone types on a Mac.
    bool beside=false;          // This mouse is next to the picture.
    QTimer *still;              // This mouse moved a moment ago.
    qint64 movedAt=0,typedAt=0;
    bool byTouch=false;         // A finger moved the host's pointer last, like on a trackpad.
    QTimer *landed;             // Its last move has arrived there by then.
    QPoint ownPointer{-1,-1};   // Where this mouse last put the host's pointer.
    QRect unseen;
    Foresight foresight;
    QTimer *settle;
    // The mouse belongs to a program over there. Automatic follows what the
    // host reports, until the person here asks for it back.
    PointerLock *lock;
    bool held=false,wanted=false,refused=false;
    PenState pen;
    quint16 penX=0,penY=0;
    // From pixels of the remote display to this widget.
    QRectF placed(QRect area) const {
        const double sx=double(dest.width())/source.width(),sy=double(dest.height())/source.height();
        return {dest.x()+area.x()*sx,dest.y()+area.y()*sy,area.width()*sx,area.height()*sy};
    }
    void repaint(const QRegion &region) {
        for (const QRect &r:region) update(placed(r).toAlignedRect().adjusted(-2,-2,2,2));
    }
    void drawGhosts(QPainter &p) {
        if (foresight.ghosts().isEmpty()) return;
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        const double sx=double(raster.width())/source.width(),sy=double(raster.height())/source.height();
        for (const auto &g:foresight.ghosts())
            p.drawImage(QRectF(raster.x()+g.area.x()*sx,raster.y()+g.area.y()*sy,g.area.width()*sx,g.area.height()*sy),g.pixels);
    }
    void drawFrame(QPainter &p,const QImage &frame) {
        const auto inverse=1.0/devicePixelRatioF();
        p.scale(inverse,inverse);
        // Bilinear filtering can skip whole strokes below half size. Average
        // the source area once and reuse it for exposure and cursor repaints.
        if (2*raster.width()<frame.width() || 2*raster.height()<frame.height()) {
            // A tiny window is left to Qt, whose sums have more room.
            const bool own=frame.depth()==32 && 16*raster.width()>=frame.width() && 16*raster.height()>=frame.height();
            if (reduced.size()!=raster.size()) {
                reduced=own?QImage(raster.size(),QImage::Format_RGB32):QImage();
                outdated=frame.rect();
            }
            if (own && !reduced.isNull()) shrink(frame,reduced,touched(frame.size(),reduced.size(),outdated));
            else if (reduced.isNull() || !outdated.isEmpty()) reduced=frame.scaled(raster.size(),Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
            outdated={};
            if (!reduced.isNull()) {p.drawImage(raster.topLeft(),reduced);return;}
        }
        p.setRenderHint(QPainter::SmoothPixmapTransform,raster.size()!=frame.size());
        p.drawImage(raster,frame);
    }
public:
    Viewer::Carry carry;
    Canvas(Viewer *v,QSize size,bool c) : QWidget(v),owner(v),source(size),pointer(new Pointer(this)),control(c),still(new QTimer(this)),settle(new QTimer(this)),landed(new QTimer(this)),
        lock(new PointerLock(this)) {
        connect(lock,&PointerLock::moved,this,[this](QPoint distance){emit owner->input(Input::moveBy(distance));});
        connect(&Shortcuts::here(),&Shortcuts::changed,this,[this]{feel=MouseFeel::saved();restX=restY=0;});
        setTabletTracking(true);
        qApp->installEventFilter(this);
        still->setInterval(2500);still->setSingleShot(true);
        connect(still,&QTimer::timeout,this,[this]{if (away) settleCursor();});
        settle->setInterval(80);
        landed->setInterval(500);landed->setSingleShot(true);
        connect(landed,&QTimer::timeout,this,[this]{placePointer();});
        connect(settle,&QTimer::timeout,this,[this]{
            repaint(foresight.expire(micros()));
            if (micros()-typedAt>6000000) settle->stop();
        });
        setObjectName("desktop");
        setAttribute(Qt::WA_OpaquePaintEvent);
        setMouseTracking(true);
        if (TouchControl::available()) touch=new TouchControl(this,this);
    }
    ~Canvas() override {lock->release();}
    TouchControl *touchControl() const {return touch;}
#ifdef FLUX_MOBILE
    std::function<QImage()> snapshot() const {
#ifdef FLUX_PHONE_VIDEO
        if (planes) return [frame=planes->frame()]{return frame?frame->image():QImage();};
#endif
        if (surface) {
            std::lock_guard lock(surface->guard);
            return [copy=surface->image.copy()]{return copy;};
        }
        return [copy=image]{return copy;};
    }
#endif
    void submit(const Picture &p) {
        settleColors();
#ifdef FLUX_DESKTOP_GL
        last=p.yuv?p:Picture();
#endif
#ifdef FLUX_HDR_WINDOW
        if (showHdr(p)) return;
#endif
#ifdef FLUX_DESKTOP_GL
        // Matched colors take the way through the processor.
        const bool converting=colors.active() && p.codec!=Codec::Deep;
        if (planes && converting) {delete planes;planes=nullptr;}
        if (p.yuv && canGL && !planes && !converting) {
            QOpenGLContext probe; probe.setFormat(QSurfaceFormat::defaultFormat());
            canGL=probe.create() && !probe.isOpenGLES() && probe.format().version()>=std::make_pair(3,2);
            if (canGL) { planes=new Planes(this); planes->setGeometry(dest); planes->show(); pointer->raise(); }
            else if (!probe.isValid())
                qCWarning(lcVideo)<<"Could not create an OpenGL context. Display"<<owner->displayIndex()+1<<"is drawn by the processor.";
            else qCInfo(lcVideo).noquote()<<QString("Display %1 is drawn by the processor. This system offers %2 %3.%4, and drawing needs OpenGL 3.2.")
                .arg(owner->displayIndex()+1).arg(probe.isOpenGLES()?"OpenGL ES":"OpenGL")
                .arg(probe.format().majorVersion()).arg(probe.format().minorVersion());
        }
        // Other pictures end it, and video may come back.
        if (planes && (planes->failed || !p.yuv)) { canGL=!planes->failed; delete planes; planes=nullptr; }
        if (planes) { planes->submit(p.yuv); return; }
#endif
#ifdef FLUX_PHONE_VIDEO
        if (planes && (planes->failed || !p.video)) {canGL=canGL && !planes->failed;delete planes;planes=nullptr;}
        if (p.video && canGL && !planes && (canGL=PhonePlanes::usable())) {
            planes=new PhonePlanes(this);planes->lower();planes->place(dest,rect());
        }
        if (planes) {planes->submit(p.video);return;}
#endif
        if (!p.surface || surface!=p.surface) outdated=QRect(0,0,1<<20,1<<20);
        surface=p.surface;
        if (surface) {
            std::lock_guard lock(surface->guard);
            const auto changes=std::exchange(surface->changed,Patches());
            const auto change=changes.bounds();
            matchSurface(change);
            outdated|=change;
            // Half an update says nothing about the key that caused it.
            unseen|=change;
            if (p.whole && !unseen.isEmpty() && p.codec==Codec::Weave2) {
                if (watching()) repaint(foresight.observe(shown(),unseen,p.inputs,micros()));
                unseen={};
            }
            // Neighbouring samples also depend on a changed pixel when enlarged.
            for (const auto &one:changes) update(placed(one.adjusted(-1,-1,1,1)).toAlignedRect().adjusted(-2,-2,2,2));
        } else { image=p.image();deep=p.codec==Codec::Deep;matchImage();update(); }
    }
    // Drawing with the graphics card is made for one window. In the next one it
    // starts over with the same picture, since the host may not send another.
    void leaveWindow() {
        lock->release();
        disconnect(screenMoved);screenMoved={};
#ifdef FLUX_HDR_WINDOW
        if (hdr) {hdr.reset();settleOverlay();}
        hdrAfter=0;
#endif
#ifdef FLUX_DESKTOP_GL
        delete std::exchange(planes,nullptr);
#endif
    }
    void enterWindow() {
        settleColors(true);
#ifdef FLUX_DESKTOP_GL
        if (last.yuv) submit(Picture(last));
#endif
    }
    // Follow the screen closely only while somebody is typing.
    bool watching() const {return typedAt && micros()-typedAt<15000000;}
    bool wholeNotches() const override {return owner->wholeNotches();}
    void typed(const QString &text,quint32 number) {
        const auto now=micros();
        // On a quick connection the letter is there before a guess could show.
        if (!surface || !slowAt || now-slowAt>60000000) return;
        const bool start=!watching();
        typedAt=now;
        if (start) {
            std::lock_guard lock(surface->guard);
            foresight.begin(shown());
        }
        repaint(foresight.press(text,number,now));
        settle->start();
    }
    void interrupt() {if (typedAt) repaint(foresight.interrupt());}
    void setDelay(double ms) {
        if (ms>=25) slowAt=micros();
        foresight.setDelay(ms);
    }
    qint64 slowAt=0; // When the connection last took long enough for guesses.
    void setRemote(int system,const QImage &image,QPoint at) {
        // Hidden there, it keeps the shape it had. That one shows as soon as the
        // mouse moves, without waiting for the other computer.
        away=system==Qt::BlankCursor;
        if (!away) {
            // Earlier hosts send some shapes as next to nothing.
            const bool seen=system>=0 || (qMax(image.width(),image.height())>8 && visibleShape(image));
            shape=system>=0 || !seen?QImage():image;hot=at;sized={};
            if (!shape.isNull()) sizePointer();
            else remote=QCursor(system>=0?Qt::CursorShape(system):Qt::ArrowCursor);
        }
        shaped=true;pictured=false;
        if (!dragging) settleCursor();
        placePointer();
    }
    // The mouse moved to this place. Wherever it is, there is a pointer.
    void moved(QPointF pos) {
        const bool out=!inPicture(pos),back=away && !still->isActive();
        if (away) still->start();
        if ((std::exchange(beside,out)!=out || back) && !dragging) settleCursor();
        showCursorNow(this);
    }
    bool inPicture(QPointF pos) const {return dest.contains(QPoint(qFloor(pos.x()),qFloor(pos.y())));}
    // As large as in the picture, because a host with a finer display sends
    // more pixels. Never larger than those, and still easy to see where the
    // picture is small. Says whether that changed.
    bool sizePointer() {
        if (shape.isNull()) return false;
        const auto dpr=devicePixelRatioF();
        const auto least=qMin(1.,32./qMax(shape.width(),shape.height()));
        const auto scale=source.isEmpty() || raster.isEmpty() ? 1. : qBound(least,raster.width()/dpr/source.width(),1.);
        if (sized==std::pair(scale,dpr)) return false;
        sized={scale,dpr};
        const auto pixels=(QSizeF(shape.size())*scale*dpr).toSize().expandedTo({1,1});
        auto picture=QPixmap::fromImage(pixels==shape.size() ? shape : shape.scaled(pixels,Qt::IgnoreAspectRatio,Qt::SmoothTransformation));
        picture.setDevicePixelRatio(dpr);
        remote=QCursor(picture,int(hot.x()*scale),int(hot.y()*scale));
        return true;
    }
    // The host reports its pointer there.
    void cursorAt(QPoint p) {
        cursor=p;
        // A finger has already moved the one drawn here. Reports of that come
        // later and would pull it back.
        if (byTouch && p.x()>=0 && landed->isActive()) return;
        placePointer();
    }
    void placePointer() {
        const auto p=cursor;
        // With control, the pointer here is the host's own, in its shape, and
        // there is one pointer across all windows and sessions. The host's
        // reports of it would only show it twice: trailing behind this mouse,
        // or left behind in this window once the mouse is in another one. They
        // count when something else moves it, such as mirrored input or the
        // person at the host, and while the pointer is held for a game.
        const bool mine=!byTouch && (underMouse() || micros()-movedAt<1000000 || (ownPointer.x()>=0 && (p-ownPointer).manhattanLength()<=4));
        if (p.x()<0 || (control && !lock->active() && mine)) { pointer->hide(); return; }
        const auto dpr=devicePixelRatioF();
        pointer->move(qRound((raster.x()+(p.x()+.5)*raster.width()/source.width())/dpr)-1,
                      qRound((raster.y()+(p.y()+.5)*raster.height()/source.height())/dpr)-1);
        pointer->show(); pointer->raise();
    }
    void arrange() {
        // Fit on the physical pixel grid, including on fractional-DPI screens.
        // Only widget placement and input use logical coordinates.
        const auto dpr=devicePixelRatioF();
        const auto viewport=size()*dpr;
        QSize s=source;
        if (scale!=2) s.scale(viewport,scale==0 ? Qt::KeepAspectRatio : Qt::KeepAspectRatioByExpanding);
        s*=zoom;
        if (s!=raster.size()) reduced={};
        raster=QRect(QPoint(),s); raster.moveCenter(QRect(QPoint(),viewport).center());
        const auto centered=raster.topLeft();
        // A picture larger than the window moves within it, never beyond.
        const auto within=[](double delta,int room,int start){return room<0 ? qBound<double>(room-start,delta,-start) : 0.;};
        offset=QPointF(within(offset.x()*dpr,viewport.width()-s.width(),centered.x()),
                       within(offset.y()*dpr,viewport.height()-s.height(),centered.y()))/dpr;
        raster.moveTopLeft(centered+(offset*dpr).toPoint());
        dest=QRect(raster.topLeft()/dpr,s/dpr);
#ifdef FLUX_PHONE_VIDEO
        if (planes) planes->place(dest,rect());
#else
        if (planes) planes->setGeometry(dest);
#endif
#ifdef FLUX_HDR_WINDOW
        if (hdr) hdr->place(raster);
#endif
        lock->follow();
        if (sizePointer() && !dragging) settleCursor();
        placePointer(); update();
    }
    // Hold the mouse here, or let it go, whichever is right now.
    void settleLock() {
        const bool possible=control && !owner->isStalled() && (owner->allowed()&FreePointer) && !pan && !ink && isVisible() &&
            owner->isActiveWindow() && !owner->menuOpen();
        // A program holds the mouse only where the mouse is. It would otherwise
        // vanish from another monitor.
        const bool here=lock->active() || rect().contains(mapFromGlobal(QCursor::pos()));
        const bool on=possible && (wanted || (held && here && !refused && owner->automaticHold()));
        if (on==lock->active()) return;
        if (on) {
            interrupt();penAway();
            lock->engage();
            owner->tellHeld();
        } else {
            // Leave the local pointer where the other one is, unless the person
            // has turned to something else.
            QPoint at=rect().center();
            if (cursor.x()>=0) at=placed({cursor,QSize(1,1)}).topLeft().toPoint();
            if (!owner->isActiveWindow()) lock->release();
            else lock->release(rect().contains(at)?at:rect().center());
        }
        setPan(pan);
        placePointer();
    }
    void setHeld(bool on) {
        held=on;
        if (!on) refused=false;
        settleLock();
    }
    // Someone took the mouse back, here or in another window of the session.
    void refuse() {if (held) refused=true;wanted=false;settleLock();}
    void toggleLock() {
        if (lock->active()) {wanted=false;refused=true;emit owner->pointerRefused();}
        else {wanted=true;refused=false;}
        settleLock();
    }
    void unlock() {wanted=false;settleLock();}
    bool locked() const {return lock->active();}
    void setScale(int value) { scale=value;offset={};zoom=1;arrange(); }
    // The host's display has another size now. Pictures of the old one are gone.
    void setSource(QSize size) {
        interrupt();
        source=size;image={};surface.reset();reduced={};unseen={};typedAt=0;
        arrange();
    }
    void settleCursor() {
        const bool unseen=pictured || (away && !still->isActive());
        setCursor(owner->isStalled() || owner->menuOpen() ? QCursor(Qt::ArrowCursor) : lock->active() ? QCursor(Qt::BlankCursor) : ink ? QCursor(Qt::CrossCursor) : pan ? QCursor(Qt::OpenHandCursor) :
                  control && !beside ? (unseen ? QCursor(Qt::BlankCursor) : remote) : QCursor(Qt::ArrowCursor));
        if (underMouse()) showCursorNow(this);
    }
    void setPan(bool on) {
        dragging=false; pan=on;
        settleCursor();
        if (lock->active() && (on || ink || !control)) settleLock();
    }
    void setInk(int mode) {ink=mode;drawing=false;setPan(pan);}
    int inkMode() const {return ink;}
    // From now on this mouse is one of its own, and the host's shows beside it.
    void revokeControl() { penAway();control=false;setPan(pan);placePointer(); }
    // One pointer: where the host's is in the picture, this one stays out of sight over it.
    void pointerInPicture(bool on) { pictured=on;setPan(pan); }
    bool panning() const { return pan; }
    void resizeEvent(QResizeEvent *) override { arrange(); }
    // The mouse is back here, and with it the only pointer.
    void enterEvent(QEnterEvent *e) override { moved(e->position()); placePointer(); QWidget::enterEvent(e); }
    void showEvent(QShowEvent *) override {
        if (auto *w=window()->windowHandle(); w && !screenMoved)
            screenMoved=connect(w,&QWindow::screenChanged,this,[this]{settleColors(true);});
    }
    void setHostColors(const QColorSpace &space) {hostColors=space;settleColors(true);}
    void setColorMatching(bool on) {matchColors=on;settleColors(true);}
    // Follows the display this window is on, and asks the system again now and
    // then, since someone may choose another profile there.
    void settleColors(bool now=false) {
        const auto *screen=window()->screen();
        const auto time=micros();
        if (!now && (!matchColors || (screen==colorScreen && time-colorsAt<2000000))) return;
        colorScreen=screen;colorsAt=time;
        if (!colors.set(matchColors ? hostColors : QColorSpace(),matchColors ? screenColors(this) : QColorSpace())) return;
        matchedFrom=nullptr;reduced={};
        if (surface) {
            std::lock_guard lock(surface->guard);
            matchSurface({});
        } else matchImage();
        update();
    }
    // Each area by itself. With one clip of several pieces, Qt goes through
    // everything between them.
    template<class Draw> void inPieces(const QRegion &region,Draw draw) {
        const bool apart=region.rectCount()>1 && region.rectCount()<=12;
        for (const QRect &r:apart?region:QRegion(region.boundingRect())) {
            QPainter p(this);
            if (apart) p.setClipRect(r);
            draw(p);
        }
    }
    void paintEvent(QPaintEvent *event) override {
        {
            // The picture covers its own place. Its edge can lie between two pixels.
            auto bare=event->region();
            if (!planes && (surface || !image.isNull())) bare-=dest.adjusted(1,1,-1,-1);
#ifdef FLUX_HDR_WINDOW
            if (hdr) bare=event->region();
#endif
            QPainter p(this);
            for (const QRect &r:bare)
#ifdef FLUX_MOBILE
                p.fillRect(r,QColor(8,11,15)); // Dark in every theme, like the edge of the phone.
#else
                p.fillRect(r,ui::colors().canvas);
#endif
        }
#ifdef FLUX_HDR_WINDOW
        if (hdr) return;
#endif
        if (planes) return;
        if (colors.active() && !matched.isNull()) {
            inPieces(event->region(),[&](QPainter &p){
                drawFrame(p,matched);
                if (surface) drawGhosts(p);
            });
        } else if (surface) {
            std::lock_guard lock(surface->guard);
            inPieces(event->region(),[&](QPainter &p){
                drawFrame(p,surface->image);
                drawGhosts(p);
            });
        } else if (!image.isNull()) {
            inPieces(event->region(),[&](QPainter &p){drawFrame(p,image);});
        } else {
            QPainter p(this);
            p.setPen(ui::colors().muted);p.drawText(rect(),Qt::AlignCenter,tr("Waiting for the first frame…"));
        }
    }
    void normalize(QPointF pos,quint16 &x,quint16 &y) const {
        // By the pixels here, like the picture. A scaled monitor has more of them
        // than whole positions, and each stands for another place there.
        const auto at=pos*devicePixelRatioF()-QPointF(raster.topLeft());
        auto norm=[](double v,int size){return quint16(qBound(0,qRound(v*65535/qMax(1,size-1)),65535));};
        x=norm(at.x(),raster.width());y=norm(at.y(),raster.height());
    }
    bool locate(QPoint pos,quint16 &x,quint16 &y) const {
        if (!dest.contains(pos)) return false;
        normalize(pos,x,y);
        return true;
    }
    void mouse(Action a,QPointF pos,int code=0) {
          if (lock->active()) {
              // The lock reports motion itself. Clicks stay where the program is.
              if (a!=Action::Move) emit owner->input({a,0,0,code,true});
              return;
          }
          // A drag goes on beside the picture, to its edge or to another display.
          const int others=pressed&~(1<<code);
          const bool drag=pressed && control && !pan && !ink && (a==Action::Move || a==Action::Up || a==Action::Down);
          if (dest.isEmpty() || (!inPicture(pos) && a!=Action::Up && !drag)) return;
          if (a==Action::Down) pressed|=1<<code;
          if (a==Action::Up) pressed&=~(1<<code);
          // In pixels here, so that the last one is still on the display.
          const auto on=pos*devicePixelRatioF()-QPointF(raster.topLeft());
          if ((drag || a==Action::Down) && carry && carry(a,spot(mapToGlobal(pos)),
              {std::floor(on.x())/qMax(1,raster.width()-1),std::floor(on.y())/qMax(1,raster.height()-1)},code,drag && others)) return;
          quint16 x=0,y=0;
          normalize(pos,x,y);
          if (ink) {
              if (a==Action::Down && code==1) drawing=true;
              if (drawing && ((a==Action::Move && micros()-sent>16000) || a==Action::Down || a==Action::Up)) {
                  emit owner->ink(ink==2 && a==Action::Down?3:ink,x,y);sent=micros();
              }
              if (a==Action::Up) drawing=false;
              return;
          }
          if (!pan && control) {
              if (a==Action::Move) {
                  movedAt=micros();
                  ownPointer=QPoint(qRound(double(x)*qMax(0,source.width()-1)/65535),qRound(double(y)*qMax(0,source.height()-1)/65535));
              }
              else interrupt();  // A click or the wheel can move the caret.
              emit owner->input({a,x,y,code});
          }
    }
    // A button goes up as it went down, whatever was chosen meanwhile.
    int button(QMouseEvent *e,bool down) {
        const int code=plainButton(e);
        if (down) return sentAs[e->button()]=control && !pan && !ink ? feel.button(code) : code;
        return sentAs.take(e->button());
    }
    int plainButton(QMouseEvent *e) const {
        switch (e->button()) {
        case Qt::LeftButton: return 1;
        case Qt::RightButton: return 2;
        case Qt::MiddleButton: return 3;
        // Earlier hosts know only the first three.
        case Qt::BackButton: return owner->allowed()&FreePointer ? 4 : 0;
        case Qt::ForwardButton: return owner->allowed()&FreePointer ? 5 : 0;
        default: return 0;
        }
    }
    void penAway() {
        if (!(pen.flags&PenState::Near)) return;
        pen={};
        emit owner->input({Action::Pen,penX,penY});
    }
    // Pressure, tilt and the eraser reach drawing programs on the other
    // computer. If it cannot take them, Qt makes this an ordinary mouse.
    void tabletEvent(QTabletEvent *e) override {
        if (!control || pan || ink || lock->active() || !(owner->allowed()&PenInput)) {e->ignore();return;}
        e->accept();
        const bool down=e->type()==QEvent::TabletPress || (e->type()==QEvent::TabletMove && (e->buttons()&Qt::LeftButton));
        const auto at=e->position().toPoint();
        if (!dest.contains(at) && !down && !(pen.flags&PenState::Touching)) return penAway();
        if (e->type()==QEvent::TabletPress) {owner->setFocus();interrupt();}
        normalize(e->position(),penX,penY);
        const auto tilt=[](double v){return qint8(qBound(-90,qRound(v),90));};
        pen={quint8(PenState::Near|(down?PenState::Touching:0)|(e->buttons()&Qt::RightButton?PenState::Barrel:0)|
                    (e->pointerType()==QPointingDevice::PointerType::Eraser?PenState::Eraser:0)),
             quint16(down?qBound(1,qRound(e->pressure()*65535),65535):0),quint16(((qRound(e->rotation())%360)+360)%360),
             tilt(e->xTilt()),tilt(e->yTilt())};
        Input event{Action::Pen,penX,penY};
        event.pen=pen;
        emit owner->input(event);
    }
    bool eventFilter(QObject *object,QEvent *event) override {
        // Only the application hears that the pen left the tablet.
        if (event->type()==QEvent::TabletLeaveProximity) penAway();
        return QWidget::eventFilter(object,event);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        byTouch=false;
        if (dragging) {offset+=e->pos()-anchor;anchor=e->pos();arrange();return;}
        if (!e->buttons() && std::exchange(pressed,0) && carry) carry(Action::Release,{},{},0,false); // The release went elsewhere.
        moved(e->position());
        mouse(Action::Move,e->position());
#ifndef FLUX_MOBILE
        if (!lock->active()) ScreenMap::here().moved(owner,spot(e->globalPosition()),e->buttons());
#endif
    }
    void leaveEvent(QEvent *e) override {
#ifndef FLUX_MOBILE
        ScreenMap::here().stay();
#endif
        QWidget::leaveEvent(e);
    }
    // The whole position that a finer one is in. Rounding would leave the monitor
    // at its last pixels.
    static QPoint spot(QPointF at) {return {qFloor(at.x()),qFloor(at.y())};}
    void mousePressEvent(QMouseEvent *e) override {
        owner->setFocus();
#ifndef FLUX_MOBILE
        ScreenMap::here().stay();
#endif
        settleLock();
        if (!ink && pan && e->button()==Qt::LeftButton) {
            dragging=true; anchor=e->pos();setCursor(Qt::ClosedHandCursor);return;
        }
        moved(e->position());
        if (const int which=button(e,true)) mouse(Action::Down,e->position(),which);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override { mousePressEvent(e); }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (dragging && e->button()==Qt::LeftButton) {setPan(true);return;}
        if (const int which=button(e,false)) mouse(Action::Up,e->position(),which);
    }
    void wheelEvent(QWheelEvent *e) override {
        auto turn=e->angleDelta();
        // Qt turns the wheel sideways with Alt down. The other computer decides about that itself.
        if (e->modifiers()&Qt::AltModifier && !turn.y()) turn=turn.transposed();
        if (control && !pan && !ink && !turn.isNull()) {
            const bool whole=owner->wholeNotches();
            turn={feel.turn(turn.x(),restX,whole),feel.turn(turn.y(),restY,whole)};
            if (turn.isNull()) return; // Too little yet.
        }
        if (turn.y() || !turn.x()) mouse(Action::Scroll,e->position(),turn.y());
        if (turn.x() && (owner->allowed()&SmartKeys)) mouse(Action::Pan,e->position(),turn.x());
    }
    // Touch screens. The gestures are in touch.cpp.
    bool event(QEvent *e) override {
        if (!touch || !touch->handle(e)) return QWidget::event(e);
        if (e->type()==QEvent::TouchBegin) {owner->setFocus();interrupt();}
        return true;
    }
    Use touchUse() const override {return ink ? Use::Mark : pan || !control ? Use::Look : Use::Control;}
    QRectF picture() const override {
        const auto dpr=devicePixelRatioF();
        return {raster.x()/dpr,raster.y()/dpr,raster.width()/dpr,raster.height()/dpr};
    }
    std::optional<QPointF> remotePointer() const override {
        if (cursor.x()<0 || source.isEmpty()) return {};
        const auto r=picture();
        return QPointF(r.x()+(cursor.x()+.5)*r.width()/source.width(),r.y()+(cursor.y()+.5)*r.height()/source.height());
    }
    void showPointer(QPointF at) override {
        const auto r=picture();
        if (r.isEmpty()) return;
        cursor=QPoint(int((at.x()-r.x())*source.width()/r.width()),int((at.y()-r.y())*source.height()/r.height()));
        byTouch=true;landed->start();
        placePointer();
    }
    void input(Action action,QPointF at,int button) override {mouse(action,at,button);}
    void zoomView(QPointF from,QPointF to,double factor) override {
        const auto before=picture();
        if (before.isEmpty()) return;
        const QPointF part((from.x()-before.x())/before.width(),(from.y()-before.y())/before.height());
        zoom=qBound(1.,zoom*factor,8.);
        arrange();
        const auto after=picture();
        offset+=to-QPointF(after.x()+part.x()*after.width(),after.y()+part.y()*after.height());
        arrange();
    }
};
Viewer::Viewer(int id,const Config &cfg,int sessionNumber)
    : index(id),count(int(cfg.screens.size())),session(sessionNumber),fps(cfg.fps),requested(cfg.fps) {
    using ui::Icon;
    setAttribute(Qt::WA_DeleteOnClose);
    sample.control=cfg.control;sample.resolution=cfg.screens[index].pixels;
    textSupported=cfg.unicodeInput;
    keyboardHost=cfg.keyboardHost;
    securityKeys=cfg.securityKeys;
    setMinimumSize(340,224);setFocusPolicy(Qt::StrongFocus);
    canvas=new Canvas(this,sample.resolution,sample.control);
    // A Mac shows its own pointer in what it captures until it sends the shape.
    // Others always send it, and where it is.
    canvas->pointerInPicture(keyboardHost==KeyboardHost::Apple);
    panel=new Performance(this);
    controls=new SessionMenu(this,canvas);
    connect(controls,&SessionMenu::opened,this,[this]{releaseKeys();updateMenu();});
    connect(controls,&SessionMenu::toggled,this,[this]{canvas->settleLock();canvas->settleCursor();});
#ifdef FLUX_MOBILE
    if (cfg.control) {
        auto *quick=new QuickKeys(cfg.keyboardHost,cfg.securityKeys,cfg.unicodeInput);
        controls->addPanel(quick);
        connect(quick,&QuickKeys::chord,this,[this](const QList<int> &chord){
            controls->dismiss();
            if (!sample.control) return;
            for (int key:chord) emit input({Action::KeyDown,0,0,key});
            for (auto it=chord.crbegin();it!=chord.crend();++it) emit input({Action::KeyUp,0,0,*it});
        });
        connect(quick,&QuickKeys::text,this,[this](const QString &text){controls->dismiss();if (touchBar) touchBar->type(text);});
        connect(quick,&QuickKeys::writing,controls,&SessionMenu::dismiss);
        connect(quick,&QuickKeys::securityRequested,this,[this]{controls->dismiss();windowsSecurity();});
        auto *board=controls->addTile("keyboard",tr("Keyboard"),[](const ui::Colors &c){return ui::symbol(Icon::Keyboard,24,c.ink);});
        auto *write=controls->addTile("write",tr("Write text"),[](const ui::Colors &c){return phoneSymbol(PhoneIcon::Write,24,c.ink);});
        connect(board,&QPushButton::clicked,this,[this]{
            controls->dismiss();
            if (!touchBar) return;
            touchBar->show();QSettings().setValue("touchKeys",true);
            touchBar->setKeyboard(true);
        });
        connect(write,&QPushButton::clicked,quick,&QuickKeys::compose);
        for (QWidget *w:{static_cast<QWidget *>(quick),static_cast<QWidget *>(board),static_cast<QWidget *>(write)}) connect(this,&Viewer::controlLost,w,&QWidget::hide);
    }
    controls->addMenu("sessions",tr("Options"),Icon::Settings,[this](QMenu *sessions){
#else
    controls->addMenu("sessions",tr("Sessions"),Icon::Window,[this](QMenu *sessions){
#endif
        sessions->clear();emit sessionsRequested(sessions);
        if (sessions->isEmpty()) sessions->addAction(tr("Session %1").arg(session))->setEnabled(false);
    });
    phone=controls->addMenu("phone",tr("Phone"),Icon::Phone);
    phone->parentWidget()->hide(); // Until the host says that it is one.
    displayMenu=controls->addMenu("displays",tr("Displays"),Icon::MonitorPair,[this](QMenu *){
        listMonitors();emit displaysRequested();
    });
#ifdef FLUX_MOBILE
    connect(controls->addButton("tools",tr("Clipboard, files and messages"),Icon::Clipboard),&QPushButton::clicked,this,&Viewer::toolsRequested);
#endif
    files=controls->addButton("sendFile",tr("File sharing off"),Icon::Folder,Shortcuts::Files);
    setFileAction({});
    connect(files,&QPushButton::clicked,this,&Viewer::fileRequested);
#ifndef FLUX_MOBILE
    code=controls->addButton("code",tr("Shared code"),Icon::Code,Shortcuts::Code);
    connect(code,&QPushButton::clicked,this,&Viewer::codeRequested);
#endif
    virtualAction=new QAction(this);
    virtualAction->setObjectName("virtualScreen");
    setVirtualAction(tr("Virtual screen unavailable"),false);
    connect(virtualAction,&QAction::triggered,this,[this]{
        // A host that knows only one screen uses the same entry to remove it.
        if (virtualAction->text()==tr("Remove virtual screen")) emit virtualScreenRemoval(-1);
        else emit virtualScreenRequested(nullptr);
    });
    setDisplays(cfg);
    full=controls->addButton("fullscreen",tr("Full screen"),Icon::Full,Shortcuts::FullScreen);
    connect(full,&QPushButton::clicked,this,&Viewer::toggle);
#ifdef FLUX_MOBILE
    full->hide(); // A phone shows nothing else anyway.
#endif
    if (cfg.audio) {
        sound=controls->addButton("mute",tr("Mute audio"),Icon::Audio);
        setMuted(false);
        connect(sound,&QPushButton::clicked,this,[this]{emit muted(!audioMuted);});
    }
    if (cfg.hostMic || cfg.viewerMic) {
        micMenu=controls->addMenu("microphones",tr("Microphone"),Icon::Microphone,
            [this,send=cfg.viewerMic,listen=cfg.hostMic](QMenu *menu) {
                fillMicMenu(menu,microphones,false,send,listen,[this](MicSelection next){
                    emit microphoneRequested(next);
                });
            });
    }
    camMenu=controls->addMenu("camera",tr("Camera"),Icon::Camera,[this](QMenu *menu){emit webcamMenu(menu);});
    camMenu->setToolTipsVisible(true);
    camMenu->parentWidget()->hide(); // Until the host offers it.
    auto badge=[this](QString id,QString text) {
        auto *b=new QPushButton(text,this);b->setObjectName(id);b->hide();
        b->setFocusPolicy(Qt::NoFocus);b->setCursor(Qt::PointingHandCursor);
        return b;
    };
    inputBadge=badge("mirrorBadge","");micBadge=badge("micBadge",tr("Mic on  ·  Stop"));
    camBadge=badge("camBadge",tr("Camera on  ·  Stop"));
    connect(camBadge,&QPushButton::clicked,this,&Viewer::webcamStopped);
    // Only says who else uses this display. Using it takes it over.
    userBadge=badge("userBadge","");userBadge->setAttribute(Qt::WA_TransparentForMouseEvents);
    connect(inputBadge,&QPushButton::clicked,this,&Viewer::stopMirroring);
    connect(micBadge,&QPushButton::clicked,this,[this]{
        auto next=microphones;next.send=false;emit microphoneRequested(next);
    });
    if (auto *touch=canvas->touchControl(); touch && cfg.control) {
        // Phones have no keys of their own. Touch screens on desktops usually do.
#if defined(Q_OS_IOS) || defined(Q_OS_ANDROID)
        constexpr bool usual=true;
#else
        constexpr bool usual=false;
#endif
        touchBar=new TouchBar(this,cfg.keyboardHost,cfg.securityKeys,cfg.unicodeInput);
        touchBar->setVisible(QSettings().value("touchKeys",usual).toBool());
        touchBar->setMode(touch->mode());
        connect(touch,&TouchControl::modeChanged,touchBar,&TouchBar::setMode);
        connect(touchBar,&TouchBar::modeToggled,touch,[touch](int mode){touch->setMode(TouchControl::Mode(mode));});
        connect(touchBar,&TouchBar::input,this,[this](Input e){if (sample.control) emit input(e);});
        // Held keys of the bar let go after the next key, wherever it came from.
        connect(this,&Viewer::input,touchBar,&TouchBar::sent,Qt::QueuedConnection);
        connect(touchBar,&TouchBar::securityRequested,this,&Viewer::windowsSecurity);
        connect(touchBar,&TouchBar::keyboardToggled,this,&Viewer::touchKeyboard);
#ifdef FLUX_MOBILE
        connect(touchBar,&TouchBar::placed,this,[this]{layoutParts();});
        connect(touchBar,&TouchBar::modeToggled,this,[this](int mode){
            toast(this,mode==TouchControl::Trackpad?tr("One finger moves the pointer"):tr("A tap clicks where you touch"));
        });
#endif
    }
    auto *scales=controls->addMenu("zoom",tr("Video settings"),Icon::Fit);
    auto *group=new QActionGroup(scales);
    auto *pan=new QAction(tr("Drag to pan"),scales);pan->setObjectName("pan");
    pan->setCheckable(true);pan->setEnabled(false);
    for (int i=0;i<3;++i) {
        auto *a=scales->addAction(QStringList{tr("Fit entire display"),tr("Fill window"),tr("Actual pixels  ·  1:1")}[i]);
        a->setObjectName(QString("scale%1").arg(i));group->addAction(a);a->setCheckable(true);a->setChecked(!i);
        connect(a,&QAction::triggered,this,[this,i,pan]{
            canvas->setScale(i);pan->setEnabled(i!=0);
            if (!i) pan->setChecked(false);
        });
    }
    scales->addSeparator();scales->addAction(pan);
    connect(pan,&QAction::toggled,this,[this](bool on){releaseKeys();canvas->setPan(on);});
    instant=QSettings().value("instantTyping",true).toBool();
    holdMouse=QSettings().value("holdMouse",true).toBool();
    if (cfg.liveControls) {
        rate=controls->addMenu("rate",tr("Frame rate  ·  %1 fps").arg(fps),Icon::Motion);
        auto *limits=new QActionGroup(rate);
        for (int n : {cfg.fps,90,60,30,15}) {
            if (n>cfg.fps || (n==cfg.fps && !limits->actions().isEmpty())) continue;
            auto *a=rate->addAction(tr("%1 fps").arg(n)+(n==cfg.fps ? "    "+tr("Host limit") : QString()));
            limits->addAction(a);a->setCheckable(true);a->setChecked(n==fps);a->setObjectName(QString("fps%1").arg(n));
            connect(a,&QAction::triggered,this,[this,n]{fps=n;rate->setTitle(tr("Frame rate  ·  %1 fps").arg(n));updateRate();emit rateChosen(n);});
        }
    }
    picture=controls->addMenu("picture",tr("Picture"),Icon::Monitor,[this](QMenu *){fillPicture();});
    picture->parentWidget()->hide();
    metrics=controls->addButton("stats",tr("Performance"),Icon::Stats,Shortcuts::Statistics);
    metrics->setCheckable(true);metrics->setAccessibleName(tr("Stream statistics"));
    connect(metrics,&QPushButton::toggled,this,[this](bool on){
        panel->setVisible(on);layoutParts();
        if (on) panel->showSample(sample);
    });
#ifndef FLUX_MOBILE
    controls->addHideButton(); // The keys that bring it back are not on a phone.
#endif
    auto *disconnectButton=controls->addButton("disconnect",tr("Disconnect"),Icon::Exit);
    disconnectButton->setAccessibleName(tr("Disconnect all displays in this session"));
    connect(disconnectButton,&QPushButton::clicked,this,&Viewer::ended);
    updateTitle();
    meter=new QTimer(this);connect(meter,&QTimer::timeout,this,&Viewer::refreshStats);
    clock.start();
    auto screens=QApplication::screens();
    if (screens.isEmpty()) return;
    auto *monitor=screens[index%screens.size()];
    auto area=monitor->availableGeometry();
    auto initial=sample.resolution.scaled(area.size()*0.84,Qt::KeepAspectRatio);
    if (cfg.compactStart) {
        // Prefer one physical pixel per source pixel when the display fits.
        // Otherwise use more of the available desktop for legible small text.
        auto native=sample.resolution/monitor->devicePixelRatio();
        auto room=area.size()*0.94;
        if (native.width()>room.width() || native.height()>room.height())
            initial=sample.resolution.scaled(room,Qt::KeepAspectRatio);
        else if (native.width()>=minimumWidth() && native.height()>=minimumHeight()) initial=native;
    }
    resize(initial);
    move(area.center()-rect().center()+QPoint(24,24)*int(index/screens.size()));
}
void Viewer::updateTitle() {
    QString title=tr("FluxDesk  /  Session %1  /  %2  ·  %3 × %4  ·  %5").arg(session).arg(config.displayName(index))
        .arg(sample.resolution.width()).arg(sample.resolution.height()).arg(sample.control?tr("Remote control"):tr("View only"));
    if (mirrored) title+=tr("  ·  Input to %1 sessions").arg(mirrored);
    if (microphones.send) title+=tr("  ·  Mic on");
    if (!camBadge->isHidden()) title+=tr("  ·  Camera on");
    setWindowTitle(title);
    updateMenu();
}
void Viewer::setVirtualAction(const QString &text,bool enabled) {
    virtualAction->setText(text);
    virtualAction->setEnabled(enabled);
#ifdef FLUX_MOBILE
    virtualAction->setVisible(enabled);
#endif
    virtualAction->setIcon(ui::glyph(text==tr("Remove virtual screen") ? ui::Icon::Minus : ui::Icon::Plus,ui::Tone::Accent));
}
Viewer::~Viewer() {ui::silenceDialogs(this);SystemKeys::give(this);}
static QString modeName(Mode mode) {
    return mode==Mode::Motion?tr("Smooth"):mode==Mode::Studio?tr("Fine detail"):mode==Mode::Exact?tr("Exact colors"):tr("Balanced");
}
void Viewer::setPicture(const PictureOffer &offer) {
    pictures=offer;
    if (!offer.modes) picture->close();
    picture->parentWidget()->setVisible(offer.modes);
    if (offer.modes) picture->setTitle(tr("Picture  ·  %1").arg(modeName(offer.now.mode)));
}
void Viewer::setRate(int perSecond) {
    if (!rate) return;
    for (auto *a:rate->actions()) if (a->objectName()==QString("fps%1").arg(perSecond)) return a->trigger();
}
// The host never sends more than it would by itself, so only less is here.
void Viewer::fillPicture() {
    picture->clear();
    const auto now=pictures.now;
    const auto choose=[this](PictureChoiceNow next){emit pictureChosen(pictures.within(next));};
    QActionGroup *one=nullptr; // Of each kind, which a phone shows with a mark and not with switches.
    const auto head=[&](const QString &text){auto *a=picture->addAction(text);a->setEnabled(false);one=new QActionGroup(a);};
    const auto entry=[&](const QString &text,const QString &name,bool on,PictureChoiceNow next) {
        auto *a=one->addAction(picture->addAction(text));a->setObjectName(name);a->setCheckable(true);a->setChecked(on);
        connect(a,&QAction::triggered,this,[choose,next]{choose(next);});
    };
    head(tr("What matters most?"));
    for (const auto mode:{Mode::Weave,Mode::Motion,Mode::Studio,Mode::Exact}) if (pictures.offers(mode)) {
        auto next=now;next.mode=mode;
        entry(modeName(mode),QString("mode%1").arg(int(mode)),mode==now.mode,next);
    }
    picture->addSeparator();head(tr("Picture size"));
    for (int height:{0,2160,1440,1080,720,540}) if (!pictures.height || (height && height<=pictures.height)) {
        auto next=now;next.height=height;
        entry((height?QString("%1p").arg(height):tr("Full size"))+(height==pictures.height?"    "+tr("Host limit"):QString()),QString("height%1").arg(height),height==now.height,next);
    }
    if (now.mode==Mode::Exact) return; // Nothing limits it.
    picture->addSeparator();head(tr("Speed limit for each screen"));
    QList<int> speeds{pictures.mbps};
    for (int n:{100,50,30,20,10,5,2}) if (n<pictures.mbps) speeds.append(n);
    if (!speeds.contains(now.mbps)) speeds.append(now.mbps);
    for (int n:speeds) {
        auto next=now;next.mbps=n;
        entry(tr("%1 Mbps").arg(n)+(n==pictures.mbps?"    "+tr("Host limit"):QString()),QString("mbps%1").arg(n),n==now.mbps,next);
    }
}
// What someone who holds the phone does with its edges and its side buttons.
void Viewer::setPhone(const PhoneState &state) {
    using ui::Icon;
    phone->clear();
    const QList<std::tuple<PhoneAct,QString,Icon,QString>> buttons{
        {PhoneAct::Back,tr("Back"),Icon::Arrow,tr("Right mouse button")},{PhoneAct::Home,tr("Home screen"),Icon::Home,tr("Middle mouse button")},
        {PhoneAct::Recents,tr("Recent apps"),Icon::Window,{}},{PhoneAct::Notifications,tr("Notifications"),Icon::Alert,{}},
        {PhoneAct::VolumeUp,tr("Louder"),Icon::Audio,{}},{PhoneAct::VolumeDown,tr("Quieter"),Icon::Muted,{}},{PhoneAct::Lock,tr("Lock the phone"),Icon::Lock,{}}};
    for (const auto &[act,text,icon,hint]:buttons) {
        if (!sample.control || !(state.acts&phoneBit(act))) continue;
        auto *a=phone->addAction(ui::glyph(icon),text,this,[this,act=act]{emit phonePressed(act);});
        a->setObjectName(QString("phone%1").arg(int(act)));a->setToolTip(hint.isEmpty()?text:hint);
    }
    phone->setToolTipsVisible(true);
    phone->parentWidget()->setVisible(!phone->isEmpty());
    // A finger there is a finger here, wherever the choice for computers stands.
    if (auto *touch=canvas->touchControl()) touch->setPlain(abilities&PhoneHost);
    if (touchBar && (abilities&PhoneHost)) touchBar->dropModes();
}
void Viewer::setAbilities(Abilities allowed) {
    if (abilities==allowed) return;
    abilities=allowed;
    setDisplays(Config(config));
    // Its shape is on the way. Until then an arrow is better than nothing.
    if (allowed&HostPointer) canvas->pointerInPicture(false);
    canvas->settleLock();
    sendLocks();
}
void Viewer::setDisplays(const Config &cfg) {
    using ui::Icon;
    config=cfg;
    count=int(cfg.screens.size());
    auto *menu=displayMenu;
    menu->close();
    delete monitors;
    delete visibility;
    delete std::exchange(virtualList,nullptr);
    visibility=nullptr;
    menu->clear();
    menu->addAction(virtualAction);
    if (abilities&ScreenWishes) {
        auto *fits=menu->addAction(tr("New virtual screens fit your monitor"));
        fits->setObjectName("fittingScreens");fits->setCheckable(true);
        fits->setChecked(QSettings().value("fittingScreens",true).toBool());
        fits->setToolTip(tr("Otherwise they have 1920 × 1080 pixels, which is less work for a slow computer."));
        connect(fits,&QAction::triggered,this,[](bool on){QSettings().setValue("fittingScreens",on);});
    }
    if (abilities&ManyScreens) {
        QList<int> extras;
        for (int i=0;i<count;++i) if (cfg.screens[i].virtualScreen && !cfg.screens[i].removed) extras.append(i);
        const auto remove=[&](QMenu *to,const QString &text,int id,bool here){
            auto *action=to->addAction(ui::glyph(Icon::Minus,ui::Tone::Accent),text,this,[this,id]{emit virtualScreenRemoval(id);});
            action->setObjectName(here?QString("removeScreen"):QString("removeScreen%1").arg(id+1));
        };
        // The window of a virtual screen removes that one.
        if (extras.contains(index)) remove(menu,tr("Remove this virtual screen"),index,true);
        else if (extras.size()==1) remove(menu,tr("Remove virtual screen"),extras.first(),true);
        if (extras.size()>1) {
            virtualList=menu->addMenu(tr("Remove a virtual screen"));
            virtualList->setObjectName("removeScreens");
            for (int id:extras) remove(virtualList,cfg.displayName(id),id,false);
        }
    }
    if (arrangeable && sample.control) {
        auto *action=menu->addAction(ui::glyph(Icon::MonitorPair),tr("Arrange displays…"),this,&Viewer::arrangeRequested);
        action->setObjectName("arrangeDisplays");
        action->setToolTip(tr("Say where the displays of the other computer are beside each other, and which is the main one."));
    }
    fillModes(menu);
    monitors=menu->addMenu(ui::glyph(Icon::Window),tr("Move this window to"));
    monitors->setObjectName("monitorMenu");
#ifndef FLUX_MOBILE
    // The menu goes along, so it has to be closed first.
    tabAction=menu->addAction(QString(),this,[this]{QTimer::singleShot(0,this,[this]{
        if (auto *tabs=TabWindow::of(this)) tabs->takeOut(this);
        else {TabWindow::add(this,TabWindow::Front);comeForward();}
    });});
    tabAction->setObjectName("asTab");
#endif
    if (count>1) {
        visibility=menu->addMenu(tr("Show or hide displays"));
        visibility->setObjectName("visibilityMenu");
    }
#ifdef FLUX_MOBILE
    // One display fills a phone, which has no windows to move or to put side by side.
    monitors->menuAction()->setVisible(false);
    if (visibility) visibility->menuAction()->setVisible(false);
    auto *which=new QActionGroup(monitors);
#endif
    menu->addSeparator();
    for (int i=0;i<count;++i) {
        if (cfg.screens[i].removed) continue;
        auto s=cfg.screens[i].pixels;
        QString name=QString("%1    %2 × %3").arg(cfg.displayName(i)).arg(s.width()).arg(s.height());
        if (visibility) {
            auto *toggle=visibility->addAction(name,this,[this,i]{emit layoutRequested(ToggleDisplay,i);});
            toggle->setCheckable(true);toggle->setChecked(true);toggle->setObjectName(QString("showDisplay%1").arg(i+1));
            toggle->setData(i);
        }
        if (i<9) name+="\t"+Shortcuts::text(Shortcuts::Display,i+1);
#ifdef FLUX_MOBILE
        auto *action=menu->addAction(name);
        which->addAction(action);action->setCheckable(true);action->setChecked(i==index);
#else
        auto *action=menu->addAction(count>1?tr("Focus %1").arg(name):name);
        if (i==index) action->setIcon(ui::glyph(Icon::Check,ui::Tone::Accent));
#endif
        action->setObjectName(QString("display%1").arg(i+1));
        connect(action,&QAction::triggered,this,[this,i]{emit layoutRequested(Focus,i);});
    }
    if (count>1 && (abilities&PointerPlace)) {
        auto *follow=menu->addMenu(tr("Follow there"));follow->setObjectName("followMenu");
        follow->setToolTip(tr("With one display in view, changes to the one where something happens."));
        auto *group=new QActionGroup(follow);
        const int now=QSettings().value("followDisplay",0).toInt();
        const QStringList names{tr("Nothing"),tr("The pointer"),tr("The active window")};
        for (int i=0;i<names.size();++i) {
            auto *one=follow->addAction(names[i],this,[this,i]{QSettings().setValue("followDisplay",i);emit followChanged();});
            one->setObjectName(QString("follow%1").arg(i));one->setCheckable(true);one->setChecked(i==now);group->addAction(one);
        }
    }
#ifndef FLUX_MOBILE
    if (count>1) {
        menu->addSeparator();
        menu->addAction(tr("Tile on this screen\t%1").arg(Shortcuts::text(Shortcuts::Tile)),this,[this]{emit layoutRequested(Tile,0);})->setObjectName("tile");
        menu->addAction(tr("Spread across monitors"),this,[this]{emit layoutRequested(Spread,0);})->setObjectName("spread");
        menu->addAction(tr("Show as tabs of one window"),this,[this]{emit layoutRequested(Tabs,0);})->setObjectName("asTabs");
    }
#endif
    emit described();
}
// The host's resolutions for this display. Each choice waits for the person
// there to allow it, so the menu only asks.
void Viewer::fillModes(QMenu *menu) {
    delete menu->findChild<QMenu *>("resolutionMenu",Qt::FindDirectChildrenOnly);
    if (modes.isEmpty()) return;
    auto *list=menu->addMenu(ui::glyph(ui::Icon::Fit),tr("Resolution"));
    list->setObjectName("resolutionMenu");
    list->setToolTipsVisible(true);
    auto *fit=list->addAction(tr("Match this window"),this,[this]{
        const QSize area=canvas->size()*devicePixelRatioF();
        const auto current=currentMode>=0?modes[currentMode]:DisplayMode{};
        if (const int best=closestMode(modes,area,current);best>=0) emit modeRequested(modes[best]);
    });
    fit->setObjectName("matchWindow");
    fit->setToolTip(tr("Asks the host for the resolution that fills this window without scaling."));
    if (modeChanged) list->addAction(tr("Restore original"),this,&Viewer::modeRestore)->setObjectName("restoreMode");
    list->addSeparator();
    auto *one=new QActionGroup(list);one->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    // Only the host changes the resolution. Until it does, the old one is marked.
    connect(one,&QActionGroup::triggered,this,[this,one=QPointer(one)]{
        if (!one) return; // The host changed it already.
        const auto all=one->actions();
        for (int i=0;i<all.size();++i) all[i]->setChecked(i==currentMode);
    },Qt::QueuedConnection);
    for (int i=0;i<modes.size();++i) {
        auto *item=list->addAction(describe(modes[i]),this,[this,mode=modes[i]]{emit modeRequested(mode);});
        item->setObjectName(QString("mode%1").arg(i));
        item->setCheckable(true);one->addAction(item);item->setChecked(i==currentMode);
    }
}
void Viewer::setModes(const QVector<DisplayMode> &list,int current,bool changed) {
    modes=list;currentMode=current;modeChanged=changed;
    setDisplays(Config(config));
}
void Viewer::resizeSource(QSize pixels) {
    releaseKeys();
    sample.resolution=pixels;
    canvas->setSource(pixels);
    updateTitle();
}
void Viewer::updateMenu() {
#ifdef FLUX_MOBILE
    QStringList now{sample.route};
    if (sample.fps) now.append(tr("%1 fps").arg(sample.fps));
    if (const double ms=sample.p95<0?sample.rtt:sample.p95/1000.;ms>=0) now.append(tr("%1 ms").arg(qMax(1,qRound(ms))));
    if (!sample.control) now.append(tr("View only"));
    controls->setStatus(computer.isEmpty()?tr("Connected computer"):computer,now.join(QString::fromUtf8("  ·  ")));
    return;
#endif
    controls->setStatus(tr("Session %1  /  %2  ·  %3").arg(session).arg(config.displayName(index))
        .arg(sample.control?tr("Control"):tr("View only")),sample.summary());
}
#ifdef FLUX_MOBILE
std::function<QImage()> Viewer::snapshot() const {return canvas->snapshot();}
#endif
QString Viewer::screenLabel(QScreen *s,int number) {
    auto size=s->size()*s->devicePixelRatio();
    auto name=s->model().isEmpty()?s->name():s->model();
    return tr("Monitor %1%2   ·   %3   ·   %4 × %5").arg(number)
        .arg(s==QApplication::primaryScreen()?" (primary)":"",name).arg(size.width()).arg(size.height());
}
void Viewer::listMonitors() {
    monitors->clear();
    const auto screens=QApplication::screens();
#ifndef FLUX_MOBILE
    tabAction->setText(TabWindow::of(this)?tr("Show in a window of its own"):tr("Show as a tab"));
    tabAction->setToolTip(tr("Several displays can share one window, each in a tab."));
#endif
    // With several monitors, a new virtual screen asks where its window opens.
    const bool choose=screens.size()>1 && virtualAction->isEnabled() && virtualAction->text()==tr("Add virtual screen");
    if (!choose) virtualAction->setMenu(static_cast<QMenu *>(nullptr));
    else {
        if (!virtualTargets) {
            virtualTargets=new QMenu(this);
            virtualTargets->setObjectName("virtualTargets");
        }
        virtualTargets->clear();
        virtualTargets->addSection(tr("Open the new screen on"));
        auto *automatic=virtualTargets->addAction(tr("A monitor with room"),this,[this]{emit virtualScreenRequested(nullptr);});
        automatic->setObjectName("virtualTarget0");
        automatic->setToolTip(tr("The monitor with the fewest FluxDesk windows. Open windows stay where they are."));
        for (int i=0;i<screens.size();++i) {
            QPointer<QScreen> s=screens[i];
            const int shown=windowsOn(s);
            auto label=screenLabel(s,i+1).replace("&","&&");
            if (shown) label+="   ·   "+(shown>1?tr("%1 windows").arg(shown):tr("1 window"));
            auto *target=virtualTargets->addAction(label,this,[this,s]{if (s) emit virtualScreenRequested(s);});
            target->setObjectName(QString("virtualTarget%1").arg(i+1));
        }
        virtualAction->setMenu(virtualTargets);
    }
    for (int i=0;i<screens.size();++i) {
        QPointer<QScreen> s=screens[i];
        auto *action=monitors->addAction(screenLabel(s,i+1).replace("&","&&"),this,[this,s]{moveToMonitor(s);});
        action->setObjectName(QString("monitor%1").arg(i+1));
        action->setCheckable(true);action->setChecked(screen()==s);
        connect(s,&QObject::destroyed,action,[action]{action->setEnabled(false);});
    }
}
int Viewer::windowsOn(QScreen *screen,const QList<Viewer *> &except) {
    int shown=0;
    for (auto *widget:QApplication::topLevelWidgets()) {
        auto *v=qobject_cast<Viewer *>(widget);
        if (v && v->screen()==screen && !except.contains(v) && v->isVisible() && !v->isMinimized()) ++shown;
#ifndef FLUX_MOBILE
        const auto *tabs=qobject_cast<TabWindow *>(widget);
        if (tabs && tabs->screen()==screen && tabs->isVisible() && !tabs->isMinimized() && !tabs->onlyHas(except)) ++shown;
#endif
    }
    return shown;
}
QList<QScreen *> Viewer::freeMonitors(const QList<Viewer *> &moving,QScreen *gone) {
    auto screens=QApplication::screens();
    screens.removeAll(gone);
    QHash<QScreen *,int> shown;
    for (auto *s:screens) shown[s]=windowsOn(s,moving);
    // The primary monitor comes first in the system's list, so it wins a tie.
    std::stable_sort(screens.begin(),screens.end(),[&](QScreen *a,QScreen *b){return shown[a]<shown[b];});
    return screens;
}
void Viewer::openOn(QScreen *s,bool fullScreen) {
#ifndef FLUX_MOBILE
    if (tabbed) return TabWindow::openOn(this,s,fullScreen);
#endif
    if (!s || !QApplication::screens().contains(s)) {
        if (s) qCDebug(lcSession)<<"The monitor chosen for display"<<index+1<<"is gone. Its window opens where the system puts it.";
        if (fullScreen) showFullScreen();else show();
        return;
    }
    moveToMonitor(s);
    if (fullScreen) showFullScreen();
}
WindowPlace Viewer::place() const {
#ifndef FLUX_MOBILE
    if (tabbed) return TabWindow::placeOf(this);
#endif
    WindowPlace p{normalGeometry(),!isHidden() && !isMinimized(),isFullScreen(),isMaximized(),false,{}};
    if (!p.area.isValid()) p.area=geometry();
    return p;
}
WindowPlace Viewer::home() const {
    if (tabbed) return place();
    const auto now=place();
    if (!awaited || now.area!=stand.area || now.full!=stand.full || now.maximized!=stand.maximized) return now;
    auto back=*awaited;
    back.shown=now.shown;
    return back;
}
void Viewer::restore(const WindowPlace &p) {
    awaited.reset();
#ifndef FLUX_MOBILE
    if (p.tab>=0) return TabWindow::restore(this,p);
    TabWindow::release(this);
#endif
    const auto screens=QApplication::screens();
    const bool there=std::any_of(screens.begin(),screens.end(),[&](QScreen *s){return s->geometry().contains(p.area.center());});
    setWindowState(Qt::WindowNoState);
    if (there) setGeometry(p.area);
    else if (auto *other=freeMonitors({this}).value(0)) {
        const auto room=other->availableGeometry();
        auto area=QRect(QPoint(),p.area.size().boundedTo(room.size()*0.9));
        area.moveCenter(room.center());
        setScreen(other);setGeometry(area);
    }
    if (p.full) showFullScreen();
    else if (p.maximized) showMaximized();
    else showNormal();
    if (!p.shown) hide();
    if (!there) {awaited=p;stand=place();}
}
void Viewer::leaveMonitor(QScreen *gone) {
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this)) return tabs->leaveMonitor(gone);
#endif
    if (screen()!=gone || isHidden() || isMinimized()) return;
    // The first place counts if one monitor after the other goes.
    if (!awaited) awaited=place();
    moveToMonitor(freeMonitors({this},gone).value(0,QApplication::primaryScreen()));
    stand=place();
}
void Viewer::lookForMonitor() {
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this)) return tabs->lookForMonitor();
#endif
    if (!awaited) return;
    const auto now=place();
    if (now.area!=stand.area || now.full!=stand.full || now.maximized!=stand.maximized) return awaited.reset();
    const auto screens=QApplication::screens();
    if (std::none_of(screens.begin(),screens.end(),[this](QScreen *s){return s->geometry().contains(awaited->area.center());})) return;
    auto back=*awaited;
    back.shown=now.shown;
    restore(back);
}
void Viewer::moveToMonitor(QScreen *s) {
    if (!s || !QApplication::screens().contains(s)) {
        if (s) qCDebug(lcSession)<<"The window of display"<<index+1<<"stays where it is. The monitor it should move to is gone.";
        return;
    }
    releaseKeys();
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this)) return tabs->moveToMonitor(s);
#endif
    const bool fullScreen=isFullScreen(),maximized=isMaximized();
    const auto area=s->availableGeometry();
    setWindowState(Qt::WindowNoState);
    setScreen(s);
    auto bounds=QRect(QPoint(),size().boundedTo(area.size()*0.9));
    bounds.moveCenter(area.center());
    setGeometry(bounds);
    // Windows can open a new window on another monitor than it was asked for.
    // Once it exists, it goes where it is told.
    winId();
    if (geometry()!=bounds) setGeometry(bounds);
    if (fullScreen) showFullScreen();
    else if (maximized) showMaximized();
    else showNormal();
    raise();activateWindow();setFocus();
}
void Viewer::setVisibleDisplays(const QList<int> &ids) {
    if (!visibility) return;
    for (auto *action:visibility->actions()) {
        const bool shown=ids.contains(action->data().toInt());
        action->setChecked(shown);
        action->setEnabled(ids.size()>1 || !shown);
    }
}
bool Viewer::locate(QPoint point,quint16 &x,quint16 &y) const {
    return canvas->locate(canvas->mapFrom(this,point),x,y);
}
void Viewer::approach(QPoint point,quint16 &x,quint16 &y) const {
    canvas->normalize(canvas->mapFrom(this,point),x,y);
}
void Viewer::setCarry(Carry carry) {canvas->carry=std::move(carry);}
void Viewer::setArrangeable(bool on) {
    if (std::exchange(arrangeable,on)!=on) setDisplays(Config(config));
}
void Viewer::setCode(bool offered,bool news) {
#ifdef FLUX_MOBILE
    Q_UNUSED(offered) Q_UNUSED(news) // Phones have no window for shared code yet.
#else
    code->setEnabled(offered);
    code->setToolTip(offered?QString():tr("Your workspace keeps shared code off."));
    code->setAccessibleDescription(code->toolTip());
    controls->setNews("code",offered && news);
#endif
}
void Viewer::setFileAction(const QString &action) {
    files->setEnabled(!action.isEmpty());
    files->setText(action.isEmpty()?tr("File sharing off"):action);
    files->setToolTip(action.isEmpty()?tr("The host can enable File sharing in Share before connecting."):
                     tr("Open Files for this session (%1)").arg(Shortcuts::text(Shortcuts::Files)));
    files->setAccessibleDescription(files->toolTip());
}
void Viewer::setMirrored(int peers) {
    if (mirrored==peers) return;
    keys.clear();mirrored=peers;
    inputBadge->setText(tr("Input × %1  ·  Stop").arg(peers));
    inputBadge->setVisible(peers>1);
    updateTitle();layoutParts();
}
void Viewer::setMicrophones(MicSelection state,bool revoked) {
    microphones=std::move(state);
    if (micMenu) {
        micMenu->setTitle(microphones.send ? tr("Microphone  ·  Sending") :
                          microphones.listen ? tr("Microphone  ·  Receiving") : tr("Microphone"));
        if (revoked) {
            micMenu->close();
            micMenu->parentWidget()->setEnabled(false);micMenu->setTitle(tr("Microphone  ·  Revoked"));
        }
    }
    micBadge->setVisible(microphones.send);
    updateTitle();layoutParts();
    emit described();
}
void Viewer::setWebcam(bool offered,bool on,bool live) {
    if (!offered) camMenu->close();
    camMenu->parentWidget()->setVisible(offered);
    camMenu->setTitle(live?tr("Camera  ·  In use"):on?tr("Camera  ·  Ready"):tr("Camera"));
    camBadge->setVisible(live);
    updateTitle();layoutParts();
    emit described();
}
void Viewer::arrange(const QList<Viewer *> &windows,Viewer *origin,Layout layout,int target,QScreen *screen,bool quietly) {
    if (!origin || windows.isEmpty() || target<0 || target>=windows.size()) return;
    if (layout==ToggleDisplay) {
        auto *selected=windows[target];
        const auto shown=[](const Viewer *w){return w->isOpen() && !w->window()->isMinimized();};
        if (!shown(selected)) selected->comeForward();
        else {
            for (auto *w:windows) if (w!=selected && shown(w)) {
                selected->putAway();
                if (selected==origin) w->comeForward();
                break;
            }
        }
        return;
    }
#ifndef FLUX_MOBILE
    if (layout==Tabs) {
        TabWindow::add(origin,TabWindow::Front);
        for (auto *w:windows) if (w!=origin) TabWindow::add(w,TabWindow::Behind);
        TabWindow::of(origin)->sort(windows);
        return origin->comeForward();
    }
#endif
    if (layout==Focus) {
        auto *selected=windows[target];
        // Tabs are one behind the other already, and a window beside them stays.
        if (selected->tabbed && quietly) {
#ifndef FLUX_MOBILE
            TabWindow::turnTo(selected);
#endif
            return;
        }
        if (!quietly && (selected->tabbed || origin->tabbed)) return selected->comeForward();
        selected->setAttribute(Qt::WA_ShowWithoutActivating,quietly);
        if (selected!=origin && !origin->tabbed) {
            const auto bounds=origin->geometry();
            const bool full=origin->isFullScreen();
            selected->setWindowState(Qt::WindowNoState);
            selected->setGeometry(bounds);
            if (full) selected->showFullScreen();
            else selected->showNormal();
        } else selected->show();
        for (auto *w:windows) if (w!=selected && !w->tabbed) w->hide();
        selected->setAttribute(Qt::WA_ShowWithoutActivating,false);
        if (!quietly) {selected->raise();selected->activateWindow();selected->setFocus();}
        return;
    }
    // Spreading starts on the monitors that other windows leave free, so that
    // one session's windows do not land on another's.
    auto monitors=layout==Spread?freeMonitors(windows):QApplication::screens();
    if (monitors.isEmpty()) return;
    if (layout==Tile) monitors={screen && monitors.contains(screen)?screen:origin->screen()};
#ifndef FLUX_MOBILE
    // To be seen at the same time, each needs a window of its own.
    for (auto *w:windows) TabWindow::release(w);
#endif
    const int total=int(windows.size()),places=int(monitors.size());
    for (int i=0;i<total;++i) {
        auto *w=windows[i];
        auto *screen=monitors[i%places];
        const int n=(total+places-1-i%places)/places,cell=i/places;
        QRect area=screen->availableGeometry();
        int cols=int(std::ceil(std::sqrt(double(n))));
        if (area.height()>area.width()) cols=(n+cols-1)/cols;
        int rows=(n+cols-1)/cols;
        int col=cell%cols,row=cell/cols;
        const int across=qMin(cols,n-row*cols);
        int left=area.left()+area.width()*col/across;
        int top=area.top()+area.height()*row/rows;
        int width=area.width()/across;
        QRect slot(left,top,width,area.height()/rows);
        w->setWindowState(Qt::WindowNoState);w->setScreen(screen);w->showNormal();
        auto frame=w->frameGeometry(),body=w->geometry();
        QMargins trim(body.left()-frame.left(),body.top()-frame.top(),frame.right()-body.right(),frame.bottom()-body.bottom());
        const auto tile=slot.marginsRemoved(trim).adjusted(3,3,-3,-3);
        w->setMinimumSize(QSize(340,224).boundedTo(tile.size()).expandedTo({164,90}));
        w->setGeometry(tile);
        w->raise();
#ifndef FLUX_MOBILE
        ScreenMap::here().raised(w);
#endif
    }
    origin->activateWindow();origin->setFocus();
}
void Viewer::layoutParts() {
    full->setText(window()->isFullScreen()?tr("Exit full screen"):tr("Full screen"));
    static const QIcon windowIcon=ui::glyph(ui::Icon::Window),expandIcon=ui::glyph(ui::Icon::Full);
    full->setIcon(window()->isFullScreen()?windowIcon:expandIcon);
#ifdef FLUX_MOBILE
    // The touch keys and the on-screen keyboard cover much of a phone, and the
    // task bar over there is at the bottom. The picture stays above both.
    auto room=rect();
    if (touchBar && touchBar->isVisibleTo(this)) {
        touchBar->place();
        if (touchBar->y()>=120) room.setBottom(touchBar->y()-1);
    }
    canvas->setGeometry(room);
#else
    canvas->setGeometry(rect());
#endif
    const bool compact=width()<330;
    if (mirrored) inputBadge->setText((compact?QString("× %1"):tr("Input × %1  ·  Stop")).arg(mirrored));
    if (microphones.send) micBadge->setText(compact?tr("Mic on"):tr("Mic on  ·  Stop"));
    camBadge->setText(compact?tr("Camera on"):tr("Camera on  ·  Stop"));
    const auto user=userBadge->property("user").toString();
    if (!user.isEmpty()) userBadge->setText(compact?user:tr("%1 is using this display").arg(user));
    int across=-4;
    for (auto *badge:{inputBadge,micBadge,camBadge,userBadge}) if (!badge->isHidden()) across+=badge->sizeHint().width()+4;
    int x=(width()-qMax(across,0))/2;
    for (auto *badge:{inputBadge,micBadge,camBadge,userBadge}) if (!badge->isHidden()) {
        badge->adjustSize();badge->move(x,8);x+=badge->width()+4;badge->raise();
    }
    const int y=width()<386 || mirrored || microphones.send || !camBadge->isHidden() || !user.isEmpty() ? 42:8;
    const int w=qMin(334,width()-16),h=height()>=y+312?304:151;
    panel->setGeometry(width()-8-w,y,w,h);
    panel->raise();controls->place();
    if (stallNotice && !stallNotice->isHidden()) {
        QString text=tr("The other computer does not answer. This picture is not live.");
#ifndef FLUX_MOBILE
        if (window()->isFullScreen()) text+=tr(" Press Esc to leave full screen.");
#endif
        stallText->setText(text);
        const int across=qMin(440,width()-16);
        stallNotice->setFixedWidth(across);
        stallNotice->setFixedHeight(stallNotice->layout()->hasHeightForWidth()?stallNotice->layout()->totalHeightForWidth(across):stallNotice->sizeHint().height());
        stallNotice->move((width()-across)/2,qMin(48,qMax(0,height()-stallNotice->height())));
        stallNotice->raise();
    }
}
void Viewer::setStalled(bool on,bool returns) {
    if (on==stalled) return;
    // Nothing held here may stay down, and nothing here may be held.
    if (on) releaseKeys();
    stalled=on;
    if (on && !stallNotice) {
        stallNotice=new QFrame(this);stallNotice->setObjectName("stallNotice");
#ifndef FLUX_MOBILE
        ui::lift(stallNotice,ui::Depth::Overlay);
#endif
        auto *v=new QVBoxLayout(stallNotice);v->setContentsMargins(14,12,14,12);v->setSpacing(10);
        stallText=new QLabel;stallText->setObjectName("text");stallText->setWordWrap(true);stallText->setTextFormat(Qt::PlainText);v->addWidget(stallText);
        auto *row=new QHBoxLayout;row->setSpacing(8);v->addLayout(row);row->addStretch();
        auto *leave=new QPushButton(tr("Disconnect")),*again=new QPushButton(tr("Connect again"));
        again->setObjectName("primary");stallAgain=again;
        for (auto *b:{leave,again}) {b->setFocusPolicy(Qt::NoFocus);row->addWidget(b);}
        connect(leave,&QPushButton::clicked,this,&Viewer::ended);
        connect(again,&QPushButton::clicked,this,&Viewer::reconnectWanted);
    }
    if (stallNotice) {stallAgain->setVisible(returns);stallNotice->setVisible(on);}
    canvas->settleLock();canvas->settleCursor();settleSystemKeys();layoutParts();
    emit described();
}
void Viewer::resizeEvent(QResizeEvent *) {layoutParts();}
void Viewer::showEvent(QShowEvent *) {layoutParts();updateRate();meter->start(1000);}
void Viewer::hideEvent(QHideEvent *) {meter->stop();controls->dismiss();releaseKeys();canvas->settleLock();updateRate();SystemKeys::give(this);
#ifndef FLUX_MOBILE
    ScreenMap::here().settle();
#endif
}
void Viewer::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type()==QEvent::WindowStateChange) {controls->dismiss();layoutParts();updateRate();settleSystemKeys();}
    if (event->type()==QEvent::ActivationChange && !isActiveWindow() && !QApplication::activePopupWidget()) controls->dismiss();
    if (event->type()==QEvent::ActivationChange && canvas) canvas->settleLock();
#ifndef FLUX_MOBILE
    if (event->type()==QEvent::ActivationChange && inFront()) ScreenMap::here().raised(this);
    else if (event->type()==QEvent::WindowStateChange) ScreenMap::here().settle();
#endif
}
bool Viewer::attend(int seconds) {
    const bool unseen=hidden || away || window()->isMinimized() || !isVisible(),rested=unseen && micros()>=attended;
    attended=micros()+seconds*1000000LL;
    if (rested) updateRate();
    if (unseen) QTimer::singleShot(seconds*1000+100,this,[this]{updateRate();});
    return rested;
}
void Viewer::updateRate() {
    if (!rate) return;
    // Whoever only listens in, such as a recording, needs no more than thirty.
    const bool seen=isVisible() && !window()->isMinimized() && !away && !hidden;
    int most=ceiling?qMin(fps,ceiling):fps;
#ifdef FLUX_MOBILE
    // More than the screen shows would only cost battery.
    if (const auto *on=screen();on && on->refreshRate()>=30) most=qMin(most,int(std::ceil(on->refreshRate())));
#endif
    const int next=seen ? most : micros()<attended ? qMin(most,30) : 0;
    if (next==requested) return;
    requested=next;emit frameRate(next);
    sample.median=sample.p95=-1;sample.pace=0;sample.fps=0;sample.mbps=0;
    sample.encode=sample.decode=-1;panel->reset();panel->showSample(sample);
    frames=0;bytes=0;encode=decode=0;clock.restart();
}
void Viewer::toggle() {
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this)) return tabs->toggleFull();
#endif
    if (isFullScreen()) showNormal();
    else showFullScreen();
    layoutParts();
}
void Viewer::setMuted(bool enabled) {
    if (!sound) return;
    audioMuted=enabled;
    sound->setText(enabled?tr("Unmute audio"):tr("Mute audio"));
    sound->setIcon(ui::glyph(enabled?ui::Icon::Muted:ui::Icon::Audio));
}
void Viewer::revokeControl() {
    if (touchBar) {touchBar->setKeyboard(false);touchBar->hide();}
    textMode=composing=false;setAttribute(Qt::WA_InputMethodEnabled,false);
    emit controlLost();
    sample.control=false;keys.clear();canvas->revokeControl();updateTitle();settleSystemKeys();
    panel->showSample(sample);
    if (isVisible()) QToolTip::showText(mapToGlobal(QPoint(24,46)),tr("The host switched this session to view only."),this,{},3500);
}
void Viewer::setRoute(const QString &name) {
    if (sample.route==name) return;
    sample.route=name;sample.median=sample.p95=-1;sample.rtt=-1;sample.pace=0;
    panel->reset();panel->showSample(sample);
}
void Viewer::setTiming(int medianUs,int p95Us,int mbps) {
    sample.median=medianUs;sample.p95=p95Us;sample.pace=mbps;
}
void Viewer::receive(Picture p) {
    // Several packets can make up one picture on a slow connection.
    if (p.whole) ++frames;
    bytes+=p.bytes;encode+=p.encodeUs;decode+=p.decodeUs;
    static const QStringList formats{"RGB","4:2:0","4:4:4","Weave RGB","Weave 2","HDR 10-bit","H.265 4:4:4","VP9","AV1"};
    // Only a processor makes VP9 here, as graphics cards make H.264 or AV1.
    sample.format=p.codec==Codec::VP9?tr("VP9, made by the processor there"):formats.value(int(p.codec));sample.decoder=p.decoder;
    canvas->submit(p);
    emit displayed(p.sequence);
}
void Viewer::refreshStats() {
    double elapsed=qMax<qint64>(1,clock.restart());
    sample.fps=qRound(frames*1000/elapsed);
    sample.mbps=bytes*0.008/elapsed;
    sample.encode=frames ? encode/1000/frames : -1;
    sample.decode=frames ? decode/1000/frames : -1;
    if (isVisible() && !window()->isMinimized()) {
        if (controls->isVisible()) updateMenu();
        panel->record(sample);
    }
    frames=0;bytes=0;encode=decode=0;
}
void Viewer::cursorAt(QPoint p) {canvas->cursorAt(p);}
void Viewer::setHostColors(const QByteArray &icc) {canvas->setHostColors(profileColors(icc));}
void Viewer::setColorMatching(bool on) {canvas->setColorMatching(on);}
void Viewer::setPointer(int system,const QImage &image,QPoint hot) {canvas->setRemote(system,image,hot);}
void Viewer::setPointerHeld(bool held) {canvas->setHeld(held);}
void Viewer::refusePointerHold() {canvas->refuse();}
void Viewer::setDisplayUser(const QString &name) {
    userBadge->setProperty("user",name);
    userBadge->setVisible(!name.isEmpty());
    layoutParts();
}
bool Viewer::menuOpen() const {return controls && controls->isOpen();}
void Viewer::tellHeld() {
    // Once in a while is enough for someone who plays.
    if (toldHeld.isValid() && toldHeld.elapsed()<60000) return;
    toldHeld.start();
    QToolTip::showText(mapToGlobal(QPoint(32,44)),tr("The other computer holds your mouse. Press %1 to get it back.").arg(Shortcuts::text(Shortcuts::HoldMouse)),this,{},4500);
}
void Viewer::setPing(double value) {sample.rtt=value;canvas->setDelay(value);}
void Viewer::keySent(quint32 count) {
    if (instant && !mirrored) canvas->typed(std::exchange(typing,QString()),count);
}
void Viewer::closeEvent(QCloseEvent *e) {
    emit ended();e->accept();
#ifndef FLUX_MOBILE
    TabWindow::release(this);
#endif
}
bool Viewer::isOpen() const {
#ifndef FLUX_MOBILE
    if (TabWindow::of(this)) return true;
#endif
    return !isHidden();
}
void Viewer::comeForward() {
#ifndef FLUX_MOBILE
    if (tabbed) return TabWindow::showTab(this);
#endif
    if (isHidden() || isMinimized()) showNormal();
    raise();activateWindow();setFocus();
}
void Viewer::putAway() {
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this)) return tabs->shut(this);
#endif
    hide();
}
Viewer *Viewer::at(QPoint global) {
    auto *top=QApplication::topLevelAt(global);
#ifndef FLUX_MOBILE
    if (const auto *tabs=qobject_cast<TabWindow *>(top)) return tabs->pictureAt(global);
#endif
    return qobject_cast<Viewer *>(top);
}
void Viewer::leaveWindow() {
    controls->dismiss();releaseKeys();
    SystemKeys::give(this);
    canvas->leaveWindow();
    // It got a handle of its own as a window. As a tab it draws into the one of that window.
    if (!canvas->testAttribute(Qt::WA_NativeWindow)) setAttribute(Qt::WA_NativeWindow,false);
}
void Viewer::enterWindow() {canvas->enterWindow();}
void Viewer::say(const QString &text,int ms) {
#ifndef FLUX_MOBILE
    if (auto *tabs=TabWindow::of(this);tabs && !isVisible()) {tabs->say(this,text,ms);emit happened();return;}
#endif
    QToolTip::showText(mapToGlobal(QPoint(32,44)),ui::plainTip(text),this,{},ms);
    emit happened();
}
bool Viewer::watched() const {return !camBadge->isHidden();}
QString Viewer::displayName() const {
    const auto there=std::count_if(config.screens.begin(),config.screens.end(),[](const Display &d){return !d.removed;});
    return there>1?config.displayName(index):QString();
}
void Viewer::releaseKeys() {
    keys.clear();canvas->interrupt();
    if (sample.control) emit input({Action::Release});
}
void Viewer::setInk(int mode) {
    if (mode==canvas->inkMode()) return;
    releaseKeys();canvas->setInk(mode);
    if (mode) QToolTip::showText(mapToGlobal(QPoint(32,44)),tr("Drag to mark the remote display. Press Escape to return."),this,{},3200);
}
int Viewer::inkMode() const {return canvas->inkMode();}
void Viewer::setKeyboard(int profile) {
    if (profile==keyboardProfile || profile<0 || profile>2) return;
    releaseKeys();
    keyboardProfile=profile;
}
void Viewer::inputMenu(QMenu *menu) {
    if (abilities&Gamepads) {
        auto *pads=menu->addAction(tr("Use my gamepads there"));
        pads->setObjectName("useGamepads");
        pads->setToolTip(tr("Games on the other computer see the gamepads of this one while this window is in front."));
        pads->setCheckable(true);pads->setChecked(QSettings().value("useGamepads",true).toBool());
        connect(pads,&QAction::toggled,this,[this](bool on){QSettings().setValue("useGamepads",on);emit gamepadsChanged();});
    }
    if (!sample.control) return;
    if (textSupported) {
        auto *text=menu->addAction(tr("Use local keyboard layout for text"));
        text->setCheckable(true);text->setChecked(textMode);
        connect(text,&QAction::toggled,this,[this](bool on){
            releaseKeys();
            textMode=sample.control && on;
            setAttribute(Qt::WA_InputMethodEnabled,textMode || composing || (touchBar && touchBar->keyboard()));
        });
    }
    if (touchBar) {
        auto *bar=menu->addAction(tr("Touch keys"));
        bar->setObjectName("touchKeys");
        bar->setToolTip(tr("Ctrl, Alt, Esc, Tab, the arrows and the on-screen keyboard at the bottom of this window."));
        bar->setCheckable(true);bar->setChecked(touchBar->isVisibleTo(this));
        connect(bar,&QAction::toggled,this,[this](bool on){
            QSettings().setValue("touchKeys",on);
            if (!on) touchBar->setKeyboard(false);
            touchBar->setVisible(on);
        });
        if (!(abilities&PhoneHost)) {
        auto *pad=menu->addAction(tr("Touch moves the pointer"));
        pad->setObjectName("touchTrackpad");
        pad->setToolTip(tr("Like a trackpad: drag to move the pointer and tap to click where it is. Off: tap where you want to click."));
        pad->setCheckable(true);pad->setChecked(canvas->touchControl()->mode()==TouchControl::Trackpad);
        connect(pad,&QAction::toggled,this,[this](bool on){
            canvas->touchControl()->setMode(on?TouchControl::Trackpad:TouchControl::Direct);
        });
        }
    }
#ifndef FLUX_MOBILE // A phone has no mouse to hold.
    if (abilities&FreePointer) {
        auto *games=menu->addAction(tr("Hold the mouse in games"));
        games->setObjectName("holdMouse");
        games->setToolTip(tr("When a program hides its pointer to turn the view, the mouse stays in this window and sends how far it moves."));
        games->setCheckable(true);games->setChecked(holdMouse);
        connect(games,&QAction::toggled,this,[this](bool on){
            holdMouse=on;QSettings().setValue("holdMouse",on);
            canvas->settleLock();
        });
        auto *now=menu->addAction(tr("Hold the mouse now\t%1").arg(Shortcuts::text(Shortcuts::HoldMouse)));
        now->setObjectName("holdNow");
        // The menu has to be gone before the window can hold the mouse.
        connect(now,&QAction::triggered,this,[this]{
            QTimer::singleShot(0,this,[this]{if (!canvas->locked()) canvas->toggleLock();});
        });
    }
#endif
    auto *at_once=menu->addAction(tr("Show letters as you type"));
    at_once->setObjectName("instantTyping");
    at_once->setToolTip(tr("On a slow connection, letters appear before the other computer has answered."));
    at_once->setCheckable(true);at_once->setChecked(instant);
    connect(at_once,&QAction::toggled,this,[this](bool on){
        instant=on;QSettings().setValue("instantTyping",on);
        if (!on) canvas->interrupt();
    });
    auto *keyboard=menu->addMenu(tr("Keyboard"));
    auto *profiles=new QActionGroup(keyboard);
    const QStringList names{tr("Automatic · Match shortcuts"),tr("PC keyboard · Ctrl for shortcuts"),
                            tr("Apple keyboard · Command for shortcuts")};
    for (int i=0;i<names.size();++i) {
        auto *option=keyboard->addAction(names[i],this,[this,i]{
            setKeyboard(i);emit keyboardChanged(i);
        });
        option->setObjectName(QString("keyboard%1").arg(i));
        profiles->addAction(option);option->setCheckable(true);option->setChecked(keyboardProfile==i);
    }
    auto *shortcuts=keyboard->addMenu(tr("Alt+Tab, Windows key and Command+Tab"));
    shortcuts->setObjectName("systemKeys");
    auto *places=new QActionGroup(shortcuts);
    const QStringList where{tr("Go there in full screen"),tr("Always go there"),tr("Stay on this computer")};
    for (int i=0;i<where.size();++i) {
        auto *option=shortcuts->addAction(where[i],this,[this,i]{QSettings().setValue("systemKeys",i);releaseKeys();settleSystemKeys();});
        option->setObjectName(QString("systemKeys%1").arg(i));
        places->addAction(option);option->setCheckable(true);option->setChecked(QSettings().value("systemKeys",0).toInt()==i);
    }
    keyboard->addSeparator();
    keyboard->addAction(tr("Send F11"),this,[this]{
        if (!sample.control) return;
        releaseKeys();
        emit input({Action::KeyDown,0,0,Qt::Key_F11});
        emit input({Action::KeyUp,0,0,Qt::Key_F11});
    });
    if (keyboardHost==KeyboardHost::Windows && securityKeys) {
        auto *security=keyboard->addAction(tr("Send Ctrl+Alt+Del"),this,&Viewer::windowsSecurity);
        security->setEnabled(!mirrored);
    } else if (keyboardHost==KeyboardHost::Windows) {
        auto *security=keyboard->addAction(tr("Ctrl+Alt+Del in Remote Desktop…"),this,[this]{
            if (!sample.control || mirrored) return;
            ask(tr("Windows handles Ctrl+Alt+Del on its sign-in screen. If the other computer is running a Windows Remote Desktop session, select its window first. Send Ctrl+Alt+End to that session?"),[this]{
                for (int k:{Qt::Key_Control,Qt::Key_Alt,Qt::Key_End}) emit input({Action::KeyDown,0,0,k});
                for (int k:{Qt::Key_End,Qt::Key_Alt,Qt::Key_Control}) emit input({Action::KeyUp,0,0,k});
            });
        });
        security->setEnabled(!mirrored);
    }
    auto *mapping=keyboard->addMenu(tr("Swap keys on this display"));
    mapping->setObjectName("keyMapping");
    auto *clear=mapping->addAction(tr("Reset all mappings"),this,[this]{releaseKeys();remap.clear();});
    clear->setEnabled(!remap.isEmpty());mapping->addSeparator();
    const QList<QPair<int,QString>> options{{Qt::Key_Control,"Ctrl / Command"},{Qt::Key_Meta,tr("Windows / Mac Control")},
        {Qt::Key_Alt,"Alt / Option"},{Qt::Key_Shift,"Shift"},{Qt::Key_Return,"Return"},{Qt::Key_Tab,"Tab"},
        {Qt::Key_Backspace,"Backspace"},{Qt::Key_Delete,"Delete"},{Qt::Key_Home,"Home"},{Qt::Key_End,"End"},
        {Qt::Key_PageUp,tr("Page up")},{Qt::Key_PageDown,tr("Page down")}};
    for (auto [a,title]:options) {
        auto *choices=mapping->addMenu(title);
        for (auto [b,label]:options) {
            if (a==b) continue;
            auto *option=choices->addAction(label);option->setCheckable(true);option->setChecked(remap.value(a)==b);
            connect(option,&QAction::triggered,this,[this,a,b](bool on){
                releaseKeys();
                for (int k:{a,b}) if (remap.contains(k)) {int old=remap.take(k);remap.remove(old);}
                if (on) {remap[a]=b;remap[b]=a;}
            });
        }
    }
}
bool Viewer::typeText(const QString &text) {return textMode && sendText(text);}
bool Viewer::sendText(const QString &text) {
    if (!textSupported || !sample.control || controls->isVisible() || QApplication::activePopupWidget() ||
        canvas->panning() || inkMode() || text.isEmpty() ||
        text.size()>128 || !text.isValidUtf16()) return false;
    const auto scalars=text.toUcs4();
    if (!std::all_of(scalars.begin(),scalars.end(),textScalar)) return false;
    for (auto scalar:scalars) {
        const char32_t letter=scalar;
        typing=QString::fromUcs4(&letter,1);
        emit input({Action::Text,0,0,qint32(scalar)});
    }
    return true;
}
// Whether these keys are for this window and not for the other computer.
bool Viewer::shortcut(QKeyEvent *e,bool down) {
    int digit=0;
    const auto action=Shortcuts::match(e,&digit);
    // The menu knows its own.
    if (!action || *action==Shortcuts::Menu) return false;
    if (*action==Shortcuts::HoldMouse && !(sample.control && (abilities&FreePointer))) return false;
    if (*action==Shortcuts::Display && digit>count) return false;
    const int turn=*action==Shortcuts::NextTab?1:*action==Shortcuts::PreviousTab?-1:0;
#ifdef FLUX_MOBILE
    if (turn) return false;
#else
    auto *tabs=TabWindow::of(this);
    if (turn && (!tabs || tabs->count()<2)) return false; // Nothing to turn to, so they are not for this window.
#endif
    const bool step=*action==Shortcuts::NextComputer || *action==Shortcuts::PreviousComputer;
    if (step) {
        // With one computer open there is nowhere to go, so that one gets the keys.
        bool any=false;
        emit computerStep(0,&any);
        if (!any) return false;
    }
    if (!down || e->isAutoRepeat()) return true;
    controls->dismiss();
    if (*action==Shortcuts::FullScreen) {toggle();return true;}
    releaseKeys();
    switch (*action) {
    case Shortcuts::Statistics: metrics->toggle();break;
    case Shortcuts::HoldMouse: canvas->toggleLock();break;
    case Shortcuts::Files:
        if (files->isEnabled()) emit fileRequested();
        else QToolTip::showText(mapToGlobal(QPoint(32,44)),files->toolTip(),this,{},4500);
        break;
    case Shortcuts::Code:
        if (code && !code->isEnabled()) say(code->toolTip(),3000);else emit codeRequested();
        break;
    case Shortcuts::Tile: emit layoutRequested(Tile,0);break;
    case Shortcuts::Display: emit layoutRequested(Focus,digit-1);break;
    case Shortcuts::NextComputer: emit computerStep(1,nullptr);break;
    case Shortcuts::PreviousComputer: emit computerStep(-1,nullptr);break;
#ifndef FLUX_MOBILE
    case Shortcuts::NextTab: case Shortcuts::PreviousTab: tabs->step(turn);break;
#endif
    case Shortcuts::Disconnect: emit ended();break;
    default: break;
    }
    return true;
}
void Viewer::key(QKeyEvent *e,bool down) {
    if (down) keepCursorWhileTyping();
    int k=e->key();
    if (inkMode() && k==Qt::Key_Escape) {if (down) setInk(0);return;}
#ifndef FLUX_MOBILE
    if (stalled && k==Qt::Key_Escape && window()->isFullScreen()) {
        if (down && !e->isAutoRepeat()) toggle();
        return;
    }
#endif
    // Escape belongs to the remote computer, in full screen too. A shortcut
    // and the session menu leave full screen.
    if (shortcut(e,down)) return;
    if (controls->handleKey(e,down) || !sample.control || canvas->panning() || inkMode() || (!down && e->isAutoRepeat())) return;
#ifdef Q_OS_MACOS
    // macOS reports Caps Lock turning on as a press and turning off as a
    // release. Each is one whole press on the other computer.
    if (k==Qt::Key_CapsLock) {
        if (e->isAutoRepeat()) return;
        typing=QStringLiteral("\x0e");
        emit input({Action::KeyDown,0,0,k});
        emit input({Action::KeyUp,0,0,k});
        return;
    }
#endif
    // Match releases by physical scan code when available. The symbol can
    // change if Shift or Num Lock is released before the letter or digit.
    const quint64 physical=e->nativeScanCode() ? (quint64(1)<<32)|e->nativeScanCode() : quint32(k);
    if (!down) {
        if (!keys.contains(physical)) return;
        const int held=keys.take(physical);
        if (!keys.values().contains(held)) emit input({Action::KeyUp,0,0,held});
        return;
    }
    const bool chord=(e->modifiers() & (Qt::ControlModifier|Qt::AltModifier|Qt::MetaModifier)) || keys.values().contains(int(Qt::Key_Meta));
    if (textMode && !chord && !remap.contains(k) && typeText(e->text())) return;
    // The character this key makes here. Macs name keys such as the arrows
    // with characters of their own.
    const auto made=e->text().toUcs4();
    const char32_t letter=made.size()==1 && textScalar(qint32(made[0])) && !(made[0]>=0xe000 && made[0]<=0xf8ff) ? made[0] : 0;
    const auto kind=keyboardKind();
    if (letter>0x7f && !(abilities&SmartKeys) && !chord && !remap.contains(k) && sendText(e->text())) return; // An earlier version has no key for it.
    // Shortcuts are known by Latin letters, in every script.
    if (chord) k=SystemKeys::latin(e);
    if (k==Qt::Key_Super_L || k==Qt::Key_Super_R) k=Qt::Key_Meta;
    // Qt normalizes Command to Control on macOS. Keep the same logical
    // shortcut on each host, including when mirroring to different systems.
#ifdef Q_OS_MACOS
    const bool swap=keyboardProfile==1;
#else
    const bool swap=keyboardProfile==2;
#endif
    if (swap && (k==Qt::Key_Control || k==Qt::Key_Meta))
        k=k==Qt::Key_Control?Qt::Key_Meta:Qt::Key_Control;
    k=remap.value(k,k);
    if (e->modifiers().testFlag(Qt::KeypadModifier) || k==Qt::Key_Enter) k|=keypadFlag;
    if (keys.contains(physical)) k=keys.value(physical);
    keys.insert(physical,k);
    // Shift by itself writes nothing and moves nothing.
    const bool plain=!chord;
    const auto text=e->text();
    typing=!plain || remap.contains(e->key()) ? QString() : k==Qt::Key_Backspace ? QStringLiteral("\b") :
           text.size()==1 && text[0].isPrint() ? text : QString();
    if (k==Qt::Key_Shift || k==Qt::Key_CapsLock) typing=QStringLiteral("\x0e");
    emit input(kind==KeyboardKind::Exact ? Input{Action::KeyDown,0,0,k} : Input::key(Action::KeyDown,k,letter,kind));
}
// The host turns shortcuts of this keyboard into its own. Keys that someone
// swapped by hand mean what they say.
KeyboardKind Viewer::keyboardKind() const {
    if (!(abilities&SmartKeys) || !remap.isEmpty()) return KeyboardKind::Exact;
#ifdef Q_OS_MACOS
    const bool apple=keyboardProfile!=1;
#else
    const bool apple=keyboardProfile==2;
#endif
    return apple ? KeyboardKind::Apple : KeyboardKind::PC;
}
void Viewer::sendLocks() {
    if (!sample.control || !(abilities&SmartKeys) || !hasFocus()) return;
    int have=0;
    const int on=SystemKeys::locks(have);
    if (have) emit input({Action::Locks,0,0,on|have<<8});
}
void Viewer::settleSystemKeys() {
    const int choice=QSettings().value("systemKeys",0).toInt();
    if (!sample.control || stalled || !isActiveWindow() || !isVisible()) return SystemKeys::give(this);
    SystemKeys::take(this,[this](int key,quint32 scan,bool down){systemKey(key,scan,down);},choice==1 || (!choice && window()->isFullScreen()));
}
void Viewer::systemKey(int k,quint32 scan,bool down) {
    if (controls->isVisible() || !sample.control || canvas->panning() || inkMode()) return;
    const quint64 physical=(quint64(1)<<32)|scan;
    if (!down) {
        if (!keys.contains(physical)) return;
        const int held=keys.take(physical);
        if (!keys.values().contains(held)) emit input({Action::KeyUp,0,0,held});
        return;
    }
    if (k==Qt::Key_Alt && keys.contains(physical)) return;
#ifndef Q_OS_MACOS
    if (keyboardProfile==2 && k==Qt::Key_Meta) k=Qt::Key_Control;
#endif
    k=remap.value(k,k);
    keys.insert(physical,k);
    typing.clear();
    emit input(keyboardKind()==KeyboardKind::Exact ? Input{Action::KeyDown,0,0,k} : Input::key(Action::KeyDown,k,0,keyboardKind()));
}
void Viewer::keyPressEvent(QKeyEvent *e) {key(e,true);}
void Viewer::keyReleaseEvent(QKeyEvent *e) {key(e,false);}
bool Viewer::event(QEvent *e) {
    if (e->type()==QEvent::InputMethod && touchBar && touchBar->keyboard()) {
        if (sample.control && !controls->isVisible()) touchBar->edit(static_cast<QInputMethodEvent *>(e));
        e->accept();return true;
    }
    if (e->type()==QEvent::InputMethod && (textMode || composing)) {
        auto *input=static_cast<QInputMethodEvent *>(e);
        if (!input->replacementLength() && sendText(input->commitString())) {e->accept();return true;}
    }
    // Shortcuts belong to the other computer, whatever this app uses them for.
    if (e->type()==QEvent::ShortcutOverride && sample.control && !controls->isVisible()) {e->accept();return true;}
    if (e->type()==QEvent::WindowActivate || e->type()==QEvent::WindowDeactivate) settleSystemKeys();
    if (e->type()==QEvent::DevicePixelRatioChange && canvas) canvas->arrange();
    if (e->type()==QEvent::KeyPress || e->type()==QEvent::KeyRelease) {
        key(static_cast<QKeyEvent *>(e),e->type()==QEvent::KeyPress);return true;
    }
    return QWidget::event(e);
}
QVariant Viewer::inputMethodQuery(Qt::InputMethodQuery query) const {
    // iOS moves the whole window up until this rectangle clears its keyboard.
    if (query==Qt::ImCursorRectangle && touchBar && touchBar->keyboard()) return QRect(0,0,1,1);
#ifdef FLUX_MOBILE
    // The text is on the other computer. Keyboards of phones ask what is before
    // the cursor, and delete nothing where they see nothing.
    if (touchBar && touchBar->keyboard()) switch (query) {
    case Qt::ImSurroundingText:case Qt::ImTextBeforeCursor:return QString(64,' ');
    case Qt::ImTextAfterCursor:case Qt::ImCurrentSelection:return QString();
    case Qt::ImCursorPosition:case Qt::ImAnchorPosition:case Qt::ImAbsolutePosition:return 64;
    default:break;
    }
#endif
    return QWidget::inputMethodQuery(query);
}
void Viewer::touchKeyboard(bool shown) {
    // Phones show their keyboard for a focused widget that takes text. What
    // is typed goes to the other computer at once, so nothing may be guessed.
    setAttribute(Qt::WA_InputMethodEnabled,shown || textMode || composing);
    if (shown) {setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhSensitiveData);setFocus();}
    auto *method=QGuiApplication::inputMethod();
    method->update(Qt::ImEnabled|Qt::ImHints);
    if (shown) method->show();else method->hide();
}
void Viewer::windowsSecurity() {
    if (!sample.control || mirrored) return;
    ask(tr("Open Windows security on the other computer? Screen sharing may stop until the desktop is unlocked."),[this]{emit input({Action::WindowsSecurity});});
}
// The session can end while this is open, also from its other windows.
void Viewer::ask(const QString &question,std::function<void()> yes) {
    auto *box=new QMessageBox(QMessageBox::Question,tr("Windows security"),question,QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setAttribute(Qt::WA_DeleteOnClose);box->setDefaultButton(QMessageBox::Cancel);
    connect(box,&QDialog::finished,this,[this,yes=std::move(yes)](int result){
        if (result!=QMessageBox::Yes || !sample.control || mirrored) return;
        releaseKeys();yes();
    });
    box->open();
}
void Viewer::focusOutEvent(QFocusEvent *) {releaseKeys();}
void Viewer::focusInEvent(QFocusEvent *) {
    composing=textSupported && SystemKeys::composes();
    setAttribute(Qt::WA_InputMethodEnabled,textMode || composing || (touchBar && touchBar->keyboard()));
    sendLocks();
}
}
