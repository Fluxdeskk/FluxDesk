#include "shareddocs.h"
#include "language.h"
#include "log.h"
#include "saveddevices.h"
#include <lz4.h>
#include <openssl/evp.h>
#include <QCborArray>
#include <QRegularExpression>
#include <QCborMap>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QtEndian>
#include <algorithm>

using namespace Qt::StringLiterals;
namespace flux {
namespace {
constexpr char magic[]="FLUXDOC1";
constexpr char ending[]=".fluxdoc";
constexpr int idSize=16,colorCount=12;
constexpr qint64 remembered=24*3600*1000;    // How long a document waits for someone to come back.
constexpr quint64 smallWindow=512*1024;      // Small messages on the way at a time.
constexpr qsizetype textLimit=128*1024*1024; // Characters of one text. The window opens files of up to 100 MB.
constexpr quint32 largest=256*1024*1024;     // Of one text. Far more than an editor can show.
constexpr qsizetype patience=128*1024*1024;  // Bytes that one connection may leave waiting here.
constexpr int rhythm=30;                     // Milliseconds between two messages with typing,
constexpr int pause=250;                     // and between two whole texts for someone who may not type.

qint64 now() {return QDateTime::currentMSecsSinceEpoch();}
QByteArray token(int size) {
    QByteArray b(size,Qt::Uninitialized);
    for (auto &c:b) c=char(QRandomGenerator::system()->bounded(256));
    return b;
}
template<class T> void put(QByteArray &b,T v) {char s[sizeof(T)];qToBigEndian(v,s);b.append(s,sizeof(T));}
template<class T> T get(const QByteArray &b,qsizetype at=0) {return b.size()>=at+qsizetype(sizeof(T))?qFromBigEndian<T>(b.constData()+at):T();}
void putPlace(QByteArray &b,SharedText::Id id) {put(b,id.author);put(b,id.number);}
SharedText::Id getPlace(const QByteArray &b,qsizetype at) {return {get<quint64>(b,at),get<quint64>(b,at+8)};}
// Text goes packed where that saves something. The size it will have comes
// first, and no more than that is ever unpacked.
QByteArray wrap(const QByteArray &change,quint8 flags=0) {
    if (change.size()>=900 && change.size()<=qsizetype(largest)) {
        QByteArray all(5+LZ4_compressBound(int(change.size())),Qt::Uninitialized);
        const int size=LZ4_compress_default(change.constData(),all.data()+5,int(change.size()),int(all.size()-5));
        if (size>0 && size+5<change.size()) {
            all[0]=char(flags|1);qToBigEndian(quint32(change.size()),all.data()+1);
            all.resize(5+size);
            return all;
        }
    }
    return QByteArray(1,char(flags))+change;
}
bool unwrap(const QByteArray &data,QByteArray &change,quint8 *flags=nullptr) {
    if (data.isEmpty()) return false;
    const auto f=quint8(data[0]);
    if (flags) *flags=f;
    if (!(f&1)) {change=data.mid(1);return true;}
    // LZ4 makes at most 255 bytes of one, so nobody fills the memory with a few.
    const auto size=get<quint32>(data,1);
    if (data.size()<6 || !size || size>largest || size>quint64(data.size())*255) return false;
    change=QByteArray(size,Qt::Uninitialized);
    return LZ4_decompress_safe(data.constData()+5,change.data(),int(data.size()-5),int(size))==int(size);
}
QCborArray list(const QList<QByteArray> &all) {QCborArray a;for (const auto &b:all) a.append(b);return a;}
QList<QByteArray> list(const QCborValue &value) {QList<QByteArray> all;for (const auto &v:value.toArray()) all.append(v.toByteArray());return all;}
quint64 whole(const QCborValue &v) {return quint64(v.toInteger());}

// ---- Who is who
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Signer=std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>;
const uchar *raw(const QByteArray &b) {return reinterpret_cast<const uchar *>(b.constData());}
QByteArray publicOf(const QByteArray &secret) {
    const Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,raw(secret),size_t(secret.size())),EVP_PKEY_free);
    QByteArray all(32,'\0');
    size_t size=32;
    return key && EVP_PKEY_get_raw_public_key(key.get(),reinterpret_cast<uchar *>(all.data()),&size)==1?all:QByteArray();
}
QByteArray signature(const QByteArray &secret,const QByteArray &text) {
    const Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519,nullptr,raw(secret),size_t(secret.size())),EVP_PKEY_free);
    const Signer signer(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    QByteArray all(64,'\0');
    size_t size=64;
    if (!key || !signer || EVP_DigestSignInit(signer.get(),nullptr,nullptr,nullptr,key.get())!=1 ||
        EVP_DigestSign(signer.get(),reinterpret_cast<uchar *>(all.data()),&size,raw(text),size_t(text.size()))!=1) return {};
    return all;
}
bool verified(const QByteArray &who,const QByteArray &sign,const QByteArray &text) {
    if (who.size()!=32 || sign.size()!=64) return false;
    const Key key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,nullptr,raw(who),32),EVP_PKEY_free);
    const Signer signer(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    return key && signer && EVP_DigestVerifyInit(signer.get(),nullptr,nullptr,nullptr,key.get())==1 &&
        EVP_DigestVerify(signer.get(),raw(sign),64,raw(text),size_t(text.size()))==1;
}
quint64 numberOf(const QByteArray &key) {return get<quint64>(QCryptographicHash::hash("person"+key,QCryptographicHash::Sha256));}
QByteArray idOf(const QByteArray &owner,const QByteArray &salt) {return QCryptographicHash::hash("document"+owner+salt,QCryptographicHash::Sha256).left(idSize);}
constexpr quint64 leap=quint64(1)<<20,lastClock=quint64(1)<<48; // A clock that jumps would leave none for anyone who comes after.
QList<quint64> stops(const QByteArray &route) {
    QList<quint64> all;
    for (qsizetype at=0;at+8<=std::min<qsizetype>(route.size(),240);at+=8) all.append(get<quint64>(route,at));
    return all;
}
}

// ---- One document -----------------------------------------------------------
SharedDoc::SharedDoc(SharedDocs *docs,const QByteArray &id):id(id),docs(docs),copy(std::make_unique<SharedText>()),created(now()),changed(created) {
    sending.setSingleShot(true);sending.setTimerType(Qt::PreciseTimer);
    cursorTimer.setSingleShot(true);cursorTimer.setInterval(40);
    connect(&sending,&QTimer::timeout,this,&SharedDoc::flush);
    connect(&cursorTimer,&QTimer::timeout,this,&SharedDoc::tellCursor);
    calm.setSingleShot(true);calm.setInterval(3000);
    connect(&calm,&QTimer::timeout,this,[this]{
        if (waiting || !live()) return;
        // Changes that still wait for others now are lost, or made up. If something is missing, the fingerprints say so.
        flush();copy->forget();
        spread('V',copy->fingerprint());
    });
    again.setSingleShot(true);again.setInterval(30); // Several may ask at once.
    connect(&again,&QTimer::timeout,this,&SharedDoc::announce);
}
SharedDoc::~SharedDoc()=default;
bool SharedDoc::live() const {return std::any_of(ties.begin(),ties.end(),[](const Tie &t){return t.live;});}
void SharedDoc::begin(const QString &text) {
    SharedText first;
    first.replace(0,0,SharedText::plain(text));
    QList<SharedText::Edit> edits;
    copy->apply(first.everything(),edits);
}
void SharedDoc::spread(char kind,const QByteArray &body,const DocLine *but) {
    for (auto it=ties.cbegin();it!=ties.cend();++it) if (it->live && it.key()!=but) it.key()->post(id,kind,body);
}
void SharedDoc::touch() {
    changed=now();dirty=true;calm.start();
    if (!docs->saving.isActive()) docs->saving.start();
    docs->enlist(this);
}
void SharedDoc::setFile(const QString &path,const QString &as,const QString &looks) {
    file=path;format=as;mark=looks;dirty=true;
    if (!docs->saving.isActive()) docs->saving.start();
}
void SharedDoc::soon() {
    if (!sending.isActive()) sending.start(int(std::clamp<qint64>(rhythm-(now()-sentAt),0,rhythm)));
}
void SharedDoc::flush() {
    const auto change=copy->take();
    if (change.isEmpty()) return;
    sentAt=now();
    if (live()) spread('U',own(wrap(change)));
    tellCursor();
}
void SharedDoc::edit(qsizetype at,qsizetype removed,const QString &added,bool together) {
    if (!editable() || (!removed && added.isEmpty())) return;
    untouched=false;apart|=way().isEmpty();
    copy->replace(at,removed,added,together);
    soon();touch();
}
void SharedDoc::travel(bool back) {
    if (!editable()) return;
    QList<SharedText::Edit> edits;
    const auto caret=back?copy->undo(edits):copy->redo(edits);
    if (caret<0) return;
    apart|=way().isEmpty();
    soon();touch();
    emit edited(edits,caret);
}

void SharedDoc::set(quint8 key,const QByteArray &value) {
    if (!editable() || traits.value(key).value==value) return;
    Trait trait{++traitClock,self,value,{}};
    trait.sign=signature(secret,setting(key,trait));
    traits[key]=trait;
    spread('M',tell(key,trait));
    untouched=false;touch();
    emit traitsChanged();
}
QByteArray SharedDoc::setting(quint8 key,const Trait &trait) const {
    QByteArray text="FluxDesk document setting"+id;
    text.append(char(key));put(text,trait.clock);
    return text+trait.value;
}
QByteArray SharedDoc::tell(quint8 key,const Trait &trait) {
    QByteArray body(1,char(key));put(body,trait.clock);put(body,trait.by);
    return body+trait.sign.leftJustified(64,'\0',true)+trait.value;
}
QByteArray SharedDoc::own(const QByteArray &change,bool host) const {
    QByteArray body;
    if (host && !permits(self)) put(body,quint64(0));
    else {put(body,self);body+=signature(secret,"FluxDesk document change"+id+change);}
    return body+change;
}
bool SharedDoc::wrote(quint64 who,const QByteArray &body) const {
    return verified(keyOf(who),body.mid(8,64),"FluxDesk document change"+id+body.mid(72));
}
QByteArray SharedDoc::keyOf(quint64 who) const {return who==self?key:who==chief?ownerKey:seen.value(who).key;}
bool SharedDoc::take(quint8 key,const Trait &trait) {
    const auto &mine=traits[key];
    if (trait.value.size()>4096 || trait.clock>lastClock || std::pair(trait.clock,trait.by)<=std::pair(mine.clock,mine.by)) return false;
    traits[key]=trait;
    traitClock=std::max(traitClock,trait.clock);
    return true;
}

