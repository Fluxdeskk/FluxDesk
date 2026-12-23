#include "camera.h"
#include "language.h"
#include "anchors.h"
#include "design.h"
#include "log.h"
#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QImageReader>
#include <QLabel>
#include <QMediaDevices>
#include <QMouseEvent>
#include <QPainter>
#ifdef Q_OS_MACOS
#include <QPermissions>
#endif
#include <QPushButton>
#include <QVBoxLayout>
#include <QtEndian>
#include <cmath>
#include <numbers>
#include <tuple>

// Messages of the camera tool after its tool byte. Earlier versions know J, P
// and X. The others need AnchoredPointers on both sides:
//   J jpeg                       video
//   P x y                        a short pointer, 0 to 65535 across the video
//   X                            the camera stopped
//   A version answer             hello: marks that stay on objects are known here
//   N id frame shape n (x y)×n   a mark on that frame, in eighths of its pixels
//   D id                         remove a mark, or all of them with id 0
//   K frame n (id state confidence x y scale angle)×n jpeg
//                                video with where each mark is on it
namespace flux {
namespace {
constexpr int record=11;          // bytes for each mark in a K frame
constexpr int strokePoints=32;
constexpr double biggest=240;     // pixels of a frame that one mark may span
constexpr qint64 patience=3000;   // milliseconds a new mark waits for the camera's side
constexpr double pi=std::numbers::pi;
const QColor ink("#eb315a");
// A mark with a white edge, which shows on any picture.
void spot(QPainter &p,QPointF at) {
    p.setPen(QPen(Qt::white,3,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(ink);
    p.drawRect(QRectF(at.x()-8,at.y()-8,16,16));
}
quint16 get16(const QByteArray &b,int at) {return qFromBigEndian<quint16>(b.constData()+at);}
void put16(QByteArray &b,quint16 v) {char c[2];qToBigEndian(v,c);b.append(c,2);}
QRectF bounds(const QVector<QPointF> &points) {
    double l=points[0].x(),t=points[0].y(),r=l,b=t;
    for (const auto &p:points) {l=std::min(l,p.x());t=std::min(t,p.y());r=std::max(r,p.x());b=std::max(b,p.y());}
    return QRectF(QPointF(l,t),QPointF(r,b));
}
bool within(QPointF p,QSize frame) {return p.x()>=0 && p.y()>=0 && p.x()<=frame.width()-1 && p.y()<=frame.height()-1;}
// Whether a mark with these points may be placed on a frame of this size.
bool fits(int shape,const QVector<QPointF> &points,QSize frame) {
    const auto n=points.size();
    if (frame.isEmpty() || !((shape==Guide::Pointer && n==1) || ((shape==Guide::Arrow || shape==Guide::Circle) && n==2) ||
                             (shape==Guide::Stroke && n>=3 && n<=strokePoints+1))) return false;
    for (const auto &p:points) if (!within(p,frame)) return false;
    const double span=n>1?QLineF(points[0],points[1]).length():0;
    if (shape==Guide::Arrow) return span>=4 && span<=biggest;
    if (shape==Guide::Circle) return span>=4 && span<=biggest/2;
    const auto box=bounds(points);
    return box.width()<=biggest && box.height()<=biggest;
}
// What the camera's side follows: the object under a pointer or at the tip of
// an arrow, the inside of a circle and the area of a stroke.
QRectF region(int shape,const QVector<QPointF> &points) {
    const auto a=points[0];
    if (shape==Guide::Circle) {const double r=QLineF(a,points[1]).length()+8;return {a.x()-r,a.y()-r,2*r,2*r};}
    if (shape==Guide::Stroke) return bounds(points).adjusted(-8,-8,8,8);
    return {a.x()-32,a.y()-32,64,64};
}
// At most n points in even steps along a line.
QVector<QPointF> resample(const QVector<QPointF> &line,int n) {
    if (line.size()<=n) return line;
    QVector<double> along{0};
    for (int i=1;i<line.size();++i) along.append(along.last()+QLineF(line[i-1],line[i]).length());
    QVector<QPointF> out;
    for (int k=0,i=1;k<n;++k) {
        const double d=along.last()*k/(n-1);
        while (i<line.size()-1 && along[i]<d) ++i;
        const double part=along[i]>along[i-1]?(d-along[i-1])/(along[i]-along[i-1]):0;
        out.append(line[i-1]+(line[i]-line[i-1])*std::clamp(part,0.,1.));
    }
    return out;
}
// The mark the helper drew: pressed at path[0], moved along the path and
// released at `end`. A click gives a mark of a usual size.
std::pair<Guide::Shape,QVector<QPointF>> drawn(Guide::Shape tool,QVector<QPointF> path,QPointF end,QSize frame) {
    const QPointF start=path.front();
    if (tool==Guide::Arrow) {
        if (QLineF(start,end).length()>=8) {
            QLineF back(end,start);
            if (back.length()>biggest) back.setLength(biggest);
            return {Guide::Arrow,{end,back.p2()}};
        }
        for (QPointF tail:{QPointF(-36,-36),QPointF(36,-36),QPointF(-36,36),QPointF(36,36)})
            if (within(start+tail,frame)) return {Guide::Arrow,{start,start+tail}};
    }
    if (tool==Guide::Circle) {
        double r=QLineF(start,end).length();
        if (r<6) r=22;
        r=std::min(r,biggest/2);
        for (QPointF way:{QPointF(1,0),QPointF(-1,0),QPointF(0,1),QPointF(0,-1)})
            if (within(start+way*r,frame)) return {Guide::Circle,{start,start+way*r}};
    }
    if (tool==Guide::Stroke) {
        path.append(end);
        // A long stroke ends where it would span more than allowed.
        QVector<QPointF> kept{start};
        double l=start.x(),t=start.y(),r=l,b=t;
        for (const auto &p:path) {
            const double nl=std::min(l,p.x()),nt=std::min(t,p.y()),nr=std::max(r,p.x()),nb=std::max(b,p.y());
            if (nr-nl>biggest || nb-nt>biggest) break;
            l=nl;t=nt;r=nr;b=nb;
            if (QLineF(kept.last(),p).length()>=2) kept.append(p);
        }
        if (kept.size()>=2 && (r-l>=4 || b-t>=4)) return {Guide::Stroke,QVector<QPointF>{{(l+r)/2,(t+b)/2}}+resample(kept,strokePoints)};
    }
    return {Guide::Pointer,{start}};
}
}

QVector<QPointF> Guide::now() const {
    QVector<QPointF> out;
    if (points.isEmpty()) return out;
    const double c=scale*std::cos(angle),s=scale*std::sin(angle);
    for (const auto &p:points) {
        const auto d=p-points[0];
        out.append(at+QPointF(c*d.x()-s*d.y(),s*d.x()+c*d.y()));
    }
    return out;
}

class CameraCanvas final : public QWidget {
    QImage image;
    QString caption;
    QPointF marker;
    QTimer timer;
    QList<Guide> guides;
    QVector<QPointF> path; // of a mark being drawn, in pixels of the frame
    bool drawing=false;
    QRect fit() const {
        QRect box(QPoint(),image.size().scaled(size(),Qt::KeepAspectRatio));
        box.moveCenter(rect().center());return box;
    }
    QPointF toFrame(QPoint pos) const {
        const auto box=fit();
        const QPointF at(double(pos.x()-box.left())*image.width()/std::max(1,box.width()),
                         double(pos.y()-box.top())*image.height()/std::max(1,box.height()));
        return {std::clamp(at.x(),0.,image.width()-1.),std::clamp(at.y(),0.,image.height()-1.)};
    }
    QPointF toWidget(const QRect &box,QPointF p) const {
        return QPointF(box.topLeft())+QPointF(p.x()*box.width()/image.width(),p.y()*box.height()/image.height());
    }
    void draw(QPainter &p,const QRect &box,const Guide &g) const {
        QVector<QPointF> w;
        for (const auto &q:g.now()) w.append(toWidget(box,q));
        if (w.isEmpty()) return;
        if (g.state==Guide::Lost || g.state==Guide::Bare) {
            // The mark is hidden. Where it was, people see that it lost its object.
            QFont font=p.font();font.setBold(true);p.setFont(font);
            QRectF chip=QRectF(p.fontMetrics().boundingRect(tr("Lost"))).adjusted(-7,-3,7,3);
            chip.moveCenter(w[0]);
            chip.moveLeft(std::clamp(chip.left(),double(box.left()),std::max(double(box.left()),box.right()-chip.width())));
            chip.moveTop(std::clamp(chip.top(),double(box.top()),std::max(double(box.top()),box.bottom()-chip.height())));
            p.fillRect(chip,QColor(0,0,0,200));
            p.setPen(Qt::white);p.drawText(chip,Qt::AlignCenter,tr("Lost"));
            return;
        }
        p.setOpacity(g.state==Guide::Pending?.55:g.confidence<.5?.75:1);
        auto twice=[&](auto paint){
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(Qt::white,7,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));paint();
            p.setPen(QPen(ink,4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));paint();
        };
        if (g.shape==Guide::Pointer) spot(p,w[0]);
        if (g.shape==Guide::Arrow && w.size()==2 && QLineF(w[1],w[0]).length()>=1) {
            const QLineF line(w[1],w[0]);
            const QPointF along=(w[0]-w[1])/line.length(),across(-along.y(),along.x());
            twice([&]{p.drawLine(w[1],w[0]-along*10);});
            p.setPen(QPen(Qt::white,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(ink);
            p.drawPolygon(QPolygonF{w[0],w[0]-along*18+across*9,w[0]-along*18-across*9});
        }
        if (g.shape==Guide::Circle && w.size()==2) {const double r=QLineF(w[0],w[1]).length();twice([&]{p.drawEllipse(w[0],r,r);});}
        if (g.shape==Guide::Stroke && w.size()>2) {const QPolygonF line(w.mid(1));twice([&]{p.drawPolyline(line);});}
        p.setOpacity(1);
    }
public:
    Guide::Shape tool=Guide::Pointer;
    std::function<void(Guide::Shape,QVector<QPointF>)> placed;
    std::function<void(QPointF)> erased;
    explicit CameraCanvas(QString name):caption(std::move(name)) {
        setMinimumSize(180,130);
        timer.setSingleShot(true);
        connect(&timer,&QTimer::timeout,this,[this]{update();});
    }
    void setFrame(QImage frame) {
        image=std::move(frame);
        if (image.isNull()) {timer.stop();guides.clear();drawing=false;}
        update();
    }
    QSize frameSize() const {return image.size();}
    void setGuides(QList<Guide> list) {guides=std::move(list);update();}
    void mark(QPointF pos) {marker=pos;timer.start(1800);update();}
    void mousePressEvent(QMouseEvent *e) override {
        if (!placed || image.isNull() || !fit().contains(e->pos())) return;
        if (e->button()==Qt::RightButton && erased) return erased(toFrame(e->pos()));
        if (e->button()!=Qt::LeftButton) return;
        path={toFrame(e->pos())};drawing=true;update();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (!drawing || image.isNull()) return;
        const auto at=toFrame(e->pos());
        if (tool!=Guide::Stroke) path.resize(1);
        if (path.size()<512 && QLineF(path.last(),at).length()>=1) path.append(at);
        update();
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (!drawing || e->button()!=Qt::LeftButton) return;
        drawing=false;update();
        if (image.isNull()) return;
        auto [shape,points]=drawn(tool,std::exchange(path,{}),toFrame(e->pos()),image.size());
        placed(shape,std::move(points));
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.fillRect(rect(),ui::darkMode()?ui::colors().canvas:QColor("#102039"));
        p.setPen(ui::darkMode()?ui::colors().ink:Qt::white);
        if (image.isNull()) {p.drawText(rect(),Qt::AlignCenter,caption);return;}
        const auto box=fit();
        p.drawImage(box,image);
        p.setRenderHint(QPainter::Antialiasing);
        p.setClipRect(box);
        for (const auto &g:guides) draw(p,box,g);
        if (drawing && !path.isEmpty()) {
            Guide preview;
            std::tie(preview.shape,preview.points)=drawn(tool,path,path.last(),image.size());
            preview.at=preview.points[0];
            draw(p,box,preview);
        }
        if (timer.isActive()) {
            const auto center=QPointF(box.topLeft())+QPointF(marker.x()*box.width(),marker.y()*box.height());
            spot(p,center);
        }
    }
};

CameraPane::CameraPane(QWidget *parent):QWidget(parent),tracker(std::make_unique<AnchorTracker>()) {
    clock.start();
    auto *col=new QVBoxLayout(this);
    auto *row=new QHBoxLayout;col->addLayout(row,1);
    local=new CameraCanvas(tr("Your camera is off"));remote=new CameraCanvas(tr("Waiting for peer video"));
    row->addWidget(local);row->addWidget(remote);remote->setCursor(Qt::CrossCursor);
    local->setObjectName("ownCamera");remote->setObjectName("otherCamera");
    remote->placed=[this](Guide::Shape shape,QVector<QPointF> points){place(shape,std::move(points));};
    remote->erased=[this](QPointF at){erase(at);};
    toolbar=new QWidget;toolbar->setObjectName("guideTools");
    auto *bar=new QHBoxLayout(toolbar);bar->setContentsMargins(0,0,0,0);
    auto *group=new QButtonGroup(toolbar);
    const std::pair<Guide::Shape,QString> kinds[]={{Guide::Pointer,tr("Point")},{Guide::Arrow,tr("Arrow")},{Guide::Circle,tr("Circle")},{Guide::Stroke,tr("Draw")}};
    for (const auto &[shape,name]:kinds) {
        auto *choice=new QPushButton(name);choice->setCheckable(true);choice->setAutoDefault(false);
        choice->setChecked(shape==Guide::Pointer);group->addButton(choice,shape);bar->addWidget(choice);
    }
    connect(group,&QButtonGroup::idClicked,this,[this](int id){remote->tool=Guide::Shape(id);});
    bar->addStretch();
    auto *clear=new QPushButton(tr("Clear marks"));clear->setAutoDefault(false);clear->setObjectName("clearMarks");
    connect(clear,&QPushButton::clicked,this,[this]{forget(true);});
    bar->addWidget(clear);col->addWidget(toolbar);toolbar->hide();
    status=new QLabel(tr("Click the other camera feed to point. Leaving this tab stops your camera."));
    status->setWordWrap(true);status->setObjectName("note");status->setTextFormat(Qt::PlainText);col->addWidget(status);
    button=new QPushButton(tr("Start my camera"));button->setAutoDefault(false);col->addWidget(button);
    connect(button,&QPushButton::clicked,this,[this]{if (sharing()) stop();else start();});
    stale.setSingleShot(true);
    connect(&stale,&QTimer::timeout,this,[this]{remote->setFrame({});forget(true);numbered=false;});
    connect(&tick,&QTimer::timeout,this,&CameraPane::shareFrame);
}
CameraPane::~CameraPane()=default;
void CameraPane::start() {
    if (sharing() || asking || !isVisible()) return;
#ifdef Q_OS_MACOS
    QCameraPermission permission;
    if (qApp->checkPermission(permission)==Qt::PermissionStatus::Undetermined) {
        asking=true;
        qApp->requestPermission(permission,this,[this]{asking=false;start();});
        return;
    }
    if (qApp->checkPermission(permission)!=Qt::PermissionStatus::Granted) {
        qCWarning(lcVideo)<<"Could not start the camera: macOS denies this app camera access.";
        return status->setText(tr("Allow camera access in System Settings to send video."));
    }
#endif
    camera=std::make_unique<QCamera>();
    const auto device=camera->cameraDevice().description();
    if (!camera->isAvailable()) {
        if (camera->cameraDevice().isNull()) qCWarning(lcVideo)<<"Could not start the camera: no camera was found.";
        else qCWarning(lcVideo).noquote()<<QString("Could not start the camera \"%1\": it is not available (%2 cameras found).")
            .arg(device).arg(QMediaDevices::videoInputs().size());
        camera.reset();return status->setText(tr("No available camera. Check the device and permissions."));
    }
    connect(camera.get(),&QCamera::errorOccurred,this,[this,device](QCamera::Error error,QString reason){
        qCWarning(lcVideo).noquote()<<QString("The camera \"%1\" stopped: %2 (error %3).").arg(device,reason).arg(int(error));
        stop();status->setText(tr("Camera stopped. %1").arg(reason));
    },Qt::QueuedConnection);
    qCInfo(lcVideo).noquote()<<QString("Starting the camera \"%1\".").arg(device);
    sink.setVideoFrame({});
    session.setVideoSink(&sink);session.setCamera(camera.get());
    camera->start();started();
}
void CameraPane::startWith(std::function<QImage()> source) {
    if (sharing() || !isVisible() || !source) return;
    frames=std::move(source);started();
}
void CameraPane::started() {
    tick.start(125);
    button->setText(tr("Stop my camera"));
    status->setText(tr("Sharing your camera. Click the peer video to point. Leaving this tab stops sharing."));
}
void CameraPane::stop() {
    if (!sharing()) return;
    tick.stop();
    if (camera) {camera->stop();session.setCamera(nullptr);session.setVideoSink(nullptr);camera.reset();}
    frames={};
    // Marks belong to this video and end with it.
    tracker->clear();placed.clear();followed={};
    local->setFrame({});button->setText(tr("Start my camera"));
    status->setText(tr("Your camera is off."));emit send("X");
}
void CameraPane::shareFrame() {
    QImage image;
    if (frames) image=frames();
    else if (auto frame=sink.videoFrame();camera && frame.isValid()) image=frame.toImage();
    if (image.isNull()) return;
    image=image.scaled(480,270,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    QByteArray head;
    if (peer) {
        // Marks follow the full picture here, before compression.
        const auto gray=image.convertToFormat(QImage::Format_Grayscale8);
        tracker->push(gray.constBits(),gray.width(),gray.height(),int(gray.bytesPerLine()),++number);
        followed=gray.size();
        const auto poses=tracker->poses();
        head.append('K');put16(head,number);head.append(char(poses.size()));
        for (const auto &p:poses) {
            head.append(char(p.id));head.append(char(p.state));head.append(char(std::lround(std::clamp(p.confidence,0.f,1.f)*255)));
            put16(head,quint16(qint16(std::clamp(std::lround(p.x*8),-32768L,32767L))));
            put16(head,quint16(qint16(std::clamp(std::lround(p.y*8),-32768L,32767L))));
            put16(head,quint16(std::clamp(std::lround(p.scale*4096),512L,32768L)));
            put16(head,quint16(qint16(std::lround(std::remainder(p.angle,2*pi)/pi*32767))));
            if (auto g=placed.find(quint8(p.id));g!=placed.end()) {
                g->state=Guide::State(p.state);g->at={p.x,p.y};g->scale=p.scale;g->angle=p.angle;g->confidence=p.confidence;
            }
        }
    }
    auto data=encode(image,32768-int(head.size()));
    if (data.isEmpty()) return;
    local->setFrame(image);local->setGuides(placed.values());
    emit send(peer?head+data:'J'+data);
}
QList<Guide> CameraPane::marks(bool theirs) const {return theirs?mine.values():placed.values();}
void CameraPane::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    // Asks whether the other side keeps marks on objects. Earlier versions ignore it.
    emit send(QByteArray("A\1\1",3));
}
void CameraPane::hideEvent(QHideEvent *event) {
    stop();forget(true);numbered=false;remote->setFrame({});QWidget::hideEvent(event);
}
void CameraPane::hello(const QByteArray &b) {
    if (b.size()!=3 || !b[1] || quint8(b[2])>1) return;
    if (!std::exchange(peer,true)) tools();
    if (b[2]) emit send(QByteArray("A\1\0",3));
}
void CameraPane::tools() {
    toolbar->setVisible(peer);
    if (peer) status->setText(tr("Choose a mark and place it on the other camera view. It stays on the object as the camera moves. Right-click a mark to remove it."));
}
// Six marks at once, then three a second, so that the camera's side keeps up.
bool CameraPane::allow(double &tokens,qint64 &last) {
    const qint64 now=clock.elapsed();
    tokens=std::min(6.,tokens+double(now-last)*3/1000);last=now;
    if (tokens<1) return false;
    tokens-=1;return true;
}
bool CameraPane::place(Guide::Shape shape,QVector<QPointF> points) {
    const QSize frame=remote->frameSize();
    if (!isVisible() || frame.isEmpty() || points.isEmpty()) return false;
    if (!peer || !numbered) {
        // Today's short pointer, all that an earlier version shows.
        if (shape!=Guide::Pointer || !within(points[0],frame)) return false;
        const QPointF at(points[0].x()/std::max(1,frame.width()-1),points[0].y()/std::max(1,frame.height()-1));
        remote->mark(at);
        QByteArray b(1,'P');put16(b,quint16(at.x()*65535));put16(b,quint16(at.y()*65535));
        emit send(b);
        return true;
    }
    if (!fits(shape,points,frame)) return false;
    if (!allow(outgoing,outgoingAt)) {status->setText(tr("Wait a moment before placing another mark."));return false;}
    // Lost marks give way to the new one, and the oldest when there are too many.
    QList<quint8> drop;
    quint8 oldest=0;
    qint64 first=0;
    for (auto it=mine.cbegin();it!=mine.cend();++it) {
        if (it->state==Guide::Lost || it->state==Guide::Bare) drop.append(it.key());
        else if (!oldest || it->since<first) {oldest=it.key();first=it->since;}
    }
    if (mine.size()-drop.size()>=AnchorTracker::maxAnchors) drop.append(oldest);
    for (auto id:drop) {mine.remove(id);emit send(QByteArray("D")+char(id));}
    quint8 id=nextId;
    while (!id || mine.contains(id)) ++id;
    nextId=quint8(id+1);
    QByteArray b("N");b.append(char(id));put16(b,shown);b.append(char(shape));b.append(char(points.size()));
    for (const auto &p:points) {put16(b,quint16(std::lround(p.x()*8)));put16(b,quint16(std::lround(p.y()*8)));}
    Guide g;g.shape=shape;g.points=std::move(points);g.at=g.points[0];g.since=clock.elapsed();
    mine.insert(id,g);remote->setGuides(mine.values());
    emit send(b);
    return true;
}
void CameraPane::erase(QPointF at) {
    quint8 nearest=0;double best=24;
    for (auto it=mine.cbegin();it!=mine.cend();++it)
        for (const auto &p:it->now()) if (QLineF(p,at).length()<best) {best=QLineF(p,at).length();nearest=it.key();}
    if (!nearest) return;
    mine.remove(nearest);remote->setGuides(mine.values());
    emit send(QByteArray("D")+char(nearest));
}
void CameraPane::forget(bool tell) {
    if (mine.isEmpty()) return;
    mine.clear();remote->setGuides({});
    if (tell) emit send(QByteArray("D\0",2));
}
// A mark from the other person on this camera's video.
void CameraPane::guide(const QByteArray &b) {
    if (!peer || !sharing() || followed.isEmpty() || b.size()<10 || b.size()!=6+4*quint8(b[5])) return;
    const quint8 id=quint8(b[1]);
    const int shape=quint8(b[4]),count=quint8(b[5]);
    QVector<QPointF> points;
    for (int i=0;i<count;++i) points.append({get16(b,6+4*i)/8.,get16(b,8+4*i)/8.});
    if (!id || !fits(shape,points,followed)) return;
    if (!placed.contains(id) && placed.size()>=AnchorTracker::maxAnchors) return;
    if (!allow(incoming,incomingAt)) return;
    const auto box=region(shape,points);
    if (!tracker->add(id,get16(b,2),float(points[0].x()),float(points[0].y()),
                      float(box.left()),float(box.top()),float(box.right()),float(box.bottom()))) return;
    Guide g;g.shape=Guide::Shape(shape);g.points=points;g.at=points[0];g.state=Guide::Following;
    placed.insert(id,g);local->setGuides(placed.values());
    status->setText(tr("The other person marked your camera view. Stopping your camera removes all marks."));
}
void CameraPane::unguide(const QByteArray &b) {
    if (b.size()!=2) return;
    const quint8 id=quint8(b[1]);
    for (auto it=placed.begin();it!=placed.end();) {
        if (id && it.key()!=id) {++it;continue;}
        tracker->remove(it.key());it=placed.erase(it);
    }
    local->setGuides(placed.values());
}
// Video of the other camera with where this side's marks are on it.
void CameraPane::guidedFrame(const QByteArray &b) {
    if (b.size()<6) return;
    const int count=quint8(b[3]),start=4+record*count;
    if (count>AnchorTracker::maxAnchors || b.size()<start+2) return;
    struct Seen {quint8 state;double confidence,x,y,scale,angle;};
    QHash<quint8,Seen> seen;
    for (int i=0;i<count;++i) {
        const int k=4+record*i;
        const quint8 id=quint8(b[k]),state=quint8(b[k+1]);
        const quint16 scale=get16(b,k+7);
        if (!id || seen.contains(id) || state<Guide::Following || state>Guide::Bare || scale<512 || scale>32768) return;
        seen.insert(id,{state,quint8(b[k+2])/255.,qint16(get16(b,k+3))/8.,qint16(get16(b,k+5))/8.,scale/4096.,qint16(get16(b,k+9))*pi/32767});
    }
    auto frame=decode(b.mid(start));
    if (frame.isNull()) return;
    if (!std::exchange(peer,true)) tools();
    shown=get16(b,1);numbered=true;
    bool lost=false,bare=false,missing=false;
    const qint64 now=clock.elapsed();
    for (auto it=mine.begin();it!=mine.end();) {
        auto &g=it.value();
        if (auto s=seen.constFind(it.key());s!=seen.cend()) {
            const auto was=g.state;
            g.state=Guide::State(s->state);g.confidence=s->confidence;g.at={s->x,s->y};g.scale=s->scale;g.angle=s->angle;
            lost|=g.state==Guide::Lost && was!=Guide::Lost;
            bare|=g.state==Guide::Bare && was!=Guide::Bare;
            ++it;
        } else if (g.state!=Guide::Pending || now-g.since>patience) {
            // Gone on the camera's side, or it never arrived there.
            missing|=g.state==Guide::Pending;
            it=mine.erase(it);
        } else ++it;
    }
    remote->setFrame(std::move(frame));remote->setGuides(mine.values());stale.start(3000);
    if (bare) status->setText(tr("Too little detail there to follow. Place the mark on an edge or a corner of the object."));
    else if (lost) status->setText(tr("A mark lost its object and is hidden. It comes back if the object does. Otherwise place it again."));
    else if (missing) status->setText(tr("A mark did not reach the other camera. Place it again."));
}
QByteArray CameraPane::encode(QImage image,int limit) {
    if (image.isNull()) return {};
    image=image.scaled(480,270,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    for (int quality:{68,42,20}) {
        QByteArray data;QBuffer buffer(&data);
        if (buffer.open(QIODevice::WriteOnly) && image.save(&buffer,"JPEG",quality) && data.size()<=std::min(limit,32768)) return data;
    }
    return {};
}
QImage CameraPane::decode(QByteArray bytes) {
    if (bytes.isEmpty() || bytes.size()>32768 || !bytes.startsWith(QByteArray::fromHex("ffd8"))) return {};
    QBuffer buffer(&bytes);buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer,"JPEG");reader.setAutoDetectImageFormat(false);
    auto size=reader.size();
    if (size.isEmpty() || size.width()>480 || size.height()>270) return {};
    return reader.read();
}
void CameraPane::receive(QByteArray b) {
    if (!isVisible() || b.isEmpty()) return;
    if (b=="X") {forget(false);numbered=false;return remote->setFrame({});}
    switch (b.front()) {
    case 'A': return hello(b);
    case 'N': return guide(b);
    case 'D': return unguide(b);
    case 'K': return guidedFrame(b);
    case 'P':
        if (b.size()==5 && sharing())
            local->mark({qFromBigEndian<quint16>(b.constData()+1)/65535.,qFromBigEndian<quint16>(b.constData()+3)/65535.});
        return;
    case 'J': break;
    default: return;
    }
    auto frame=decode(b.mid(1));
    if (!frame.isNull()) {numbered=false;remote->setFrame(std::move(frame));stale.start(3000);}
}
}
