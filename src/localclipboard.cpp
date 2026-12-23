#include "localclipboard.h"
#include "clipboard.h"
#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QPointer>
#include <QRandomGenerator>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
#ifdef Q_OS_MACOS
qint64 clipboardChanges();  // mac.mm
bool clipboardConcealed();
void placeConcealed(const QString &text,const QByteArray &png,const QByteArray &mark);
void stayPrompt(bool on);
#endif
namespace {
// Fast enough to copy there and paste here without a thought.
constexpr int usual=100;
constexpr auto windowsMark="application/x-qt-windows-mime;value=\"%1\"";
QString mark(const char *name) {return QString::fromLatin1(windowsMark).arg(QLatin1String(name));}
}
LocalClipboard &LocalClipboard::shared() {
    static QPointer<LocalClipboard> one;
    if (!one) one=new LocalClipboard(qApp);
    return *one;
}
LocalClipboard::LocalClipboard(QObject *parent) : QObject(parent) {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName()=="cocoa") setCounter(&clipboardChanges);
#endif
    connect(QGuiApplication::clipboard(),&QClipboard::dataChanged,this,[this]{
        // With a counter, only the counter decides, or one copy counts twice.
        if (counter) look();
        else if (!placing) noticed();
    });
    connect(&timer,&QTimer::timeout,this,&LocalClipboard::look);
}
void LocalClipboard::setCounter(std::function<qint64()> source) {
    counter=std::move(source);
    if (counter) counted=counter();
    if (counter && !watching.isEmpty()) timer.start(usual);
    else timer.stop();
}
void LocalClipboard::watch(QObject *session) {
    if (!session || watching.contains(session)) return;
    look();
    watching.insert(session);
    connect(session,&QObject::destroyed,this,[this,session]{unwatch(session);});
    if (counter && !timer.isActive()) timer.start(usual);
#ifdef Q_OS_MACOS
    stayPrompt(true);
#endif
}
void LocalClipboard::unwatch(QObject *session) {
    if (!watching.remove(session)) return;
    session->disconnect(this);
    if (placedBy==session) placedBy=this; // It is gone, but nobody here copied this either.
    if (!watching.isEmpty()) return;
    timer.stop();
#ifdef Q_OS_MACOS
    stayPrompt(false);
#endif
}
void LocalClipboard::look() {
    if (!counter || placing) return;
    const auto now=counter();
    if (now==counted) return;
    counted=now;
    noticed();
}
bool LocalClipboard::answers() {
#ifdef Q_OS_WIN
    // One that is gone left everything with Windows.
    const auto owner=GetClipboardOwner();
    DWORD_PTR ignored=0;
    return !owner || SendMessageTimeoutW(owner,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,200,&ignored) || !IsWindow(owner);
#else
    return true;
#endif
}
void LocalClipboard::noticed() {
    // Windows and X11 tell later about contents that a session placed.
    const auto *data=QGuiApplication::clipboard()->mimeData();
    if (!placed.isEmpty() && data && data->data(ClipboardText::marker)==placed) return;
    ++number;placedBy=nullptr;placed.clear();
    emit changed();
}
void LocalClipboard::place(std::unique_ptr<QMimeData> data,QObject *session,bool secret) {
    if (!data) return;
    look();
    placed=QByteArray::number(QRandomGenerator::system()->generate64(),16);
    data->setData(ClipboardText::marker,placed);
    placing=true;
    bool done=false;
    if (secret) {
        data->setData("x-kde-passwordManagerHint","secret");
#ifdef Q_OS_WIN
        for (const auto *name:{"ExcludeClipboardContentFromMonitorProcessing","CanIncludeInClipboardHistory","CanUploadToCloudClipboard"})
            data->setData(mark(name),QByteArray(4,0));
#elif defined(Q_OS_MACOS)
        // The type that clipboard managers look for there has no MIME name.
        if (QGuiApplication::platformName()=="cocoa") {
            QByteArray png;QBuffer file(&png);
            if (data->hasImage()) qvariant_cast<QImage>(data->imageData()).save(&file,"PNG");
            placeConcealed(data->text(),png,placed);done=true;
        }
#endif
    }
    if (!done) QGuiApplication::clipboard()->setMimeData(data.release());
    placing=false;
    if (counter) counted=counter();
    ++number;placedBy=session;
}
bool LocalClipboard::concealed(const QMimeData *data) {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName()=="cocoa" && clipboardConcealed()) return true;
#endif
    if (!data) return false;
    if (data->hasFormat(mark("ExcludeClipboardContentFromMonitorProcessing")) || data->hasFormat("x-kde-passwordManagerHint")) return true;
    // Zero in either of these says the same.
    for (const auto *name:{"CanIncludeInClipboardHistory","CanUploadToCloudClipboard"}) {
        const auto value=data->data(mark(name));
        if (value.size()>=4 && value.left(4)==QByteArray(4,0)) return true;
    }
    return false;
}
}