QByteArray SharedDoc::allTraits() const {
    QCborArray all;
    for (auto it=traits.cbegin();it!=traits.cend();++it) all.append(QCborArray{int(it.key()),qint64(it->clock),qint64(it->by),it->value,it->sign});
    return all.toCborValue().toCbor();
}
bool SharedDoc::readAccess(const QByteArray &body) {
    const auto text=body.chopped(std::min<qsizetype>(64,body.size()));
    if (text.size()<5 || text.size()%8!=5 || get<quint32>(text)<=accessCount || !verified(ownerKey,body.last(64),"FluxDesk document rules"+id+text)) return false;
    accessCount=get<quint32>(text);everyone=text[4];exceptions.clear();rules=body;
    for (qsizetype at=5;at<text.size();at+=8) exceptions.insert(get<quint64>(text,at));
    return true;
}
void SharedDoc::rule() {
    QByteArray text;put(text,++accessCount);text.append(char(everyone));
    for (const auto person:std::as_const(exceptions)) put(text,person);
    rules=text+signature(secret,"FluxDesk document rules"+id+text);
}
QSet<DocLine *> SharedDoc::writers() const {
    QSet<DocLine *> all;
    for (auto it=ties.cbegin();it!=ties.cend();++it) if (it->live && permits(it->person)) all.insert(it.key());
    return all;
}
void SharedDoc::welcome(const QSet<DocLine *> &before) {
    const auto all=writers();
    for (auto *line:all) if (!before.contains(line)) line->post(id,'G',copy->known());
}
void SharedDoc::announceAccess(const QSet<DocLine *> &before) {
    rule();
    spread('A',rules);welcome(before);
    touch();
    emit accessChanged();emit peopleChanged();
}
void SharedDoc::setEveryoneEdits(bool on) {
    if (!owned || (everyone==on && exceptions.isEmpty())) return;
    flush(); // What was typed before that goes first.
    const auto before=writers();
    everyone=on;exceptions.clear();
    announceAccess(before);
}
void SharedDoc::setEdits(quint64 person,bool on) {
    if (!owned || person==self || permits(person)==on) return;
    const auto before=writers();
    if (!on && everyone) {
        // Everyone who was here goes on writing, also those who are away just now. Whoever is new only looks, or the same person could come back as someone else.
        QSet<quint64> named;
        for (auto it=seen.cbegin();it!=seen.cend();++it) if (permits(it.key()) && it->via!=person) named.insert(it.key());
        for (const auto &p:std::as_const(partners)) if (permits(p.person)) named.insert(p.person);
        everyone=false;exceptions=named;
    }
    if (!exceptions.remove(person)) exceptions.insert(person);
    if (!on) for (auto it=others.cbegin();it!=others.cend();++it) if (it.key()!=person && it->line->hosting && ties.value(it->line).person==person && permits(it.key())) {
        if (!exceptions.remove(it.key())) exceptions.insert(it.key());
    }
    announceAccess(before);
}

bool SharedDoc::sharedWith(const DocLine *with) const {
    return with?ties.contains(const_cast<DocLine *>(with)):withViewers;
}
QStringList SharedDoc::awaited() const {
    QStringList names;
    QSet<quint64> here;
    for (const auto &tie:ties) if (tie.live) here.insert(tie.person);
    for (const auto &p:partners) if (p.until>now() && !here.contains(p.person) && !names.contains(p.name)) names.append(p.name);
    return names;
}
void SharedDoc::stopWaiting() {
    QSet<quint64> here;
    for (const auto &tie:ties) if (tie.live) here.insert(tie.person);
    for (auto &p:partners) if (!here.contains(p.person)) p.until=0;
    touch();
    emit sharingChanged();
}
QList<DocPerson> SharedDoc::people() const {
    DocPerson me;
    me.id=self;me.name=docs->myName();me.me=true;me.owner=owned;me.edits=permits(self);me.looks=looking;me.color=colors.value(self);
    if (placed) {me.head=copy->place(head);me.tail=copy->place(tail);}
    QList<DocPerson> all;
    for (auto it=others.cbegin();it!=others.cend();++it) {
        DocPerson p;
        p.id=it.key();p.name=it->name;p.owner=p.id==chief;
        p.edits=permits(p.id);p.looks=it->looks;p.color=colors.value(p.id);p.moves=it->moves;
        if (it->placed) {p.head=copy->place(it->head);p.tail=copy->place(it->tail);}
        all.append(p);
    }
    std::sort(all.begin(),all.end(),[](const DocPerson &a,const DocPerson &b){
        const int order=QString::localeAwareCompare(a.name,b.name);
        return order?order<0:a.id<b.id;
    });
    all.prepend(me);
    return all;
}
// Everyone gets the color of their own number unless someone before them has
// it. All computers count in the same order, so they agree without asking.
void SharedDoc::recolor() {
    auto ids=others.keys();ids.append(self);
    std::sort(ids.begin(),ids.end());
    colors.clear();
    QSet<int> taken;
    for (const auto person:std::as_const(ids)) {
        int color=int(person%colorCount);
        for (int i=0;i<colorCount && taken.contains(color);++i) color=(color+1)%colorCount;
        taken.insert(color);colors.insert(person,color);
        if (taken.size()==colorCount) taken.clear();
    }
}
QByteArray SharedDoc::aboutMe() {
    QByteArray body;put(body,self);put(body,++presence);
    body.append(char(1|(looking?2:0)));
    return body+key+docs->myName().toUtf8();
}
void SharedDoc::announce() {
    if (live()) spread('P',aboutMe());
}
void SharedDoc::need(quint64 who,quint64 clock) {
    const auto it=others.constFind(who);
    if (it==others.cend()) return;
    if (auto &s=seen[who];s.asked<=clock) s.asked=clock+1;else return;
    QByteArray body;put(body,who);put(body,clock);
    it->line->post(id,'N',body);
}
void SharedDoc::look(bool on) {
    if (std::exchange(looking,on)==on) return;
    if (on && std::exchange(fresh,false)) {dirty=true;docs->enlist(this);if (!docs->saving.isActive()) docs->saving.start();}
    if (!on) placed=false;
    announce();
    if (!on) docs->settling.start();
    emit peopleChanged();
}
void SharedDoc::place(qsizetype to,qsizetype from) {
    head=copy->before(to);tail=copy->before(from);placed=true;
    if (!cursorTimer.isActive()) cursorTimer.start();
}
void SharedDoc::tellCursor() {
    if (!placed || !live()) return;
    // What stands before it may still be on its way out.
    if (copy->changed()) return soon();
    QByteArray body;put(body,self);putPlace(body,head);putPlace(body,tail);
    if (body==toldCursor) return;
    toldCursor=body;
    spread('C',body);
}
// The way to the owner has another text than the one here, and that counts.
bool SharedDoc::startOver(const QByteArray &state,QByteArray &more) {
    const bool writes=editable();
    flush();
    QList<SharedText::Edit> edits;
    auto next=std::make_unique<SharedText>();
    if (next->apply(state,edits)==SharedText::Arrival::Broken || next->fingerprint()==copy->fingerprint()) return false;
    // Whoever may write keeps what they have, as it may have come here while the owner was away.
    if (writes) if (const auto all=copy->since(next->known());!next->knows(all)) {
        auto both=std::make_unique<SharedText>();
        if (both->apply(state,edits)!=SharedText::Arrival::Broken && both->apply(all,edits)==SharedText::Arrival::Applied) {next=std::move(both);more=all;}
    }
    const auto before=copy->text(),after=next->text();
    // What someone wrote for themselves meanwhile is not lost over this.
    QByteArray kept;
    const auto known=next->known();
    const bool much=std::exchange(apart,false) || copy->ahead(known)>=20; // The last letters are not worth a document.
    if (much && !writes && before!=after && !next->knows(copy->since(known))) kept=docs->duplicate(this)->id;
    copy=std::move(next);
    qsizetype same=0,end=0;
    const auto most=std::min(before.size(),after.size());
    while (same<most && before[same]==after[same]) ++same;
    while (end<most-same && before[before.size()-1-end]==after[after.size()-1-end]) ++end;
    placed=false;toldCursor.clear();
    touch();
    if (before!=after) emit edited({{same,before.size()-same-end,after.mid(same,after.size()-same-end)}},-1);
    if (before!=after && !writes) emit refused(kept);
    return true;
}
// Someone who had it before, or someone new.
SharedDoc::Partner &SharedDoc::partner(DocLine *line,quint64 person,bool &met) {
    const auto fresh=line->fresh(id);
    auto it=std::find_if(partners.begin(),partners.end(),[&](const Partner &p){return p.person==person;});
    met=it!=partners.end();
    // One for each connection, however often someone else comes over it.
    if (!met) it=std::find_if(partners.begin(),partners.end(),[&](const Partner &p){return !p.leads && p.secrets==QList<QByteArray>{fresh};});
    if (it==partners.end()) {
        // Each one is a few bytes. Those of last year can start afresh, but nobody pushes out the way to the owner.
        for (auto n=partners.size();n-->0 && partners.size()>=200;) if (!partners[n].leads && partners[n].until<=now()) partners.removeAt(n);
        for (auto n=partners.size();n-->0 && partners.size()>=200;) if (!partners[n].leads) partners.removeAt(n);
        partners.prepend({});it=partners.begin();
    }
    if (!met) *it=Partner();
    it->person=person;
    if (!it->secrets.contains(fresh)) it->secrets.prepend(fresh);
    while (it->secrets.size()>3) it->secrets.removeLast();
    return *it;
}
bool SharedDoc::expects(quint64 person) const {return std::any_of(partners.begin(),partners.end(),[&](const Partner &p){return p.person==person && p.until>now();});}
bool SharedDoc::brought(quint64 person) const {return std::any_of(partners.begin(),partners.end(),[&](const Partner &p){return p.leads && p.person==person;});}
void SharedDoc::become(const QByteArray &with) {
    secret=with;key=publicOf(secret);self=numberOf(key);presence=0;
    owned=key==ownerKey;
}
void SharedDoc::another() {
    QByteArray gone;put(gone,self);put(gone,presence);gone.append('\0');
    QList<DocLine *> open;
    for (auto it=ties.begin();it!=ties.end();) if (it->live) ++it;else {open.append(it.key());it=ties.erase(it);}
    become(token(32));
    for (auto it=ties.begin();it!=ties.end();++it) it.key()->present(this,false);
    spread('P',gone);announce();
    touch();recolor();follow();
    for (auto *line:std::as_const(open)) line->begin(this);
}
QList<quint64> SharedDoc::way() const {
    if (owned) return {self};
    if (!path) return {};
    const auto tie=ties.value(path);
    if (tie.person==chief) return {self,chief};
    if (tie.way.isEmpty() || tie.way.contains(self) || tie.way.size()>=30) return {};
    return QList<quint64>{self}+tie.way;
}
QByteArray SharedDoc::route() const {
    QByteArray all;
    for (const auto person:way()) put(all,person);
    return all;
}
// The way to the owner is their own line, or the shortest one that someone says
// they have. What comes from there counts if it is the owner, someone who may
// write, whoever brought the document, or a host, who can say anything to its
// viewers as it is. A viewer who may only look leads nobody else: what comes
// through them has to be signed by someone who may write, see beg(). Without a
// way nobody leads, or several could lead each other in a circle.
void SharedDoc::follow() {
    DocLine *next=nullptr,*over=nullptr;
    int best=0,nearest=0;
    if (!owned) for (auto it=ties.cbegin();it!=ties.cend();++it) if (it->live) {
        auto *line=it.key();
        const bool owners=it->person==chief,writes=permits(it->person);
        const bool came=brought(it->person),has=owners || it->guides(self);
        // Only between ways of the same length does it matter who it is, or they would go on changing for ever.
        const int rank=(has?16*(40-(owners?0:int(it->way.size()))):1)+(came?8:0)+(line->hosting?0:4)+(writes?2:0);
        if (has && rank+(line==path)>nearest) {nearest=rank+(line==path);over=line;}
        if ((has?came || !line->hosting || writes:came && waiting) && rank+(line==lead)>best) {best=rank+(line==lead);next=line;}
    }
    path=over;
    if (!waiting || !lead) lead=next;
    const auto now=route();
    const auto open=ties.keys();
    for (auto *line:open) if (auto it=ties.find(line);it!=ties.end() && it->live && std::exchange(it->route,now)!=now) line->post(id,'O',now);
}
bool SharedDoc::led() const {
    const auto tie=ties.value(lead);
    return tie.live && (tie.person==chief || tie.guides(self));
}
void SharedDoc::ask(const DocLine *before) {
    auto *line=guide();
    if (!line || line==before || waiting) return;
    ties[line].soon=true;
    line->post(id,'G',copy->known());line->post(id,'v',{});
}
// Copies that know the same say the same. Should they ever not, the one that
// is closer to the owner decides. Both have to be calm and say so twice, as
// something may still be on its way.
void SharedDoc::compare(DocLine *line,const QByteArray &theirs) {
    if (waiting || theirs.size()!=16 || !ties.contains(line)) return;
    auto &tie=ties[line];
    const auto mine=copy->fingerprint();
    const bool soon=std::exchange(tie.soon,false);
    if (theirs==mine) {
        tie.doubt.clear();tie.resets=0;
        if (lead==line) apart=false;
        return;
    }
    // Someone who may only look has just found a way to the owner, and got what they lacked. Whatever they have beyond that does not count.
    if (soon && !permits(self)) {
        if (lead==line) line->post(id,'D',{});else if (!led() && tie.guides(self)) line->beg(this);
        return;
    }
    const bool lacking=theirs.left(8)!=mine.left(8);
    const auto again=[&]{QTimer::singleShot(2000,line,[line,id=id]{line->post(id,'v',{});});};
    if (std::exchange(tie.doubt,theirs+mine)!=theirs+mine) {tie.asked=0;return again();}
    // One of the two lacks something. If it still does after that, it is something that does not count.
    if (lacking && !tie.asked++) {line->post(id,'G',copy->known());return again();}
    tie.doubt.clear();
    if (lead==line) {
        if (tie.resets++>=3) return;
        qCWarning(lcFiles).noquote()<<"Two copies of the shared document"<<id.toHex().left(8)<<"say different things. The one of the owner counts.";
        return line->post(id,'D',{});
    }
    if (!owned && !led() && tie.guides(self)) {if (tie.resets++<3) line->beg(this);}
    else if (!lacking) line->refuse(this);
}
void SharedDoc::drop(DocLine *line,bool ended) {
    if (!ties.contains(line)) return;
    const auto secret=line->fresh(id);
    for (auto &p:partners) if (p.secrets.contains(secret)) p.until=ended?0:now()+remembered;
    const auto *before=guide();
    ties.remove(line);
    if (lead==line) lead=nullptr;
    if (path==line) path=nullptr;
    for (auto it=others.begin();it!=others.end();) {
        if (it->line!=line) {++it;continue;}
        auto &s=seen[it.key()];
        s.asked=0;
        QByteArray body;put(body,it.key());put(body,s.clock);body.append('\0');
        it=others.erase(it);
        spread('P',body);
    }
    // The owner remembers who was there, for when someone else may no longer write.
    if (!live() && !owned) seen.clear();
    recolor();toldCursor.clear();
    if (waiting && !lead) { // It never came. What is here is all there is.
        waiting=false;
        for (auto it=ties.cbegin();it!=ties.cend();++it) if (it->live) it.key()->account(this,{});
    }
    follow();ask(before);
    dirty=true;
    if (!docs->saving.isActive()) docs->saving.start();
    docs->enlist(this);docs->settling.start();
    emit sharingChanged();emit peopleChanged();
}

