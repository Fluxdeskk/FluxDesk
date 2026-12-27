#include "collaboration.h"
#include "language.h"
#include "chatview.h"
#include "design.h"
#include "localclipboard.h"
#include "log.h"
#include "phone.h"
#include "phonewidgets.h"
#include "sheet.h"
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <QtEndian>

namespace flux {
namespace {
constexpr int inlineClipboard=24<<10; // Larger contents yield to the display and input.
constexpr auto clipboardName="Clipboard-";
constexpr qint64 maxFile=qint64(1)<<30;
constexpr int understood=Chat|Clipboard|Files;
QWidget *part(QVBoxLayout *page,const QString &title,QVBoxLayout *&inside) {
    auto *w=new QWidget;inside=new QVBoxLayout(w);
    inside->setContentsMargins(0,0,0,20);inside->setSpacing(8);
    inside->addWidget(phoneText("field",title));
    page->addWidget(w);w->hide();
    return w;
}
QList<const Collaboration *> sharers; // Those that share the clipboard now.
// Files of others wait here until they are complete.
QString stagingFolder() {return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)+"/received";}
}
Collaboration::Collaboration(Link *link,bool) : channel(new LinkTools(link,this)) {
    setObjectName("root");setAttribute(Qt::WA_StyledBackground);
    auto *outer=new QVBoxLayout(this);outer->setContentsMargins(0,10,0,0);outer->setSpacing(0);
    QPushButton *back=nullptr;
    auto *top=phoneHeader(tr("Clipboard, files, messages"),back);
    static_cast<QHBoxLayout *>(top->layout())->setContentsMargins(10,0,20,0);outer->addWidget(top);
    connect(back,&QPushButton::clicked,this,&QWidget::hide);
    auto *body=new QWidget;
    auto *scroll=phonePage(body);outer->addWidget(scroll,1);
    auto *page=new QVBoxLayout(body);page->setContentsMargins(20,10,20,12);page->setSpacing(0);
    state=phoneText("body",tr("For as long as this connection lasts."));page->addWidget(state);page->addSpacing(20);

    QVBoxLayout *v=nullptr;
    clipPart=part(page,tr("Clipboard"),v);
    auto *group=new Group;v->addWidget(group);
    sync=new Toggle(tr("Share the clipboard"));sync->setObjectName("shareClipboard");sync->setEnabled(false);group->add(sync);
    connect(sync,&QCheckBox::toggled,this,[this](bool on){
        send(Clipboard,QByteArray(on?"\xff+":"\xff-",2));
        syncChanged();syncStatus();
    });

    filePart=part(page,tr("Files"),v);
    group=new Group;v->addWidget(group);
    choose=new Row(tr("Send files"),tr("Files from the other computer go to Downloads > FluxDesk"));choose->setObjectName("sendFiles");
    choose->setSymbol(ui::Icon::ArrowUp);choose->setOpens(true);group->add(choose);
    moving=new QWidget;auto *m=new QVBoxLayout(moving);m->setContentsMargins(16,14,16,14);m->setSpacing(10);moving->hide();group->add(moving);
    fileState=phoneText("body");m->addWidget(fileState);
    progress=new QProgressBar;progress->setRange(0,100);progress->setTextVisible(false);progress->hide();m->addWidget(progress);
    stopFile=phoneButton(tr("Stop"),Weight::Danger,"stopFile");stopFile->hide();m->addWidget(stopFile);
    connect(choose,&QPushButton::clicked,this,&Collaboration::sendFile);
    connect(stopFile,&QPushButton::clicked,this,[this]{queue.clear();files.cancel();settleFiles();});

    chatPart=part(page,tr("Messages"),v);
    log=new ChatView;v->addWidget(log);
    connect(log,&ChatView::added,scroll,[scroll]{scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());});
    connect(log,&ChatView::copied,this,[this]{toast(this,tr("Copied"));});
    page->addStretch(1);
    // Always in reach, whatever the page above shows.
    speech=new QFrame;speech->setObjectName("speech");speech->hide();outer->addWidget(speech);
    auto *row=new QHBoxLayout(speech);row->setContentsMargins(16,10,12,10);row->setSpacing(8);
    entry=new QLineEdit;entry->setObjectName("message");entry->setMaxLength(1000);entry->setMinimumHeight(48);
    entry->setPlaceholderText(tr("Message to the other computer"));entry->setAccessibleName(tr("Message"));
    row->addWidget(entry,1);
    auto *say=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::ArrowUp,22,c.onAccent);},tr("Send"),"sendMessage");
    say->setProperty("weight","send");row->addWidget(say);
    const auto speak=[this]{
        const auto text=entry->text().trimmed();
        if (text.isEmpty() || !(flags&Chat)) return;
        send(Chat,text.toUtf8());log->add(text,true);entry->clear();
    };
    connect(say,&QPushButton::clicked,this,speak);connect(entry,&QLineEdit::returnPressed,this,speak);

    files.setParent(this);files.setObjectName("files");
    connect(&files,&FileTransfer::send,this,[this](const QByteArray &data){send(Files,data);});
    connect(&files,&FileTransfer::consumed,channel,&ToolChannel::toolConsumed);
    connect(&files,&FileTransfer::update,this,[this](const QString &text,int percent){
        fileState->setText(text);moving->show();
        progress->setValue(qBound(0,percent,100));settleFiles();
    });
    connect(&files,&FileTransfer::offered,this,&Collaboration::receiveOffered);
    connect(&files,&FileTransfer::complete,this,[this](bool fromThere){
        if (fromThere) keepReceived();
        else tell(tr("The file is on the other computer."));
        settleFiles();QTimer::singleShot(0,this,&Collaboration::nextFile);
    });
    connect(&files,&FileTransfer::stopped,this,[this]{
        if (!receiving.isEmpty()) QDir(std::exchange(receiving,{})).removeRecursively();
        settleFiles();QTimer::singleShot(0,this,&Collaboration::nextFile);
    });

    clipOut.setParent(this);clipIn.setParent(this);
    // Each direction has a transfer of its own, so both may copy at once.
    connect(&clipOut,&Transfer::send,this,[this](const QByteArray &data){send(Clipboard,QByteArray("\0\1",2)+data);});
    connect(&clipIn,&Transfer::send,this,[this](const QByteArray &data){send(Clipboard,QByteArray("\0\2",2)+data);});
    connect(&clipOut,&Transfer::stopped,this,[this]{if (awaited && !clipOut.busy()) {awaited=0;emit pasteReady();}});
    connect(&clipIn,&Transfer::offered,this,[this]{
        const auto name=clipIn.name();bool ok=false;
        incoming={name.startsWith(clipboardName)?name.mid(int(qstrlen(clipboardName))).toUInt(&ok):0,LocalClipboard::shared().revision(),{}};
        if (!ok || !syncing()) return clipIn.cancel();
        newest=incoming.serial;
        clipIn.acceptBytes(ClipboardContents::maxPacked);
    });
    connect(&clipIn,&Transfer::receivedBytes,this,[this](const QByteArray &data){incoming.packed=data;unpack(std::exchange(incoming,{}));});
    copyLimit.setSingleShot(true);connect(&copyLimit,&QTimer::timeout,this,&Collaboration::copySettled);
    syncTimer.setSingleShot(true);connect(&syncTimer,&QTimer::timeout,this,[this]{share(false);});
    connect(&LocalClipboard::shared(),&LocalClipboard::changed,this,[this]{if (syncing()) syncTimer.start(80);});

    connect(channel,&ToolChannel::controlRevoked,this,[this]{
        // Whoever may only watch from now on shares no clipboard by itself.
        withdrawn=true;syncChanged();syncStatus();
    });
    connect(channel,&ToolChannel::extendedTools,this,[this]{extended=true;files.enableWindow();clipOut.enableWindow();clipIn.enableWindow();});
    connect(channel,&ToolChannel::toolsChanged,this,&Collaboration::open);
    connect(channel,&ToolChannel::toolReceived,this,[this](const QByteArray &data){
        // Hold the transport credit until the file worker consumes the block.
        // Places for drops, shared folders and printing are for desktops.
        if (data.size()>=2 && data[0]==Files && (flags&Files) && !QByteArrayView("TUVMJLQ").contains(data[1]))
            return files.receive(data.mid(1));
        deliver(data);
        channel->toolConsumed();
    });
    connect(channel,&ToolChannel::finished,this,[this]{files.interrupt();open(0);});
}
Collaboration::~Collaboration() {
    *alive=false;sharers.removeAll(this);
    LocalClipboard::shared().unwatch(this);
    if (!receiving.isEmpty()) QDir(receiving).removeRecursively();
}
void Collaboration::present() {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    showMaximized();
#else
    show();
#endif
    raise();activateWindow();
}
void Collaboration::send(int kind,const QByteArray &body) {
    if (flags&kind) channel->sendTool(QByteArray(1,char(kind))+body);
}
void Collaboration::tell(const QString &message) {
    state->setText(message);
    if (!isActiveWindow()) emit notice(message);
}
void Collaboration::open(int permissions) {
    const int now=permissions&understood,fresh=now&~flags;
    const bool was=flags;
    flags=now;
    // A phone records nothing. But a host that ends recording would take all
    // tools away from a viewer that does not say it understands the end of one.
    if (const bool may=permissions&Recording;std::exchange(recording,may)!=may && may) channel->sendTool(QByteArray(1,char(Recording))+"2");
    chatPart->setVisible(flags&Chat);speech->setVisible(flags&Chat);filePart->setVisible(flags&Files);clipPart->setVisible(flags&Clipboard);
    if (!flags) {
        queue.clear();files.cancel();
        sync->setChecked(false);sync->setEnabled(false);
        peerSync=peerModern=false;syncChanged();
        clipOut.cancel();clipIn.cancel();received={};lastImage={};echo=Echo::None;
        settleFiles();hide();
        if (was) emit available(false);
        return;
    }
    if (fresh&Files) files.advertiseFastFiles();
    if ((fresh&Clipboard) && extended) {
        // Says what this side understands. Nothing is read or sent yet.
        send(Clipboard,QByteArray("\xff?",2));send(Clipboard,QByteArray("\xffV\2",3));
    }
    syncStatus();settleFiles();
    emit available(true);
}
void Collaboration::deliver(const QByteArray &data) {
    if (data.size()<2) return;
    const int kind=uchar(data[0]);
    const auto body=data.mid(1);
    if (kind==Recording) {
        if (body=="X" && std::exchange(recording,false)) tell(tr("The other computer no longer allows recording."));
        return;
    }
    if (!(flags&kind)) return;
    if (kind==Clipboard) {
        if (body[0]=='\0' && body.size()>2 && (body[1]=='\1' || body[1]=='\2')) {
            if (syncing()) (body[1]=='\1'?clipIn:clipOut).receive(body.mid(2));
            return;
        }
        if (body[0]!='\0') clipboardMessage(body);
        return;
    }
    if (kind==Chat && body.size()<=4096) {
        const auto text=QString::fromUtf8(body);
        if (text.toUtf8()!=body || text.contains(QChar::Null)) return;
        log->add(text,false);
        tell("Message: "+(text.size()>80?text.left(80)+QString::fromUtf8("…"):text));
    }
}

