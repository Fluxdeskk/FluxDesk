#include "link.h"
#include "log.h"
#include "webcam.h"
#include <QtEndian>

// The viewer's camera for programs on the host, on the way between the two.
// Both sides know it (Webcams), and the host grants it. See webcam.h.
namespace flux {
void Link::shareWebcam(bool on) {
    if (hosting || phase!=Phase::Live || !can(Webcams)) return;
    const char message[]{char(webcam::Share),char(on)};
    send(WebcamState,0,QByteArrayView(message,2));
}
void Link::sendWebcam(QByteArray message) {
    if (hosting || phase!=Phase::Live) return;
    // On one connection for everything, a picture must not hold up a key press.
    const bool crowded=socket && socket->bytesToWrite()+socket->encryptedBytesToWrite()>131072;
    if (!can(Webcams) || crowded || !send(WebcamFrame,0,message)) emit webcamLost();
}
void Link::revokeWebcam() {
    if (!hosting || phase!=Phase::Live || !std::exchange(cfg.viewerCam,false)) return;
    qCInfo(lcSession).noquote()<<tag()<<"took back the use of the viewer's camera.";
    const bool heard=webcams!=nullptr;
    webcams.reset();
    if (heard) tellWebcam(webcam::Status::Revoked);
    if (phase==Phase::Live) stateAbilities();
    if (phase==Phase::Live) withdrawResume();
}
void Link::tellWebcam(webcam::Status status) {
    const char message[]{char(webcam::State),char(status)};
    send(WebcamState,0,QByteArrayView(message,2));
    if (phase==Phase::Live) emit webcamChanged(int(status));
}
// False only for what no honest side sends, because it ends the session.
bool Link::webcamMessage(const QByteArray &b) {
    if (b.isEmpty()) return false;
    if (hosting) {
        if (b.size()!=2 || b[0]!=webcam::Share || quint8(b[1])>1) return false;
        // Permission can end while a message is on its way.
        if (!can(Webcams)) return true;
        if (!webcams) {
            if (!b[1]) return true;
            webcams=std::make_unique<WebcamReceiver>();
            connect(webcams.get(),&WebcamReceiver::acknowledge,this,[this](quint16 stream,quint32 number){
                if (phase!=Phase::Live) return;
                QByteArray answer(7,char(webcam::Ack));
                qToBigEndian(stream,answer.data()+1);qToBigEndian(number,answer.data()+3);
                send(WebcamState,0,answer);
            },Qt::QueuedConnection);
            connect(webcams.get(),&WebcamReceiver::status,this,[this](webcam::Status now){
                if (phase==Phase::Live) tellWebcam(now);
            },Qt::QueuedConnection);
        }
        qCInfo(lcSession).noquote()<<tag()<<(b[1]?"offers its camera to programs here.":"no longer offers its camera.");
        webcams->share(b[1]);
        if (!b[1]) tellWebcam(webcam::Status::Off);
        return true;
    }
    if (b[0]==webcam::Ack && b.size()==7) {
        emit webcamAcknowledged(qFromBigEndian<quint16>(b.constData()+1),qFromBigEndian<quint32>(b.constData()+3));
        return true;
    }
    if (b[0]!=webcam::State || b.size()<2) return false;
    if (quint8(b[1])<=quint8(webcam::Status::Revoked)) emit webcamChanged(quint8(b[1]));
    return true;
}
bool Link::webcamPicture(QByteArray b) {
    if (!hosting) return false;
    return !can(Webcams) || !webcams || webcams->receive(std::move(b));
}
}