// ---- The file ---------------------------------------------------------------
QByteArray SharedDoc::header(const QByteArray &nextStamp) const {
    QCborArray values,except,with,met;
    for (auto it=traits.cbegin();it!=traits.cend();++it) values.append(QCborArray{int(it.key()),qint64(it->clock),qint64(it->by),it->value,it->sign});
    for (const auto person:exceptions) except.append(qint64(person));
    if (owned) for (auto it=seen.keyBegin();it!=seen.keyEnd() && met.size()<5000;++it) met.append(qint64(*it));
    for (const auto &p:partners) with.append(QCborArray{list(p.secrets),p.leads,qint64(p.person),p.name,p.until});
    return QCborMap{{"title",title()},{"language",language()},{"size",qint64(size())},{"created",created},{"changed",changed},{"traits",values},
        {"owned",owned},{"owner",ownerName},{"self",qint64(self)},{"everyone",everyone},{"except",except},{"access",qint64(accessCount)},
        {"partners",with},{"file",file},{"format",format},{"mark",mark},{"fresh",fresh},{"stamp",nextStamp},
        {"secret",secret},{"ownerKey",ownerKey},{"salt",salt},{"rules",rules},{"apart",apart},{"met",met}}.toCborValue().toCbor();
}
static QList<QCborArray> rows(const QCborValue &value) {QList<QCborArray> all;for (const auto &v:value.toArray()) all.append(v.toArray());return all;}
void SharedDoc::readHeader(const QByteArray &data) {
    const auto m=QCborValue::fromCbor(data).toMap();
    for (const auto &row:rows(m["traits"_L1])) {
        const Trait trait{whole(row.at(1)),whole(row.at(2)),row.at(3).toByteArray(),row.at(4).toByteArray()};
        traits[quint8(row.at(0).toInteger())]=trait;
        traitClock=std::max(traitClock,trait.clock);
    }
    ownerName=m["owner"_L1].toString();
    ownerKey=m["ownerKey"_L1].toByteArray();salt=m["salt"_L1].toByteArray();rules=m["rules"_L1].toByteArray();
    chief=numberOf(ownerKey);apart=m["apart"_L1].toBool();
    if (const auto with=m["secret"_L1].toByteArray();with.size()==32) become(with);
    everyone=m["everyone"_L1].toBool(true);accessCount=quint32(m["access"_L1].toInteger());
    for (const auto &v:m["except"_L1].toArray()) exceptions.insert(whole(v));
    for (const auto &v:m["met"_L1].toArray()) seen.insert(whole(v),{});
    for (const auto &row:rows(m["partners"_L1])) {
        Partner p;
        p.secrets=list(row.at(0));p.leads=row.at(1).toBool();p.person=whole(row.at(2));p.name=row.at(3).toString();p.until=row.at(4).toInteger();
        partners.append(p);
    }
    created=m["created"_L1].toInteger(created);changed=m["changed"_L1].toInteger(changed);
    file=m["file"_L1].toString();format=m["format"_L1].toString();mark=m["mark"_L1].toString();fresh=m["fresh"_L1].toBool();stamp=m["stamp"_L1].toByteArray();
}
static QByteArray readStart(QFile &file) {
    const auto start=file.read(12);
    if (start.size()<12 || !start.startsWith(magic)) return {};
    const auto size=get<quint32>(start,8);
    return size<=64*1024*1024 ? file.read(size) : QByteArray();
}
static QByteArray readState(QFile &file) {
    QByteArray state;
    return unwrap(file.readAll(),state)?state:QByteArray();
}
// Two programs of one person can have the same document, each with people who
// write in it. All of them get what is new.
void SharedDoc::takeIn(const QString &path) {
    QFile from(path);
    if (!from.open(QIODevice::ReadOnly)) return;
    SharedDoc other(docs,id);
    other.readHeader(readStart(from));
    if (other.stamp.isEmpty() || other.stamp==stamp) return;
    flush(); // What was written here goes its own way.
    const auto before=copy->known();
    QList<SharedText::Edit> edits;
    const auto result=copy->apply(readState(from),edits);
    stamp=other.stamp;
    if (result!=SharedText::Arrival::Known && result!=SharedText::Arrival::Broken) {
        const auto news=wrap(copy->since(before));
        for (auto it=ties.cbegin();it!=ties.cend();++it) if (it->live) it.key()->post(id,'U',own(news,it.key()->hosting));
    }
    bool named=false;
    for (auto it=other.traits.cbegin();it!=other.traits.cend();++it) if (take(it.key(),*it)) {spread('M',tell(it.key(),*it));named=true;}
    const bool ruled=readAccess(other.rules);
    if (ruled) {spread('A',rules);follow();}
    // Whoever has someone on the line knows best how to meet them again.
    for (const auto &theirs:std::as_const(other.partners)) {
        const auto mine=std::find_if(partners.begin(),partners.end(),[&](const Partner &p){
            return std::any_of(p.secrets.begin(),p.secrets.end(),[&](const QByteArray &secret){return theirs.secrets.contains(secret);});
        });
        if (mine==partners.end()) partners.append(theirs);
        else if (std::none_of(ties.begin(),ties.end(),[&](const Tie &t){return t.live && t.person==mine->person;})) *mine=theirs;
    }
    if (file.isEmpty()) {file=other.file;format=other.format;mark=other.mark;}
    fresh=fresh && other.fresh;
    created=std::min(created,other.created);changed=std::max(changed,other.changed);
    if (!edits.isEmpty()) emit edited(edits,-1);
    if (named) emit traitsChanged();
    if (ruled) {emit accessChanged();emit peopleChanged();}
}