QString Collaboration::fileAction() const {
    if (!(flags&Files)) return {};
    return files.busy() || preparing?tr("File transfer"):tr("Send file…");
}
void Collaboration::settleFiles() {
    const bool busy=files.busy() || preparing;
    choose->setText(busy?tr("Send more files"):tr("Send files"));
    progress->setVisible(busy);stopFile->setVisible(busy);
    if (const auto action=fileAction();action!=lastAction) {lastAction=action;emit fileActionChanged(action);}
}
void Collaboration::sendFile() {
    if (!(flags&Files)) return;
    if (sender()!=choose && (files.busy() || preparing)) return present();
    auto *dialog=new QFileDialog(this,tr("Send files to the other computer"));
    dialog->setObjectName("chooseFiles");dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFiles);
    // Android names documents by addresses of other apps, not by paths.
    dialog->setSupportedSchemes({"content","file"});
    connect(dialog,&QFileDialog::urlsSelected,this,&Collaboration::sendDocuments);
    dialog->open();
}
void Collaboration::sendDocuments(const QList<QUrl> &documents) {
    if (!(flags&Files)) return;
    for (const auto &document:documents) if (queue.size()<200) queue.append({document,Phone::documentName(document)});
    nextFile();
}
// A copy goes, because Android may close the document at any time.
void Collaboration::nextFile() {
    if (queue.isEmpty() || preparing || files.busy() || !(flags&Files)) return;
    auto file=queue.takeFirst();
    const auto cut=file.name.lastIndexOf('/');
    auto name=(cut<0?file.name:file.name.mid(cut+1)).trimmed();
    if (name.isEmpty() || name=="." || name=="..") name="file";
    auto copy=std::make_shared<ForwardFile>();
    copy->label=name;
    preparing=true;settleFiles();
    moving->show();fileState->setText(tr("Reading %1%2").arg(name,QString::fromUtf8("…")));
    if (!copy->folder.isValid()) {
        preparing=false;settleFiles();
        return tell(tr("There is no room for a copy of %1.").arg(name));
    }
    QtConcurrent::run([document=file.document,path=copy->path()]{return Phone::fetch(document,path,maxFile);})
        .then(this,[this,copy,name,held=alive](bool ok){
            if (!*held) return;
            preparing=false;
            if (!(flags&Files)) return settleFiles();
            if (!ok) tell(tr("Could not read %1. Files up to 1 GB can be sent.").arg(name));
            else if (!files.offer(copy->path(),copy)) tell(tr("Could not send %1.").arg(name));
            settleFiles();
            if (!files.busy()) nextFile();
        });
}
void Collaboration::receiveOffered() {
    if (!(flags&Files)) return files.cancel();
    // A folder for this file alone. Its name there stays what it is, and what
    // arrives is known without asking the transfer.
    const QDir base(stagingFolder());
    static quint32 number=0;
    receiving=base.filePath(QString::number(QDateTime::currentMSecsSinceEpoch())+"-"+QString::number(++number));
    if (!QDir().mkpath(receiving)) {
        receiving.clear();files.cancel();
        return tell(tr("There is no room for %1.").arg(files.name()));
    }
    files.acceptInto(receiving);
    tell(tr("Receiving %1 (%2)").arg(files.name(),QLocale().formattedDataSize(files.size())));
    settleFiles();
}
void Collaboration::keepReceived() {
    const auto from=std::exchange(receiving,{});
    if (from.isEmpty()) return;
    QtConcurrent::run([from]{
        const QDir base(from);
        QString place;int kept=0,lost=0;
        for (QDirIterator it(from,QDir::Files|QDir::Hidden|QDir::NoSymLinks,QDirIterator::Subdirectories);it.hasNext();) {
            const QFileInfo file(it.next());
            const auto inside=base.relativeFilePath(file.path());
            const auto got=Phone::keep(file.filePath(),inside=="."?QString("FluxDesk"):"FluxDesk/"+inside,file.fileName());
            if (got.isEmpty()) ++lost;
            else {++kept;if (place.isEmpty() || inside==".") place=got;}
        }
        // What could not be moved stays, so that nothing is lost.
        if (!lost) QDir(from).removeRecursively();
        return std::make_tuple(kept,lost,place);
    }).then(this,[this,held=alive](const std::tuple<int,int,QString> &done){
        if (!*held) return;
        const auto &[kept,lost,place]=done;
        if (lost) {
            qCWarning(lcFiles)<<"Could not move"<<lost<<"received files to Downloads.";
            return tell(tr("The file arrived, but could not be saved in Downloads. Check the free space of this device."));
        }
        fileState->setText(tr("Saved in %1.").arg(place));moving->show();
        tell(kept==1?tr("A file from the other computer is in %1.").arg(place):tr("%1 files from the other computer are in %2.").arg(kept).arg(place));
    });
}

