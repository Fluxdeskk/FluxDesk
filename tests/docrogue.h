#pragma once
// A program that speaks the language of shared documents and keeps to none of
// their rules, at the other end of one honest line. For shareddocs.cpp.
#include "docwire.h"
#include <QCborArray>
#include <QCborMap>
#include <QCryptographicHash>
#include <QtEndian>
#include <openssl/evp.h>
namespace {
template<class T> void put(QByteArray &b,T v) {char s[sizeof(T)];qToBigEndian(v,s);b.append(s,sizeof(T));}
template<class T> T get(const QByteArray &b,qsizetype at=0) {return b.size()>=at+qsizetype(sizeof(T))?qFromBigEndian<T>(b.constData()+at):T();}
QByteArray token(int size) {QByteArray b(size,'\0');for (auto &c:b) c=char(QRandomGenerator::system()->bounded(256));return b;}
QByteArray publicOf(const QByteArray &secret) {
    auto *key=EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,reinterpret_cast<const uchar *>(secret.constData()),32);
    QByteArray all(32,'\0');
    size_t size=32;
    EVP_PKEY_get_raw_public_key(key,reinterpret_cast<uchar *>(all.data()),&size);
    EVP_PKEY_free(key);
    return all;
}
QByteArray signature(const QByteArray &secret,const QByteArray &text) {
    auto *key=EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,reinterpret_cast<const uchar *>(secret.constData()),32);
    auto *signer=EVP_MD_CTX_new();
    QByteArray all(64,'\0');
    size_t size=64;
    EVP_DigestSignInit(signer,nullptr,nullptr,nullptr,key);
    EVP_DigestSign(signer,reinterpret_cast<uchar *>(all.data()),&size,reinterpret_cast<const uchar *>(text.constData()),size_t(text.size()));
    EVP_MD_CTX_free(signer);EVP_PKEY_free(key);
    return all;
}
quint64 numberOf(const QByteArray &key) {return get<quint64>(QCryptographicHash::hash("person"+key,QCryptographicHash::Sha256));}
quint64 numberIn(const SharedDoc *doc,const QString &name) {for (const auto &p:doc->people()) if (p.name==name) return p.id;return 0;}
// A change that puts something at the start of the text that is there.
QByteArray typed(const QString &what,const SharedDoc *doc) {
    SharedText text;
    QList<SharedText::Edit> edits;
    SharedText all;all.replace(0,0,doc->text());text.apply(all.take(),edits);
    text.replace(0,0,what);
    return text.take();
}
struct Rogue {
    struct Said {QByteArray doc;char kind;QByteArray body;};
    // `viewer`: they view the honest one.
    Rogue(Someone &honest,bool viewer,const QString &name="Mallory"):line(honest.docs.get(),viewer,name),viewer(viewer),name(name) {
        QObject::connect(&line,&DocLine::send,&here,[this](const QByteArray &m,bool large){
            inbox.push_back(m);
            if (!QByteArrayView("HBK").contains(m[0])) took[large]+=quint64(std::max<qsizetype>(m.size(),4096));
        });
        QObject::connect(&line,&DocLine::broken,&here,[this]{broken=true;});
        line.setAble(true);read();
        line.receive("H\1"+nonce+theirs);read();
        check(line.ready(),"The honest side does not take part");
    }
    void read() {
        while (!inbox.empty()) {
            const auto m=inbox.front();inbox.pop_front();
            const auto one=[this](const QByteArray &m){heard.append({m.mid(1,16),m[0],m.mid(21)});};
            if (m[0]=='H') theirs=m.mid(2,16);
            else if (m[0]=='Z') for (qsizetype at=1;at<m.size();) {const auto size=get<quint32>(m,at);one(m.mid(at+4,size));at+=4+size;}
            else if (m[0]!='B' && m[0]!='K' && m[0]!='F') one(m);
        }
        if (!line.ready() || !takes) return;
        QByteArray all("K");put(all,took[0]);put(all,took[1]);
        line.receive(all);
        if (!inbox.empty()) read();
    }
    void say(const QByteArray &doc,char kind,const QByteArray &body) {
        QByteArray m(1,kind);m+=doc;put(m,count[doc]++);
        line.receive(m+body);
        read();
    }
    QByteArray last(char kind,const QByteArray &doc) const {
        for (auto i=heard.size();i-->0;) if (heard[i].kind==kind && heard[i].doc==doc) return heard[i].body;
        return {};
    }
    int times(char kind) const {return int(std::count_if(heard.begin(),heard.end(),[&](const Said &s){return s.kind==kind;}));}
    // Answers an offer like anyone else, but for what `more` says.
    void answer(const QByteArray &doc,const QCborMap &more={}) {
        const auto offer=QCborValue::fromCbor(last('S',doc)).toMap();
        const auto word=[](const char *s){return QLatin1String(s);};
        check(!offer.isEmpty(),"There is no offer to answer");
        QCborMap m{{"key",key},{"sign",signature(secret,"FluxDesk document person"+doc+(viewer?'v':'h')+(viewer?theirs+nonce:nonce+theirs))},{"name",name},
            {"ownerKey",offer[word("ownerKey")]},{"salt",offer[word("salt")]},{"owner",offer[word("owner")]},{"answer",true},{"looks",true},{"clock",1},
            {"traits",QCborArray()},{"access",QByteArray()},{"way",QByteArray()},{"known",SharedText().known()}};
        for (auto it=more.begin();it!=more.end();++it) m[it.key()]=it.value();
        say(doc,'S',m.toCborValue().toCbor());
    }
    // A change, in the name of anyone and signed by herself.
    void write(const QByteArray &doc,quint64 who,const QByteArray &change,quint8 flags=0) {
        QByteArray body;put(body,who);
        const auto part=QByteArray(1,char(flags))+change;
        if (who) body+=signature(secret,"FluxDesk document change"+doc+part);
        say(doc,'U',body+part);
    }
    void present(const QByteArray &doc,const QByteArray &as,quint64 clock,const QString &called,bool there=true) {
        QByteArray body;put(body,numberOf(as));put(body,clock);body.append(char(there?3:0));
        say(doc,'P',there?body+as+called.toUtf8():body);
    }
    QObject here;
    DocLine line;
    bool viewer,takes=true,broken=false;
    QString name;
    QByteArray secret=token(32),key=publicOf(secret),nonce=token(16),theirs=QByteArray(16,'\0');
    quint64 number=numberOf(key),took[2]{};
    QHash<QByteArray,quint32> count;
    std::deque<QByteArray> inbox;
    QList<Said> heard;
};
}