// ---- All of them ------------------------------------------------------------
SharedDocs &SharedDocs::here() {
    static QPointer<SharedDocs> all;
    if (!all) {
        all=new SharedDocs(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("documents"),qApp);
        all->personal=true;
        all->called=QSettings().value("documentName").toString();
        connect(qApp,&QCoreApplication::aboutToQuit,all,&SharedDocs::saveAll);
    }
    return *all;
}
SharedDocs::SharedDocs(const QString &folder,QObject *parent):QObject(parent),place(folder) {
    saving.setSingleShot(true);saving.setInterval(1500);
    listing.setSingleShot(true);listing.setInterval(150);
    settling.setSingleShot(true);settling.setInterval(200);
    writer.setMaxThreadCount(1);
    connect(&saving,&QTimer::timeout,this,[this]{
        saving.setInterval(1500);
        const auto all=documents.values();
        for (auto *doc:all) if (doc->dirty) save(doc);
        settling.start();
    });
    connect(&listing,&QTimer::timeout,this,&SharedDocs::listChanged);
    connect(&settling,&QTimer::timeout,this,&SharedDocs::settle);
}
SharedDocs::~SharedDocs() {
    saveAll();
    // The lines belong to their connections, and can outlive this.
    for (auto *line:std::exchange(lines,{})) {line->end();line->docs=nullptr;}
    qDeleteAll(std::exchange(documents,{}));
}
QString SharedDocs::myName() const {return called.isEmpty()?Saved::ownName():called;}
void SharedDocs::setMyName(const QString &name) {
    const auto next=name.simplified().left(60);
    if (next==called) return;
    called=next;
    if (personal) QSettings().setValue("documentName",called);
    for (auto *doc:std::as_const(documents)) {doc->announce();emit doc->peopleChanged();}
}
SharedDocs::Defaults SharedDocs::defaults() {
    const QSettings s;
    Defaults d;
    d.language=s.value("documents/language").toString();d.indent=qBound(1,s.value("documents/indent",4).toInt(),16);
    d.tabs=s.value("documents/tabs",false).toBool();d.crlf=s.value("documents/crlf",false).toBool();d.everyone=s.value("documents/everyone",true).toBool();
    return d;
}
void SharedDocs::setDefaults(const Defaults &d) {
    QSettings s;
    s.setValue("documents/language",d.language);s.setValue("documents/indent",d.indent);s.setValue("documents/tabs",d.tabs);
    s.setValue("documents/crlf",d.crlf);s.setValue("documents/everyone",d.everyone);
}
QString SharedDocs::path(const QByteArray &id) const {return QDir(place).filePath(QString::fromLatin1(id.toHex())+ending);}
void SharedDocs::scan() const {
    if (std::exchange(scanned,true)) return;
    for (const auto &info:QDir(place).entryInfoList({QString("*")+ending},QDir::Files)) {
        const auto id=QByteArray::fromHex(info.completeBaseName().toLatin1());
        QFile file(info.filePath());
        if (id.size()!=idSize || known.contains(id) || !file.open(QIODevice::ReadOnly)) continue;
        const auto start=readStart(file);
        if (start.isEmpty()) continue;
        const auto m=QCborValue::fromCbor(start).toMap();
        Record r;
        r.entry={id,m["title"_L1].toString(),m["language"_L1].toString(),m["owned"_L1].toBool(true)?QString():m["owner"_L1].toString(),
                 m["changed"_L1].toInteger(),qsizetype(m["size"_L1].toInteger()),false,m["fresh"_L1].toBool()};
        for (const auto &row:rows(m["partners"_L1])) if (row.at(4).toInteger()>now()) {
            SharedDoc::Partner p;p.secrets=list(row.at(0));p.until=row.at(4).toInteger();r.partners.append(p);
        }
        known.insert(id,r);
    }
}
void SharedDocs::enlist(SharedDoc *doc) {
    Record r;
    r.entry={doc->id,doc->title(),doc->language(),doc->owned?QString():doc->ownerName,doc->changed,doc->size(),doc->live(),doc->fresh};
    for (const auto &p:std::as_const(doc->partners)) if (p.until>now()) r.partners.append(p);
    known.insert(doc->id,r);
    soon();
}
QList<SharedDocs::Entry> SharedDocs::entries() const {
    scan();
    QList<Entry> all;all.reserve(known.size());
    for (const auto &r:std::as_const(known)) all.append(r.entry);
    std::sort(all.begin(),all.end(),[](const Entry &a,const Entry &b){return a.changed!=b.changed?a.changed>b.changed:a.id<b.id;});
    return all;
}
int SharedDocs::freshCount() const {
    QSet<QByteArray> all;
    for (const auto *doc:std::as_const(documents)) if (doc->fresh && doc->live()) all.insert(doc->id);
    for (const auto *line:lines) for (const auto &id:line->asks) if (known.value(id).entry.fresh) all.insert(id);
    return int(all.size());
}
SharedDoc *SharedDocs::create(const QString &title,const QString &text) {
    scan();
    const auto d=defaults();
    const auto secret=token(32),salt=token(16);
    auto *doc=new SharedDoc(this,idOf(publicOf(secret),salt));
    doc->ownerKey=publicOf(secret);doc->salt=salt;doc->chief=numberOf(doc->ownerKey);doc->become(secret);
    QString name=title.simplified().left(200);
    const bool given=!name.isEmpty();
    if (!given) {
        QSet<QString> taken;
        for (const auto &r:std::as_const(known)) taken.insert(r.entry.title);
        name=tr("Untitled");
        for (int n=2;taken.contains(name);++n) name=tr("Untitled %1").arg(n);
    }
    doc->setTitle(name);
    if (!d.language.isEmpty()) doc->setLanguage(d.language);
    doc->setIndent(d.indent,d.tabs);
    doc->setCrlf(d.crlf || text.contains(QLatin1String("\r\n")));
    doc->everyone=d.everyone;doc->rule();
    if (!text.isEmpty()) doc->begin(text);
    doc->untouched=!given && text.isEmpty();
    doc->recolor();
    documents.insert(doc->id,doc);
    doc->touch();
    return doc;
}
SharedDoc *SharedDocs::open(const QByteArray &id) {
    if (auto *doc=documents.value(id)) return doc;
    QFile file(path(id));
    if (id.size()!=idSize || !file.open(QIODevice::ReadOnly)) return nullptr;
    const auto start=readStart(file);
    const auto state=start.isEmpty()?QByteArray():readState(file);
    auto *doc=new SharedDoc(this,id);
    QList<SharedText::Edit> edits;
    if (state.isEmpty() || doc->copy->apply(state,edits)==SharedText::Arrival::Broken) {
        qCWarning(lcFiles).noquote()<<"Could not read the shared document"<<file.fileName()+".";
        delete doc;
        return nullptr;
    }
    doc->readHeader(start);
    doc->kept=true;doc->untouched=false;doc->recolor();
    documents.insert(id,doc);
    return doc;
}
SharedDoc *SharedDocs::duplicate(const SharedDoc *doc) {
    auto *next=create(tr("Copy of %1").arg(doc->title()),doc->text());
    next->setLanguage(doc->language());next->setIndent(doc->indent(),doc->tabs());next->setCrlf(doc->crlf());
    return next;
}
void SharedDocs::remove(const QByteArray &id) {
    if (auto *doc=documents.value(id)) {
        const auto open=doc->ties.keys();
        for (auto *line:open) {line->withdraw(id);line->post(id,'X',{});doc->drop(line,true);}
        documents.remove(id);
        doc->looking=false;
        doc->deleteLater();
    }
    writer.waitForDone(); // Or the file could come back.
    const auto file=path(id);
    if (QFile::exists(file) && !QFile::remove(file)) qCWarning(lcFiles).noquote()<<"Could not delete the shared document"<<file+".";
    known.remove(id);
    soon();
}
QString SharedDocs::read(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || readStart(file).isEmpty()) return {};
    SharedText text;
    QList<SharedText::Edit> edits;
    text.apply(readState(file),edits);
    return text.text();
}
void SharedDocs::save(SharedDoc *doc) {
    if (doc->writing) return void(saving.start());
    doc->dirty=false;
    if (!doc->kept && doc->untouched) return;
    const auto file=path(doc->id);
    // One program keeps the documents of a person, see docdesk.h. Should there
    // ever be two at it, neither loses what the other one wrote.
    if (doc->kept) doc->takeIn(file);
    doc->flush();
    const auto stamp=token(8);
    const auto start=doc->header(stamp),state=doc->copy->everything();
    doc->writing=true;
    auto write=[file,start,state,folder=place]{
        QDir().mkpath(folder);
        QSaveFile out(file);
        QByteArray head(magic,8);put(head,quint32(start.size()));head+=start;
        const auto body=wrap(state);
        const bool good=out.open(QIODevice::WriteOnly) && out.setPermissions(QFile::ReadOwner|QFile::WriteOwner) &&
            out.write(head)==head.size() && out.write(body)==body.size() && out.commit();
        return good?QString():out.errorString();
    };
    auto done=[this,id=doc->id,stamp,file](const QString &error){
        auto *doc=documents.value(id);
        if (!error.isEmpty()) qCWarning(lcFiles).noquote()<<"Could not save the shared document"<<file+":"<<error;
        if (!doc) return;
        doc->writing=false;
        if (error.isEmpty()) {doc->kept=true;doc->stamp=stamp;}
        else {doc->dirty=true;if (!saving.isActive()) saving.start(15000);} // Once more, when there may be room.
        if (std::exchange(doc->unsaved,error)!=error) emit doc->problemChanged();
    };
    if (state.size()<200000) return done(write());
    writer.start([this,write,done]{
        const auto error=write();
        QMetaObject::invokeMethod(this,[done,error]{done(error);},Qt::QueuedConnection);
    });
}
void SharedDocs::saveAll() {
    writer.waitForDone();
    const auto all=documents.values();
    for (auto *doc:all) {doc->writing=false;if (doc->dirty) save(doc);}
    writer.waitForDone();
}
void SharedDocs::reload() {
    writer.waitForDone();
    const auto all=documents.values();
    for (auto *doc:all) if (doc->kept) doc->takeIn(path(doc->id));
    for (auto it=known.begin();it!=known.end();) if (documents.contains(it.key())) ++it;else it=known.erase(it);
    scanned=false;
    soon();
}
void SharedDocs::settle() {
    const auto all=documents.values();
    for (auto *doc:all) if (!doc->looking && doc->ties.isEmpty() && !doc->dirty && !doc->writing) {
        documents.remove(doc->id);
        if (!doc->kept) known.remove(doc->id);
        soon();
        doc->deleteLater();
    }
}
QList<DocCircle> SharedDocs::circles() const {
    QList<DocCircle> all;
    DocCircle viewers;
    viewers.count=0;viewers.able=false;
    for (auto *line:lines) {
        if (!line->reached()) continue;
        if (!line->hosting || !line->ready()) {all.append({line->hosting?nullptr:line,line->title,line->ready(),1,line->pending(),line->device});continue;}
        ++viewers.count;viewers.able=true;viewers.name=line->title;viewers.device=line->device;
    }
    if (viewers.count>1) {viewers.name=tr("%1 viewers of this computer").arg(viewers.count);viewers.device.clear();}
    if (viewers.count) all.prepend(viewers);
    return all;
}
void SharedDocs::share(SharedDoc *doc,DocLine *with,bool on) {
    // Only for those who are here now. Whoever comes after they all left is someone else.
    if (!with) doc->withViewers=on && viewersReady();
    const auto open=lines;
    for (auto *line:open) if (with?line==with:line->hosting) {
        if (on) {if (line->ready()) line->begin(doc);continue;}
        line->offered.remove(doc->id);
        const bool open=line->unanswered.remove(doc->id),asks=line->asks.removeAll(doc->id);
        if (!doc->ties.contains(line)) {
            if (open || asks) line->post(doc->id,'X',{});
            continue;
        }
        line->withdraw(doc->id);
        line->post(doc->id,'X',{});doc->drop(line,true);
    }
    enlist(doc);
    emit doc->sharingChanged();
}
bool SharedDocs::viewersReady() const {return std::any_of(lines.begin(),lines.end(),[](const DocLine *l){return l->hosting && l->ready();});}
bool SharedDocs::viewersThere() const {return std::any_of(lines.begin(),lines.end(),[](const DocLine *l){return l->hosting && l->reached();});}
QList<QPointer<DocLine>> SharedDocs::viewersHere() const {
    QList<QPointer<DocLine>> all;
    for (auto *line:lines) if (line->hosting && line->reached()) all.append(line);
    return all;
}
DocLine *SharedDocs::lineTo(const QString &computer) const {
    DocLine *one=nullptr;
    // What they call themselves says nothing.
    for (auto *line:lines) if (!line->hosting && line->named && line->reached() && line->title==computer) {
        if (one) return nullptr;
        one=line;
    }
    return one;
}
DocLine *SharedDocs::asking(const SharedDoc *doc) const {
    for (auto *line:lines) if (line->asks.contains(doc->id)) return line;
    return nullptr;
}
QString SharedDocs::asked(const SharedDoc *doc) const {
    for (const auto *line:lines) if (line->unanswered.contains(doc->id)) return line->title;
    return {};
}
void SharedDocs::decline(SharedDoc *doc) {
    const auto open=lines;
    for (auto *line:open) if (line->asks.removeAll(doc->id)) line->post(doc->id,'X',{});
    soon();
    emit doc->sharingChanged();
}
bool SharedDocs::news(const DocLine *with) const {
    for (auto *line:lines) if (with?line==with:line->hosting) {
        for (const auto *doc:std::as_const(documents)) if (doc->fresh && doc->ties.contains(line)) return true;
        for (const auto &id:std::as_const(line->asks)) if (known.value(id).entry.fresh) return true;
    }
    return false;
}
void SharedDocs::setAllowed(bool on) {
    if (std::exchange(permitted,on)!=on) emit allowedChanged(on);
}
SharedDoc *SharedDocs::latest(const DocLine *with) {
    // First what someone there wants to go on with, once.
    const auto open=lines;
    for (auto *line:open) if ((with?line==with:line->hosting) && !line->asks.isEmpty())
        if (auto *doc=this->open(line->asks.last());doc && doc->fresh) return doc;
    SharedDoc *best=nullptr;
    for (auto *doc:std::as_const(documents))
        if (doc->sharedWith(with) && doc->live() && (!best || std::pair(doc->fresh,doc->changed)>std::pair(best->fresh,best->changed))) best=doc;
    return best;
}

