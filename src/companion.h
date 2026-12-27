#pragma once
#include "saveddevices.h"
#include "toolchannel.h"
#include "courier.h"
#include <QElapsedTimer>
#include <QWidget>
class QApplication;
class QLabel;
class QPushButton;

namespace flux {
class Collaboration;
// The session tools of a visit that another process on this computer serves.
class PipeTools final : public ToolChannel {
    Q_OBJECT
public:
    PipeTools(Courier *courier,QObject *parent):ToolChannel(parent),courier(courier) {}
    void sendTool(const QByteArray &message) override {courier->send(Courier::SendTool,message);}
    void toolConsumed() override {courier->send(Courier::ToolConsumed);}
    void revokeTools() override {courier->send(Courier::RevokeTools);}
    bool spacious() const override {return true;} // Saved access always comes over QUIC.
private:
    Courier *const courier;
};
// Says who is connected when no FluxDesk window was open for it, lets people
// here end the visit and handles files with their own rights. See agent.h.
class Companion final : public QWidget {
    Q_OBJECT
public:
    explicit Companion(QLocalSocket *socket);
    ~Companion() override;
private:
    void closeEvent(QCloseEvent *event) override;
    void receive(int kind,const QByteArray &body);
    void begin(const QByteArray &body);
    void describe();
    void forget();
    Saved::Device visitor() const;
    void leaveWorkspace();
    Courier *courier;
    PipeTools *channel;
    std::unique_ptr<Collaboration> tools;
    VisitInfo visit;
    int pads=0;
    bool savedFiles=false,ending=false;
    QElapsedTimer since;
    QLabel *title,*access,*note;
    QPushButton *sendFile,*showTools,*viewOnly,*remove,*stop;
};
int runCompanion(QApplication &app,const QString &name);
}
