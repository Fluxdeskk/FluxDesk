#include "collaboration.h"
#include "codewindow.h"
#include "language.h"
#include "brandinfo.h"
#include "parts.h"
#include "localclipboard.h"
#include "log.h"
#include <optional>
#include "sessionrecorder.h"
#include "archivequeue.h"
#include "managed.h"
#include "design.h"
#include "camera.h"
#include "workspace.h"
#include "printing.h"
#include "remoteprint.h"
#include "usbshare.h"
#include "folder.h"
#include "dragcatcher.h"
#include "dropfolder.h"
#include "viewer.h"
#include "filelist.h"
#include <QMessageBox>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QPointer>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QStandardPaths>
#include <QUrl>
#include <QRegularExpression>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QThreadPool>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QtEndian>

namespace flux {
namespace {
// A file manager that hangs must not keep this app from quitting, as the pool
// that everything else shares would.
QThreadPool *lookups() {static auto *pool=new QThreadPool;return pool;}
}
namespace {
// The viewing sessions of this app that share the clipboard. With one, a copy
// goes there at once. With several, each gets it when it is used next, so that
// what is copied for one computer does not reach all the others.
QList<Collaboration *> sharers;
constexpr int inlineClipboard=24<<10; // Larger contents yield to the display and input.
constexpr auto clipboardName="Clipboard-";
// The person recording learns when it starts that a workspace receives a copy.
QString collected(QWidget *tools,const QString &text) {
    const auto notice=ArchiveQueue::notice();
    for (auto *line:tools->findChildren<QLabel *>("note"))
        if (line->property("archiveNotice").toBool()) {line->setText(notice);line->setVisible(!notice.isEmpty());}
    return notice.isEmpty()?text:text+" "+notice;
}
QLabel *label(QString message) {
    auto *l=new QLabel(message);l->setObjectName("note");l->setTextFormat(Qt::PlainText);l->setWordWrap(true);return l;
}
QPushButton *button(QLayout *row,QString text,std::function<void()> run,QString style={}) {
    auto *b=new QPushButton(text);b->setObjectName(style);b->setAutoDefault(false);row->addWidget(b);
    QObject::connect(b,&QPushButton::clicked,b,std::move(run));return b;
}
QVBoxLayout *tab(QTabWidget *tabs,QString title) {
    auto *w=new QWidget;tabs->addTab(w,title);auto *v=new QVBoxLayout(w);v->setContentsMargins(14,14,14,14);v->setSpacing(12);return v;
}
}
class InkOverlay final : public QWidget {
    static constexpr qint64 fade=350000;
    struct Ink {
        QPointF from,to;qint64 expires;bool laser;
        QRect area() const {return QRectF(from,to).normalized().toAlignedRect().adjusted(-9,-9,9,9);}
    };
    QList<Ink> strokes;
    QTimer timer;
    int current=-1;
public:
    InkOverlay():QWidget(nullptr,Qt::Tool|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|
                                Qt::WindowTransparentForInput|Qt::WindowDoesNotAcceptFocus) {
        setAttribute(Qt::WA_TranslucentBackground);setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        connect(&timer,&QTimer::timeout,this,[this]{
            // Only what fades looks different. Whatever is painted here also has to be captured and compared.
            const auto now=micros();
            QRegion news;
            for (const auto &s:strokes) if (s.expires-now<fade) news+=s.area();
            strokes.removeIf([now](const Ink &s){return s.expires<=now;});
            if (strokes.isEmpty()) {hide();timer.stop();} else if (!news.isEmpty()) update(news);
        });
    }
    void draw(const Display &display,int id,int mode,quint16 x,quint16 y) {
        QScreen *screen=nullptr;
        for (auto *s:QApplication::screens()) {
#ifdef _WIN32
            // Qt names a monitor after its model if it can. Scaling keeps the
            // corner where Windows has it.
            if (s->name()==display.id || s->geometry().topLeft()==display.bounds.topLeft()) {screen=s;break;}
#else
            if (s->geometry()==display.bounds) {screen=s;break;}
#endif
        }
        if (!screen) return;
        if (current!=id || geometry()!=screen->geometry()) {
            strokes.clear();current=id;setScreen(screen);setGeometry(screen->geometry());
        }
        const QPointF pos(double(x)*(width()-1)/65535,double(y)*(height()-1)/65535);
        const auto now=micros();
        QRegion news;
        if (mode==1) strokes.removeIf([&](const Ink &s){if (s.laser) news+=s.area();return s.laser;});
        auto start=mode==2 && !strokes.isEmpty() && !strokes.last().laser ? strokes.last().to : pos;
        if (strokes.size()>=240) news+=strokes.takeFirst().area();
        strokes.append({start,pos,now+(mode==1?700000:4000000),mode==1});
        news+=strokes.last().area();
        if (!isVisible()) show();
        if (!timer.isActive()) timer.start(40);
        update(news);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto now=micros();
        for (auto s:strokes) {
            p.setOpacity(qBound(0.,double(s.expires-now)/fade,1.));
            if (s.laser) {
                p.setPen(QPen(Qt::white,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(QColor("#f43452"));p.drawRect(QRectF(s.to.x()-7,s.to.y()-7,14,14));
            } else {
                p.setPen(QPen(QColor("#f43452"),5,Qt::SolidLine,Qt::RoundCap));
                if (s.from==s.to) p.drawPoint(s.to);else p.drawLine(s.from,s.to);
            }
        }
    }
};
class BoardCanvas final : public QWidget {
    QImage image{960,540,QImage::Format_RGB32};
    QPoint start;
    bool down=false;
    qint64 last=0;
    std::function<void(QByteArray)> transmit;
    QPoint point(QMouseEvent *e) const {
        return {qBound(0,e->pos().x()*960/width(),959),qBound(0,e->pos().y()*540/height(),539)};
    }
    void line(QPoint a,QPoint b,QColor color) {
        QPainter p(&image);p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(color,4,Qt::SolidLine,Qt::RoundCap));p.drawLine(a,b);update();
    }
    void draw(QPoint end) {
        QByteArray data;
        for (int n:{start.x(),start.y(),end.x(),end.y()}) {
            data.append(char(n>>8));data.append(char(n));
        }
        line(start,end,QColor("#1456eb"));start=end;last=micros();transmit(data);
    }
public:
    explicit BoardCanvas(std::function<void(QByteArray)> fn):transmit(std::move(fn)) {
        image.fill(Qt::white);setCursor(Qt::CrossCursor);setMinimumSize(390,200);
    }
    void clear() {image.fill(Qt::white);update();}
    void receive(const QByteArray &b) {
        if (b=="!") return clear();
        if (b.size()!=8) return;
        auto get=[&](int i){return int(qFromBigEndian<quint16>(b.constData()+i));};
        QPoint a(get(0),get(2)),c(get(4),get(6));
        if (image.rect().contains(a) && image.rect().contains(c)) line(a,c,QColor("#087958"));
    }
    void paintEvent(QPaintEvent *) override {QPainter p(this);p.drawImage(rect(),image);p.setPen(ui::colors().outline);p.drawRect(rect().adjusted(0,0,-1,-1));}
    void mousePressEvent(QMouseEvent *e) override {if (e->button()==Qt::LeftButton) {down=true;start=point(e);}}
    void mouseMoveEvent(QMouseEvent *e) override {if (down && micros()-last>16000) draw(point(e));}
    void mouseReleaseEvent(QMouseEvent *e) override {if (down) {draw(point(e));down=false;}}
};

Collaboration::Collaboration(Link *link,bool host) : Collaboration(new LinkTools(link,nullptr),host) {
    channel->setParent(this);
    if (host) return;
    recorder=new SessionRecorder(link,this);
    connect(recorder,&SessionRecorder::attend,this,&Collaboration::recorded);
    connect(recorder,&SessionRecorder::changed,this,&Collaboration::showRecordings);
    connect(recorder,&SessionRecorder::notice,this,&Collaboration::tell);
    connect(recorder,&SessionRecorder::announce,this,[this](const QByteArray &code){
        send(Recording,code);
        if (code=="R") tell(collected(this,recorder->automatic()?tr("This session is being recorded."):tr("Recording…")));
        if (code=="A") tell(collected(this,tr("Recording system audio…")));
    });
}
Collaboration::Collaboration(ToolChannel *messages,bool host) : folderLookup(&folderAt),channel(messages),hosting(host) {
    transfer.setParent(this);transfer.setObjectName("files");
    images.setParent(this);images.setObjectName("images");
    clipOut.setParent(this);clipIn.setParent(this);
    // Each direction has a transfer of its own, so both may copy at once.
    connect(&clipOut,&Transfer::send,this,[this](const QByteArray &data){send(Clipboard,QByteArray("\0\1",2)+data);});
    connect(&clipIn,&Transfer::send,this,[this](const QByteArray &data){send(Clipboard,QByteArray("\0\2",2)+data);});
    connect(&clipOut,&Transfer::stopped,this,[this]{if (awaited && !clipOut.busy()) {awaited=0;emit pasteReady();}});
    connect(&clipIn,&Transfer::offered,this,[this]{
        const auto name=clipIn.name();bool ok=false;
        incoming={name.startsWith(clipboardName)?name.mid(int(qstrlen(clipboardName))).toUInt(&ok):0,LocalClipboard::shared().revision(),{}};
        if (!ok || !syncing()) return clipIn.cancel();
        newest=incoming.serial;forgetCopies();
        clipIn.acceptBytes(ClipboardContents::maxPacked);
    });
    connect(&clipIn,&Transfer::receivedBytes,this,[this](const QByteArray &data){incoming.packed=data;unpack(std::exchange(incoming,{}));});
    copyLimit.setSingleShot(true);
    connect(&copyLimit,&QTimer::timeout,this,&Collaboration::copySettled);
    syncTimer.setSingleShot(true);
    connect(&syncTimer,&QTimer::timeout,this,[this]{shareClipboard(false);});
    connect(&LocalClipboard::shared(),&LocalClipboard::changed,this,[this]{
        forgetCopies(); // What is here now is newer.
        // Programs often write it in several steps.
        if (syncing()) {passing=false;syncTimer.start(80);}
    });
    setWindowTitle(tr("FluxDesk · Session tools"));resize(680,540);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(18,18,18,18);v->setSpacing(10);
    tabs=new QTabWidget;v->addWidget(tabs,1);
    status=label(tr("Only available during this connection."));
    auto *foot=new QHBoxLayout;v->addLayout(foot);foot->addWidget(status,1);foot->addWidget(parts::label(brand::madeBy(),"maker"));
    if (host) button(v,tr("Revoke session tools"),[this]{onlyRecording=false;channel->revokeTools();},"danger");
    connect(this,&Collaboration::outgoing,channel,&ToolChannel::sendTool);
    connect(channel,&ToolChannel::started,this,[this](Config cfg,bool host){
        negotiating=!host && cfg.toolsOffered;
        screens=cfg.screens;controlled=cfg.control;
        if (recorder) recorder->setSound(cfg.audio);
        setProperty("displays",int(cfg.screens.size()));
    });
    connect(channel,&ToolChannel::displayAdded,this,[this](int id,const Display &screen){
        if (id>=0 && id<screens.size()) screens[id]=screen;
        else if (id==screens.size()) screens.append(screen);
        setProperty("displays",int(screens.size()));
    });
    connect(channel,&ToolChannel::displayRemoved,this,[this](int id){
        if (id>=0 && id<screens.size()) {screens[id].removed=true;latest[id]={};}
        if (recorder) recorder->removed(id);
        while (!screens.isEmpty() && screens.last().removed) screens.removeLast();
        setProperty("displays",int(screens.size()));
    });
    connect(channel,&ToolChannel::controlRevoked,this,[this]{
        controlled=false;places.clear();fetches.clear();catcher.reset();
        // Whoever may only watch from now on shares no clipboard by itself.
        withdrawn=true;syncChanged();
    });
    connect(channel,&ToolChannel::extendedTools,this,[this]{extended=true;transfer.enableWindow();images.enableWindow();clipOut.enableWindow();clipIn.enableWindow();});
    connect(channel,&ToolChannel::toolsChanged,this,&Collaboration::openTools);
    connect(&transfer,&FileTransfer::consumed,channel,&ToolChannel::toolConsumed);
    connect(channel,&ToolChannel::toolReceived,this,[this](QByteArray data){
        // Hold the transport credit until the file worker consumes the block.
        if (data.size()>=2 && data[0]==Files && (flags&Files) && !QByteArrayView("TUVMJG").contains(data[1]) && !data.startsWith("\x04Z3") &&
            !(listing && (data[1]=='L' || data[1]=='Q')))
            return transfer.receive(data.mid(1));
        deliver(std::move(data));
        channel->toolConsumed();
    });
    connect(channel,&ToolChannel::finished,this,[this]{transfer.interrupt();openTools(0);});
    // Text that both write needs no permission, as it touches nothing on either computer.
    // Only a workspace that keeps text from leaving through the clipboard keeps this off too, also from now on.
    auto *all=&SharedDocs::here();
    all->setAllowed(!Managed::denied("clipboardSync"));
    documents=std::make_unique<DocLine>(all,host,host?tr("The viewer"):tr("The other computer"));
    auto *line=documents.get();
    carry(channel,line);
    connect(all,&SharedDocs::listChanged,this,&Collaboration::codeChanged);
    connect(all,&SharedDocs::circlesChanged,this,&Collaboration::codeChanged);
    connect(all,&SharedDocs::allowedChanged,this,[this,channel=channel](bool on){channel->shareDocuments(on);emit codeChanged();});
    connect(all,&SharedDocs::arrived,this,[this,line](SharedDoc *doc,DocLine *from){
        if (from!=line) return;
        emit codeArrived();
        emit notice(tr("%1 shares “%2” with you. Open it with Shared code.").arg(line->name(),doc->title()));
    });
    channel->shareDocuments(all->allowed());
}
void carry(ToolChannel *channel,DocLine *line) {
    QObject::connect(line,&DocLine::send,channel,&ToolChannel::sendDocument);
    QObject::connect(channel,&ToolChannel::documentsReady,line,[line](bool on,const QByteArray &mark){if (on) line->bind(mark);line->setAble(on);});
    QObject::connect(channel,&ToolChannel::documentReceived,line,[line,channel](const QByteArray &m){line->receive(m);channel->documentConsumed(m.size());});
    QObject::connect(channel,&ToolChannel::started,line,[line]{line->setLive(true);});
    QObject::connect(channel,&ToolChannel::finished,line,[line]{line->setAble(false);line->setLive(false);});
}
bool Collaboration::canCode() const {return documents && SharedDocs::here().allowed();}
bool Collaboration::codeNews() const {return canCode() && SharedDocs::here().news(hosting?nullptr:documents.get());}
void Collaboration::openCode() {if (canCode()) CodeWindow::open(hosting?nullptr:documents.get());}
void Collaboration::setPeer(const QString &name,bool known) {if (documents) documents->setName(name,known);}
Collaboration::~Collaboration() {
    // A disconnect may destroy the viewer windows before this dialog.
    // Finalize local output without posting notices into the closing session.
    blockSignals(true);ui::silenceDialogs(this);
    sharers.removeAll(this);
    if (camera) camera->stop();
    delete std::exchange(recorder,nullptr);
}
void Collaboration::present() {
    if (!flags) return;
    showNormal();raise();activateWindow();
}
void Collaboration::hideEvent(QHideEvent *event) {
    QDialog::hideEvent(event);
    if (hosting && listing) listing->hide();
}
QString Collaboration::fileAction() const {
    if (!(flags&Files)) return {};
    if (transfer.pending()) return tr("Save file…");
    return transfer.busy() || packing?tr("File transfer"):tr("Send file…");
}
void Collaboration::updateFileAction() {
    auto action=fileAction();
    if (action==lastFileAction) return;
    lastFileAction=action;
    emit fileActionChanged(action);
}
void Collaboration::sendFile() {
    if (!(flags&Files) || !filesPage) return;
    const bool fromShortcut=!isVisible();
    tabs->setCurrentWidget(filesPage);
    present();
    for (auto *dialog:findChildren<QFileDialog *>()) if (dialog->isVisible()) {
        dialog->raise();dialog->activateWindow();return;
    }
    if (transfer.pending()) return chooseDestination();
    if (transfer.busy() || packing) return;
    auto *picker=openFile(false,[this](QString path){
        if (transfer.busy() || packing) return tell(tr("Finish the current transfer first."));
        offerPath(path);
    });
    connect(picker,&QDialog::finished,this,[this,fromShortcut](int result){
        if (tabs->currentWidget()==filesPage && !transfer.pending() &&
            (fromShortcut || (hosting && result==QDialog::Accepted && (transfer.busy() || packing)))) hide();
    });
}
void Collaboration::openTools(int mask) {
    // A settings profile of this computer can turn files and clipboard off, whatever the other side offers.
    flags=mask&~Managed::deniedTools();
    negotiating=false;
    if (!(mask&Recording)) {latest={};if (recorder && mask) recorder->refuse();}
    if (!(flags&Files)) {
        if (hosting) endLending();else endCopies();
        requestTimeout.stop();destination.clear();forwardTicket=0;queue.clear();sending={};places.clear();fetches.clear();
        catcher.reset();peerSkills=0;
        endDrive({});
        if (printing) printing->end();
    }
    // Every lent device goes back at once. A later grant starts afresh.
    if (!(flags&Usb) && usb) {usb->share()->close();tabs->removeTab(tabs->indexOf(usb));usb->deleteLater();usb=nullptr;}
    if (!flags) {
        updateFileAction();
        for (auto *dialog:findChildren<QFileDialog *>()) dialog->reject();
        syncTimer.stop();
        if (sync) sync->setChecked(false);
        peerSync=peerModern=false;received={};syncChanged();
        if (listing) listing->revoke();
        if (camera) camera->stop();
        if (recorder) recorder->allow(false);
        transfer.cancel();images.cancel();clipOut.cancel();clipIn.cancel();lastImage={};overlay.reset();hide();tabs->setEnabled(false);
        emit available(false);return;
    }
    if (flags&(Chat|Clipboard)) buildChat();
    if (flags&Files) {buildFiles();updateFileAction();}
    if (flags&Board) buildBoard();
    if (flags&Recording) {
        const bool before=filmButton;
        buildRecorder();
        if (recorder) {
            send(Recording,"2"); // This version ends them when the host says so.
            recorder->allow(true);
            if (before) recorder->repeatNotice();
        }
    }
    if (flags&Camera) {
        camera=new CameraPane;
        tabs->addTab(camera,tr("Camera"));
        connect(camera,&CameraPane::send,this,[this](QByteArray bytes){send(Camera,std::move(bytes));});
    }
    if ((flags&Usb) && !usb) {
        usb=new UsbPanel(hosting);
        tabs->addTab(usb,tr("USB devices"));
        connect(usb,&UsbPanel::send,this,[this](QByteArray bytes){send(Usb,std::move(bytes));});
        connect(usb,&UsbPanel::notice,this,&Collaboration::tell);
    }
    emit available(true);
}
void Collaboration::tell(QString message) {
    status->setText(message);
    if (!isActiveWindow()) emit notice(message);
}
void Collaboration::send(Tool kind,QByteArray data) {
    if (flags&kind) emit outgoing(char(kind)+data);
}
QFileDialog *Collaboration::openFile(bool save,std::function<void(QString)> selected,QString suffix) {
    auto *dialog=new QFileDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (!save) {
        // Let Qt use the desktop picker, including the Linux file portal.
        // On desktops without a native helper, keep Qt's existing places
        // and add the user's standard folders to its sidebar.
        dialog->setSupportedSchemes({"file"});
        auto places=dialog->sidebarUrls();
        if (!places.isEmpty()) {
            for (auto location:{QStandardPaths::DesktopLocation,QStandardPaths::DocumentsLocation,
                               QStandardPaths::DownloadLocation,QStandardPaths::PicturesLocation,
                               QStandardPaths::MusicLocation,QStandardPaths::MoviesLocation}) {
                const auto path=QStandardPaths::writableLocation(location);
                const auto url=QUrl::fromLocalFile(path);
                if (!path.isEmpty() && !places.contains(url)) places.append(url);
            }
            dialog->setSidebarUrls(places);
        }
    }
    dialog->setWindowTitle(save?tr("Choose a local destination"):suffix=="fluxpart"?
        tr("Select the partial file from your previous transfer"):tr("Select a file to send"));
    dialog->setAcceptMode(save?QFileDialog::AcceptSave:QFileDialog::AcceptOpen);
    dialog->setFileMode(save?QFileDialog::AnyFile:QFileDialog::ExistingFile);
    if (!suffix.isEmpty()) {dialog->setDefaultSuffix(suffix);dialog->setNameFilter(suffix.toUpper()+" (*."+suffix+")");}
    connect(dialog,&QFileDialog::fileSelected,this,[this,selected](QString path){
        if (flags && !path.isEmpty()) selected(path);
    });
    dialog->open();
    return dialog;
}
void Collaboration::buildChat() {
    auto *v=tab(tabs,flags&Chat?tr("Chat"):tr("Text"));
    log=new QPlainTextEdit;log->setReadOnly(true);log->setMaximumBlockCount(300);
    log->setPlaceholderText(tr("Messages stay in this window for the session."));
    v->addWidget(log,1);
    if (flags&Chat) {
        auto *row=new QHBoxLayout;v->addLayout(row);
        auto *entry=new QLineEdit;entry->setPlaceholderText(tr("Write a message"));entry->setObjectName("message");
        entry->setMaxLength(1000);row->addWidget(entry,1);
        auto *post=button(row,tr("Send"),[this,entry]{
            auto text=entry->text().trimmed();if (text.isEmpty()) return;
            send(Chat,text.toUtf8());log->appendPlainText("You  ·  "+text);entry->clear();
        },"primary");
        connect(entry,&QLineEdit::returnPressed,post,&QPushButton::click);
    }
    if (flags&Clipboard) {
        auto *row=new QHBoxLayout;v->addLayout(row);
        button(row,tr("Send clipboard text"),[this]{
            auto data=ClipboardText::encode(qApp->clipboard()->mimeData(),format->isChecked(),false);
            if (data.isEmpty()) return tell(tr("Choose text up to 16 KiB."));
            send(Clipboard,data);log->appendPlainText(tr("You sent clipboard text."));
        });
        copy=button(row,tr("Copy latest text"),[this]{copyLatest();});
        copy->setEnabled(false);
        auto *prefs=new QHBoxLayout;v->addLayout(prefs);
        format=new QCheckBox(tr("Keep formatting"));format->setObjectName("keepFormatting");
        format->setToolTip(tr("Share bold, italic, underline and strikethrough when possible. Otherwise send plain text."));
        sync=new QCheckBox(tr("Sync new text both ways"));sync->setObjectName("syncClipboard");
        sync->setToolTip(tr("On in every session. New copied text and images, including sensitive information, replace the other clipboard until either person turns this off."));
        for (auto *option:{format,sync}) {option->setEnabled(false);prefs->addWidget(option);}
        connect(sync,&QCheckBox::toggled,this,[this](bool on){
            send(Clipboard,QByteArray("\xff",1)+(on?"+":"-"));
            syncChanged();
            syncStatus();
        });
        // Invalid UTF-8 is ignored by older text receivers, and so is a tag
        // they do not know. No clipboard content is read or sent during
        // capability exchange.
        if (extended) {
            send(Clipboard,QByteArray("\xff?",2));
            send(Clipboard,QByteArray("\xffV\2",3));
        }
        buildImages(v);
    }
}
void Collaboration::syncStatus() {
    if (!(flags&Clipboard)) return;
    tell(!sync->isChecked()?tr("Automatic clipboard sync is off.") :
         peerSync?peerModern?tr("Copied text and images are on both computers. Avoid copying passwords and private data."):
                             tr("Syncing new text both ways. Avoid copying passwords and private data.") :
                  tr("Waiting for the other person to enable text sync."));
}
bool Collaboration::syncing() const {return !withdrawn && (flags&Clipboard) && sync && sync->isChecked() && peerSync;}
// Syncing began or ended.
void Collaboration::syncChanged() {
    auto &clipboard=LocalClipboard::shared();
    if (syncing()) {
        clipboard.watch(this);
        before=clipboard.revision();agreed=0;
        if (!hosting && !sharers.contains(this)) sharers.append(this);
        return;
    }
    clipboard.unwatch(this);
    syncTimer.stop();copyLimit.stop();sharers.removeAll(this);next={};
    if (hosting) endLending();else endCopies();
    const bool waited=awaited || pasteHeld;
    awaited=0;pasteHeld=false;
    if (waited) emit pasteReady();
}
// Unpacking an image takes time and memory, so it happens elsewhere, one at a
// time, and only the newest one waits for its turn.
void Collaboration::unpack(Arriving contents) {
    if (unpacking) {next=std::move(contents);return;}
    unpacking=true;
    QtConcurrent::run([packed=contents.packed]{return ClipboardContents::unpack(packed);})
        .then(this,[this,serial=contents.serial,over=contents.over](const ClipboardContents &c){
            unpacking=false;
            placeClipboard(serial,c,over);
            if (!next.packed.isEmpty()) unpack(std::exchange(next,{}));
        });
}
void Collaboration::expectCopy() {
    if (!hosting && peerModern && syncing()) {copied.start();copies.used.start();}
}
// What was copied there is here, or cannot come, or nothing was copied.
void Collaboration::copySettled() {
    copied.invalidate();copyLimit.stop();
    if (!std::exchange(pasteHeld,false)) return;
    shareClipboard(true);
    if (!awaited) emit pasteReady();
}
void Collaboration::setFront(bool on) {
    if (passing) syncTimer.stop();
    front=on;passing=false;
    // What was copied meanwhile, here or in another session, comes along. Not
    // at once: on the way through several windows or tabs, those in between
    // would get it too. A paste or a click does not wait for that.
    if (on && syncing() && LocalClipboard::shared().revision()!=before && !syncTimer.isActive()) {passing=true;syncTimer.start(700);}
    copiesFront(on);
}
// Sends what this computer has and the other one lacks. `pasting`: someone
// pastes it there right now, which also takes what was here before the session
// and what a password manager placed since.
void Collaboration::shareDrive(const QString &folder,bool writable) {
    driveShare=std::make_unique<DriveShare>(folder,writable);
    if (peerSkills&WideDrive && channel->spacious()) driveShare->setPace(drive::wide);
    connect(driveShare.get(),&DriveShare::send,this,[this](QByteArray m){send(Files,"M"+m);});
    connect(driveShare.get(),&DriveShare::accepted,this,[this]{
        driveButton->setText(tr("Stop sharing the folder"));tell(tr("The other computer shows the folder as a drive."));
    });
    connect(driveShare.get(),&DriveShare::ended,this,[this](QString why){QTimer::singleShot(0,this,[this,why]{endDrive(why);});});
    driveButton->setText(tr("Waiting for the other computer…"));driveShare->start();
}
void Collaboration::shareClipboard(bool pasting) {
    passing=false;
    if (!syncing()) return;
    syncTimer.stop();
    auto &clipboard=LocalClipboard::shared();
    const auto revision=clipboard.revision();
    if (revision==agreed || (!pasting && revision==before)) return;
    const bool used=pasting || front;
    if (!hosting && !used && sharers.size()>1) return;
    // A busy program gets time to hand it over.
    if (!LocalClipboard::answers()) {syncTimer.start(1000);return;}
    const auto *source=qApp->clipboard()->mimeData();
    if (!peerModern) {
        // Only new text, which is all it knows.
        if (revision==before) return;
        agreed=revision;
        if (echo==Echo::Text && source && source->text()==received.text) return;
        auto bytes=ClipboardText::encode(source,format->isChecked(),true);
        if (bytes.isEmpty() && used) {
            ClipboardContents::Kept why;
            const auto text=ClipboardContents::take(source,false,!hosting,false,why).text.text.toUtf8();
            if (!text.isEmpty() && text.size()<=16384) bytes=QByteArray("\xffT",2)+text;
        }
        if (!bytes.isEmpty()) send(Clipboard,std::move(bytes));
        return;
    }
    ClipboardContents::Kept why;
    // What another session brought goes on only when someone uses it here.
    auto contents=ClipboardContents::take(source,format->isChecked(),used && !hosting,pasting && revision!=before,why);
    if (contents.empty()) {
        // It stays here. The viewer must not take its own older copy for the
        // newest one and paste that over it.
        if (hosting) {
            QByteArray told("\xffN\0\0\0\0\0",7);
            told[2]=char(why);qToBigEndian(++clipSerial,told.data()+3);
            agreed=revision;echo=Echo::None;
            lend(clipSerial,why==ClipboardContents::Kept::Files?source:nullptr);
            send(Clipboard,told);
        }
        return;
    }
    agreed=revision;
    lent={};forgetCopies(); // Files that were copied before are no longer the newest.
    // A clipboard manager here wrote back what came from there.
    if (contents.image.isNull() ? contents.text.text==received.text && echo==Echo::Text :
        echo==Echo::Image && contents.image.size()==lastImage.size() && contents.image.convertToFormat(lastImage.format())==lastImage) return;
    echo=Echo::None;
    const auto serial=awaited=++clipSerial;
    if (contents.image.isNull()) return postClipboard(serial,contents.pack());
    QtConcurrent::run([contents]{return contents.pack();}).then(this,[this,serial](const QByteArray &packed){postClipboard(serial,packed);});
}
void Collaboration::postClipboard(quint32 serial,const QByteArray &packed) {
    if (serial!=awaited || !syncing()) return; // Something newer was copied.
    awaited=0;clipOut.cancel();awaited=serial; // The end of an older one is no news.
    if (packed.size()>0 && packed.size()<=inlineClipboard) {
        QByteArray head("\xffP\0\0\0\0",6);
        qToBigEndian(serial,head.data()+2);
        return send(Clipboard,head+packed);
    }
    if (packed.isEmpty() || !clipOut.offerBytes(clipboardName+QString::number(serial),packed)) {awaited=0;emit pasteReady();}
}
void Collaboration::placeClipboard(quint32 serial,const ClipboardContents &contents,quint64 over) {
    if (!syncing()) return;
    auto &clipboard=LocalClipboard::shared();
    // Someone here copied something else while a large one was on its way.
    // Or there, and it overtook the large one.
    if (!contents.empty() && serial==newest && (clipboard.revision()==over || clipboard.author())) {
        syncTimer.stop();
        if (!contents.text.text.isEmpty()) {received=contents.text;copy->setEnabled(true);echo=Echo::Text;}
        else {lastImage=contents.image;echo=Echo::Image;}
        clipboard.place(contents.mime(),this,contents.secret);
        agreed=clipboard.revision();lent={};
        // It is simply there to paste. A notice for every copy would be noise.
        status->setText(contents.image.isNull()?tr("Text from the other computer is on your clipboard."):tr("An image from the other computer is on your clipboard."));
    }
    QByteArray done("\xffK\0\0\0\0",6);
    qToBigEndian(serial,done.data()+2);
    send(Clipboard,done);
    if (serial==newest) copySettled();
}
Collaboration::Paste Collaboration::preparePaste(QWidget *window,QPoint at) {
    if (hosting || !syncing()) return Paste::Now;
    // Ctrl+C and Ctrl+V in one go. The copy takes a moment to be known here,
    // and what this computer has is older.
    constexpr int moment=600;
    if (copied.isValid() && copied.elapsed()<moment && LocalClipboard::shared().revision()!=agreed) {
        pasteHeld=true;copyLimit.start(moment-int(copied.elapsed()));
        return Paste::Wait;
    }
    // Copied files land where a drop there would put them, for as long as
    // nothing newer was copied there. Older versions do not tell about that.
    if (peerModern && window && LocalClipboard::shared().revision()!=agreed && LocalClipboard::answers()) {
        auto &clipboard=LocalClipboard::shared();
        const auto *source=qApp->clipboard()->mimeData();
        if (flags&Files) {
            // Copied in another session, and not here yet.
            for (auto *other:std::as_const(sharers)) if (other!=this && other==clipboard.author() && other->passCopies(this,window,at)) return Paste::Taken;
            const auto paths=source?localPaths(source):QStringList();
            if (!paths.isEmpty() && sendPaths(paths,placeAt(window,at),clipboard.keeps())) return Paste::Taken;
        }
        // The key would paste something older there. Once is enough to say so.
        if (const auto why=cannotPaste(source,flags&Files);!why.isEmpty()) {
            const auto revision=clipboard.revision();
            if (std::exchange(refused,revision)!=revision) tell(why);
            return Paste::Taken;
        }
    }
    shareClipboard(true);
    return awaited?Paste::Wait:Paste::Now;
}
void Collaboration::copyLatest(bool quiet) {
    if (!(flags&Clipboard) || received.text.isEmpty()) return;
    syncTimer.stop();
    LocalClipboard::shared().place(received.mime(),this);
    agreed=LocalClipboard::shared().revision();echo=Echo::Text;lent={};
    // Synced text is simply there to paste. A notice for every copy would be noise.
    if (quiet) status->setText(tr("Text from the other computer is on your clipboard."));
    else tell(tr("Text copied locally."));
}
void Collaboration::clipboardMessage(const QByteArray &data) {
    const bool tagged=data.startsWith(char(0xff));
    if (tagged && (!extended || data.size()<2)) return;
    if (data==QByteArray("\xff?",2)) {
        format->setEnabled(true);sync->setEnabled(true);
        // Copy on one computer, paste on the other, without asking first.
        // Older versions still wait for their person to turn it on.
        sync->setChecked(true);
        return;
    }
    if (tagged && !sync->isEnabled()) return;
    if (tagged && data.size()==2 && (data[1]=='+' || data[1]=='-')) {
        const bool on=data[1]=='+';
        if (std::exchange(peerSync,on)!=on) syncChanged();
        if (sync->isChecked()) syncStatus();
        return;
    }
    if (tagged && data[1]=='V' && data.size()==3) {peerModern=data[2]>=2;return;}
    if (tagged && peerModern && data.size()>=3 && QByteArrayView("PKN").contains(data[1])) {
        if (!syncing()) return;
        auto &clipboard=LocalClipboard::shared();
        if (data[1]=='N') {
            if (hosting || data.size()!=7) return;
            newest=qFromBigEndian<quint32>(data.constData()+3);
            const auto why=ClipboardContents::Kept(data[2]);
            const bool files=why==ClipboardContents::Kept::Files && canPasteFiles();
            if (files) expectFiles(newest);else forgetCopies();
            agreed=clipboard.revision();echo=Echo::None;
            copySettled();
            if (files) return;
            if (why==ClipboardContents::Kept::Files) tell(tr("Copied files stay on the other computer. Use Browse shared files or its Send file."));
            if (why==ClipboardContents::Kept::TooLarge) tell(tr("What was copied there is too large for the shared clipboard."));
            if (why==ClipboardContents::Kept::Private) tell(tr("What was copied there is marked as private and stays there."));
            return;
        }
        if (data.size()<6) return;
        const auto serial=qFromBigEndian<quint32>(data.constData()+2);
        if (data[1]=='P') {
            newest=serial;forgetCopies();
            const auto packed=data.mid(6);
            if (ClipboardContents::pictured(packed)) return unpack({serial,clipboard.revision(),packed});
            return placeClipboard(serial,ClipboardContents::unpack(packed),clipboard.revision());
        }
        if (serial==awaited) {awaited=0;emit pasteReady();}
        return;
    }
    const bool automatic=tagged && (data[1]=='T' || data[1]=='S');
    if (automatic && !syncing()) return;
    auto next=ClipboardText::decode(data);
    if (next.text.isEmpty()) return;
    received=std::move(next);copy->setEnabled(true);
    if (automatic) return copyLatest(true);
    log->appendPlainText("Clipboard  ·  "+received.text);
    tell(tr("Clipboard text received. Open session tools."));
}
void Collaboration::buildImages(QVBoxLayout *v) {
    constexpr int maximum=4+1920*1080*3;
    auto *row=new QHBoxLayout;v->addLayout(row);
    auto *preview=new QLabel;preview->setFixedSize(55,34);row->addWidget(preview);
    auto *offer=button(row,tr("Send image"),[this]{
        auto image=qApp->clipboard()->image();
        if (image.isNull()) return tell(tr("Copy an image first."));
        if (image.width()>1920 || image.height()>1080)
            image=image.scaled(1920,1080,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        const auto scaled=image.size();
        image=image.convertToFormat(QImage::Format_RGB888);
        if (image.isNull()) {
            qCWarning(lcFiles).noquote()<<QString("Could not convert a clipboard image of %1x%2 for sending.").arg(scaled.width()).arg(scaled.height());
            return tell(tr("Cannot convert this image."));
        }
        QByteArray bytes(4,0);
        qToBigEndian(quint16(image.width()),bytes.data());
        qToBigEndian(quint16(image.height()),bytes.data()+2);
        for (int y=0;y<image.height();++y) bytes.append(reinterpret_cast<const char *>(image.constScanLine(y)),image.width()*3);
        images.offerBytes("Clipboard.rgb",std::move(bytes));
    });
    auto *accept=button(row,tr("Receive"),[this]{images.acceptBytes(maximum);});
    auto *copyImage=button(row,tr("Copy image"),[this]{
        if (!lastImage.isNull()) {qApp->clipboard()->setImage(lastImage);tell(tr("Image copied locally."));}
    });
    auto *decline=button(row,tr("Cancel"),[this]{images.cancel();});
    for (auto *b:{accept,copyImage,decline}) b->setEnabled(false);
    connect(&images,&Transfer::send,this,[this](QByteArray data){send(Clipboard,'\0'+data);});
    connect(&images,&Transfer::update,this,[=,this](QString message,int percent){
        offer->setEnabled(!images.busy());accept->setEnabled(images.pending());decline->setEnabled(images.busy());
        status->setText(images.busy()?tr("Clipboard image · %1%").arg(percent):message);
    });
    connect(&images,&Transfer::offered,this,[this]{
        if (images.name()!="Clipboard.rgb" || images.size()<7 || images.size()>maximum) return images.cancel();
        tell(tr("Image offered. Choose Receive to preview it."));
    });
    connect(&images,&Transfer::receivedBytes,this,[this,preview,copyImage](QByteArray data){
        if (data.size()<7) return;
        const int w=qFromBigEndian<quint16>(data.constData()),h=qFromBigEndian<quint16>(data.constData()+2);
        if (!w || !h || w>1920 || h>1080 || 4+3*w*h!=data.size()) {
            qCWarning(lcFiles).noquote()<<QString("Refused a clipboard image of %1x%2 in %3 from the other computer.").arg(w).arg(h).arg(Log::size(data.size()));
            return tell(tr("Invalid image."));
        }
        lastImage=QImage(reinterpret_cast<const uchar *>(data.constData()+4),w,h,w*3,QImage::Format_RGB888).copy();
        preview->setPixmap(QPixmap::fromImage(lastImage.scaled(preview->size(),Qt::KeepAspectRatio)));
        copyImage->setEnabled(true);tell(tr("Image received. Choose Copy image to put it on your clipboard."));
    });
}
bool Collaboration::offerNext(Outgoing next) {
    if (!(flags&Files) || transfer.busy() || packing) return false;
    sending=next;
    const auto announce=[this]{
        // Ahead of the offer on the same ordered stream.
        sendingPlace=sending.place;
        if (!hosting || sending.place) send(Files,QByteArray("U")+char(sending.place));
    };
    if (next.copy) {
        announce();
        return transfer.offer(next.paths.first(),next.copy);
    }
    packing=true;updateFileAction();
    tell(next.asked?tr("The viewer gets the files that were copied here."):tr("Preparing the selection..."));
    // Even a metadata lookup may wait on a mounted network drive.
    struct Prepared {std::optional<BundlePlan> plan;std::optional<FolderArchive> archive;};
    auto *watcher=new QFutureWatcher<Prepared>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,announce]{
        watcher->deleteLater();packing=false;updateFileAction();
        if (!(flags&Files)) return;
        // One that came in meanwhile goes first.
        if (transfer.busy()) {queue.prepend(std::exchange(sending,{}));return;}
        auto ready=watcher->result();
        const auto refuse=[this](const QString &why){
            const auto last=std::exchange(sending,{});
            tell(tr("Could not send %1. %2").arg(QFileInfo(last.paths.first()).fileName(),why));
            if (last.asked) refuseFiles(last.place,mayLend()?LentFiles::Unreadable:LentFiles::Gone);
            sendNext();
        };
        if (sending.asked && !mayLend()) return refuse(tr("This is no longer allowed."));
        if (ready.plan && !ready.plan->error.isEmpty()) return refuse(ready.plan->error);
        if (ready.archive && !ready.archive->error.isEmpty()) return refuse(ready.archive->error);
        if (ready.plan && ready.plan->left)
            tell(ready.plan->left==1?tr("1 link or unreadable file stays behind."):tr("%1 links or unreadable files stay behind.").arg(ready.plan->left));
        announce();
        const bool offered=ready.plan?transfer.offerBundle(std::move(*ready.plan)):
            ready.archive?transfer.offerFolder(ready.archive->name,ready.archive->zip):transfer.offer(sending.paths.first(),{},sending.kept);
        if (!offered) return tell(tr("Finish the current transfer first."));
        // Someone chose these here. What the viewer asks for leaves this window as it is.
        if (hosting && !sending.asked && !QApplication::activeModalWidget() && tabs->currentWidget()==filesPage) hide();
    });
    watcher->setFuture(QtConcurrent::run([paths=next.paths,kept=next.kept,asked=next.asked,bundles=bool(peerSkills&Bundles)]() -> Prepared {
        Q_UNUSED(kept); // A copy for this must not go while it is being read.
        const bool folder=asked || paths.size()>1 || QFileInfo(paths.first()).isDir();
        if (!folder) return {};
        if (bundles) return {planBundle(paths),{}};
        return {{},packFolder(paths.first())};
    }));
    return true;
}
void Collaboration::chooseDestination() {
    if (!(flags&Files) || !transfer.pending()) return;
    // The host turned on File sharing for this session. Save without a window
    // so an unattended computer can receive files. Nothing is opened or run.
    const bool ask=QSettings().value("askWhereToSave",false).toBool();
    if (!ask && !requestTimeout.isActive()) return saveOffered();
    // Never stack an unsolicited save prompt over another local choice.
    if (QApplication::activeModalWidget()) {
        return tell(tr("File waiting. Finish the open dialog, then choose Save file in this session."));
    }
    if (confirmForward()) return;
    if (!ask) return saveOffered();
    if (transfer.bundled()) return chooseFolder();
    const auto ticket=transfer.ticket();
    const bool openedHere=!isVisible();
    tabs->setCurrentWidget(filesPage);
    present();
    auto *save=new QFileDialog(this);
    save->setObjectName("incomingFile");
    save->setAttribute(Qt::WA_DeleteOnClose);
    save->setOption(QFileDialog::DontUseNativeDialog);
    save->setOption(QFileDialog::DontConfirmOverwrite); // Asked below, without a loop inside of this window.
    save->setAcceptMode(QFileDialog::AcceptSave);
    save->setFileMode(QFileDialog::AnyFile);
    save->setWindowTitle(tr("Save incoming file (%1)").arg(QLocale().formattedDataSize(transfer.size())));
    const auto downloads=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const auto dropped=places.value(offeredPlace);
    if (dropped.isValid() && dropped.isFinished() && !dropped.result().isEmpty()) save->setDirectory(dropped.result());
    else save->setDirectory(QDir(downloads).exists() && !downloads.isEmpty()?downloads:QDir::homePath());
    // The peer supplies a suggested basename only. Avoid device names and
    // shell-style expansions when populating the editable filename.
    static const QRegularExpression unsafe(R"(^(con|prn|aux|nul|com[0-9\x{b9}\x{b2}\x{b3}]|lpt[0-9\x{b9}\x{b2}\x{b3}]) *(?:\.|$)|[~$%]|[. ]$)",
                                            QRegularExpression::CaseInsensitiveOption);
    save->selectFile(transfer.name().contains(unsafe)?"download":transfer.name());
    auto *options=new QHBoxLayout;
    auto *grid=qobject_cast<QGridLayout *>(save->layout());
    if (grid) grid->addLayout(options,grid->rowCount(),0,1,grid->columnCount());
    else save->layout()->addItem(options);
    auto *more=new QPushButton(tr("More options"));
    more->setAutoDefault(false);options->addWidget(more);
    more->setCheckable(true);
    auto *advanced=new QWidget;
    auto *details=new QHBoxLayout(advanced);
    details->setContentsMargins(0,0,0,0);
    options->addWidget(advanced);options->addStretch();
    advanced->hide();
    connect(more,&QPushButton::toggled,advanced,&QWidget::setVisible);
    auto *keep=new QCheckBox(tr("Keep a .fluxpart file on disconnect"));
    details->addWidget(keep);keep->setVisible(extended);
    auto *resume=button(details,tr("Resume from partial…"),[save,keep]{
        auto *part=new QFileDialog(save,tr("Select a partial file"));
        part->setAttribute(Qt::WA_DeleteOnClose);
        part->setOption(QFileDialog::DontUseNativeDialog);
        part->setFileMode(QFileDialog::ExistingFile);
        part->setNameFilter(tr("FluxDesk partial (*.fluxpart)"));
        connect(part,&QFileDialog::fileSelected,save,[save,keep](const QString &path){
            save->setProperty("partial",path);
            keep->setChecked(true);
            keep->setText(tr("Resume from %1").arg(QFileInfo(path).fileName()));
        });
        part->open();
    });
    resume->setVisible(extended);
    if (!preparingPrint && transfer.size()>0 && transfer.size()<=printLimit &&
        transfer.name().endsWith(".pdf",Qt::CaseInsensitive)) {
        button(details,tr("Print preview"),[save]{save->setProperty("preview",true);save->reject();});
    } else more->setVisible(extended);
    connect(save,&QDialog::finished,this,[this,save,keep,ticket,openedHere](int result){
        if (ticket!=transfer.ticket()) return;
        const bool preview=save->property("preview").toBool();
        if (transfer.pending()) {
            const auto path=save->selectedFiles().value(0);
            if (!(flags&Files)) transfer.cancel();
            else if (preview) transfer.acceptBytes(printLimit);
            else if (result!=QDialog::Accepted || path.isEmpty()) transfer.cancel();
            else if (QFileInfo::exists(path)) return replaceFile(path,keep->isChecked(),save->property("partial").toString());
            else if (keep->isChecked()) transfer.acceptResumable(path,save->property("partial").toString());
            else transfer.accept(path);
        }
        if ((openedHere || hosting) && !preview && tabs->currentWidget()==filesPage) hide();
    });
    connect(&transfer,&FileTransfer::update,save,[this,save,ticket]{
        if (save->isVisible() && (ticket!=transfer.ticket() || !transfer.pending())) save->reject();
    });
    save->open();
}
void Collaboration::replaceFile(const QString &path,bool keep,const QString &partial) {
    const auto ticket=transfer.ticket();
    auto *box=new QMessageBox(QMessageBox::Question,tr("Already there"),tr("%1 is already there.").arg(QFileInfo(path).fileName()),QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setObjectName("replaceFile");box->setAttribute(Qt::WA_DeleteOnClose);box->setTextFormat(Qt::PlainText);
    box->button(QMessageBox::Yes)->setText(tr("Replace"));box->setDefaultButton(QMessageBox::Cancel);
    connect(box,&QDialog::finished,this,[this,ticket,path,keep,partial](int answer){
        if (ticket!=transfer.ticket() || !transfer.pending()) return;
        if (answer!=QMessageBox::Yes) return chooseDestination();
        if (keep) transfer.acceptResumable(path,partial);
        else transfer.accept(path);
        if (hosting && tabs->currentWidget()==filesPage) hide();
    });
    connect(&transfer,&FileTransfer::update,box,[this,box,ticket]{
        if (box->isVisible() && (ticket!=transfer.ticket() || !transfer.pending())) box->reject();
    });
    box->open();
}
// Several files and folders in one go, for someone who wants to be asked.
void Collaboration::chooseFolder() {
    const auto ticket=transfer.ticket();
    const bool openedHere=!isVisible();
    tabs->setCurrentWidget(filesPage);
    present();
    auto *pick=new QFileDialog(this,tr("Choose a folder for %1 items (%2)").arg(transfer.bundled()).arg(QLocale().formattedDataSize(transfer.size())));
    pick->setObjectName("incomingFolder");
    pick->setAttribute(Qt::WA_DeleteOnClose);
    pick->setOption(QFileDialog::DontUseNativeDialog);
    pick->setFileMode(QFileDialog::Directory);pick->setOption(QFileDialog::ShowDirsOnly);
    const auto dropped=places.value(offeredPlace);
    const auto downloads=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    pick->setDirectory(dropped.isValid() && dropped.isFinished() && !dropped.result().isEmpty()?dropped.result():
        QDir(downloads).exists() && !downloads.isEmpty()?downloads:QDir::homePath());
    connect(pick,&QDialog::finished,this,[this,pick,ticket,openedHere](int result){
        if (ticket!=transfer.ticket()) return;
        if (transfer.pending()) {
            const auto path=pick->selectedFiles().value(0);
            if (!(flags&Files) || result!=QDialog::Accepted || path.isEmpty()) transfer.cancel();
            else transfer.acceptInto(path);
        }
        if ((openedHere || hosting) && tabs->currentWidget()==filesPage) hide();
    });
    connect(&transfer,&FileTransfer::update,pick,[this,pick,ticket]{
        if (pick->isVisible() && (ticket!=transfer.ticket() || !transfer.pending())) pick->reject();
    });
    pick->open();
}
void Collaboration::buildFiles() {
    auto *v=tab(tabs,tr("Files"));
    filesPage=v->parentWidget();attachDropTarget(this);
    v->addWidget(label(tr("Drop files or folders here or onto a session window. Use Browse to drag shared files between sessions.")));
    if (saveFolder.isEmpty()) {
        const auto downloads=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        // A separate folder keeps received files away from installers, which
        // can load libraries from the folder they were started in.
        saveFolder=QDir(downloads.isEmpty()?QDir::homePath():downloads).filePath("FluxDesk");
    }
    v->addWidget(label(tr("Drop files onto the remote desktop or an open folder to save them there. Other files are saved in %1.").arg(
        hosting?QDir::toNativeSeparators(saveFolder):tr("Downloads > FluxDesk"))));
    auto *ask=new QCheckBox(tr("Ask where to save each file"));
    ask->setObjectName("askWhereToSave");
    ask->setChecked(QSettings().value("askWhereToSave",false).toBool());
    ask->setToolTip(tr("Opens a Save window on this computer for every incoming file. Includes print preview and resuming partial files."));
    connect(ask,&QCheckBox::toggled,this,[](bool on){QSettings().setValue("askWhereToSave",on);});
    v->addWidget(ask);
    printing=new PrintPanel(hosting,channel,filesPage);v->addWidget(printing);
    connect(printing,&PrintPanel::send,this,[this](QByteArray m){send(Files,std::move(m));});
    connect(printing,&PrintPanel::notice,this,&Collaboration::tell);
    v->addStretch();auto *info=label(tr("No transfer in progress."));v->addWidget(info);
    auto *progress=new QProgressBar;progress->setRange(0,100);progress->setValue(0);v->addWidget(progress);
    auto *row=new QHBoxLayout;v->addLayout(row);
    auto *offer=button(row,tr("Send file…"),[this]{sendFile();},"primary");
    auto *folder=button(row,tr("Folder"),[this]{
        auto *d=new QFileDialog(this,tr("Select a folder up to 128 MiB"));
        d->setAttribute(Qt::WA_DeleteOnClose);d->setFileMode(QFileDialog::Directory);
        connect(d,&QFileDialog::fileSelected,this,[this](const QString &path){offerPath(path);});d->open();
    });
    auto *cancel=button(row,tr("Cancel transfer"),[this]{
        for (const auto &next:std::as_const(queue)) if (next.asked) refuseFiles(next.place,LentFiles::Later);
        queue.clear();
        if (!copies.ticket) return transfer.cancel();
        copies.coming.pasted.clear();stopCopies();
    },"danger");
    auto *extras=new QHBoxLayout;v->addLayout(extras);
    auto *pause=button(extras,tr("Pause"),[this]{transfer.pause(!transfer.paused());});
    pause->setEnabled(false);
    if (extended) {
        listing=new FileList(this);
        listing->setWindowTitle(tr("%1 - Shared files").arg(windowTitle()));
        attachDropTarget(listing);
        button(extras,tr("Browse"),[this]{browseFiles();});
        if (!hosting) driveButton=button(extras,tr("Share a folder as a drive…"),[this]{
            if (driveShare) return driveShare->stop();
            // Neither holds up another window, and the session may end meanwhile.
            auto *pick=new QFileDialog(this,tr("Choose a folder to show on the other computer"));
            pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::Directory);pick->setOption(QFileDialog::ShowDirsOnly);
            connect(pick,&QFileDialog::fileSelected,this,[this](const QString &folder){
                if (folder.isEmpty() || !(flags&Files)) return;
                auto *box=new QMessageBox(QMessageBox::Question,tr("Share a folder"),
                    tr("Let the other computer change files in this folder too? Choose No to share it read-only."),QMessageBox::Yes|QMessageBox::No,this);
                box->setAttribute(Qt::WA_DeleteOnClose);box->setDefaultButton(QMessageBox::No);
                connect(box,&QDialog::finished,this,[this,folder](int result){
                    if (!driveShare && flags&Files) shareDrive(folder,result==QMessageBox::Yes);
                });
                box->open();
            });
            pick->open();
        });
        if (hosting) button(extras,tr("Remove shared drive"),[this]{if (driveServer) driveServer->stop();});
        connect(listing,&FileList::send,this,[this](QByteArray bytes){send(Files,std::move(bytes));});
        connect(listing,&FileList::notice,this,&Collaboration::tell);
        connect(listing,&FileList::offer,this,[this](const QString &path){
            if (!(flags&Files) || transfer.busy() || packing) return tell(tr("Finish the current transfer first."));
            offerPath(path);
        });
    }
    connect(&transfer,&FileTransfer::receivedBytes,this,[this](QByteArray pdf){
        preparingPrint=true;tell(tr("Preparing PDF preview…"));
        auto *watcher=new QFutureWatcher<QList<QImage>>(this);
        connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
            preparingPrint=false;watcher->deleteLater();
            if (!(flags&Files)) return;
            auto pages=watcher->result();
            if (pages.isEmpty()) return tell(tr("Cannot preview this PDF. Use an unencrypted document up to 12 pages."));
            tell(tr("PDF ready. Choose a local printer in the preview."));
            // It has its own copy, and may stay when the session ends.
            previewPages(nullptr,std::move(pages));Workspace::log("Print preview","Received PDF");
        });
        watcher->setFuture(QtConcurrent::run(&renderPdf,std::move(pdf)));
    });
    cancel->setEnabled(false);v->addStretch();
    connect(&transfer,&FileTransfer::send,this,[this](QByteArray b){send(Files,b);});
    connect(&transfer,&FileTransfer::update,this,[=,this](QString status,int n){
        updateFileAction();
        // Copied files that come by themselves have words of their own.
        const bool copied=(copies.ticket && copies.ticket==transfer.ticket()) || (transfer.pending() && copies.requests.contains(nextPlace));
        if (copied) status=copiesStatus(status,n);
        info->setText(status);progress->setValue(n);
        if ((flags&Files) && !isVisible() && !status.isEmpty() && (!copied || (copies.coming.chosen && transfer.busy()))) {
            // Show results right away and progress about once a second.
            const bool busy=transfer.busy();
            if (!busy || !lastNotice.isValid() || lastNotice.elapsed()>=1000) {
                auto text=busy && n?QString("%1 · %2%").arg(status).arg(n):status;
                const auto place=placeNames.value(sendingPlace);
                if (!hosting && !busy && !place.isEmpty() && status.startsWith(tr("Sent")+" · ")) text+=tr(" to %1").arg(place);
                emit notice(text);
                lastNotice.start();
            }
        }
        folder->setEnabled(!transfer.busy());pause->setEnabled(transfer.canPause());
        pause->setText(transfer.paused()?tr("Resume"):tr("Pause"));
        offer->setEnabled(!transfer.busy());cancel->setEnabled(transfer.busy());
    });
    requestTimeout.setSingleShot(true);
    connect(&requestTimeout,&QTimer::timeout,this,[this]{
        destination.clear();
        tell(tr("File request expired. Drag the shared file again to retry."));
    });
    connect(&transfer,&FileTransfer::verifiedCopy,this,[this](quint64 ticket,ForwardCopy copy){
        if (ticket!=forwardTicket || !(flags&Files)) return;
        forwardTicket=0;
        auto target=std::exchange(destination,{});
        const auto place=std::exchange(passingPlace,quint8(0));
        if (!target || !target->takesFiles()) {
            qCWarning(lcFiles).noquote()<<QString("Could not forward \"%1\": the other session ended.").arg(copy->label);
            return tell(tr("Destination unavailable. The temporary copy was discarded."));
        }
        target->tell(tr("Offering %1 to the recipient.").arg(copy->label));
        target->passOn(copy,place);
    });
    connect(&transfer,&FileTransfer::offered,this,[this]{
        offeredPlace=std::exchange(nextPlace,quint8(0));
        if (hosting) return chooseDestination();
        if (copiesOffered()) return;
        // Files that were dragged out of the other computer, and no others, go
        // where they were dropped.
        const auto it=fetches.find(offeredPlace);
        if (it==fetches.end()) {offeredPlace=0;return chooseDestination();}
        const auto fetch=*it;
        if (transfer.bundled()>fetch.left) {
            qCWarning(lcFiles)<<"The other computer sends more than was dragged. It goes to the folder for received files.";
            fetches.erase(it);offeredPlace=0;return chooseDestination();
        }
        it->left-=qMax(1,transfer.bundled());
        const bool last=it->left<=0;
        if (last) fetches.erase(it);
        if (fetch.passes) {
            if (!fetch.to || !fetch.to->takesFiles()) {
                tell(tr("The other session has ended, so nothing was sent there."));
                return transfer.cancel();
            }
            destination=fetch.to;passingPlace=fetch.place;forwardTicket=transfer.ticket();
            return transfer.acceptForForward();
        }
        chooseDestination();
        if (last) places.remove(offeredPlace);
    });
    connect(&transfer,&FileTransfer::complete,this,[this](bool received){
        if (received && copies.ticket) copiesEnded(true);
        else Workspace::log("File transfer",received?"Received":"Sent");
        if (!received) sending={}; // A copy for another session goes with it.
        sendNext();
    });
    connect(&transfer,&FileTransfer::damaged,this,[this](int files){copies.damaged=files;});
    connect(&transfer,&FileTransfer::stopped,this,[this](bool outgoing){
        // Declining or cancelling one file also stops the rest of a selection.
        // What the viewer asks for is no part of one.
        if (outgoing) {
            const auto last=std::exchange(sending,{});
            if (last.asked) refuseFiles(last.place,LentFiles::Later);
            else queue.removeIf([](const Outgoing &next){return !next.asked;});
        } else if (copies.ticket) copiesEnded(false);
        sendNext();
    });
    connect(&transfer,&FileTransfer::yielded,this,[this]{if (!sending.paths.isEmpty()) queue.prepend(std::exchange(sending,{}));});
    if (extended) {
        transfer.advertiseFastFiles();
        send(Files,QByteArray("Z3")+char(DragsOut|WideWindow|Bundles|CopiesOut|WideDrive));
    }
}
void Collaboration::browseFiles() {
    if (!canBrowseFiles()) return;
    if (hosting) present();
    listing->setWindowTitle(tr("%1 - Shared files").arg(windowTitle()));
    listing->show();listing->raise();listing->activateWindow();
}
namespace {
QHash<const QWidget *,QPointer<Collaboration>> takers;
}
Collaboration *Collaboration::of(const QWidget *window) {return takers.value(window);}
void Collaboration::attachDropTarget(QWidget *target) {
    takers.insert(target,this);
    connect(target,&QObject::destroyed,qApp,[target]{takers.remove(target);});
    target->setAcceptDrops(flags&Files);
    target->installEventFilter(this);
    connect(this,&Collaboration::available,target,[this,target]{target->setAcceptDrops(flags&Files);});
    if (target!=this && target!=listing) connect(this,&QObject::destroyed,target,[target]{target->setAcceptDrops(false);});
}
bool Collaboration::eventFilter(QObject *object,QEvent *event) {
    const auto type=event->type();
    if (type==QEvent::DragEnter || type==QEvent::Drop) {
        auto *drop=static_cast<QDropEvent *>(event);
        if (handleDrop(drop,type==QEvent::Drop,static_cast<QWidget *>(object))) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
        } else drop->ignore();
        return true;
    }
    return QDialog::eventFilter(object,event);
}
bool Collaboration::canOffer() const {
    return (flags&Files) && !transfer.busy() && !packing;
}
bool Collaboration::handleDrop(QDropEvent *event,bool commit,QWidget *target) {
    if (!(flags&Files) || !(event->possibleActions()&Qt::CopyAction)) return false;
    const auto item=FileList::selection(event);
    if (item.list) {
        if (!canOffer()) return false;
        auto *source=qobject_cast<Collaboration *>(item.list->parentWidget());
        if (!source || !(source->flags&Files) || !item.list->current(item)) return false;
        if (item.local) {
            if (!commit) return true;
            packing=true;updateFileAction();
            item.list->resolve(item,this,[this,place=placeAt(target,event->position().toPoint())](const QString &path){
                packing=false;updateFileAction();
                if (!canOffer()) return;
                if (path.isEmpty()) return tell(tr("File changed. Share the list again."));
                sendPaths({path},place);
            });
            return true;
        }
        if (!source->canOffer() || source->requestTimeout.isActive()) return false;
        if (!commit) return true;
        if (source!=this) {
            source->requested=item;
            source->destination=this;
            source->requestTimeout.start(120000);
            tell(tr("Requested %1 from %2.").arg(item.name,source->windowTitle()));
        }
        return item.list->request(item);
    }
    const auto paths=localPaths(event->mimeData());
    return !paths.isEmpty() && (!commit || sendPaths(paths,placeAt(target,event->position().toPoint())));
}
// Files and folders go one at a time. A drop during a transfer waits its turn.
bool Collaboration::sendPaths(const QStringList &paths,quint8 place,const std::shared_ptr<void> &hold) {
    if (!(flags&Files)) return false;
    // One offer for all of them, or one for each with an older version.
    if (peerSkills&Bundles) queue.append({paths,place,{},{},hold});
    else for (const auto &path:paths) queue.append({{path},place,{},{},hold});
    sendNext();
    return true;
}
// Files that came from another session, on their way to the other computer of
// this one. They wait their turn while more arrives.
void Collaboration::passOn(const ForwardCopy &copy,quint8 place) {
    if (!copy->bundle || (peerSkills&Bundles)) {
        queue.append({{copy->path()},place,copy,{}});
        return sendNext();
    }
    // An older version takes them one by one.
    auto *watcher=new QFutureWatcher<QStringList>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,copy,place]{
        watcher->deleteLater();
        const auto files=watcher->result();
        if (files.isEmpty()) return tell(tr("Could not prepare %1 for the other computer.").arg(copy->label));
        for (const auto &path:files) queue.append({{path},place,{},copy});
        sendNext();
    });
    watcher->setFuture(QtConcurrent::run([copy]() -> QStringList {
        const auto folder=copy->folder.filePath("files");
        QFile file(copy->path());
        if (!QDir().mkpath(folder) || !file.open(QIODevice::ReadOnly)) return {};
        BundleSink sink(folder,copy->bundle);
        while (!file.atEnd()) if (!sink.write(file.read(1<<20))) {
            qCWarning(lcFiles).noquote()<<"Could not unpack the files for another session:"<<sink.error<<sink.detail;
            return {};
        }
        return sink.complete()?sink.places:QStringList();
    }));
}
void Collaboration::sendNext() {
    if (queue.isEmpty() || !canOffer()) return;
    offerNext(queue.takeFirst());
}
// Older hosts ignore these messages and save to their usual folder.
quint8 Collaboration::placeAt(QWidget *target,QPoint point) {
    const auto *screen=qobject_cast<Viewer *>(target);
    quint16 x=0,y=0;
    if (hosting || !controlled || !screen || !screen->locate(point,x,y)) return 0;
    lastPlace=quint8(lastPlace%255+1);
    placeNames.remove(lastPlace);
    QByteArray body(7,0);
    body[0]='T';body[1]=char(lastPlace);body[2]=char(screen->displayIndex());
    qToBigEndian(x,body.data()+3);qToBigEndian(y,body.data()+5);
    send(Files,body);
    return lastPlace;
}
QString Collaboration::placeLabel(const QString &folder) const {
    const auto desktop=QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (folder.isEmpty()) return "Downloads > FluxDesk";
    if (QDir(folder)==QDir(desktop)) return tr("Desktop");
    const auto name=QDir(folder).dirName();
    return name.isEmpty()?QDir::toNativeSeparators(folder):name;
}
void Collaboration::placeMessage(const QByteArray &b) {
    const auto number=b.size()>1?quint8(b[1]):quint8(0);
    if (b[0]=='U' && b.size()==2) {nextPlace=number;return;}
    if (!hosting) {
        if (b[0]!='V' || !number || b.size()>122) return;
        const auto name=QString::fromUtf8(b.mid(2)).simplified();
        if (name.isEmpty() || name.contains(QChar::Null)) return;
        placeNames[number]=name;
        return tell(tr("Saving to %1 on the other computer.").arg(name));
    }
    if (b[0]!='T' || b.size()!=7 || !number) return;
    places.remove(number);
    // Only someone who already controls this desktop may choose where files
    // go on it. Anyone else uses the folder for received files.
    const int id=quint8(b[2]);
    if (!controlled || id>=screens.size() || screens[id].portal || screens[id].removed) return;
    const auto area=screens[id].bounds;
    const QPoint point(area.x()+int((area.width()-1)*qFromBigEndian<quint16>(b.constData()+3)/65535.),
                       area.y()+int((area.height()-1)*qFromBigEndian<quint16>(b.constData()+5)/65535.));
    // Look now. The window may be gone by the time a large file arrives.
    auto found=QtConcurrent::run(lookups(),folderLookup,point);
    places.insert(number,found);
    found.then(this,[this,number](const QString &folder){
        auto name=placeLabel(folder);
        while (name.toUtf8().size()>120) name.chop(1);
        send(Files,QByteArray("V")+char(number)+name.toUtf8());
    });
}
// Which files are being dragged on the other computer. A drag that leaves the
// picture asks, the host answers with their number and the name of the first,
// and says when the button may come up. The drop itself names a place, like one
// on the host does, and the files follow like any others.
void Collaboration::askDrag() {
    if (!canFetch()) return;
    dragNumber=quint8(dragNumber%255+1);dragCount=0;
    send(Files,QByteArray("G?")+char(dragNumber));
}
void Collaboration::letDrag() {
    if (canFetch()) send(Files,QByteArray("G-")+char(dragNumber));
}
quint8 Collaboration::newFetch() {
    lastFetch=quint8(lastFetch%255+1);
    places.remove(lastFetch);copies.requests.remove(lastFetch);
    fetches.insert(lastFetch,{dragCount,{},0,false});
    return lastFetch;
}
void Collaboration::requestDrag(quint8 number) {
    send(Files,QByteArray("G!")+char(dragNumber)+char(number));
}
void Collaboration::takeDrag(const QString &folder) {
    if (!canFetch() || !dragCount) return;
    const auto number=newFetch();
    places.insert(number,QtFuture::makeReadyValueFuture(folder));
    requestDrag(number);
}
void Collaboration::takeDrag(QPoint at) {
    if (!canFetch() || !dragCount) return;
    const auto number=newFetch();
    // Look now. The window may be gone by the time a large file arrives.
    places.insert(number,QtConcurrent::run(lookups(),folderLookup,at));
    requestDrag(number);
}
void Collaboration::takeDrag(Collaboration *to,quint8 place) {
    if (!canFetch() || !dragCount) return;
    const auto number=newFetch();
    fetches[number]={dragCount,to,place,true};
    requestDrag(number);
}
void Collaboration::dragMessage(const QByteArray &b) {
    if (b.size()<3) return;
    const char what=b[1];
    const auto number=quint8(b[2]);
    if (hosting && what=='c') return lendFiles(b);
    if (!hosting) {
        if (what=='x') return copiesRefused(number,b.size()>3?quint8(b[3]):0);
        if (number!=dragNumber) return;
        if (what=='=' && b.size()>=5 && b.size()<=300) {
            dragCount=qFromBigEndian<quint16>(b.constData()+3);
            emit dragFound(dragCount,QString::fromUtf8(b.mid(5)).remove(QChar::Null).simplified());
        } else if (what=='.' && dragCount) emit dragReady();
        return;
    }
    // Whoever controls this desktop could open Send file on it just as well.
    const auto answer=[this](const QStringList &files){
        QByteArray reply("G=\0\0\0",5);
        reply[2]=char(dragNumber);
        qToBigEndian(quint16(files.size()),reply.data()+3);
        auto name=files.isEmpty()?QString():QFileInfo(files.first()).fileName();
        while (name.toUtf8().size()>240) name.chop(1);
        send(Files,reply+name.toUtf8());
    };
    if (what=='?') {
        dragNumber=number;
        if (!controlled) return answer({});
        if (!catcher) {
            catcher=std::make_unique<DragCatcher>();
            connect(catcher.get(),&DragCatcher::found,this,[this,answer]{if (flags&Files) answer(catcher->paths());});
            connect(catcher.get(),&DragCatcher::unready,this,[this,answer]{if (flags&Files) answer(catcher->paths());});
            connect(catcher.get(),&DragCatcher::lost,this,[this,answer]{if (flags&Files) answer({});});
            connect(catcher.get(),&DragCatcher::ready,this,[this]{if (flags&Files) send(Files,QByteArray("G.")+char(dragNumber));});
        }
        catcher->look();
    } else if (catcher && number==dragNumber && what=='-') catcher->leave();
    else if (catcher && number==dragNumber && what=='!' && b.size()==4 && controlled && !catcher->paths().isEmpty()) {
        qCInfo(lcFiles)<<"The viewer dragged"<<catcher->paths().size()<<"files or folders out of this computer.";
        sendPaths(catcher->paths(),quint8(b[3]));
    }
}
void Collaboration::saveOffered() {
    const auto found=places.value(offeredPlace);
    if (!offeredPlace || !found.isValid()) return transfer.acceptInto(saveFolder);
    // A busy file manager must not hold up the transfer for long.
    auto *wait=new QFutureWatcher<QString>(this);
    auto save=[this,wait,ticket=transfer.ticket()](const QString &folder){
        wait->deleteLater();
        if (ticket!=transfer.ticket() || !transfer.pending()) return;
        if (folder.isEmpty()) transfer.acceptInto(saveFolder);
        else transfer.acceptInto(folder,saveFolder);
    };
    connect(wait,&QFutureWatcherBase::finished,this,[wait,save]{save(wait->result());});
    QTimer::singleShot(5000,wait,[save]{save({});});
    wait->setFuture(found);
}
bool Collaboration::confirmForward() {
    if (!requestTimeout.isActive()) return false;
    requestTimeout.stop();
    const auto item=std::exchange(requested,{});
    if (!destination || !destination->canOffer() || !listing || !listing->current(item) ||
        item.name!=transfer.name() || item.size!=transfer.size()) {
        destination.clear();
        return false;
    }
    const auto ticket=transfer.ticket();
    const bool openedHere=!isVisible();
    tabs->setCurrentWidget(filesPage);present();
    auto *box=new QMessageBox(QMessageBox::Question,tr("Forward shared file"),
        tr("Receive %1 (%2) from %3 and send it to %4?").arg(item.name,
            QLocale().formattedDataSize(item.size),windowTitle(),destination->windowTitle()),
        QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setObjectName("forwardFile");
    box->setInformativeText(tr("FluxDesk verifies a private temporary copy before offering it to the recipient."));
    box->setTextFormat(Qt::PlainText);box->setDefaultButton(QMessageBox::Cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(&transfer,&FileTransfer::update,box,[this,box,ticket]{
        if (box->isVisible() && (!transfer.pending() || ticket!=transfer.ticket())) box->reject();
    });
    connect(box,&QDialog::finished,this,[this,ticket,openedHere,item](int result){
        if (ticket!=transfer.ticket() || !transfer.pending()) return;
        if (result==QMessageBox::Yes && (flags&Files) && listing->current(item) && destination && destination->canOffer()) {
            forwardTicket=ticket;
            transfer.acceptForForward();
        } else {
            destination.clear();
            transfer.cancel();
        }
        if (openedHere || hosting) hide();
    });
    box->open();
    return true;
}
void Collaboration::mark(int id,int mode,quint16 x,quint16 y) {
    if (!canMark() || id<0 || id>=screens.size() || mode<1 || mode>3) return;
    QByteArray data(7,0);data[0]='P';data[1]=char(id);data[2]=char(mode);
    qToBigEndian(x,data.data()+3);qToBigEndian(y,data.data()+5);send(Board,data);
}
void Collaboration::buildBoard() {
    auto *v=tab(tabs,tr("Whiteboard"));
    board=new BoardCanvas([this](QByteArray data){send(Board,data);});v->addWidget(board,1);
    auto *row=new QHBoxLayout;v->addLayout(row);
    row->addWidget(label(hosting?tr("Draw here in blue. The viewer can also mark your shared displays."):tr("Draw here in blue. For live marks, use Sessions → Mark this display.")),1);
    button(row,tr("Clear for both"),[this]{board->clear();send(Board,"!");});
}
void Collaboration::frame(int id,const Picture &picture) {
    if ((!negotiating && !(flags&Recording)) || id<0 || id>=maxDisplays) return;
    latest[id]=picture;
    if (recorder) recorder->frame(id,picture);
}
void Collaboration::pointer(int id,QPoint at,int system,const QImage &image,QPoint hot) {
    if (!recorder || id<0 || id>=maxDisplays) return;
    Recorder::Pointer now;
    if (at.x()>=0 && system!=Qt::BlankCursor) {
        now.at=at;now.image=image;now.hot=hot;
        if (image.isNull()) {
            static QHash<int,std::pair<QImage,QPoint>> known;
            if (!known.contains(system)) {QPoint tip;const auto drawn=pointerPicture(system,&tip);known.insert(system,{drawn,tip});}
            std::tie(now.image,now.hot)=known.value(system);
        }
    }
    recorder->pointer(id,now);
}
void Collaboration::setComputer(const QString &name) {if (recorder) recorder->setComputer(name);}
QImage Collaboration::shot() const {
    const int id=target->currentIndex();
    auto image=latest[size_t(id)].image();
    if (const auto &p=recorder->pointerOf(id);!image.isNull() && !p.image.isNull() && p.at.x()>=0) QPainter(&image).drawImage(p.at-p.hot,p.image);
    return image;
}
void Collaboration::buildRecorder() {
    if (filmButton) return; // Before anyone signed in there. The rest came later.
    auto *v=tab(tabs,tr("Capture"));
    if (hosting || !recorder) {
        recordingState=label(tr("You allowed the viewer to record what it sees and to save pictures of it, with shared system sound."));v->addWidget(recordingState);
        filmButton=button(v,tr("Allow no more recording"),[this]{withdrawRecording();},"danger");
        v->addStretch();return;
    }
    v->addWidget(label(tr("Save what you see as a picture or a video. The other computer shows that you do.")));
    auto *kept=label(ArchiveQueue::notice());kept->setProperty("archiveNotice",true);v->addWidget(kept);kept->setVisible(!kept->text().isEmpty());
    target=new ui::Combo;target->setAccessibleName(tr("Display"));v->addWidget(target);
    const int count=property("displays").toInt();
    for (int i=0;i<qMax(1,count);++i) target->addItem(tr("Display %1").arg(i+1));
    connect(target,&QComboBox::currentIndexChanged,this,&Collaboration::showRecordings);
    auto *row=new parts::Wrap;v->addLayout(row);
    filmButton=button(row,tr("Record video"),[this]{
        const int id=target->currentIndex();
        if (recorder->active(id)) return recorder->stop(id);
        if (!recorder->start(id)) tell(tr("Wait for the selected display to start."));
    },"primary");
    filmButton->setProperty("part","recordVideo");
    button(row,tr("Save snapshot"),[this]{
        openFile(true,[this](QString path){
            QSaveFile file(path);
            const auto &picture=latest[target->currentIndex()];
            if (!picture.sequence || !file.open(QIODevice::WriteOnly) || !shot().save(&file,"PNG") || !file.commit()) {
                qCWarning(lcRecording).noquote()<<"Could not save a snapshot of display"<<target->currentIndex()+1<<"to"<<QDir::toNativeSeparators(path)+":"
                    <<(!picture.sequence?QString("the display has no picture yet."):file.error()!=QFileDevice::NoError?file.errorString():QString("PNG encoding failed."));
                return tell(tr("Cannot save snapshot. Make sure this display is visible."));
            }
            send(Recording,"S");tell(tr("Snapshot saved."));Workspace::log("Snapshot","Saved locally");
        },"png");
    });
    showButton=button(row,tr("Show recordings"),[this]{
        const auto file=recorder->lastFile();
        const auto folder=file.isEmpty()?Recordings::folder():QFileInfo(file).absolutePath();
        if (!QDir().mkpath(folder) || !QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) tell(tr("Could not open the local folder."));
    });
    recordingState=label({});v->addWidget(recordingState);
    auto *more=new parts::Wrap;v->addLayout(more);
    clipButton=button(more,tr("Record a silent clip"),[this]{
        if (recorder->active(SessionRecorder::Clip)) return recorder->stop(SessionRecorder::Clip);
        if (!recorder->start(SessionRecorder::Clip,target->currentIndex())) tell(tr("Wait for the selected display to start."));
    });
    clipButton->setToolTip(tr("An animated picture with five pictures a second, for chats and documents."));
    soundButton=button(more,tr("Record system audio"),[this]{
        if (recorder->active(SessionRecorder::Sound)) return recorder->stop(SessionRecorder::Sound);
        recorder->start(SessionRecorder::Sound);
    });
    soundButton->setToolTip(tr("What the other computer plays, without pictures."));
    soundButton->setVisible(recorder->hasSound());
    v->addWidget(label(tr("Videos have the sound that the other computer shares with you, never a microphone. The folder and the format are in Settings, Recording.")));
    v->addStretch();
    showRecordings();
}
void Collaboration::withdrawRecording() {
    if (!hosting || !(flags&Recording)) return;
    flags&=~Recording;onlyRecording=true;
    channel->withdrawRecording();
    if (filmButton) filmButton->setEnabled(false);
    if (recordingState) recordingState->setText(tr("The viewer can no longer record in this session."));
    emit recordingWithdrawn();
}
void Collaboration::showRecordings() {
    if (!filmButton || !recorder) return;
    const int id=target->currentIndex();
    const auto caption=[&](QPushButton *b,int what,const QString &start,const QString &stop){
        b->setText(recorder->active(what)?stop:start);
        b->setEnabled(recorder->allowed() && (!recorder->busy(what) || recorder->active(what)));
    };
    caption(filmButton,id,tr("Record video"),tr("Stop and save video"));
    caption(clipButton,SessionRecorder::Clip,tr("Record a silent clip"),tr("Stop and save clip"));
    caption(soundButton,SessionRecorder::Sound,tr("Record system audio"),tr("Stop and save audio"));
    QStringList lines;
    for (const int what:{id,int(SessionRecorder::Clip),int(SessionRecorder::Sound)}) if (recorder->active(what)) {
        const auto s=recorder->seconds(what);
        lines<<QString("%1  ·  %2:%3").arg(QFileInfo(recorder->path(what)).fileName()).arg(s/60).arg(s%60,2,10,QChar('0'));
    }
    recordingState->setText(lines.join("\n"));recordingState->setVisible(!lines.isEmpty());
}
void Collaboration::deliver(QByteArray b) {
    if (b.size()<2) return;
    auto kind=Tool(quint8(b.front()));b.remove(0,1);
    if (!(flags&kind)) return;
    if (kind==Camera && camera) return camera->receive(std::move(b));
    if (kind==Usb) {if (usb) usb->receive(b);return;}
    if (kind==Files && QByteArrayView("TUV").contains(b[0])) return placeMessage(b);
    if (kind==Files && b[0]=='G') return dragMessage(b);
    if (kind==Files && b.startsWith("Z3")) {
        peerSkills=b.size()>2?quint8(b[2]):0;
        transfer.meet(peerSkills,channel->spacious());
        return;
    }
    if (kind==Files && listing && (b[0]=='L' || b[0]=='Q')) return listing->receive(b);
    if (kind==Files && b.startsWith('M')) return driveMessage(b.mid(1));
    if (kind==Files && b.startsWith(printer::prefix)) {if (printing) printing->receive(b);return;}
    if (kind==Files) return transfer.receive(b);
    if (kind==Clipboard && b.startsWith(QByteArrayView("\0\1",2))) return clipIn.receive(b.mid(2));
    if (kind==Clipboard && b.startsWith(QByteArrayView("\0\2",2))) return clipOut.receive(b.mid(2));
    if (kind==Clipboard && b.startsWith('\0')) return images.receive(b.mid(1));
    if (kind==Clipboard) return clipboardMessage(b);
    if (kind==Board && hosting && b.size()==7 && b[0]=='P') {
        const int id=quint8(b[1]),mode=quint8(b[2]);
        if (id>=screens.size() || screens[id].removed || mode<1 || mode>3) return;
        if (!overlay) overlay=std::make_unique<InkOverlay>();
        overlay->draw(screens[id],id,mode,qFromBigEndian<quint16>(b.constData()+3),qFromBigEndian<quint16>(b.constData()+5));
        return;
    }
    if (kind==Board) return board->receive(b);
    if (kind==Recording && !hosting) {
        if (b!="X" || !recorder) return;
        flags&=~Recording;latest={};
        recorder->allow(false);showRecordings();
        return tell(tr("The other computer no longer allows recording. What was recorded is saved."));
    }
    if (kind==Recording) {
        if (b=="R") tell(tr("Viewer started recording."));
        if (b=="E") tell(tr("Viewer stopped recording."));
        if (b=="S") tell(tr("Viewer saved a snapshot."));
        if (b=="A") tell(tr("Viewer started saving system audio."));
        if (b=="Z") tell(tr("Viewer stopped saving system audio."));
        return;
    }
    if (kind==Chat && b.size()<=4096) {
        auto text=QString::fromUtf8(b);
        if (text.toUtf8()!=b || text.contains(QChar::Null)) return;
        log->appendPlainText("Peer  ·  "+text);
        tell(tr("Message received. Open session tools."));
    }
}
void Collaboration::driveMessage(const QByteArray &m) {
    if (driveShare) return driveShare->receive(m);
    if (driveServer) return driveServer->receive(m);
    QString name;bool writable=false;
    if (!hosting || !DriveServer::readOffer(m,&name,&writable)) return;
    if (driveQuestion) return send(Files,"M"+DriveServer::decline());
    // Programs here could read and change the other person's files, so ask first.
    auto *box=new QMessageBox(QMessageBox::Question,tr("Show a shared folder"),
        tr("The other person offers the folder “%1” as a drive%2. Show it on this computer? Programs here can open%3 its files until the session ends.")
            .arg(name,writable?QString():tr(", read-only"),writable?tr(" and change"):QString()),
        QMessageBox::Yes|QMessageBox::No,this);
    box->setAttribute(Qt::WA_DeleteOnClose);driveQuestion=box;
    connect(box,&QMessageBox::finished,this,[this,m](int result){
        if (!(flags&Files)) return;
        if (result!=QMessageBox::Yes) return send(Files,"M"+DriveServer::decline());
        driveServer=std::make_unique<DriveServer>(m);
        if (peerSkills&WideDrive && channel->spacious()) driveServer->setPace(drive::wide);
        connect(driveServer.get(),&DriveServer::send,this,[this](QByteArray b){send(Files,"M"+b);});
        connect(driveServer.get(),&DriveServer::ended,this,[this](QString why){QTimer::singleShot(0,this,[this,why]{endDrive(why);});});
        if (!driveServer->start()) {driveServer.reset();return send(Files,"M"+DriveServer::decline());}
        tell(tr("Shared folder ready. %1").arg(driveServer->mountHint()));driveServer->openInFileManager();
    });
    box->open();
}
void Collaboration::endDrive(const QString &why) {
    if (driveQuestion) driveQuestion->reject();
    driveShare.reset();driveServer.reset();
    if (driveButton) driveButton->setText(tr("Share a folder as a drive…"));
    if (!why.isEmpty()) tell(why);
}
}