// ---- One connection ---------------------------------------------------------
DocLine::DocLine(SharedDocs *docs,bool hosting,const QString &name,QObject *parent):QObject(parent),docs(docs),hosting(hosting),title(name) {
    docs->lines.append(this);
    emit docs->circlesChanged();
}
DocLine::~DocLine() {
    blockSignals(true);
    end();
    if (docs && docs->lines.removeOne(this)) emit docs->circlesChanged();
}
void DocLine::setName(const QString &name,bool known) {
    named|=known;
    if (name.isEmpty() || name==title) return;
    title=name;
    emit renamed();
    if (docs) emit docs->circlesChanged();
}
void DocLine::setAble(bool on) {
    if (able==on || !docs) return;
    if (!on) return end();
    able=true;nonce=token(16);
    hello();
    if (const auto theirs=std::exchange(early,{});!theirs.isEmpty()) greeted(theirs);
}
void DocLine::setLive(bool on) {
    if (std::exchange(live,on)==on || !docs) return;
    since=now();
    if (on) QTimer::singleShot(grace+100,this,[this]{if (docs && live && !ready()) emit docs->circlesChanged();});
    emit docs->circlesChanged();
}
bool DocLine::pending() const {return !ready() && (able || (live && now()-since<grace));}
void DocLine::hello() {emit send("H\1"+nonce+(theirNonce.isEmpty()?QByteArray(16,'\0'):theirNonce)+Saved::ownId().toLatin1(),false);
}
void DocLine::end() {
    const bool was=ready();
    able=confirmed=false;early.clear();
    going.clear();turns.clear();coming.clear();refusals.clear();kept=queued=0;
    offered.clear();unanswered.clear();asks.clear();
    sentSmall=sentLarge=heardSmall=heardLarge=tookSmall=tookLarge=toldTook=0;
    asked.clear();brought=0;
    if (!was) {theirNonce.clear();return;}
    const auto all=docs->documents.values();
    // The secret of this connection is still needed to know whose it was.
    for (auto *doc:all) doc->drop(this,false);
    if (hosting && std::none_of(docs->lines.begin(),docs->lines.end(),[this](const DocLine *l){return l!=this && l->hosting && l->ready();}))
        for (auto *doc:all) doc->withViewers=false; // Whoever comes next is someone else.
    theirNonce.clear();
    emit readyChanged(false);
    emit docs->circlesChanged();
}
void DocLine::fail(const char *why) {
    qCWarning(lcFiles).noquote()<<"Shared documents with"<<title<<"end here:"<<why;
    end();
    emit broken();
}
QByteArray DocLine::fresh(const QByteArray &doc) const {
    return QCryptographicHash::hash("FluxDesk document v1 secret\n"+std::min(nonce,theirNonce)+std::max(nonce,theirNonce)+doc,QCryptographicHash::Sha256).left(16);
}

