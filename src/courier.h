#pragma once
#include "model.h"
#include <QLocalSocket>

namespace flux {
// The process that serves this computer before sign-in runs as the system. It
// must not touch anyone's files or show windows, so a companion does both in
// the desktop of whoever is signed in. This connects the two.
class Courier final : public QObject {
    Q_OBJECT
public:
    enum Message : quint8 {
        // To the companion.
        Started=1, ScreenAdded, ScreenRemoved, ControlRevoked, ExtendedTools, ToolsChanged, ToolReceived, PadCount, Route,
        DocumentsReady=20, DocumentReceived,
        // To the host.
        SendTool=32, ToolConsumed, RevokeTools, ViewOnly, Stop, SigningOut, WithdrawRecording,
        SendDocument=48, DocumentConsumed, ShareDocuments,
        // Between the programs of one person, see docdesk.h. The kinds for documents above go on there.
        DeskHello=64, DeskVisit, DeskOpen,
        DeskWelcome=80, DeskYours, DeskArrived
    };
    explicit Courier(QLocalSocket *socket,QObject *parent=nullptr);
    void send(Message kind,const QByteArray &body={});
    void close();
signals:
    void received(int kind,QByteArray body);
    void closed();
private:
    void read();
    QLocalSocket *socket;
    QByteArray buffer;
    bool open=true;
};
// Who is connected, for the window of the companion.
struct VisitInfo {
    QByteArray key;
    QString name,route;
    bool local=false;
    Config cfg;
    int place=0;     // Of its window, counted from the corner, as several may visit.
    QByteArray pack() const;
    static VisitInfo unpack(const QByteArray &data);
};
QByteArray packScreen(int id,const Display &screen);
Display unpackScreen(const QByteArray &data,int &id);
}
