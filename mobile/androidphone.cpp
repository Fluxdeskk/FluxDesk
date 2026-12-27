#include "phone.h"
#include "clipboard.h"
#include "localclipboard.h"
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QTemporaryFile>
#include <QImageReader>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMimeData>
#include <QSettings>
#include <QStandardPaths>
#include <private/qguiapplication_p.h>
#include <qpa/qplatformintegration.h>

extern "C" void fx_android(void *vm,void *context); // net/src/lib.rs

namespace flux::Phone {
namespace {
constexpr auto helper="io/github/fluxdeskk/FluxDesk/Phone";
QJniObject context() {return QJniObject(QNativeInterface::QAndroidApplication::context());}
QJniObject java(const QString &text) {return QJniObject::fromString(text);}
}
void start() {
    // Qt hears of links only from the moment the app itself opens a page for the first time. This is what it makes then.
    QGuiApplicationPrivate::platformIntegration()->services();
    // The transport keeps this one for as long as the app runs.
    static const auto app=context().callObjectMethod("getApplicationContext","()Landroid/content/Context;");
    if (app.isValid()) fx_android(QJniEnvironment::javaVM(),app.object());
    else qCWarning(lcSession)<<"Android gave no context. Name servers of this network are unknown.";
    LocalClipboard::shared().setCounter([]{
        return qint64(QJniObject::callStaticMethod<jlong>(helper,"copied","(Landroid/content/Context;)J",context().object()));
    });
}
void session(bool on) {
    const bool lit=on && QSettings().value("keepScreenOn",true).toBool();
    QJniObject::callStaticMethod<void>(helper,"session","(Landroid/content/Context;ZZ)V",context().object(),jboolean(on),jboolean(lit));
}
void waiting(bool on) {
    QJniObject::callStaticMethod<void>(helper,"waiting","(Landroid/content/Context;Z)V",context().object(),jboolean(on));
}
QString name() {
    return QJniObject::callStaticObjectMethod(helper,"name","(Landroid/content/Context;)Ljava/lang/String;",context().object()).toString();
}
void toBackground() {
    QJniObject::callStaticMethod<void>(helper,"toBackground","(Landroid/content/Context;)V",context().object());
}
void conceal(bool on) {
    QJniObject::callStaticMethod<void>(helper,"conceal","(Landroid/content/Context;Z)V",context().object(),jboolean(on));
}
void send(const QString &text) {
    QJniObject::callStaticMethod<void>(helper,"send","(Landroid/content/Context;Ljava/lang/String;)V",context().object(),java(text).object<jstring>());
}
void bars(bool dark,const QColor &color) {
    QJniObject::callStaticMethod<void>(helper,"bars","(Landroid/content/Context;ZI)V",context().object(),jboolean(dark),jint(color.rgb()));
}
void buzz() {
    QJniObject::callStaticMethod<void>(helper,"buzz","(Landroid/content/Context;)V",context().object());
}
QString documentName(const QUrl &document) {
    if (document.isLocalFile()) return document.fileName();
    return QJniObject::callStaticObjectMethod(helper,"documentName","(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;",
        context().object(),java(document.toString(QUrl::FullyEncoded)).object<jstring>()).toString();
}
bool fetch(const QUrl &document,const QString &path,qint64 limit) {
    return QJniObject::callStaticMethod<jlong>(helper,"fetch","(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;J)J",
        context().object(),java(document.toString(QUrl::FullyEncoded)).object<jstring>(),java(path).object<jstring>(),jlong(limit))>=0;
}
QString keep(const QString &path,const QString &folder,const QString &name) {
    return QJniObject::callStaticObjectMethod(helper,"keep",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",context().object(),
        java(path).object<jstring>(),java(folder).object<jstring>(),java(name).object<jstring>()).toString();
}
QImage copiedImage(const QMimeData *data) {
    if (!data || !data->hasUrls()) return {};
    const auto url=data->urls().value(0);
    if (url.scheme()!="content") return {};
    QTemporaryFile file;
    if (!file.open() || !fetch(url,file.fileName(),64<<20)) return {};
    QImageReader reader(file.fileName());
    reader.setAutoTransform(true);reader.setDecideFormatFromContent(true);
    const auto size=reader.size();
    if (!size.isValid() || qint64(size.width())*size.height()>ClipboardContents::maxPixels) return {};
    return reader.read();
}
bool copyImage(const QImage &image) {
    // One file is enough. The clipboard holds only its address.
    const auto folder=QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)+"/clipboard";
    QDir(folder).removeRecursively();
    // A new name each time, so that no app shows an earlier picture it kept.
    const auto path=folder+QString("/image-%1.png").arg(QDateTime::currentMSecsSinceEpoch());
    if (!QDir().mkpath(folder) || !image.save(path,"PNG")) return false;
    return QJniObject::callStaticMethod<jboolean>(helper,"copyImage","(Landroid/content/Context;Ljava/lang/String;)Z",
        context().object(),java(path).object<jstring>());
}
bool copiedSecret() {
    return QJniObject::callStaticMethod<jboolean>(helper,"secret","(Landroid/content/Context;)Z",context().object());
}
}