bool Collaboration::sharing() {return !sharers.isEmpty();}
bool Collaboration::syncing() const {return !withdrawn && (flags&Clipboard) && sync->isChecked() && peerSync;}
void Collaboration::syncStatus() {
    sync->setNote(withdrawn?tr("The other person took back control, so nothing is copied by itself."):
        !sync->isEnabled()?tr("The other computer does not share its clipboard by itself."):
        !sync->isChecked()?tr("What you copy stays on the device where you copy it."):
        !peerSync?tr("Waiting for the other computer."):
        tr("What you copy on one device can be pasted on the other. Avoid copying passwords and private data."));
}
void Collaboration::syncChanged() {
    auto &clipboard=LocalClipboard::shared();
    if (syncing()) {
        clipboard.watch(this);
        before=clipboard.revision();agreed=0;
        if (!sharers.contains(this)) sharers.append(this);
        return;
    }
    clipboard.unwatch(this);sharers.removeAll(this);
    syncTimer.stop();copyLimit.stop();next={};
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
            place(serial,c,over);
            if (!next.packed.isEmpty()) unpack(std::exchange(next,{}));
        });
}
void Collaboration::expectCopy() {if (peerModern && syncing()) copied.start();}
void Collaboration::copySettled() {
    copied.invalidate();copyLimit.stop();
    if (!std::exchange(pasteHeld,false)) return;
    share(true);
    if (!awaited) emit pasteReady();
}
void Collaboration::setFront(bool on) {
    front=on;
    // What was copied in another app meanwhile comes along.
    if (on && syncing() && LocalClipboard::shared().revision()!=before) syncTimer.start(0);
}
// Sends what this phone has and the other computer lacks. `pasting`: someone
// pastes it there right now, which also takes what was here before the session.
void Collaboration::share(bool pasting) {
    if (!syncing()) return;
    syncTimer.stop();
    auto &clipboard=LocalClipboard::shared();
    const auto revision=clipboard.revision();
    if (revision==agreed || (!pasting && revision==before)) return;
    const auto *source=QGuiApplication::clipboard()->mimeData();
    if (!peerModern) {
        // Only new text, which is all it knows.
        if (revision==before) return;
        agreed=revision;
        if (echo==Echo::Text && source && source->text()==received.text) return;
        if (Phone::copiedSecret()) return;
        if (auto bytes=ClipboardText::encode(source,false,true);!bytes.isEmpty()) send(Clipboard,bytes);
        return;
    }
    ClipboardContents::Kept why;
    ClipboardContents contents;
    // An app marked it as secret. It goes only when someone pastes it.
    const bool secret=Phone::copiedSecret();
    if (secret && !(pasting && revision!=before)) return;
    contents.image=Phone::copiedImage(source);
    // Other addresses are those of documents, which stay here.
    if (contents.image.isNull() && !(source && source->hasUrls() && source->urls().value(0).scheme()=="content"))
        contents=ClipboardContents::take(source,false,true,pasting && revision!=before,why);
    contents.secret|=secret;
    if (contents.empty()) return;
    agreed=revision;
    // The clipboard here changed, but still holds what came from there.
    if (contents.image.isNull() ? contents.text.text==received.text && echo==Echo::Text :
        echo==Echo::Image && contents.image.size()==lastImage.size() && contents.image.convertToFormat(lastImage.format())==lastImage) return;
    echo=Echo::None;
    const auto serial=awaited=++clipSerial;
    if (contents.image.isNull()) return post(serial,contents.pack());
    QtConcurrent::run([contents]{return contents.pack();}).then(this,[this,serial](const QByteArray &packed){post(serial,packed);});
}
void Collaboration::post(quint32 serial,const QByteArray &packed) {
    if (serial!=awaited || !syncing()) return; // Something newer was copied.
    awaited=0;clipOut.cancel();awaited=serial; // The end of an older one is no news.
    if (packed.size()>0 && packed.size()<=inlineClipboard) {
        QByteArray head("\xffP\0\0\0\0",6);
        qToBigEndian(serial,head.data()+2);
        return send(Clipboard,head+packed);
    }
    if (packed.isEmpty() || !clipOut.offerBytes(clipboardName+QString::number(serial),packed)) {awaited=0;emit pasteReady();}
}
void Collaboration::place(quint32 serial,const ClipboardContents &contents,quint64 over) {
    if (!syncing()) return;
    auto &clipboard=LocalClipboard::shared();
    // Someone here copied something else while a large one was on its way.
    // Or there, and it overtook the large one.
    if (!contents.empty() && serial==newest && (clipboard.revision()==over || clipboard.author())) {
        syncTimer.stop();
        if (!contents.text.text.isEmpty()) {received=contents.text;echo=Echo::Text;}
        else {lastImage=contents.image;echo=Echo::Image;}
        // Qt puts no images into Android's clipboard.
        if (contents.text.text.isEmpty() && Phone::copyImage(contents.image)) clipboard.look();
        else clipboard.place(contents.mime(),this,contents.secret);
        syncTimer.stop();
        agreed=clipboard.revision();
        state->setText(contents.image.isNull()?tr("Text from the other computer is on your clipboard."):tr("An image from the other computer is on your clipboard."));
    }
    QByteArray done("\xffK\0\0\0\0",6);
    qToBigEndian(serial,done.data()+2);
    send(Clipboard,done);
    if (serial==newest) copySettled();
}
Collaboration::Paste Collaboration::preparePaste(QWidget *,QPoint) {
    if (!syncing()) return Paste::Now;
    // Ctrl+C and Ctrl+V in one go. The copy takes a moment to be known here,
    // and what this phone has is older.
    constexpr int moment=600;
    if (copied.isValid() && copied.elapsed()<moment && LocalClipboard::shared().revision()!=agreed) {
        pasteHeld=true;copyLimit.start(moment-int(copied.elapsed()));
        return Paste::Wait;
    }
    share(true);
    return awaited?Paste::Wait:Paste::Now;
}
void Collaboration::clipboardMessage(const QByteArray &data) {
    const bool tagged=data.startsWith(char(0xff));
    if (tagged && (!extended || data.size()<2)) return;
    if (data==QByteArray("\xff?",2)) {
        // Copy on one device, paste on the other, without asking first.
        sync->setEnabled(true);sync->setChecked(QSettings().value("shareClipboard",true).toBool());syncStatus();
        return;
    }
    if (tagged && !sync->isEnabled()) return;
    if (tagged && data.size()==2 && (data[1]=='+' || data[1]=='-')) {
        const bool on=data[1]=='+';
        if (std::exchange(peerSync,on)!=on) syncChanged();
        return syncStatus();
    }
    if (tagged && data[1]=='V' && data.size()==3) {peerModern=data[2]>=2;return;}
    if (tagged && peerModern && data.size()>=3 && QByteArrayView("PKN").contains(data[1])) {
        if (!syncing()) return;
        auto &clipboard=LocalClipboard::shared();
        if (data[1]=='N') {
            if (data.size()!=7) return;
            newest=qFromBigEndian<quint32>(data.constData()+3);
            agreed=clipboard.revision();echo=Echo::None;
            copySettled();
            const auto why=ClipboardContents::Kept(data[2]);
            if (why==ClipboardContents::Kept::Files) tell(tr("Copied files stay on the other computer. Send them from its session tools."));
            if (why==ClipboardContents::Kept::TooLarge) tell(tr("What was copied there is too large for the shared clipboard."));
            if (why==ClipboardContents::Kept::Private) tell(tr("What was copied there is marked as private and stays there."));
            return;
        }
        if (data.size()<6) return;
        const auto serial=qFromBigEndian<quint32>(data.constData()+2);
        if (data[1]=='P') {
            newest=serial;
            const auto packed=data.mid(6);
            if (ClipboardContents::pictured(packed)) return unpack({serial,clipboard.revision(),packed});
            return place(serial,ClipboardContents::unpack(packed),clipboard.revision());
        }
        if (serial==awaited) {awaited=0;emit pasteReady();}
        return;
    }
    const bool automatic=tagged && (data[1]=='T' || data[1]=='S');
    if (automatic && !syncing()) return;
    auto text=ClipboardText::decode(data);
    if (text.text.isEmpty()) return;
    // Text that someone sent by hand goes to the clipboard as well. A phone
    // has no second place for it.
    received=std::move(text);
    syncTimer.stop();
    LocalClipboard::shared().place(received.mime(),this);
    agreed=LocalClipboard::shared().revision();echo=Echo::Text;
    if (automatic) state->setText(tr("Text from the other computer is on your clipboard."));
    else tell(tr("Text from the other computer is on your clipboard."));
}
}
