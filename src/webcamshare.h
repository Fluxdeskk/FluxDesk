#pragma once
// The viewer's side of the camera for programs on the host: the choice in the
// session's menu, and the camera here while a program there uses it.
#include "webcam.h"
#include <QByteArray>
#include <QList>
#include <QPointer>
class QMenu;

namespace flux {
class Link;
// The camera of this computer or phone. src/webcamsource.cpp for computers,
// mobile/phonecamera.* for phones. All of it on the GUI thread, except `frames`.
class WebcamSource {
public:
    struct Camera {QByteArray id;QString name;};
    static bool supported();
    static QList<Camera> cameras();
    // `trouble` says why no picture comes, or nothing once one does.
    static std::unique_ptr<WebcamSource> open(const QByteArray &device,QObject *context,std::function<void(WebcamSender::Frame)> frames,
                                              std::function<void(QString)> trouble);
    virtual ~WebcamSource()=default;
    // For tests: pictures come from here instead.
    static void setStand(std::function<QImage()> pictures);
};
class WebcamShare final : public QObject {
    Q_OBJECT
public:
    // `computer` tells which choice to remember. Empty for a visit by invitation.
    WebcamShare(Link *transport,QByteArray computer,QObject *parent);
    ~WebcamShare() override;
    // The host's part of the abilities changed.
    void allow(bool offered);
    void choose(bool on);
    void fill(QMenu *menu);
    bool offered() const {return allowed;}
    bool on() const {return wanted;}
    // Its pictures are on their way right now.
    bool live() const {return bool(source);}
    // What to tell the person, for the menu.
    QString state() const;
    // A setting that holds for one computer: the microphone is remembered the same way.
    static bool remembered(const char *what,const QByteArray &computer);
    static void remember(const char *what,const QByteArray &computer,bool on);
signals:
    void changed();
    void notice(QString text);
private:
    void hear(int status);
    void open();
    void close();
    Link *link;
    QByteArray computer;
    bool allowed=false,wanted=false;
    webcam::Status status=webcam::Status::Off;
    QString trouble;
    std::unique_ptr<WebcamSender> sender;   // Goes after the source, which feeds it.
    std::unique_ptr<WebcamSource> source;
};
}
