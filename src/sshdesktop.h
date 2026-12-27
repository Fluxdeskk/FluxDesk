#pragma once
#include "sshhosts.h"
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>

namespace flux {
class SshSession;
// Windows Remote Desktop of a saved computer in one step: a port of it that
// opens here, and the RDP client of this computer on it. The port stays as
// long as the client uses it. Each computer keeps its port here, as clients
// remember passwords and certificates by that.
class SshDesktop final : public QObject {
    Q_OBJECT
public:
    // The one for this computer goes on if there is one.
    static SshDesktop *open(const SshHost &host,QWidget *parent=nullptr);
    static QList<SshDesktop *> all();
    static quint16 usualPort(const QByteArray &device);
    quint16 port() const {return here;}
    // For tests: what to start instead of a client, and the port to reach.
    std::function<QString(quint16)> client;
    static quint16 service;
    ~SshDesktop() override;
signals:
    void said(QString text,bool problem);
private:
    SshDesktop(const SshHost &host,QWidget *parent);
    void begin();
    void listen();
    void tunnel(const QJsonObject &news);
    void launch();
    void fail(const QString &text);
    QString start(); // Why there is no client, or nothing.
    const SshHost what;
    QPointer<QWidget> window;
    SshSession *link;
    QTimer rest;
    QPointer<QObject> viewer; // The client, where we can tell that it ended.
    quint32 id=0;
    quint16 here=0;
    int tries=0,visitors=0;
    bool ready=false,shown=false,refused=false,used=false;
};
}
