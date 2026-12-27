#include "handmodel.h"
#include "language.h"
#include "log.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTimer>

namespace flux {
namespace {
// Google's own copy of version 1, which never changes. Apache-2.0.
constexpr auto address="https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/1/hand_landmarker.task";
constexpr auto digest="fbc2a30080c3c557093b5ddfc334698132eb341044ccee322ccf8bcf3607cde1";
}
HandModel::HandModel(QObject *parent,Source from) : QObject(parent),source(std::move(from)) {
    // The full check comes when it is used. A look at the size is quick.
    if (QFileInfo(path()).size()==size()) now=State::Ready;
}
HandModel::~HandModel() {
    if (reply) {reply->disconnect(this);reply->abort();delete reply;}
}
HandModel::Source HandModel::official() {
    return {QString::fromLatin1(address),7819105,digest,QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("models/hand_landmarker.task")};
}
bool HandModel::right(const QByteArray &bytes) const {
    return bytes.size()==size() && QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()==source.digest;
}
QByteArray HandModel::data() const {
    QFile file(path());
    if (!file.open(QIODevice::ReadOnly)) return {};
    auto bytes=file.readAll();
    return right(bytes)?bytes:QByteArray();
}
void HandModel::set(State state,const QString &problem) {
    now=state;why=problem;
    emit changed();
}
void HandModel::download() {
    if (now==State::Downloading || now==State::Checking || now==State::Ready) return;
    const auto folder=QFileInfo(path()).path();
    if (!QDir().mkpath(folder)) return set(State::Failed,tr("The file could not be saved on this computer."));
    if (const QStorageInfo disk(folder);disk.isValid() && disk.bytesAvailable()<4*size()) return set(State::Failed,tr("There is too little free space on this computer."));
    part=std::make_unique<QFile>(path()+".part");
    if (!part->open(QIODevice::ReadWrite)) {part.reset();return set(State::Failed,tr("The file could not be saved on this computer."));}
    if (part->size()>=size()) part->resize(0);
    done=part->size();part->seek(done);
    if (!network) network=new QNetworkAccessManager(this);
    QNetworkRequest request{QUrl(source.address)};
    request.setHeader(QNetworkRequest::UserAgentHeader,"FluxDesk");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
    request.setRawHeader("Accept-Encoding","identity");
    if (done) request.setRawHeader("Range","bytes="+QByteArray::number(done)+"-");
    request.setTransferTimeout(20000); // Without any data.
    qCInfo(lcApp).noquote()<<"Downloading the hand model from"<<request.url().host()<<"starting at byte"<<done;
    reply=network->get(request);
    set(State::Downloading);
    connect(reply,&QNetworkReply::readyRead,this,[this]{
        const int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status!=200 && status!=206) return;
        if (status==200 && done && part->pos()==done && !reply->property("whole").toBool()) {part->resize(0);part->seek(0);done=0;} // It starts over.
        reply->setProperty("whole",true);
        // Some networks answer with a page of their own until one signs in.
        const auto length=reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        const auto bytes=reply->readAll();
        if (!reply->property("fits").toBool() && length>0 && done+length!=size()) {reply->setProperty("other",true);return reply->abort();}
        reply->setProperty("fits",true);
        if (done+bytes.size()>size()) {reply->setProperty("other",true);return reply->abort();}
        if (part->write(bytes)!=bytes.size()) {reply->setProperty("full",true);return reply->abort();}
        done+=bytes.size();emit changed();
    });
    connect(reply,&QNetworkReply::finished,this,&HandModel::finish);
}
void HandModel::finish() {
    auto *r=reply.data();
    if (!r) return;
    reply=nullptr;r->deleteLater();
    if (part) {part->flush();part->close();}
    const int status=r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (done!=size() || r->error()!=QNetworkReply::NoError) {
        qCWarning(lcApp).noquote()<<"The hand model did not arrive:"<<r->errorString()<<"status"<<status<<"after"<<done<<"bytes";
        const bool other=r->property("other").toBool();
        if (status==416 || other) {QFile::remove(path()+".part");done=0;}
        QString reason=tr("The download stopped. Check your internet connection and try again.");
        if (r->property("full").toBool()) reason=tr("There is too little free space on this computer.");
        else if (other) reason=tr("Your network answered with something else. If it asks you to sign in, do that in a browser first.");
        else if (status>=400 && status!=416) reason=tr("The download server does not answer. Try again later.");
        part.reset();
        return set(State::Failed,reason);
    }
    set(State::Checking);
    QTimer::singleShot(0,this,[this]{
        if (now!=State::Checking) return;
        QFile file(path()+".part");
        const bool good=file.open(QIODevice::ReadOnly) && right(file.readAll());
        file.close();part.reset();
        if (!good) {
            // Something in between changed it, so none of it is of use.
            QFile::remove(path()+".part");done=0;
            qCWarning(lcApp)<<"The hand model arrived damaged.";
            return set(State::Failed,tr("The file arrived damaged. Try again."));
        }
        QFile::remove(path());
        if (!QFile::rename(path()+".part",path())) return set(State::Failed,tr("The file could not be saved on this computer."));
        qCInfo(lcApp)<<"The hand model is ready.";
        set(State::Ready);
    });
}
void HandModel::cancel() {
    if (now!=State::Downloading) return;
    if (reply) {auto *r=reply.data();reply=nullptr;r->disconnect(this);r->abort();r->deleteLater();}
    // What is there stays for the next time.
    if (part) {part->close();part.reset();}
    set(State::Missing);
}
void HandModel::remove() {
    cancel();
    QFile::remove(path());QFile::remove(path()+".part");
    done=0;set(State::Missing);
}
}
