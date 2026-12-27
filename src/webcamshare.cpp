#include "webcamshare.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include <QActionGroup>
#include <QMenu>
#include <QSettings>

namespace flux {
using webcam::Status;
namespace {
constexpr char deviceKey[]="webcamDevice",computersKey[]="webcamComputers";
}
WebcamShare::WebcamShare(Link *transport,QByteArray key,QObject *parent)
    : QObject(parent),link(transport),computer(std::move(key)),wanted(remembered(computersKey,computer)) {
    connect(link,&Link::webcamChanged,this,&WebcamShare::hear);
}
WebcamShare::~WebcamShare() {close();}
bool WebcamShare::remembered(const char *what,const QByteArray &computer) {
    return !computer.isEmpty() && QSettings().value(what).toStringList().contains(QString::fromLatin1(computer.toHex()));
}
void WebcamShare::remember(const char *what,const QByteArray &computer,bool on) {
    if (computer.isEmpty()) return;
    QSettings prefs;
    auto list=prefs.value(what).toStringList();
    const auto id=QString::fromLatin1(computer.toHex());
    list.removeAll(id);
    if (on) list.prepend(id);
    prefs.setValue(what,list.mid(0,100));
}
void WebcamShare::allow(bool now) {
    if (allowed==now) return;
    allowed=now;
    if (!allowed) {status=Status::Off;close();}
    else if (wanted) QMetaObject::invokeMethod(link,[l=link]{l->shareWebcam(true);});
    emit changed();
}
void WebcamShare::choose(bool on) {
    if (!allowed) return;
    wanted=on;trouble.clear();
    remember(computersKey,computer,on);
    if (!on) {status=Status::Off;close();}
    QMetaObject::invokeMethod(link,[l=link,on]{l->shareWebcam(on);});
    emit changed();
}
void WebcamShare::hear(int now) {
    const auto before=std::exchange(status,Status(now));
    if (!wanted && status!=Status::Revoked) status=Status::Off;
    if (status==Status::Revoked) {wanted=false;close();}
    if (status==Status::InUse) open();
    else close();
    if (status!=before) {
        if (status==Status::Asking) emit notice(tr("Approve the camera once on the other computer. It asks for an administrator there."));
        else if (status==Status::Declined) emit notice(tr("The camera was not set up on the other computer. Try again in Settings, Camera, there."));
        else if (status==Status::Failed) emit notice(tr("Programs on the other computer cannot use a camera from here. Its log says why."));
        else if (status==Status::Revoked) emit notice(tr("The other computer no longer uses your camera."));
        else if (status==Status::Ready && before!=Status::InUse)
            emit notice(tr("Choose “%1” as the camera in a program there. Your camera turns on when it is used.").arg(VirtualCamera::label()));
    }
    emit changed();
}
QString WebcamShare::state() const {
    if (!wanted) return {};
    if (!trouble.isEmpty() && status==Status::InUse) return trouble;
    switch (status) {
    case Status::InUse: return tr("A program there sees your camera now");
    case Status::Ready: return tr("Ready. Your camera is off until a program there uses it");
    case Status::Asking: return tr("Waiting for approval on the other computer");
    case Status::Declined: return tr("Not set up on the other computer");
    case Status::Failed: return tr("Not possible on the other computer");
    default: return {};
    }
}
void WebcamShare::open() {
    if (source) return;
    trouble.clear();
    sender=std::make_unique<WebcamSender>();
    connect(sender.get(),&WebcamSender::packet,link,&Link::sendWebcam,Qt::QueuedConnection);
    // Both may be called from any thread, and an answer should not wait for the interface.
    connect(link,&Link::webcamAcknowledged,sender.get(),&WebcamSender::acknowledge,Qt::DirectConnection);
    connect(link,&Link::webcamLost,sender.get(),&WebcamSender::lost,Qt::DirectConnection);
    source=WebcamSource::open(QSettings().value(deviceKey).toByteArray(),this,
        [to=sender.get()](WebcamSender::Frame frame){to->offer(std::move(frame));},
        [this](const QString &why){
            if (trouble==why) return;
            trouble=why;
            if (!why.isEmpty()) emit notice(why);
            emit changed();
        });
    qCInfo(lcVideo)<<"A program on the other computer uses this camera.";
}
void WebcamShare::close() {
    if (!source && !sender) return;
    source.reset();
    if (sender) {
        // Its thread ends with it, and the connection's thread may be calling it.
        disconnect(link,nullptr,sender.get(),nullptr);
        sender.release()->deleteLater();
    }
    qCInfo(lcVideo)<<"This camera is off again.";
}
void WebcamShare::fill(QMenu *menu) {
    menu->clear();
    auto *use=menu->addAction(tr("Use my camera there"));
    use->setObjectName("useCamera");use->setCheckable(true);use->setChecked(wanted);use->setProperty("asks",true);
    connect(use,&QAction::triggered,this,&WebcamShare::choose);
    if (const auto text=state();!text.isEmpty()) menu->addAction(text)->setEnabled(false);
    const auto cameras=WebcamSource::cameras();
    if (cameras.isEmpty()) {menu->addAction(tr("No camera found here"))->setEnabled(false);return;}
    menu->addSeparator();
    const auto chosen=QSettings().value(deviceKey).toByteArray();
    const bool known=std::any_of(cameras.begin(),cameras.end(),[&](const auto &c){return c.id==chosen;});
    auto *group=new QActionGroup(use);
    for (const auto &c:cameras) {
        auto *item=menu->addAction(QString(c.name).replace("&","&&"));
        item->setCheckable(true);group->addAction(item);
        item->setChecked(known?c.id==chosen:&c==&cameras.first());
        connect(item,&QAction::triggered,this,[this,id=c.id]{
            QSettings().setValue(deviceKey,id);
            if (source) {close();open();}
        });
    }
}
}