// Large pieces go their own way, and can arrive long after the rest of an
// earlier beginning. This says which one they belong to.
static QByteArray tagOf(const QByteArray &nonce) {return nonce.left(2);}
static quint64 weight(qsizetype bytes);
static bool whole(char kind,const QByteArray &body) {return QByteArrayView("ATRGVvDY").contains(kind) || (kind=='U' && body.size()>8 && (body[8]&2));}
static qsizetype weighs(char kind,const QByteArray &body) {return whole(kind,body)?0:body.size()+64;}
void DocLine::post(const QByteArray &doc,char kind,const QByteArray &body) {
    if (!ready()) return;
    auto &g=going[doc];
    const bool idle=g.messages.isEmpty();
    // Each of these says all there is to say, so only the last one waits while the connection is busy.
    if (kind=='C' || kind=='P') {for (auto i=g.messages.size();i-->(g.at?1:0);) if (g.messages[i].kind==kind && g.messages[i].body.startsWith(body.first(8))) {queued-=weighs(kind,g.messages[i].body);g.messages.removeAt(i);}}
    queued+=weighs(kind,body);
    if (whole(kind,body)) for (auto i=g.messages.size();i-->(g.at?1:0);) if (g.messages[i].kind==kind && whole(kind,g.messages[i].body)) g.messages.removeAt(i);
    if (idle) turns.append(doc);
    g.messages.append({kind,body});
    pump();
    if (queued>patience) QMetaObject::invokeMethod(this,[this]{if (docs && queued>patience) fail("it takes nothing of what waits for it.");},Qt::QueuedConnection);
}
// A message has its number from the moment it goes out, so what is taken back
// leaves no gap. One that is half way there is called off.
void DocLine::withdraw(const QByteArray &doc) {
    const auto it=going.find(doc);
    if (it==going.end()) return;
    if (it->at) {
        QByteArray out="F"+tagOf(nonce)+doc;put(out,it->count++);out.append('\2');
        depart(out);
    }
    if (auto again=going.find(doc);again!=going.end()) {for (const auto &m:std::as_const(again->messages)) queued-=weighs(m.kind,m.body);again->messages.clear();again->at=0;}
    turns.removeAll(doc);
}
static quint64 weight(qsizetype bytes) {return std::max<quint64>(quint64(bytes),4096);}
void DocLine::depart(const QByteArray &out) {
    sentLarge+=weight(out.size());
    flow.sent(sentLarge,clock.nsecsElapsed()/1000);
    emit send(out,true);
}
void DocLine::pump() {
    // Small ones. Those that had to wait go together.
    while (ready() && sentSmall-heardSmall<smallWindow) {
        QList<QByteArray> some;
        qsizetype size=0;
        for (auto n=turns.size();n>0 && size<piece;--n) {
            const auto doc=turns.takeFirst();
            auto &g=going[doc];
            while (!g.messages.isEmpty() && g.messages.first().body.size()<=piece && (some.isEmpty() || size+g.messages.first().body.size()+64<=piece)) {
                const auto m=g.messages.takeFirst();queued-=weighs(m.kind,m.body);
                QByteArray one=m.kind+doc;put(one,g.count++);one+=m.body;
                size+=one.size()+4;some.append(one);
            }
            if (!g.messages.isEmpty()) turns.append(doc);
        }
        if (some.isEmpty()) break;
        QByteArray out=some.first();
        if (some.size()>1) {
            out="Z";
            for (const auto &one:std::as_const(some)) {put(out,quint32(one.size()));out+=one;}
        }
        sentSmall+=weight(out.size());
        emit send(out,false);
    }
    // Large ones in pieces, a piece of each in turn.
    for (bool sent=true;sent && ready();) {
        sent=false;
        for (auto n=turns.size();n>0 && !turns.isEmpty();--n) {
            const auto doc=turns.takeFirst();
            auto &g=going[doc];
            const auto &m=g.messages.first();
            if (m.body.size()<=piece || sentLarge-heardLarge>=flow.room()) {turns.append(doc);continue;}
            // The kind goes in front of the first piece.
            const auto part=m.body.mid(g.at,flow.piece());
            const bool last=g.at+part.size()>=m.body.size();
            QByteArray out="F"+tagOf(nonce)+doc;put(out,g.count);out.append(char(last));
            if (!g.at) out.append(m.kind);
            out+=part;
            g.at+=part.size();
            if (last) {queued-=weighs(m.kind,m.body);g.messages.removeFirst();g.at=0;++g.count;}
            if (!g.messages.isEmpty()) turns.append(doc);
            sent=true;
            depart(out);
            if (!ready()) return;
        }
    }
}
void DocLine::consumed(qsizetype bytes,bool large,bool now) {
    if (!ready()) return;
    (large?tookLarge:tookSmall)+=weight(bytes);
    // Every piece of a large one, as the other side goes by that. See docflow.h.
    if (!now && !large && tookSmall+tookLarge-toldTook<64*1024) return;
    toldTook=tookSmall+tookLarge;
    QByteArray body("K");put(body,tookSmall);put(body,tookLarge);
    emit send(body,false);
}
void DocLine::receive(const QByteArray &m) {
    if (!docs || m.isEmpty()) return;
    const char kind=m[0];
    if (kind=='H') return able?greeted(m.mid(1)):void(early=m.mid(1));
    if (!ready()) return;
    if (kind=='B') return resume(m.mid(1));
    if (kind=='K') {
        const auto small=get<quint64>(m,1),large=get<quint64>(m,9);
        if (small>sentSmall || large>sentLarge) return fail("it took more than there was.");
        if (large>heardLarge) flow.confirmed(large,clock.nsecsElapsed()/1000);
        heardSmall=std::max(heardSmall,small);heardLarge=std::max(heardLarge,large);
        return pump();
    }
    if (kind=='Z') {
        for (qsizetype at=1;at<m.size();) {
            const auto size=at+4<=m.size()?qsizetype(get<quint32>(m,int(at))):0;
            if (size<1 || size>m.size()-at-4) return fail("messages that came together are cut off.");
            if (!take(m.mid(at+4,size))) return;
            at+=4+size;
        }
        return consumed(m.size(),false,false);
    }
    if (kind!='F') {
        if (take(m)) consumed(m.size(),false,false);
        return;
    }
    constexpr int start=3+idSize+4;
    if (m.size()<start+1) return fail("a piece is too short.");
    if (m.mid(1,2)!=tagOf(theirNonce)) return;
    const auto doc=m.mid(3,idSize);
    const auto count=get<quint32>(m,3+idSize);
    if (coming.size()>100000) return fail("it speaks of too many documents.");
    auto &c=coming[doc];
    if (m[start]==2) {
        kept-=c.part.size();c.part.clear();
        arrive(doc,count,{});
        return consumed(m.size(),true,true);
    }
    c.part+=QByteArrayView(m).mid(start+1);kept+=m.size()-start-1;
    if (kept>patience) return fail("it leaves too much waiting.");
    const bool last=m[start];
    if (last) {kept-=c.part.size();arrive(doc,count,std::exchange(c.part,{}));}
    consumed(m.size(),true,last);
}
// One small message of a document. False once the connection ended over it.
bool DocLine::take(const QByteArray &m) {
    constexpr int start=1+idSize+4;
    if (m.size()<start || QByteArrayView("HBKFZ").contains(m[0])) {fail("a message is not what it should be.");return false;}
    arrive(m.mid(1,idSize),get<quint32>(m,1+idSize),m[0]+m.mid(start));
    return ready();
}
void DocLine::arrive(const QByteArray &doc,quint32 count,const QByteArray &message) {
    if (coming.size()>100000) return fail("it speaks of too many documents.");
    auto &c=coming[doc];
    if (count<c.next || c.early.contains(count)) return;
    c.early.insert(count,message);kept+=message.size()+64;
    // What is lost here would be missing for good.
    if (kept>patience) return fail("it leaves too much waiting.");
    // What it leads to may end the connection, or bring more.
    while (ready()) {
        auto &now=coming[doc];
        if (now.early.isEmpty() || now.early.firstKey()!=now.next) return;
        const auto next=now.early.take(now.next++);
        kept-=next.size()+64;
        if (!next.isEmpty()) handle(doc,next[0],next.mid(1));
    }
}
// That a side knows the secret of an earlier connection. It holds for this
// connection and for who says it, so nothing is won by repeating it elsewhere.
QByteArray DocLine::proof(const QByteArray &secret,const QByteArray &doc,bool mine) const {
    const auto host=hosting?nonce:theirNonce,viewer=hosting?theirNonce:nonce;
    return QMessageAuthenticationCode::hash("FluxDesk document v1\n"+QByteArray(mine==hosting?"host":"viewer")+host+viewer+doc+bound,secret,QCryptographicHash::Sha256).left(16);
}
void DocLine::greeted(const QByteArray &body) {
    const auto theirs=body.mid(1,16),answers=body.mid(17,16);
    if (answers.size()<16 || theirs==nonce) return;
    // Only to tell two computers apart. It proves nothing.
    static const QRegularExpression number("^[0-9A-F]{4}-[0-9A-F]{4}$");
    if (const auto told=QString::fromLatin1(body.mid(33,9));number.match(told).hasMatch()) device=told;
    if (theirs!=theirNonce) {
        // The other side began anew, so this one does as well.
        if (ready()) {end();able=true;nonce=token(16);}
        theirNonce=theirs;
        hello();
    }
    if (confirmed || answers!=nonce) return;
    confirmed=true;
    flow=DocFlow();clock.start();
    // Documents that were open with someone lately. Only they can tell which
    // ones that are. The viewer then offers what both still want.
    docs->scan();
    QByteArray known("B");
    for (auto it=docs->known.cbegin();it!=docs->known.cend();++it) for (const auto &p:it->partners) if (p.until>now())
        for (const auto &secret:p.secrets) known+=proof(secret,it.key(),true);
    // It fits into one message for more than a thousand documents of one day.
    known.truncate(1+(piece-1)/16*16);
    emit send(known,false);
    emit readyChanged(true);
    emit docs->circlesChanged();
    const auto all=docs->documents.values();
    if (hosting) for (auto *doc:all) if (doc->withViewers) begin(doc);
}
void DocLine::resume(const QByteArray &body) {
    if (hosting) return;
    QSet<QByteArray> theirs;
    for (qsizetype i=0;i+16<=body.size();i+=16) theirs.insert(body.mid(i,16));
    QList<QByteArray> both;
    for (auto it=docs->known.cbegin();it!=docs->known.cend();++it) for (const auto &p:it->partners) if (p.until>now())
        for (const auto &secret:p.secrets) if (theirs.contains(proof(secret,it.key(),false)) && !both.contains(it.key())) both.append(it.key());
    for (const auto &id:std::as_const(both)) if (auto *doc=docs->open(id)) begin(doc);
}

