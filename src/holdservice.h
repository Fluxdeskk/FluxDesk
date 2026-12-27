#pragma once
// The service from before sign-in holds back the devices of this computer for
// the app of the person at the screen, see evdevhold.h. Only the kernel can do
// that with Wayland, and only for root. The app hears that Escape is held and
// that someone pressed a key, never which one.
#include "linuxcover.h"
#include <QObject>
#include <functional>
#include <memory>
#include <sys/types.h>
class QLocalServer;
class QLocalSocket;
class QTimer;

namespace flux {
class HoldService final : public QObject {
public:
    // `may` tells whether the app of this person may have it now.
    HoldService(QString place,std::function<bool(uid_t)> may,std::function<std::unique_ptr<Hold>()> make,QObject *parent=nullptr);
    ~HoldService() override;
    bool listening() const;
    bool busy() const {return app;}
private:
    void arrived();
    void step();
    void over(char word);
    const QString place;
    std::function<bool(uid_t)> may;
    std::function<std::unique_ptr<Hold>()> make;
    std::unique_ptr<QLocalServer> server;
    QLocalSocket *app=nullptr; // One at a time.
    int waiting=0;             // Connections, also those that said nothing yet.
    uid_t person=0;
    std::unique_ptr<Hold> hold;
    bool begun=false;
    qint64 leaving=0; // Escape ended it. The app locks this computer first, but not for long.
    qint64 asked=0,told=0,judged=0,seen=0;
    QTimer *clock;
};
}
