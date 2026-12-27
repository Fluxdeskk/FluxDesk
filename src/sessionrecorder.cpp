#include "sessionrecorder.h"
#include "archivequeue.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "recordingindex.h"
#include "workspace.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

namespace flux {
// Sound goes from the connection's thread to the recordings without a stop at
// the windows, which are busy at times.
struct SessionRecorder::Tap {
    std::mutex guard;
    QList<Recorder *> takers;
};
SessionRecorder::SessionRecorder(Link *source,QObject *parent):QObject(parent),link(source),tap(std::make_shared<Tap>()) {
    if (link) connect(link,&Link::systemSound,link,[tap=tap,l=source](quint64,const QByteArray &pcm){
        l->soundConsumed();
        std::lock_guard lock(tap->guard);
        for (auto *taker:std::as_const(tap->takers)) taker->sound(pcm);
    });
    attending.setInterval(2000);
    connect(&attending,&QTimer::timeout,this,[this]{
        for (const auto &[what,take]:takes) if (take.display>=0) emit attend(take.display);
        emit changed();
    });
    // The app quits during a session. Once the last event is done, nobody
    // would hear that a file is complete.
    connect(qApp,&QCoreApplication::aboutToQuit,this,[this]{
        permitted=byItself=false;left.clear();
        {std::lock_guard lock(tap->guard);tap->takers.clear();}
        for (auto &[what,take]:takes) {take.recorder->disconnect(this);take.recorder->end();}
        for (auto &[what,take]:takes) {take.recorder->wait();keep(take.recorder->result());}
        takes.clear();attending.stop();vigil.reset();
    });
}
SessionRecorder::~SessionRecorder() {
    blockSignals(true);
    {std::lock_guard lock(tap->guard);tap->takers.clear();}
    for (auto &[what,take]:takes) {take.recorder->disconnect(this);release(std::move(take.recorder));}
}
void SessionRecorder::keep(const Recorder::Result &result) {
    // Say why when it fails, as only they know.
    for (const auto &path:result.paths) {
        RecordingIndex::remember(path,MovieFile::title(path));
        ArchiveQueue::recorded(path);
    }
}
// The session is over, and nobody waits for the end of the file but the app.
void SessionRecorder::release(std::unique_ptr<Recorder> recorder) {
    auto *left=recorder.release();
    left->end();left->setParent(qApp);
    const auto settle=[left]{
        if (!left->wait() || left->property("kept").toBool()) return;
        left->setProperty("kept",true);
        keep(left->result());left->deleteLater();
    };
    connect(left,&QThread::finished,left,settle);
    connect(qApp,&QCoreApplication::aboutToQuit,left,settle);
    if (left->isFinished()) QMetaObject::invokeMethod(left,settle,Qt::QueuedConnection);
}
void SessionRecorder::allow(bool on) {
    if (permitted==on) return;
    permitted=on;
    if (on) {
        byItself=Recordings::automatic();declined.fill(stopped);refused=false;
        resume(-1);
        if (byItself || !left.isEmpty()) for (int i=0;i<maxDisplays;++i) if (!pictures[size_t(i)].empty()) frame(i,Picture(pictures[size_t(i)]));
    } else {
        byItself=false;
        stopAll();
        pictures={};
    }
    emit changed(); // The buttons that start one follow this, also while none runs.
}
void SessionRecorder::refuse() {
    refused=true;
    allow(false);forgo();
}
QMap<int,int> SessionRecorder::byHand() const {
    auto all=left; // Lost again before that could go on.
    for (const auto &[what,take]:takes) if (!take.recorder->ending() && (what<0 || !byItself || stopped)) all.insert(what,take.display);
    if (stopped) all.insert(None,None);
    return all;
}
void SessionRecorder::goOn(const QMap<int,int> &what) {
    left=what;
    if (left.remove(None)) {stopped=true;declined.fill(true);}
    if (refused) return forgo();
    if (permitted) resume(-1);
    // A display that comes back much later, or another one with its number, is another matter.
    if (!left.isEmpty()) QTimer::singleShot(60000,this,&SessionRecorder::forgo);
}
// Each begins with the first picture of its display, and sound alone (-1) at once.
void SessionRecorder::resume(int display) {
    for (const int what:left.keys(display)) {
        left.remove(what);
        if (start(what,display)) emit notice(tr("The connection was lost for a moment. The recording goes on in another file."));
    }
}
void SessionRecorder::forgo() {
    if (left.isEmpty()) return;
    left.clear();
    emit notice(tr("A recording ended with the connection. What it had until then is saved."));
}
void SessionRecorder::frame(int display,const Picture &picture) {
    if (display<0 || display>=maxDisplays) return;
    pictures[size_t(display)]=picture;
    if (!permitted) return;
    for (const auto &[what,take]:takes) if (take.display==display) take.recorder->picture(picture);
    if (!left.isEmpty()) resume(display);
    if (byItself && !declined[size_t(display)] && !takes.contains(display) && !start(display)) declined[size_t(display)]=true;
}
void SessionRecorder::removed(int display) {
    if (display<0 || display>=maxDisplays) return;
    pictures[size_t(display)]={};pointers[size_t(display)]={};
    for (const auto &[what,take]:takes) if (take.display==display) take.recorder->end();
}
void SessionRecorder::pointer(int display,const Recorder::Pointer &pointer) {
    if (display<0 || display>=maxDisplays) return;
    pointers[size_t(display)]=pointer;
    for (const auto &[what,take]:takes) if (take.display==display) take.recorder->pointer(pointer);
}
bool SessionRecorder::start(int what,int display) {
    if (!permitted || takes.contains(what) || what<Sound || what>=maxDisplays) return false;
    if (what>=0) display=what;
    Recorder::Plan plan;
    plan.kind=what==Clip?MovieFile::Kind::APNG:what==Sound?MovieFile::Kind::WAV:Recordings::kind();
    plan.pictures=what!=Sound;plan.sound=sounds && what!=Clip;
    if (plan.pictures && (display<0 || display>=maxDisplays || pictures[size_t(display)].empty())) return false;
    if (!plan.pictures && !plan.sound) return false;
    plan.path=Recordings::place(computer,QDateTime::currentDateTime(),plan.pictures?display:0,plan.kind);
    Take take;
    take.recorder=std::make_unique<Recorder>(plan);
    if (plan.pictures) take.display=display;
    auto *recorder=take.recorder.get();
    connect(recorder,&Recorder::done,this,[this,what,recorder]{finished(what,recorder);});
    connect(recorder,&Recorder::notice,this,&SessionRecorder::notice);
    connect(recorder,&Recorder::started,this,&SessionRecorder::changed);
    if (plan.pictures) {
        recorder->pointer(pointers[size_t(display)]);
        recorder->picture(pictures[size_t(display)]);
        emit attend(display);
    }
    recorder->start();
    takes.emplace(what,std::move(take));
    attending.start();
    if (!vigil) vigil=std::make_unique<Awake::Vigil>();
    feed();tell();
    Workspace::log(what==Sound?"Audio capture":"Recording","Started");
    emit changed();
    return true;
}
void SessionRecorder::stop(int what) {
    const auto at=takes.find(what);
    if (at==takes.end()) return;
    // Whoever ends one that began by itself wants none for this session. Later ones they start by hand.
    if (byItself && what>=0 && !stopped) {
        stopped=true;declined.fill(true);
        for (const auto &[other,take]:takes) if (other>=0) take.recorder->end();
    } else at->second.recorder->end();
    feed();tell();
    emit changed();
}
void SessionRecorder::stopAll() {
    for (const auto &[what,take]:takes) take.recorder->end();
    feed();tell();
    if (!takes.empty()) emit changed();
}
void SessionRecorder::finished(int what,Recorder *recorder) {
    const auto at=takes.find(what);
    if (at==takes.end() || at->second.recorder.get()!=recorder) return;
    recorder->wait();
    const auto result=recorder->result();
    // Not again by itself after it failed. A new display in the place of one that left is another matter.
    if (what>=0 && (!result.saved || !result.message.isEmpty())) declined[size_t(what)]=true;
    {std::lock_guard lock(tap->guard);tap->takers.removeAll(recorder);}
    takes.erase(at);
    if (takes.empty()) {attending.stop();vigil.reset();}
    feed();tell();
    keep(result);
    if (result.saved) {
        latest=result.path;
        emit notice((result.message.isEmpty()?QString():result.message+" ")+tr("Saved as %1.").arg(QFileInfo(result.path).fileName()));
    } else emit notice(result.message.isEmpty()?tr("Nothing was recorded."):result.message);
    Workspace::log(what==Sound?"Audio capture":"Recording",result.saved?"Saved":"No file saved");
    emit changed();
}
// Sound only comes while someone takes it.
void SessionRecorder::feed() {
    bool any=false;
    {
        std::lock_guard lock(tap->guard);
        tap->takers.clear();
        if (sounds) for (const auto &[what,take]:takes) if (what!=Clip && !take.recorder->ending()) {tap->takers.append(take.recorder.get());any=true;}
    }
    if (link) QMetaObject::invokeMethod(link,[l=link.data(),any]{l->recordSound(any);});
}
void SessionRecorder::tell() {
    bool pictures=false,sound=false;
    for (const auto &[what,take]:takes) if (!take.recorder->ending()) (what==Sound?sound:pictures)=true;
    if (std::exchange(toldSound,sound)!=sound) emit announce(sound?"A":"Z");
    if (std::exchange(toldPictures,pictures)!=pictures) emit announce(pictures?"R":"E");
}
void SessionRecorder::repeatNotice() {
    toldSound=toldPictures=false;
    tell();
}
QString SessionRecorder::path(int what) const {
    const auto at=takes.find(what);
    return at==takes.end()?QString():at->second.recorder->path();
}
qint64 SessionRecorder::seconds(int what) const {
    const auto at=takes.find(what);
    const auto since=at==takes.end()?0:at->second.recorder->begun();
    return since?(micros()-since)/1000000:0;
}
}
