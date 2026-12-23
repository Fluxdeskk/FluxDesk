#pragma once
// Printing from the host on the viewer's printers. The viewer offers them,
// and the person at the host agrees to a printer called "FluxDesk – <viewer>".
// Programs at the host print to it, and each document reaches the viewer as a
// PDF that opens in a print preview there. Either side can stop at any time,
// and the printer goes away with the session.
#include "printing.h"
#include "printqueue.h"
#include "transfer.h"
#include <QPointer>
#include <QWidget>
#include <deque>
#include <functional>
#include <memory>
class QCheckBox;
class QLabel;
class QMessageBox;
class QPushButton;

namespace flux {
class ToolChannel;
namespace printer {
// The messages travel on the Files tool after this letter, so they go the
// way file transfers go. The session refuses anything larger than maxMessage,
// counting the tool's own byte, and older versions never receive them: the
// viewer offers only to a host that states the RemotePrinting ability, and
// the host sends nothing but answers to that offer.
constexpr char prefix='J';
constexpr int maxMessage=32768+16;
constexpr int maxName=64;       // Bytes of the name in an offer.
constexpr int maxTitle=200;     // Bytes of a document title.
enum Refusal : quint8 {Declined,Unavailable,Failed,Busy};
// The viewer takes at most this many documents a minute and turns down the
// rest, and one preview is open at a time with at most maxWaiting behind it.
constexpr int maxDocuments=10;
constexpr int maxWaiting=2;
// How long the host turns down offers after `refusals` questions in a row
// were answered with no or withdrawn: 20 seconds, doubling up to 5 minutes.
qint64 offerPause(int refusals);
}

// What the host adds to its system for one approved offer.
class PrintBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    struct Job {quint32 id=0;PrintOptions options;QByteArray pdf;};
    // Adds the printer. Emits ready() once, with a problem if that failed.
    virtual void start(const QString &viewer)=0;
    virtual QString printerName() const=0;
    // The oldest finished document. False when none waits.
    virtual bool next(Job &job)=0;
    virtual void finish(quint32 id,bool delivered)=0;
signals:
    void ready(QString problem);
    void waiting();
    void cancelled(quint32 id);   // A document that was taken.
    void notice(QString message);
};
// The IPP printer with a CUPS queue in front, for macOS and Linux.
std::unique_ptr<PrintBackend> cupsPrinter(QueueRunner runner);
// The Microsoft Print to PDF driver on a file in `folder`, for Windows.
std::unique_ptr<PrintBackend> spoolPrinter(QueueRunner runner,const QString &folder);
// The one for this system, or nothing when it cannot add a printer.
std::unique_ptr<PrintBackend> systemPrinter(QueueRunner runner={});

class PrintRelay final : public QObject {
    Q_OBJECT
public:
    enum class Phase {Off,Offered,Asking,Adding,Active};
    using Factory=std::function<std::unique_ptr<PrintBackend>()>;
    explicit PrintRelay(bool hosting,QObject *parent=nullptr);
    ~PrintRelay() override;
    // A message that starts with the prefix.
    void receive(const QByteArray &message);
    Phase phase() const;
    QString printerName() const;
    // Viewer: offer the printers here under this name.
    void offer(const QString &name);
    // Host: how to make a printer, or none when this system cannot.
    void setFactory(Factory factory);
    void approve();
    void decline();
    // Either side: stop, and tell the other.
    void stop();
    // The session or its tools ended. Nothing more is sent.
    void end();
signals:
    void send(QByteArray message);
    void changed();
    void notice(QString message);
    void asked(QString viewer);                                 // Host.
    void sent(QString title);                                   // Host.
    void document(QByteArray pdf,flux::PrintOptions options);   // Viewer.
private:
    struct State;
    std::unique_ptr<State> s;
};

// The part of the session tools that shows this and asks the questions.
class PrintPanel final : public QWidget {
    Q_OBJECT
public:
    PrintPanel(bool hosting,ToolChannel *channel,QWidget *parent=nullptr);
    ~PrintPanel() override;
    void receive(const QByteArray &message);
    void end();
signals:
    void send(QByteArray message);
    void notice(QString message);
private:
    void refresh();
    void act();
    void ask(const QString &viewer);
    void open(QByteArray pdf,PrintOptions options);
    void present(QByteArray pdf,PrintOptions options);
    void advance();
    PrintRelay relay;
    bool hosting,shared=false,ended=false;
    PrintRelay::Phase shown=PrintRelay::Phase::Off;
    bool showing=false;   // A document renders or its preview is open.
    struct Waiting {QByteArray pdf;PrintOptions options;};
    std::deque<Waiting> waiting;
    QLabel *status;
    QPushButton *action;
    QCheckBox *direct=nullptr;
    QPointer<QMessageBox> question;
};
}