QByteArray DocLine::claim(const QByteArray &doc,bool mine) const {
    return "FluxDesk document person"+doc+(mine==hosting?'h':'v')+(hosting?nonce+theirNonce:theirNonce+nonce)+bound;
}
void DocLine::begin(SharedDoc *doc,bool answer) {
    if (!ready() || doc->ties.contains(this)) return;
    doc->ties.insert(this,{});
    offered.insert(doc->id);unanswered.remove(doc->id);asks.removeOne(doc->id);
    doc->flush();
    present(doc,answer);
}
void DocLine::present(SharedDoc *doc,bool answer) {
    const auto me=doc->aboutMe();
    auto &tie=doc->ties[this];
    tie.told=me.mid(16);tie.traits=doc->allTraits();tie.access=doc->rules;tie.route=doc->route();
    post(doc->id,'S',QCborMap{{"key",doc->key},{"sign",signature(doc->secret,claim(doc->id,true))},{"name",docs->myName()},
        {"ownerKey",doc->ownerKey},{"salt",doc->salt},{"owner",doc->owned?docs->myName():doc->ownerName},{"answer",answer},
        {"looks",doc->looking},{"clock",qint64(doc->presence)},{"traits",QCborValue::fromCbor(tie.traits)},{"access",tie.access},{"way",tie.route},{"known",doc->copy->known()}}.toCborValue().toCbor());
}
void DocLine::shared(const QByteArray &id,const QByteArray &body) {
    if (body.size()>4000000) return fail("an offer is too long.");
    const auto m=QCborValue::fromCbor(body).toMap();
    const auto key=m["key"_L1].toByteArray(),ownerKey=m["ownerKey"_L1].toByteArray(),salt=m["salt"_L1].toByteArray();
    const auto person=numberOf(key);
    const bool answer=m["answer"_L1].toBool();
    // Who they are, and whose document it is, has to be proven.
    if (!person || idOf(ownerKey,salt)!=id || !verified(key,m["sign"_L1].toByteArray(),claim(id,false))) return post(id,'X',{});
    auto *doc=docs->open(id);
    const bool unknown=!doc;
    if (unknown) {
        // Taken back before they answered. Or there is one that cannot be read just now, and must not be lost over this.
        if (answer || QFile::exists(docs->path(id))) return post(id,'X',{});
        if (++brought>2000) return fail("it brings documents without end.");
        doc=new SharedDoc(docs,id);
        doc->ownerKey=ownerKey;doc->salt=salt;doc->chief=numberOf(ownerKey);doc->become(token(32));
        // It is saved before its text is here, as how they meet again has to outlast this connection.
        doc->waiting=true;doc->fresh=true;doc->untouched=false;
        docs->documents.insert(id,doc);
    }
    if (doc->ties.value(this).live) {
        if (person==doc->self || person==doc->ties.value(this).person) return;
        // The same connection, and so the same people, with another key.
        const auto before=doc->ties.value(this).person;
        const bool leads=doc->brought(before);
        bool met=false;
        auto &partner=doc->partner(this,person,met);
        partner.name=m["name"_L1].toString().simplified().left(60);partner.until=now()+remembered;partner.leads|=leads;
        doc->ties[this].person=person;doc->ties[this].way=stops(m["way"_L1].toByteArray());
        doc->follow();
        return;
    }
    const bool theirs=!doc->ties.contains(this);
    if (theirs && answer) return post(id,'X',{});
    if (person==doc->self) {
        // A copy of the profile here. One of the two becomes someone else, the viewer where both began at once.
        if (!theirs && hosting) return;
        doc->another();
    }
    if (theirs && !unknown && !offered.contains(id) && !doc->expects(person)) {
        if (!named) setName(m["name"_L1].toString().simplified().left(60),false);
        asks.removeOne(id);asks.append(id);
        post(id,'W',{});
        if (!doc->looking) doc->fresh=true;
        doc->dirty=true;
        if (!docs->saving.isActive()) docs->saving.start();
        docs->enlist(doc);
        emit doc->sharingChanged();
        emit docs->arrived(doc,this);
        return;
    }
    bool met=false;
    auto &partner=doc->partner(this,person,met);
    const bool back=met && partner.until>now();
    if (unknown) partner.leads=true;
    partner.name=m["name"_L1].toString().simplified().left(60);partner.until=now()+remembered;
    if (!named) setName(partner.name,false);
    begin(doc,true); // Unless this is an answer itself.
    if (!doc->ties.contains(this)) return;
    auto &tie=doc->ties[this];
    tie.person=person;tie.live=true;tie.way=stops(m["way"_L1].toByteArray());
    if (doc->ownerName.isEmpty() || person==doc->chief) doc->ownerName=m["owner"_L1].toString().simplified().left(60);
    auto writers=doc->writers();
    writers.insert(this); // They bring what they have in any case.
    const bool ruled=doc->readAccess(m["access"_L1].toByteArray());
    doc->follow();
    // Who is there comes before what they write.
    QByteArray about;put(about,person);put(about,std::min(whole(m["clock"_L1]),lastClock));
    about.append(char(1|(m["looks"_L1].toBool()?2:0)));
    this->person(doc,about+key+m["name"_L1].toString().toUtf8());
    const bool leads=doc->lead==this;
    bool traits=false,refused=false;
    const auto furthest=doc->traitClock+leap;
    for (const auto &row:rows(m["traits"_L1])) {
        const auto key=quint8(row.at(0).toInteger());
        const SharedDoc::Trait trait{whole(row.at(1)),whole(row.at(2)),row.at(3).toByteArray(),row.at(4).toByteArray()};
        if (leads || ((doc->permits(person) || counts(doc,key,trait)) && trait.clock<=furthest)) traits|=doc->take(key,trait);
        else if (const auto &mine=doc->traits.value(key);std::pair(trait.clock,trait.by)>std::pair(mine.clock,mine.by)) refused=true;
    }
    introduce(doc);
    // What changed here since the offer went out.
    if (doc->rules!=doc->ties.value(this).access) post(id,'A',doc->rules);
    if (const auto all=doc->allTraits();!leads && refused) post(id,'T',all);
    else if (all!=doc->ties.value(this).traits) for (auto it=doc->traits.cbegin();it!=doc->traits.cend();++it) post(id,'M',SharedDoc::tell(it.key(),*it));
    if (!doc->waiting || theirs) account(doc,m["known"_L1].toByteArray());
    if (hosting) {
        // Everyone at this computer works together, whoever began it. But what
        // goes on from earlier is not for someone who came in between.
        const auto open=docs->lines;
        const bool others=std::any_of(open.begin(),open.end(),[&](DocLine *l){return l!=this && l->hosting && l->ready() && !doc->ties.contains(l);});
        if (doc->withViewers || !back || !others) {
            doc->withViewers=true;
            for (auto *line:open) if (line!=this && line->hosting) line->begin(doc);
        }
    }
    if (ruled) {doc->spread('A',doc->rules,this);doc->welcome(writers);}
    if (traits) for (auto it=doc->traits.cbegin();it!=doc->traits.cend();++it) doc->spread('M',SharedDoc::tell(it.key(),*it),this);
    doc->recolor();doc->touch();
    emit doc->traitsChanged();emit doc->accessChanged();emit doc->peopleChanged();emit doc->sharingChanged();
    if (theirs && !back) {
        if (!doc->looking) doc->fresh=true;
        docs->enlist(doc);
        emit docs->arrived(doc,this);
    }
}
// Someone who may write set it, by whatever way it comes.
bool DocLine::counts(SharedDoc *doc,quint8 key,const SharedDoc::Trait &trait) {
    return doc->permits(trait.by) && (trait.by==doc->ties.value(this).person || verified(doc->keyOf(trait.by),trait.sign,doc->setting(key,trait)));
}
void DocLine::bring(SharedDoc *doc,const QByteArray &change,quint8 flags) {post(doc->id,'U',doc->own(wrap(change,2|flags),hosting));}
void DocLine::restart(SharedDoc *doc,const QByteArray &state) {
    QByteArray more;
    if (!doc->startOver(state,more)) return;
    doc->spread('R',wrap(doc->copy->everything()),this);
    if (!more.isEmpty()) bring(doc,more);
    if (doc->lead==this) post(doc->id,'G',doc->copy->known()); // What went past each other.
}
void DocLine::beg(SharedDoc *doc) {
    auto &tie=doc->ties[this];
    if (now()-tie.begged<2000) return; // Whatever is still missing then shows once it is calm.
    tie.begged=now();tie.hopes=true;
    post(doc->id,'Y',{});
}
void DocLine::account(SharedDoc *doc,const QByteArray &known) {
    doc->flush();
    bring(doc,doc->copy->since(known));
}
void DocLine::introduce(SharedDoc *doc) {
    if (const auto me=doc->aboutMe();me.mid(16)!=doc->ties.value(this).told) post(doc->id,'P',me);
    for (auto it=doc->others.cbegin();it!=doc->others.cend();++it) if (it->line!=this) {
        const auto seen=doc->seen.value(it.key());
        QByteArray body;put(body,it.key());put(body,seen.clock);body.append(char(1|(it->looks?2:0)));
        post(doc->id,'P',body+seen.key+it->name.toUtf8());
        if (!it->placed) continue;
        QByteArray at;put(at,it.key());putPlace(at,it->head);putPlace(at,it->tail);
        post(doc->id,'C',at);
    }
    doc->toldCursor.clear();
    if (doc->placed) doc->cursorTimer.start();
}
void DocLine::person(SharedDoc *doc,const QByteArray &body) {
    if (body.size()<17) return;
    const auto who=get<quint64>(body),clock=get<quint64>(body,8);
    if (who==doc->self && body.size()==17 && !(body[16]&1) && !doc->again.isActive()) doc->again.start();
    if (!who || who==doc->self || clock>lastClock) return;
    const auto flags=quint8(body[16]);
    auto it=doc->others.find(who);
    if (doc->seen.size()>20000) doc->seen.removeIf([&](const auto &one){return !doc->others.contains(one.key());});
    if (!(flags&1)) {
        // Not behind this line any more. If there is another way to them, those who lost them have to hear that.
        if (it==doc->others.end()) return;
        if (it->line!=this) return doc->need(who,clock);
        if (doc->ties.value(this).person==who) return;
        auto &seen=doc->seen[who];
        if (clock<seen.clock) return;
        seen.clock=clock;seen.asked=0;
        doc->others.erase(it);
    } else {
        const auto key=body.mid(17,32);
        if (numberOf(key)!=who) return;
        // Everyone is behind one line only, and best behind their own.
        const bool own=doc->ties.value(this).person==who;
        if (it!=doc->others.end() && it->line!=this) {
            if (!own) return;
            it->line=this;
        }
        auto &seen=doc->seen[who];
        seen.key=key;
        if (!seen.via || own) seen.via=doc->ties.value(this).person;
        if (seen.clock && clock>seen.clock+leap && !own) return;
        if (clock<=seen.clock) {
            // Their program may have begun anew since, and others count on from there as well.
            if (it==doc->others.end()) {QByteArray again;put(again,who);put(again,seen.clock);post(doc->id,'N',again);}
            if (!own || it!=doc->others.end()) return;
        }
        seen.clock=std::max(seen.clock,clock);
        if (it==doc->others.end()) {
            if (doc->others.size()>=1000 && !own) return;
            it=doc->others.insert(who,{});
        }
        it->line=this;it->looks=flags&2;
        it->name=QString::fromUtf8(body.mid(49,240)).simplified().left(60);
        if (!it->looks) it->placed=false;
    }
    doc->spread('P',body,this);
    doc->recolor();
    emit doc->peopleChanged();
}
// What came too late is not taken, so the other side gets what counts instead.
// Not for every key they press, but always after the last one.
void DocLine::refuse(SharedDoc *doc) {
    if (doc->lead==this) return; // What comes from there counts by now.
    auto &r=refusals[doc->id];
    if (const auto wait=r.last+pause-now();wait>0) {
        if (!std::exchange(r.planned,true)) QTimer::singleShot(int(wait),this,[this,id=doc->id]{
            if (!std::exchange(refusals[id].planned,false) || !docs) return;
            if (auto *doc=docs->documents.value(id);doc && doc->ties.value(this).live) refuse(doc);
        });
        return;
    }
    r.last=now();
    doc->flush();
    const auto id=doc->id;
    const auto start=r.last;
    post(id,'A',doc->rules);
    post(id,'T',doc->allTraits());
    post(id,'R',wrap(doc->copy->everything()));
    refusals[id].last=now()+4*(now()-start);
}
void DocLine::text(SharedDoc *doc,const QByteArray &body) {
    const auto id=doc->id;
    auto who=get<quint64>(body);
    const auto part=body.mid(who?72:8);
    QByteArray change;
    quint8 flags=0;
    if (!unwrap(part,change,&flags)) return fail("a change cannot be read.");
    const auto direct=doc->ties.value(this).person;
    if (flags&4) {
        // Someone who may write signed all of it for whoever asked for that.
        const auto open=doc->ties.keys();
        const bool here=std::exchange(doc->ties[this].hopes,false) && !doc->led();
        if (!here && std::none_of(open.begin(),open.end(),[&](DocLine *l){return l!=this && doc->ties.value(l).wants;})) return;
        if (!doc->permits(who) || (who!=direct && !doc->wrote(who,body))) return;
        for (auto *line:open) if (line!=this && doc->ties.contains(line) && std::exchange(doc->ties[line].wants,false)) line->post(id,'U',body);
        return here?restart(doc,change):void();
    }
    if (doc->lead!=this && !(doc->everyone && doc->exceptions.isEmpty())) {
        // Nothing new is nothing to refuse, such as what someone who only looks has when they come.
        if (doc->copy->knows(change)) return;
        // Whoever signed it wrote it. Without that it is from the other side, or
        // from several people at once, which only a host brings, and only to
        // someone who has no way to the owner or is the owner.
        if (who && who!=direct && !doc->wrote(who,body)) {
            if (!doc->keyOf(who).isEmpty() && ++refusals[id].forged>100) return fail("it signs for others.");
            who=direct;
        }
        if (!who && (hosting || doc->lead)) who=direct;
        // While nobody knows a way to the owner, what a host has, or whoever brought the document, is the best there is.
        const bool best=(flags&2) && (!who || who==direct) && !doc->owned && !doc->guide() && (!hosting || doc->brought(direct));
        if (!best && !(who?doc->permits(who):!doc->exceptions.isEmpty())) {
            // Whoever has no way to the owner needs the text all the same, if the other side has one.
            if ((flags&2) && !doc->owned && !doc->led() && doc->ties.value(this).guides(doc->self)) return beg(doc);
            return refuse(doc);
        }
    }
    if (doc->size()>textLimit || change.size()>2*textLimit) return fail("a text is larger than any may be.");
    QList<SharedText::Edit> edits;
    const auto result=doc->copy->apply(change,edits);
    if (result==SharedText::Arrival::Broken) {
        // A part of it may be in the text by now.
        if (!edits.isEmpty()) {doc->touch();emit doc->edited(edits,-1);}
        // The copy closer to the owner is the one that counts. A few times, until it is clear that this is no accident.
        // The way to the owner gets a chance to send all of it afresh as well.
        if (++refusals[id].broken>5) return fail("a change makes no sense.");
        return doc->lead==this?post(id,'D',{}):refuse(doc);
    }
    if (result==SharedText::Arrival::Early) post(doc->id,'G',doc->copy->known());
    const bool complete=doc->waiting && doc->lead==this && (flags&2);
    if (complete) doc->waiting=false;
    if (result!=SharedText::Arrival::Known || complete) {
        // What nobody signed goes on in the name of the person here, if they may write.
        doc->spread('U',get<quint64>(body) || !doc->permits(doc->self)?body:doc->own(part),this);
        doc->untouched=false;doc->touch();
    }
    if (!edits.isEmpty()) emit doc->edited(edits,-1);
    if (complete) {doc->follow();emit doc->sharingChanged();docs->enlist(doc);}
}
void DocLine::unhurried(const QByteArray &id,char kind,const QByteArray &body) {
    auto &one=asked[id+kind];
    if (const auto wait=one.last+100-now();wait>0) {
        one.body=body; // The latest one says it all.
        if (!std::exchange(one.planned,true)) QTimer::singleShot(int(wait),this,[this,id,kind]{
            auto &one=asked[id+kind];
            if (!std::exchange(one.planned,false) || !docs) return;
            one.last=0;
            if (auto *doc=docs->documents.value(id);doc && doc->ties.value(this).live) unhurried(id,kind,one.body);
        });
        return;
    }
    const auto start=one.last=now();
    if (auto *doc=docs->documents.value(id)) answer(doc,kind,body);
    // What takes long, as with a very large text, has to be asked for less often.
    asked[id+kind].last=now()+9*(now()-start);
}
void DocLine::answer(SharedDoc *doc,char kind,const QByteArray &body) {
    const auto id=doc->id;
    switch (kind) {
    case 'G': return account(doc,body);
    case 'V': return doc->compare(this,body);
    case 'v': return post(id,'V',doc->copy->fingerprint());
    case 'D': return refuse(doc);
    case 'Y':
        // Whoever may write says it all. Anyone else passes the question on towards the owner.
        if (doc->permits(doc->self)) {doc->flush();return bring(doc,doc->copy->everything(),4);}
        if (!doc->path || doc->path==this || !doc->ties.contains(this)) return;
        doc->ties[this].wants=true;
        return doc->path->post(id,'Y',{});
    }
}
void DocLine::handle(const QByteArray &id,char kind,const QByteArray &body) {
    if (kind=='S') return shared(id,body);
    auto *doc=docs->documents.value(id);
    if (!doc || !doc->ties.contains(this)) {
        // Taken back, or turned down, before it began.
        if (kind=='X' && int(offered.remove(id))+int(unanswered.remove(id))+asks.removeAll(id)) {
            docs->soon();
            if (doc) emit doc->sharingChanged();
        }
        return;
    }
    if (kind=='W') {
        // They have it already, and someone there has to agree first.
        if (doc->ties.value(this).live) return;
        doc->drop(this,true);
        unanswered.insert(id);
        emit doc->sharingChanged();
        return;
    }
    if (kind=='X') {
        offered.remove(id);
        // The owner stopped it for everyone, others only for themselves. Without a way to the owner it is over as well.
        const auto whose=doc->ties.value(this).person;
        const bool ends=whose==doc->chief,brought=doc->brought(whose);
        doc->drop(this,true);
        if (ends || (brought && !doc->path)) {
            const auto open=doc->ties.keys();
            for (auto *line:open) {line->offered.remove(id);line->post(id,'X',{});doc->drop(line,true);}
            doc->withViewers=false;
        }
        return;
    }
    if (!doc->ties.value(this).live) return;
    switch (kind) {
    case 'U': return text(doc,body);
    case 'P': return person(doc,body);
    case 'O': {
        const auto *before=doc->guide();
        doc->ties[this].way=stops(body);
        doc->follow();doc->ask(before);
        return;
    }
    case 'C': {
        const auto who=get<quint64>(body);
        auto it=doc->others.find(who);
        if (body.size()!=40 || it==doc->others.end() || it->line!=this) return;
        it->head=getPlace(body,8);it->tail=getPlace(body,24);it->placed=true;++it->moves;
        doc->spread('C',body,this);
        emit doc->cursorsChanged();
        return;
    }
    case 'M': {
        if (body.size()<81) return;
        const auto key=quint8(body[0]);
        const SharedDoc::Trait trait{get<quint64>(body,1),get<quint64>(body,9),body.mid(81),body.mid(17,64)};
        if (doc->lead!=this) {
            const bool may=doc->permits(doc->ties.value(this).person) || counts(doc,key,trait);
            if (!may && trait.by==doc->self) return;
            if (!may || trait.clock>doc->traitClock+leap) return refuse(doc);
        }
        if (!doc->take(key,trait)) return;
        doc->spread('M',body,this);
        doc->untouched=false;doc->touch();
        emit doc->traitsChanged();
        return;
    }
    case 'A': {
        if (body.size()>1000000) return fail("the rules are too long.");
        const auto writers=doc->writers();
        if (!doc->readAccess(body)) return;
        doc->spread('A',doc->rules,this);doc->welcome(writers);doc->touch();
        const auto *before=doc->guide();
        doc->follow();doc->ask(before);
        emit doc->accessChanged();emit doc->peopleChanged();
        return;
    }
    case 'T':
        // What they turned down here stands in no other copy, however late it was.
        if (doc->lead!=this || doc->allTraits()==body) return;
        doc->traits.clear();
        for (const auto &row:rows(QCborValue::fromCbor(body)))
            doc->take(quint8(row.at(0).toInteger()),{whole(row.at(1)),whole(row.at(2)),row.at(3).toByteArray(),row.at(4).toByteArray()});
        doc->spread('T',body,this);doc->touch();
        emit doc->traitsChanged();
        return;
    case 'R': {
        QByteArray state;
        if (doc->lead!=this) {
            // It is not theirs to decide that here. But if there is another text further on, someone who may write can sign it.
            if (!doc->owned && !doc->led() && doc->ties.value(this).guides(doc->self)) beg(doc);
            return;
        }
        if (!unwrap(body,state)) return fail("a document cannot be read.");
        return restart(doc,state);
    }
    case 'G': case 'V': case 'v': case 'D': case 'Y': return unhurried(id,kind,body);
    case 'N': {
        const auto who=get<quint64>(body),clock=get<quint64>(body,8);
        if (body.size()!=16 || clock>lastClock) return;
        if (who!=doc->self) {if (doc->others.value(who).line!=this) doc->need(who,clock);return;}
        if (clock>doc->presence+leap) return;
        doc->presence=std::max(doc->presence,clock);
        if (!doc->again.isActive()) doc->again.start();
        return;
    }
    }
}
}
