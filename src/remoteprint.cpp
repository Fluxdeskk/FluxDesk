#include "remoteprint.h"
#include "language.h"
#include "ipprinter.h"
#include "log.h"
#include "toolchannel.h"
#include "workspace.h"
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSysInfo>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <QtEndian>

namespace flux {
namespace {
using namespace printer;
QByteArray message(char type,QByteArrayView body={}) {
    QByteArray m;
    m.reserve(2+body.size());m.append(prefix);m.append(type);m.append(body);
    return m;
}
// UTF-8 of at most `bytes`, cut between characters.
QByteArray limited(QString text,int bytes) {
    auto utf8=text.toUtf8();
    while (utf8.size()>bytes) {
        text.chop(text.size()>1 && text.back().isLowSurrogate()?2:1);
        utf8=text.toUtf8();
    }
    return utf8;
}
// Text from the other side, or nothing when it is not clean UTF-8.
QString decoded(QByteArrayView bytes) {
    const auto text=QString::fromUtf8(bytes);
    return text.toUtf8()==bytes && !text.contains(QChar::Null)?text:QString();
}
// A title to show. Control and format characters could hide or reorder text.
QString cleanTitle(const QString &title) {
    QString clean;
    for (const QChar c:title) {
        const auto category=c.category();
        if (category!=QChar::Other_Control && category!=QChar::Other_Format && category!=QChar::Other_PrivateUse &&
            category!=QChar::Other_NotAssigned) clean+=c;
    }
    clean=clean.simplified();
    if (clean.size()>120) {
        clean.truncate(120);
        if (clean.back().isHighSurrogate()) clean.chop(1);
    }
    return clean.isEmpty()?tr("Document"):clean;
}
QString localName() {
    auto name=QSysInfo::machineHostName();
    if (const auto dot=name.indexOf('.');dot>0) name.truncate(dot);
    return viewerLabel(name);
}

class CupsBackend final : public PrintBackend {
public:
    explicit CupsBackend(QueueRunner runner) : queue(std::move(runner)) {
        connect(&printer,&IppPrinter::ready,this,&PrintBackend::waiting);
        connect(&printer,&IppPrinter::cancelled,this,&PrintBackend::cancelled);
        connect(&queue,&PrintQueue::added,this,[this](bool ok,QString problem){
            if (!ok) printer.stop();
            emit ready(ok?QString():problem);
        });
    }
    void start(const QString &viewer) override {
        const auto tag=randomTag();
        printer.describe("FluxDesk-"+tag,QString::fromUtf8("FluxDesk – ")+viewerLabel(viewer),tr("FluxDesk session"));
        if (!printer.start()) {
            QTimer::singleShot(0,this,[this]{emit ready(tr("No local port was free for the printer."));});
            return;
        }
        spec=cupsQueue(viewer,printer.uri().toString(),tag);
        queue.add(spec);
    }
    QString printerName() const override {return spec.description;}
    bool next(Job &job) override {
        IppPrinter::Job taken;
        if (!printer.take(taken)) return false;
        job.id=taken.id;job.pdf=std::move(taken.pdf);
        job.options={taken.title,taken.copies,taken.sides,taken.monochrome};
        return true;
    }
    void finish(quint32 id,bool delivered) override {printer.finish(id,delivered);}
private:
    // The queue goes first and the printer after it.
    IppPrinter printer;
    PrintQueue queue;
    QueueSpec spec;
};
class SpoolBackend final : public PrintBackend {
public:
    SpoolBackend(QueueRunner runner,QString folder) : queue(std::move(runner)),folder(std::move(folder)) {
        connect(&queue,&PrintQueue::added,this,[this](bool ok,QString problem){
            if (ok) {
                spool=std::make_unique<SpoolFolder>(spec.port);
                connect(spool.get(),&SpoolFolder::ready,this,&PrintBackend::waiting);
                connect(spool.get(),&SpoolFolder::skipped,this,&PrintBackend::notice);
                spool->start();
            }
            emit ready(ok?QString():problem);
        });
    }
    void start(const QString &viewer) override {
        spec=windowsQueue(viewer,folder,randomTag());
        if (!QDir().mkpath(folder)) {
            qCWarning(lcPrint).noquote()<<"Could not create the folder for printed documents:"<<QDir::toNativeSeparators(folder);
            QTimer::singleShot(0,this,[this]{emit ready(tr("The folder for printed documents could not be created."));});
            return;
        }
        queue.add(spec);
    }
    QString printerName() const override {return spec.name;}
    bool next(Job &job) override {
        if (!spool || !spool->take(job.pdf)) return false;
        job.id=++count;job.options.title=tr("Printed document");
        return true;
    }
    void finish(quint32,bool) override {}
private:
    PrintQueue queue;
    QString folder;
    QueueSpec spec;
    std::unique_ptr<SpoolFolder> spool;
    quint32 count=0;
};
}
// After a no, offers are turned down without asking, so that a viewer cannot
// cover the host's screen with questions. A withdrawn question counts as a no.
qint64 printer::offerPause(int refusals) {return refusals<1?0:qMin<qint64>(20000LL<<qMin(refusals-1,5),300000);}
std::unique_ptr<PrintBackend> cupsPrinter(QueueRunner runner) {return std::make_unique<CupsBackend>(std::move(runner));}
std::unique_ptr<PrintBackend> spoolPrinter(QueueRunner runner,const QString &folder) {
    return std::make_unique<SpoolBackend>(std::move(runner),folder);
}
std::unique_ptr<PrintBackend> systemPrinter(QueueRunner runner) {
#ifdef _WIN32
    return spoolPrinter(std::move(runner),spoolFolder());
#else
    if (!canAddPrinters()) return nullptr;
    return cupsPrinter(std::move(runner));
#endif
}

struct PrintRelay::State {
    PrintRelay *q;
    bool hosting;
    Phase phase=Phase::Off;
    Factory factory;
    std::unique_ptr<PrintBackend> backend;
    Transfer jobs;          // One document at a time, one block in flight.
    QString viewer,printer,title;
    quint32 current=0;      // Host: the document on its way.
    PrintOptions next;      // Viewer: how the document on its way asks to print.
    QElapsedTimer declined; // Host: no new question for a while after a no.
    int refusals=0;         // Host: questions in a row without a yes, for the whole session.
    QElapsedTimer clock;
    std::deque<qint64> arrivals; // Viewer: when the documents of the last minute came.
    bool quiet=false;
    State(PrintRelay *owner,bool host) : q(owner),hosting(host) {clock.start();}
    void refused() {++refusals;declined.start();}
    void out(char type,QByteArrayView body={}) {if (!quiet) emit q->send(message(type,body));}
    void retire() {
        if (!backend) return;
        backend->disconnect(q);
        // It may be in the middle of a signal. Its destructor removes the printer.
        backend.release()->deleteLater();
    }
    void finishCurrent(bool delivered) {
        if (current && backend) backend->finish(current,delivered);
        current=0;
    }
    void reset(bool tell) {
        const bool on=phase!=Phase::Off;
        phase=Phase::Off;
        if (tell && on) out('z');
        jobs.cancel();
        finishCurrent(false);
        retire();
        next={};
    }
    void pump() {
        if (!hosting || phase!=Phase::Active || !backend || current || jobs.busy()) return;
        PrintBackend::Job job;
        if (!backend->next(job)) return;
        current=job.id;
        title=cleanTitle(job.options.title);
        QByteArray info(4,0);
        qToBigEndian(quint16(qBound(1,job.options.copies,99)),info.data());
        info[2]=char(job.options.sides<=2?job.options.sides:0);
        info[3]=char(job.options.monochrome?1:0);
        info+=limited(title,maxTitle);
        out('j',info);
        // One line for each document, without its title, which can name people or what they print.
        const auto size=job.pdf.size();
        qCInfo(lcPrint).noquote()<<QString("Sending print job %1 to the other computer: %2, %3 cop%4.").arg(job.id).arg(Log::size(size))
            .arg(job.options.copies).arg(job.options.copies==1?"y":"ies");
        if (!jobs.offerBytes("document.pdf",std::move(job.pdf))) {
            qCWarning(lcPrint).noquote()<<QString("Could not offer print job %1 of %2 to the other computer.").arg(job.id).arg(Log::size(size));
            finishCurrent(false);
            QTimer::singleShot(0,q,[relay=q]{relay->s->pump();});
        }
    }
};
PrintRelay::PrintRelay(bool hosting,QObject *parent) : QObject(parent),s(std::make_unique<State>(this,hosting)) {
    connect(&s->jobs,&Transfer::send,this,[this](QByteArray data){
        if (s->quiet) return;
        data.prepend(prefix);
        emit send(std::move(data));
    });
    if (hosting) {
        // Documents only go to the viewer. An offer from there is turned down.
        connect(&s->jobs,&Transfer::offered,this,[this]{s->jobs.cancel();});
        connect(&s->jobs,&Transfer::complete,this,[this](bool received){
            if (received || !s->current) return;
            const auto title=s->title;
            s->finishCurrent(true);
            emit sent(title);
            emit notice(tr("Sent “%1” to the other computer.").arg(title));
            QTimer::singleShot(0,this,[this]{s->pump();});
        });
        connect(&s->jobs,&Transfer::stopped,this,[this](bool outgoing){
            if (!outgoing || !s->current) return;
            qCWarning(lcPrint).noquote()<<QString("Print job %1 did not reach the other computer.").arg(s->current);
            const auto title=s->title;
            s->finishCurrent(false);
            if (s->phase==Phase::Active) emit notice(tr("“%1” did not reach the other computer.").arg(title));
            QTimer::singleShot(0,this,[this]{s->pump();});
        });
        return;
    }
    connect(&s->jobs,&Transfer::offered,this,[this]{
        // Only while the printers are shared, and only what a preview takes.
        if (s->phase!=Phase::Active) return s->jobs.cancel();
        // A few documents a minute, so that the other side cannot keep this
        // computer printing or rendering. The host hears that it failed.
        const auto now=s->clock.elapsed();
        while (!s->arrivals.empty() && now-s->arrivals.front()>=60000) s->arrivals.pop_front();
        if (int(s->arrivals.size())>=maxDocuments) {
            qCInfo(lcPrint)<<"Turned down a document from the other computer, which sent more than"<<maxDocuments<<"in a minute.";
            const auto title=std::exchange(s->next,{}).title;
            s->jobs.cancel();
            return emit notice(tr("“%1” was turned down. The other computer sent more than %2 documents in a minute.")
                               .arg(title.isEmpty()?tr("Document"):title).arg(maxDocuments));
        }
        s->arrivals.push_back(now);
        s->jobs.acceptBytes(printLimit);
    });
    connect(&s->jobs,&Transfer::receivedBytes,this,[this](QByteArray pdf){
        if (s->phase!=Phase::Active) return;
        auto options=std::exchange(s->next,{});
        if (options.title.isEmpty()) options.title=tr("Document");
        emit document(std::move(pdf),options);
    });
}
PrintRelay::~PrintRelay() {
    s->quiet=true;
    s->jobs.disconnect(this);
    s->phase=Phase::Off;
    // Not inside a signal of the printer, so it can go at once.
    s->backend.reset();
}
PrintRelay::Phase PrintRelay::phase() const {return s->phase;}
QString PrintRelay::printerName() const {return s->printer;}
void PrintRelay::setFactory(Factory factory) {s->factory=std::move(factory);}
void PrintRelay::receive(const QByteArray &m) {
    if (s->quiet || m.size()<2 || m[0]!=prefix || m.size()>maxMessage) return;
    const char type=m[1];
    // Upper case letters belong to the document transfer.
    if (type>='A' && type<='Z') return s->jobs.receive(m.mid(1));
    const auto body=QByteArrayView(m).sliced(2);
    if (s->hosting) {
        if (type=='o') {
            const auto name=decoded(body);
            if (body.isEmpty() || body.size()>maxName || name.isEmpty()) return;
            if (s->phase!=Phase::Off) return s->out('n',QByteArray(1,char(Busy)));
            if (!s->factory) return s->out('n',QByteArray(1,char(Unavailable)));
            if (s->declined.isValid() && s->declined.elapsed()<offerPause(s->refusals)) return s->out('n',QByteArray(1,char(Declined)));
            s->viewer=viewerLabel(name);
            s->phase=Phase::Asking;
            emit changed();
            emit asked(s->viewer);
        } else if (type=='z' && body.isEmpty() && s->phase!=Phase::Off) {
            const bool added=s->phase==Phase::Active || s->phase==Phase::Adding;
            // Withdrawing and offering again must not get around the pause.
            if (s->phase==Phase::Asking) s->refused();
            s->reset(false);
            emit changed();
            emit notice(added?tr("The other person stopped sharing their printers. The printer was removed."):
                              tr("The other person withdrew the offer of their printers."));
        }
        return;
    }
    switch (type) {
    case 'a': {
        const auto name=decoded(body);
        if (s->phase!=Phase::Offered || name.isEmpty() || body.size()>128) return;
        s->printer=cleanTitle(name);
        s->phase=Phase::Active;
        emit changed();
        emit notice(tr("The other computer added the printer “%1”. Documents printed to it come here.").arg(s->printer));
        return;
    }
    case 'n': {
        if (s->phase!=Phase::Offered || body.size()!=1) return;
        s->phase=Phase::Off;
        emit changed();
        const auto why=quint8(body[0]);
        emit notice(why==Declined?tr("The other person did not add the printer."):
                    why==Unavailable?tr("The other computer cannot add printers."):
                    why==Busy?tr("The other computer is already busy with a printer."):
                    tr("The other computer could not add the printer."));
        return;
    }
    case 'z':
        if (!body.isEmpty() || s->phase==Phase::Off) return;
        s->reset(false);
        emit changed();
        emit notice(tr("The other computer removed the printer."));
        return;
    case 'j': {
        if (s->phase!=Phase::Active || body.size()<4 || body.size()>4+maxTitle) return;
        const auto title=decoded(body.sliced(4));
        if (body.size()>4 && title.isEmpty()) return;
        const int copies=qFromBigEndian<quint16>(body.data());
        PrintOptions options;
        options.title=cleanTitle(title);
        options.copies=copies>=1 && copies<=99?copies:1;
        options.sides=quint8(body[2])<=2?quint8(body[2]):0;
        options.monochrome=body[3]==1;
        s->next=options;
        return;
    }
    default:
        return;
    }
}
void PrintRelay::offer(const QString &name) {
    if (s->hosting || s->quiet || s->phase!=Phase::Off) return;
    s->phase=Phase::Offered;
    s->out('o',limited(viewerLabel(name),maxName));
    emit changed();
}
void PrintRelay::approve() {
    if (!s->hosting || s->phase!=Phase::Asking) return;
    s->refusals=0;
    s->backend=s->factory?s->factory():nullptr;
    if (!s->backend) {
        qCInfo(lcPrint)<<"This computer cannot add a printer, so the offer of printers was turned down.";
        s->phase=Phase::Off;
        s->out('n',QByteArray(1,char(Unavailable)));
        emit changed();
        emit notice(tr("This computer cannot add a printer."));
        return;
    }
    s->phase=Phase::Adding;
    auto *backend=s->backend.get();
    connect(backend,&PrintBackend::ready,this,[this](QString problem){
        if (s->phase!=Phase::Adding) return;
        if (!problem.isEmpty()) {
            s->phase=Phase::Off;
            s->out('n',QByteArray(1,char(Failed)));
            s->retire();
            emit changed();
            emit notice(problem);
            return;
        }
        s->printer=s->backend->printerName();
        s->phase=Phase::Active;
        s->out('a',limited(s->printer,128));
        emit changed();
        emit notice(tr("Added the printer “%1”. What programs here print to it goes to the other person.").arg(s->printer));
        s->pump();
    });
    connect(backend,&PrintBackend::waiting,this,[this]{s->pump();});
    connect(backend,&PrintBackend::cancelled,this,[this](quint32 id){if (id==s->current) s->jobs.cancel();});
    connect(backend,&PrintBackend::notice,this,&PrintRelay::notice);
    emit changed();
    backend->start(s->viewer);
}
void PrintRelay::decline() {
    if (!s->hosting || s->phase!=Phase::Asking) return;
    s->phase=Phase::Off;
    s->refused();
    s->out('n',QByteArray(1,char(Declined)));
    emit changed();
}
void PrintRelay::stop() {
    if (s->phase==Phase::Off) return;
    if (s->phase==Phase::Asking) return decline();
    s->reset(true);
    emit changed();
    emit notice(s->hosting?tr("Removed the printer."):tr("Your printers are no longer shared."));
}
void PrintRelay::end() {
    s->quiet=true;
    if (s->phase==Phase::Off) return;
    s->reset(false);
    emit changed();
}

PrintPanel::PrintPanel(bool host,ToolChannel *channel,QWidget *parent) : QWidget(parent),relay(host),hosting(host) {
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    status=new QLabel;status->setObjectName("note");status->setTextFormat(Qt::PlainText);status->setWordWrap(true);
    v->addWidget(status);
    auto *row=new QHBoxLayout;v->addLayout(row);
    action=new QPushButton;action->setAutoDefault(false);action->setObjectName(hosting?"danger":"remotePrinting");
    row->addWidget(action);
    if (!hosting) {
        direct=new QCheckBox(tr("Print without asking on my default printer"));
        direct->setObjectName("printWithoutAsking");
        direct->setToolTip(tr("Documents from the other computer print at once instead of opening in a preview. Only for people you trust."));
        direct->setChecked(QSettings().value("printWithoutAsking",false).toBool());
        connect(direct,&QCheckBox::toggled,this,[this](bool on){QSettings().setValue("printWithoutAsking",on);refresh();});
        row->addWidget(direct);
    }
    row->addStretch();
    connect(action,&QPushButton::clicked,this,&PrintPanel::act);
    connect(&relay,&PrintRelay::send,this,&PrintPanel::send);
    connect(&relay,&PrintRelay::notice,this,&PrintPanel::notice);
    connect(&relay,&PrintRelay::changed,this,&PrintPanel::refresh);
    connect(&relay,&PrintRelay::asked,this,&PrintPanel::ask);
    connect(&relay,&PrintRelay::document,this,&PrintPanel::open);
    connect(&relay,&PrintRelay::sent,this,[]{Workspace::log("Print job","Sent to the viewer");});
    if (hosting) {
        if (canAddPrinters()) relay.setFactory([]{return systemPrinter();});
    } else if (channel) {
        // Offer only to a host that states the ability. Older ones never
        // see a printing message.
        auto update=[this](Abilities abilities){shared=abilities&RemotePrinting;refresh();};
        update(channel->abilities());
        connect(channel,&ToolChannel::abilitiesChanged,this,update);
    }
    refresh();
}
PrintPanel::~PrintPanel()=default;
void PrintPanel::receive(const QByteArray &message) {if (!ended) relay.receive(message);}
void PrintPanel::end() {
    ended=true;
    if (question) question->reject();
    relay.end();
    refresh();
}
void PrintPanel::refresh() {
    using Phase=PrintRelay::Phase;
    const auto phase=relay.phase();
    if (question && phase!=Phase::Asking) question->reject();
    // Documents that wait for a preview go when sharing stops.
    if (ended || phase!=Phase::Active) waiting.clear();
    // Activity records the changes, without names or documents.
    if (phase!=shown) {
        const auto *event=hosting?"Remote printer":"Remote printing";
        if (phase==Phase::Active) Workspace::log(event,hosting?"Added":"Printers shared");
        else if (shown==Phase::Active) Workspace::log(event,hosting?"Removed":"Stopped");
        shown=phase;
    }
    const auto name=relay.printerName();
    if (hosting) {
        setVisible(!ended && phase!=Phase::Off);
        action->setText(tr("Remove the printer"));
        action->setVisible(phase==Phase::Adding || phase==Phase::Active);
        status->setText(phase==Phase::Asking?tr("The other person offers their printers."):
                        phase==Phase::Adding?tr("Adding the printer…"):
                        tr("Programs here can print to “%1”. Each document goes to the other person.").arg(name));
        return;
    }
    setVisible(!ended && (shared || phase!=Phase::Off));
    action->setText(phase==Phase::Off?tr("Offer my printers…"):
                    phase==Phase::Offered?tr("Withdraw the offer"):tr("Stop sharing printers"));
    const bool now=direct && direct->isChecked();
    status->setText(phase==Phase::Off?tr("The other computer can print on your printers once you offer them."):
                    phase==Phase::Offered?tr("Waiting for the other person to add the printer…"):
                    (now?tr("The other computer prints to “%1”. Documents print here on your default printer."):
                        tr("The other computer prints to “%1”. Documents open here in a print preview.")).arg(name));
}
void PrintPanel::act() {
    if (hosting || relay.phase()!=PrintRelay::Phase::Off) return relay.stop();
    const auto name=localName();
    auto *box=new QMessageBox(QMessageBox::Question,tr("Share your printers"),
        tr("Let the other computer print on the printers of this computer?"),QMessageBox::Yes|QMessageBox::No,this);
    box->setInformativeText(tr("It adds a printer called “FluxDesk – %1” there. Each document opens here in a print "
        "preview before anything prints, unless you turn on printing without asking. You can stop at any time, and the "
        "printer goes away when the session ends.").arg(name));
    box->setDefaultButton(QMessageBox::No);box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box,&QMessageBox::finished,this,[this,name](int result){
        if (result==QMessageBox::Yes && !ended && shared) relay.offer(name);
    });
    box->open();
}
void PrintPanel::ask(const QString &viewer) {
    if (question) question->reject();
    // The person here has to answer, so the session tools come forward.
    if (auto *w=window()) {w->showNormal();w->raise();w->activateWindow();}
    auto *box=new QMessageBox(QMessageBox::Question,tr("Add a printer"),
        tr("The other person offers their printers. Add a printer called “FluxDesk – %1” on this computer?").arg(viewer),
        QMessageBox::Yes|QMessageBox::No,this);
    box->setTextFormat(Qt::PlainText);
    box->setInformativeText(tr("Programs here can print to it until the session ends or either of you stops it. "
                            "Each document goes to the other person as a PDF."));
    box->setDefaultButton(QMessageBox::No);box->setAttribute(Qt::WA_DeleteOnClose);
    question=box;
    connect(box,&QMessageBox::finished,this,[this](int result){
        if (relay.phase()!=PrintRelay::Phase::Asking) return;
        if (result==QMessageBox::Yes) relay.approve();
        else relay.decline();
    });
    emit notice(tr("The other person offers their printers. Answer in session tools."));
    box->open();
}
void PrintPanel::open(QByteArray pdf,PrintOptions options) {
    Workspace::log("Print job","Received");
    // The pages of a document stay in memory until its preview closes, so
    // one is shown at a time and only a few wait behind it.
    if (!showing) return present(std::move(pdf),options);
    if (int(waiting.size())>=printer::maxWaiting) {
        qCInfo(lcPrint).noquote()<<QString("Skipped a document of %1: %2 others wait for the open print preview.")
            .arg(Log::size(pdf.size())).arg(waiting.size());
        return emit notice(tr("“%1” was skipped while other documents were waiting for the open preview.").arg(options.title));
    }
    waiting.push_back({std::move(pdf),options});
    emit notice(tr("“%1” opens once the open preview is closed.").arg(options.title));
}
void PrintPanel::present(QByteArray pdf,PrintOptions options) {
    showing=true;
    auto *watcher=new QFutureWatcher<QList<QImage>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,options,bytes=pdf.size()]{
        watcher->deleteLater();
        if (ended) return advance();
        auto pages=watcher->result();
        if (pages.isEmpty()) {
            emit notice(tr("Cannot show “%1”. FluxDesk prints unencrypted PDFs up to 12 pages and 20 MiB.").arg(options.title));
            return advance();
        }
        // Without asking only up to 12 sheets, copies included. A larger
        // document opens in the preview instead.
        QString printer;
        const auto what=QString("a document of %1 page%2 and %3").arg(pages.size()).arg(pages.size()==1?"":"s").arg(Log::size(bytes));
        if (direct && direct->isChecked() && printsUnasked(pages.size(),options.copies) && printPages(pages,options,&printer)) {
            qCInfo(lcPrint).noquote()<<QString("Printed %1 on \"%2\" without asking, %3 cop%4.").arg(what,printer).arg(options.copies)
                .arg(options.copies==1?"y":"ies");
            emit notice(tr("Printed “%1” on %2.").arg(options.title,printer));
            return advance();
        }
        auto *dialog=previewPages(nullptr,std::move(pages),options); // It may outlast the session.
        if (!dialog) return advance();
        qCInfo(lcPrint).noquote()<<QString("Opened %1 in the print preview.").arg(what);
        connect(dialog,&QObject::destroyed,this,&PrintPanel::advance);
        emit notice(tr("“%1” is ready. Choose a printer in the preview.").arg(options.title));
    });
    watcher->setFuture(QtConcurrent::run(&renderPdf,std::move(pdf)));
}
void PrintPanel::advance() {
    showing=false;
    if (ended || waiting.empty()) return waiting.clear();
    auto next=std::move(waiting.front());
    waiting.pop_front();
    present(std::move(next.pdf),next.options);
}
}
