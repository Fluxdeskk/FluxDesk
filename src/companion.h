#pragma once
#include "saveddevices.h"
#include "toolchannel.h"
#include "courier.h"
#include <QElapsedTimer>
#include <QWidget>
#include <memory>
class QApplication;
class QLabel;
class QPushButton;

namespace flux {
class Collaboration;
class DocDesk;
// The session tools of a visit that another process on this computer serves.
class PipeTools final : public ToolChannel {
    Q_OBJECT
public:
    PipeTools(Courier *courier,QObject *parent):ToolChannel(parent),courier(courier) {}
    void sendTool(const QByteArray &message) override {courier->send(Courier::SendTool,message);}
    void toolConsumed() override {courier->send(Courier::ToolConsumed);}
    void revokeTools() override {courier->send(Courier::RevokeTools);}
    void withdrawRecording() override {courier->send(Courier::WithdrawRecording);}
    bool spacious() const override {return true;} // Saved access always comes over QUIC.
    // Not while the documents are in another program, which says all of this itself.
    bool aside=false;
    void shareDocuments(bool on) override {if (!aside) courier->send(Courier::ShareDocuments,QByteArray(1,char(on)));}
    void sendDocument(const QByteArray &message,bool large) override {if (!aside) courier->send(Courier::SendDocument,QByteArray(1,char(large))+message);}
    void documentConsumed(qsizetype bytes) override {if (!aside) courier->send(Courier::DocumentConsumed,QByteArray::number(bytes));}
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
    void endRecording(); // For its later visits as well.
    Saved::Device visitor() const;
    void leaveWorkspace();
    void leave(); // The visit is over.
    Courier *courier;
    PipeTools *channel;
    DocDesk *desk;
    std::unique_ptr<Collaboration> tools;
    VisitInfo visit;
    int pads=0;
    bool savedFiles=false,ending=false,over=false;
    QElapsedTimer since;
    QLabel *title,*access,*note;
    QPushButton *sendFile,*showTools,*code,*viewOnly,*remove,*stop;
};
// `host`: the process that serves the visit, as the service names it that
// starts this one. Only tests leave it out.
int runCompanion(QApplication &app,const QString &name,unsigned long host=0);
}
