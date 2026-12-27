#include "sharedtext.h"
#include <QRandomGenerator>
#include <QCryptographicHash>
#include <unordered_map>
#include <QStringView>
#include <QtEndian>
#include <algorithm>

namespace flux {
namespace {
constexpr char format=1;
constexpr quint64 most=quint64(1)<<62;  // Numbers and clocks stay far away from their end.
constexpr quint32 longest=quint32(1)<<30;
constexpr int patience=4096;            // Changes that wait for earlier ones,
constexpr qsizetype room=64*1024*1024;  // and how many bytes they may have.
constexpr quint64 leap=quint64(1)<<32;  // Nobody is that far ahead of everyone else.

// Seven bits at a time, the lowest first.
void put(QByteArray &b,quint64 v) {
    while (v>127) {b.append(char(v|128));v>>=7;}
    b.append(char(v));
}
void putId(QByteArray &b,quint64 v) {
    char bytes[8];qToBigEndian(v,bytes);b.append(bytes,8);
}
struct Reader {
    explicit Reader(const QByteArray &data):at(data.constData()),end(at+data.size()) {}
    const char *at,*end;
    bool good=true;
    quint64 number() {
        quint64 v=0;
        for (int shift=0;shift<63 && at!=end;shift+=7) {
            const auto c=quint8(*at++);
            v|=quint64(c&127)<<shift;
            if (!(c&128)) return v;
        }
        good=false;
        return 0;
    }
    quint64 id() {
        if (left()<8) {good=false;return 0;}
        const auto v=qFromBigEndian<quint64>(at);at+=8;
        return v;
    }
    quint64 left() const {return quint64(end-at);}
};
bool odd(QChar c) {
    const auto u=c.unicode();
    return !u || u=='\r' || u==0x2028 || u==0x2029 || u==0xfdd0 || u==0xfdd1;
}
// One character for one, so that every copy still counts the same.
void tame(QString &text) {
    if (std::none_of(text.cbegin(),text.cend(),odd)) return;
    for (auto &c:text) if (odd(c)) c=c.unicode() && c.unicode()<0xfdd0?QChar('\n'):QChar(QChar::ReplacementCharacter);
}
void note(QList<SharedText::Edit> &edits,qsizetype at,qsizetype removed,const QString &added) {
    if (!edits.isEmpty()) {
        auto &l=edits.last();
        if (!removed && at==l.at+l.added.size()) {l.added+=added;return;}
        if (added.isEmpty() && l.added.isEmpty() && (at==l.at || at+removed==l.at)) {l.at=at;l.removed+=removed;return;}
    }
    edits.append({at,removed,added});
}
}

// One change as it travels. `piece` gets each run with its authors as places
// in the list of the change, and `gone` each range that was deleted. Nothing
// is kept in between, so a large change needs no more room than it has to.
struct SharedText::Change {
    std::vector<quint64> authors; // The first one is the place before the text.
    template<class Piece,class Gone> bool walk(const QByteArray &data,Piece piece,Gone gone) {
        Reader in(data);
        if (!in.left() || *in.at++!=format) return false;
        const auto count=in.number();
        if (!in.good || count>in.left()/8) return false;
        authors.assign(1,0);authors.reserve(count+1);
        for (quint64 i=0;i<count;++i) {
            authors.push_back(in.id());
            if (!authors.back()) return false;
        }
        for (auto left=in.number();left;--left) {
            Run run;
            const auto head=in.number(),author=head>>2;
            run.number=in.number();run.clock=in.number();
            if (!in.good || !author || author>count || run.number>=most || !run.clock || run.clock>=most) return false;
            run.author=quint32(author);run.gone=head&1;
            if (head&2) {
                if (!run.number) return false;
                run.parentAuthor=run.author;run.parent=run.number-1;
            } else if (const auto parent=in.number()) {
                run.parentAuthor=quint32(parent);run.parent=in.number();
                if (parent>count || run.parent>=most) return false;
            }
            const auto length=in.number();
            if (!in.good || !length || length>longest) return false;
            run.length=quint32(length);
            QByteArrayView bytes;
            bool raw=false;
            if (!run.gone) {
                const auto size=in.number();
                raw=size&1;
                if (!in.good || size>>1>in.left()) return false;
                bytes={in.at,qsizetype(size>>1)};in.at+=size>>1;
                // A character takes a byte at least, so a few bytes cannot stand for a long text.
                if (raw?length*2!=quint64(bytes.size()):length>quint64(bytes.size())) return false;
            }
            piece(run,bytes,raw);
        }
        for (auto left=in.number();left;--left) {
            const auto author=in.number();
            Span span{quint32(author),in.number(),in.number()};
            if (!in.good || !author || author>count || span.number>=most || !span.length || span.length>=most) return false;
            gone(span);
        }
        return in.good;
    }
};

SharedText::SharedText():ids{0},index(1),next{0} {
    quint64 author=0;
    while (!author) author=QRandomGenerator::system()->generate64();
    me=enlist(author);
}
quint32 SharedText::enlist(quint64 author) {
    auto &place=places[author];
    if (!place) {
        place=quint32(ids.size());
        ids.push_back(author);index.emplace_back();next.push_back(0);
    }
    return place;
}
QString SharedText::plain(QString text) {
    text.replace(QLatin1String("\r\n"),QLatin1String("\n"));
    tame(text);
    return text;
}

// The tree. Every run knows how much can be seen of it and of all below it.
void SharedText::rotate(quint32 r) {
    const auto p=runs[r].up,g=runs[p].up;
    if (runs[p].left==r) {
        runs[p].left=runs[r].right;
        if (runs[r].right) runs[runs[r].right].up=p;
        runs[r].right=p;
    } else {
        runs[p].right=runs[r].left;
        if (runs[r].left) runs[runs[r].left].up=p;
        runs[r].left=p;
    }
    runs[p].up=r;runs[r].up=g;
    if (!g) top=r;
    else if (runs[g].left==p) runs[g].left=r;
    else runs[g].right=r;
    sum(p);sum(r);
}
void SharedText::attach(quint32 after,quint32 r) {
    runs[r].left=runs[r].right=runs[r].up=0;
    runs[r].rank=QRandomGenerator::global()->generate();
    if (!top) {top=r;return sum(r);}
    quint32 p;
    if (!after) {p=first();runs[p].left=r;}
    else if (!runs[after].right) {p=after;runs[p].right=r;}
    else {
        p=runs[after].right;
        while (runs[p].left) p=runs[p].left;
        runs[p].left=r;
    }
    runs[r].up=p;
    climb(r);
    while (runs[r].up && runs[r].rank>runs[runs[r].up].rank) rotate(r);
}
quint32 SharedText::first() const {
    auto r=top;
    while (runs[r].left) r=runs[r].left;
    return r;
}
quint32 SharedText::following(quint32 r) const {
    if (runs[r].right) {
        r=runs[r].right;
        while (runs[r].left) r=runs[r].left;
        return r;
    }
    while (runs[r].up && runs[runs[r].up].right==r) r=runs[r].up;
    return runs[r].up;
}
qsizetype SharedText::start(quint32 r) const {
    auto at=runs[runs[r].left].shown;
    for (;runs[r].up;r=runs[r].up) {
        const auto &p=runs[runs[r].up];
        if (p.right==r) at+=p.shown-runs[r].shown;
    }
    return at;
}
quint32 SharedText::find(qsizetype at,quint32 &offset) const {
    for (auto r=top;r;) {
        const auto left=runs[runs[r].left].shown;
        if (at<left) {r=runs[r].left;continue;}
        at-=left;
        if (at<own(r)) {offset=quint32(at);return r;}
        at-=own(r);r=runs[r].right;
    }
    return 0;
}
// The run with this character, which is here.
quint32 SharedText::holder(quint32 author,quint64 number) const {
    return std::prev(index[author].upper_bound(number))->second;
}
// Whether a character directly follows the one before it by the same author.
// Something deleted may lie in between, and could come back there.
bool SharedText::touches(quint32 author,quint64 number) const {
    const auto a=holder(author,number-1),b=holder(author,number);
    return a==b || following(a)==b;
}
quint32 SharedText::split(quint32 r,quint32 offset) {
    auto rest=runs[r];
    rest.number+=offset;rest.clock+=offset;rest.length-=offset;
    rest.parentAuthor=rest.author;rest.parent=rest.number-1;
    if (!rest.gone) rest.at+=offset;
    const auto s=quint32(runs.size());
    runs.push_back(rest);
    runs[r].length=offset;climb(r);
    attach(r,s);
    index[rest.author].emplace(rest.number,s);
    return s;
}

// Among characters that follow the same one, the later comes first. All that
// follows such a one is later still, so whole runs can be passed over.
bool SharedText::newer(quint32 r,quint32 offset,quint32 author,quint64 clock) const {
    const auto theirs=runs[r].clock+offset;
    return theirs!=clock?theirs>clock:ids[runs[r].author]>ids[author];
}
void SharedText::add(Run run,const QString &content,QList<Edit> *edits) {
    quint32 before=0;
    if (run.parentAuthor) {
        before=holder(run.parentAuthor,run.parent);
        const auto after=quint32(run.parent-runs[before].number)+1;
        if (after<runs[before].length && !newer(before,after,run.author,run.clock)) split(before,after);
    }
    for (auto n=before?following(before):first();n && newer(n,0,run.author,run.clock);n=following(n)) before=n;
    qsizetype at;
    if (const auto &b=runs[before];before && b.author==run.author && b.number+b.length==run.number && run.parentAuthor==run.author &&
        run.parent+1==run.number && b.clock+b.length==run.clock && b.gone==run.gone && b.length+quint64(run.length)<=longest &&
        (run.gone || b.at+qsizetype(b.length)==pool.size())) {
        at=start(before)+own(before);
        runs[before].length+=run.length;climb(before);
    } else {
        run.at=pool.size();
        const auto r=quint32(runs.size());
        runs.push_back(run);
        attach(before,r);
        index[run.author].emplace(run.number,r);
        at=start(r);
    }
    if (!run.gone) pool+=content;
    next[run.author]=run.number+run.length;
    clock=std::max(clock,run.clock+run.length-1);
    if (!run.gone && edits) note(*edits,at,0,content);
}
SharedText::Span SharedText::write(quint32 parentAuthor,quint64 parent,const QString &text,QList<Edit> *edits) {
    Run run;
    run.author=me;run.number=next[me];run.clock=clock+1;run.length=quint32(text.size());
    run.parentAuthor=parentAuthor;run.parent=parent;
    add(run,text,edits);
    return {me,run.number,run.length};
}
bool SharedText::remove(Span what,QList<Edit> *edits,QList<Cut> *kept) {
    bool any=false;
    while (what.length) {
        auto r=holder(what.author,what.number);
        const auto skip=quint32(what.number-runs[r].number);
        const auto n=quint32(std::min<quint64>(what.length,runs[r].length-skip));
        if (!runs[r].gone) {
            if (skip) r=split(r,skip);
            if (n<runs[r].length) split(r,n);
            if (kept) kept->append({{what.author,what.number,n},pool.mid(runs[r].at,n)});
            if (edits) note(*edits,start(r),n,{});
            runs[r].gone=true;waste+=n;climb(r);
            any=true;
        }
        what.number+=n;what.length-=n;
    }
    return any;
}
// Deleted text stays in the pool until there is more of it than of the rest.
void SharedText::tidy() {
    if (waste<1<<20 || waste<pool.size()/2) return;
    QString live;live.reserve(size());
    for (auto r=first();r;r=following(r)) if (!runs[r].gone) {
        const auto at=live.size();
        live+=QStringView(pool).mid(runs[r].at,runs[r].length);
        runs[r].at=at;
    }
    pool=std::move(live);waste=0;
}

QString SharedText::text(qsizetype at,qsizetype length) const {
    at=qBound<qsizetype>(0,at,size());length=qBound<qsizetype>(0,length,size()-at);
    QString all;all.reserve(length);
    quint32 offset=0;
    for (auto r=length?find(at,offset):0;r && all.size()<length;r=following(r),offset=0)
        if (!runs[r].gone) all+=QStringView(pool).mid(runs[r].at+offset,std::min<qsizetype>(runs[r].length-offset,length-all.size()));
    return all;
}
SharedText::Id SharedText::before(qsizetype at) const {
    if (at<=0 || !size()) return {};
    quint32 offset=0;
    const auto r=find(std::min(at,size())-1,offset);
    return {ids[runs[r].author],runs[r].number+offset};
}
qsizetype SharedText::place(Id id) const {
    if (!id.author) return 0;
    const auto author=places.value(id.author);
    if (!author || id.number>=next[author]) return -1;
    const auto r=holder(author,id.number);
    return start(r)+(runs[r].gone?0:qsizetype(id.number-runs[r].number)+1);
}

// Changes made here.
void SharedText::replace(qsizetype at,qsizetype removed,const QString &added,bool together) {
    at=qBound<qsizetype>(0,at,size());removed=qBound<qsizetype>(0,removed,size()-at);
    if (!removed && added.isEmpty()) return;
    Step step;
    for (auto left=removed;left>0;) {
        quint32 offset=0;
        const auto r=find(at,offset);
        const auto n=std::min<qsizetype>(left,runs[r].length-offset);
        remove({runs[r].author,runs[r].number+offset,quint64(n)},nullptr,&step.removed);
        left-=n;
    }
    for (const auto &cut:std::as_const(step.removed)) cuts.append(cut.what);
    for (qsizetype i=0;i<added.size();i+=longest) {
        const auto after=before(at+i);
        step.added.append(write(places.value(after.author),after.number,added.mid(i,longest),nullptr));
    }
    // Typing goes together, and so does deleting one character after the other.
    const bool erases=added.isEmpty();
    const bool goesOn=typing && last.isValid() && last.elapsed()<pause && erases==erasing &&
        (erases?at==caret || at+removed==caret:!removed && at==caret);
    if ((together || goesOn) && !past.isEmpty()) {
        auto &whole=past.last();
        for (const auto &span:std::as_const(step.added)) {
            if (!whole.added.isEmpty() && whole.added.last().number+whole.added.last().length==span.number) whole.added.last().length+=span.length;
            else whole.added.append(span);
        }
        for (const auto &cut:std::as_const(step.removed)) {
            auto *l=whole.removed.isEmpty()?nullptr:&whole.removed.last();
            const bool same=goesOn && l && l->what.author==cut.what.author;
            if (same && cut.what.number+cut.what.length==l->what.number && touches(cut.what.author,l->what.number)) {
                l->what.number=cut.what.number;l->what.length+=cut.what.length;l->text.prepend(cut.text);
            } else if (same && l->what.number+l->what.length==cut.what.number && touches(cut.what.author,cut.what.number)) {
                l->what.length+=cut.what.length;l->text+=cut.text;
            } else whole.removed.append(cut);
        }
    } else past.append(std::move(step));
    future.clear();
    caret=at+added.size();erasing=erases;typing=!added.contains('\n');last.start();
    tidy();
}
QList<SharedText::Span> SharedText::current(Span what) const {
    QList<Span> found,open{what};
    while (!open.isEmpty()) {
        auto s=open.takeLast();
        // The entry that begins at or before it, and the one after that.
        auto later=revived.upper_bound({s.author,s.number});
        if (later!=revived.begin()) {
            const auto &[from,to]=*std::prev(later);
            if (from.first==s.author && from.second+to.first>s.number) {
                const auto skip=s.number-from.second,n=std::min(s.length,to.first-skip);
                if (n<s.length) open.append({s.author,s.number+n,s.length-n});
                open.append({me,to.second+skip,n});
                continue;
            }
        }
        auto n=s.length;
        if (later!=revived.end() && later->first.first==s.author) n=std::min(n,later->first.second-s.number);
        if (n<s.length) open.append({s.author,s.number+n,s.length-n});
        found.append({s.author,s.number,n});
    }
    return found;
}
qsizetype SharedText::travel(QList<Step> &from,QList<Step> &to,QList<Edit> &edits) {
    typing=false;
    while (!from.isEmpty()) {
        const auto step=from.takeLast();
        QList<Edit> done; // Apart from what the list already has, which could grow instead.
        Step back;
        for (const auto &span:step.added) for (const auto &part:current(span)) remove(part,&done,&back.removed);
        for (const auto &cut:std::as_const(back.removed)) cuts.append(cut.what);
        for (const auto &cut:step.removed) {
            // Right behind what is left of it.
            const auto span=write(cut.what.author,cut.what.number+cut.what.length-1,cut.text,&done);
            revived[{cut.what.author,cut.what.number}]={cut.what.length,span.number};
            back.added.append(span);
        }
        tidy();
        // Others may have deleted all of it meanwhile. Then the step before counts.
        if (done.isEmpty()) continue;
        to.append(std::move(back));
        edits+=done;
        return done.last().at+done.last().added.size();
    }
    return -1;
}

// What travels.
void SharedText::trim(Run &run,quint64 known) {
    run.number+=known;run.clock+=known;run.length-=quint32(known);
    run.parentAuthor=run.author;run.parent=run.number-1;
    if (!run.gone) run.at+=qsizetype(known);
}
void SharedText::collect(std::vector<Run> &found,const Run &run) {
    if (!found.empty()) {
        auto &b=found.back();
        if (b.author==run.author && b.number+b.length==run.number && run.parentAuthor==run.author && run.parent+1==run.number &&
            b.clock+b.length==run.clock && b.gone==run.gone && (run.gone || b.at+qsizetype(b.length)==run.at) &&
            b.length+quint64(run.length)<=longest) {
            b.length+=run.length;return;
        }
    }
    found.push_back(run);
}
void SharedText::collect(QList<Span> &gone,const Span &span) {
    if (!gone.isEmpty() && gone.last().author==span.author && gone.last().number+gone.last().length==span.number) gone.last().length+=span.length;
    else gone.append(span);
}
QByteArray SharedText::pack(const std::vector<Run> &found,const QList<Span> &gone) const {
    // Authors go in once, and are counted from 1 after that.
    std::vector<quint32> counted(ids.size());
    quint32 count=0;
    QByteArray names,body;
    const auto name=[&](quint32 author)->quint64 {
        if (!counted[author]) {counted[author]=++count;putId(names,ids[author]);}
        return counted[author];
    };
    put(body,found.size());
    for (const auto &run:found) {
        const bool linked=run.parentAuthor==run.author && run.parent+1==run.number;
        put(body,name(run.author)<<2|quint64(linked)<<1|quint64(run.gone));
        put(body,run.number);put(body,run.clock);
        if (!linked) {
            put(body,run.parentAuthor?name(run.parentAuthor):0);
            if (run.parentAuthor) put(body,run.parent);
        }
        put(body,run.length);
        if (run.gone) continue;
        const auto text=QStringView(pool).mid(run.at,run.length);
        // A mark at the start would be taken for one of the encoding, and be left out.
        if (text.isValidUtf16() && text.front()!=QChar(0xfeff)) {
            const auto bytes=text.toUtf8();
            put(body,quint64(bytes.size())<<1);body+=bytes;
        } else {
            // Or half of a character that needs two. UTF-8 has no room for it.
            put(body,quint64(text.size())<<2|1);
            for (const auto c:text) {char two[2];qToLittleEndian(c.unicode(),two);body.append(two,2);}
        }
    }
    put(body,quint64(gone.size()));
    for (const auto &span:gone) {put(body,name(span.author));put(body,span.number);put(body,span.length);}
    QByteArray all(1,format);
    all.reserve(12+names.size()+body.size());
    put(all,count);
    return all+names+body;
}
QByteArray SharedText::take() {
    if (!changed()) return {};
    std::vector<Run> found;
    if (next[me]>told) for (auto it=std::prev(index[me].upper_bound(told));it!=index[me].end();++it) {
        auto run=runs[it->second];
        if (run.number<told) trim(run,told-run.number);
        collect(found,run);
    }
    QList<Span> gone;
    for (auto span:std::as_const(cuts)) {
        // What came and went since then says so itself.
        if (span.author==me) span.length=span.number<told?std::min(span.length,told-span.number):0;
        if (span.length) collect(gone,span);
    }
    told=next[me];cuts.clear();
    return pack(found,gone);
}
QByteArray SharedText::known() const {
    QByteArray b;
    put(b,quint64(std::count_if(next.begin(),next.end(),[](quint64 n){return n>0;})));
    for (quint32 a=1;a<ids.size();++a) if (next[a]) {putId(b,ids[a]);put(b,next[a]);}
    return b;
}
QHash<quint64,quint64> SharedText::reading(const QByteArray &known) {
    QHash<quint64,quint64> all;
    Reader in(known);
    for (auto left=known.isEmpty()?0:in.number();left && in.good;--left) {
        const auto author=in.id(),count=in.number();
        if (in.good) all.insert(author,count);
    }
    return all;
}
quint64 SharedText::ahead(const QByteArray &theirs) const {
    const auto has=reading(theirs).value(ids[me]);
    return next[me]>has?next[me]-has:0;
}
QByteArray SharedText::since(const QByteArray &theirs) const {
    const auto known=reading(theirs);
    std::vector<Run> found;
    QList<Span> gone;
    for (quint32 a=1;a<ids.size();++a) {
        const auto have=known.value(ids[a]);
        for (const auto &entry:index[a]) {
            auto run=runs[entry.second];
            if (run.number<have) {
                const auto part=std::min<quint64>(run.length,have-run.number);
                if (run.gone) collect(gone,{a,run.number,part});
                if (part==run.length) continue;
                trim(run,part);
            }
            collect(found,run);
        }
    }
    // What something follows is always earlier.
    std::sort(found.begin(),found.end(),[this](const Run &a,const Run &b){return a.clock!=b.clock?a.clock<b.clock:ids[a.author]<ids[b.author];});
    return pack(found,gone);
}

// A change from elsewhere.
SharedText::Arrival SharedText::merge(const QByteArray &data,QList<Edit> &edits,bool &applied,Id &lacks) {
    Change change;
    bool waits=false,broken=false;
    applied=false;
    const auto wait=[&](quint64 author,quint64 number){if (!std::exchange(waits,true)) lacks={author,number};};
    std::unordered_map<quint32,quint64> cut; // By author, how much of what is here.
    change.walk(data,[&](Run run,QByteArrayView bytes,bool raw) {
        if (broken) return;
        run.author=enlist(change.authors[run.author]);
        const auto have=next[run.author];
        // Only this copy writes under its own name. And a clock that jumps leaves none for the others.
        if ((run.author==me && run.number+run.length>have) || run.clock>clock+leap) {broken=true;return;}
        if (run.number>have) return wait(ids[run.author],run.number-1);
        quint64 part=0;
        if (run.number<have) {
            part=std::min<quint64>(run.length,have-run.number);
            if (run.gone) applied|=remove({run.author,run.number,part},&edits,nullptr);
            if (part==run.length) return;
        }
        if (part) trim(run,part);
        else if (run.parentAuthor) {
            const auto parent=change.authors[run.parentAuthor];
            run.parentAuthor=places.value(parent);
            if (!run.parentAuthor || run.parent>=next[run.parentAuthor]) return wait(parent,run.parent);
        }
        // Time only moves on, or a character would have no place of its own.
        const auto time=[this](quint32 author,quint64 number){const auto r=holder(author,number);return runs[r].clock+(number-runs[r].number);};
        if ((run.parentAuthor && time(run.parentAuthor,run.parent)>=run.clock) || (run.number && time(run.author,run.number-1)>=run.clock)) {broken=true;return;}
        QString content;
        if (!run.gone) {
            if (raw) {
                content.resize(bytes.size()/2);
                for (qsizetype i=0;i<content.size();++i) content[i]=QChar(qFromLittleEndian<quint16>(bytes.data()+2*i));
            } else content=QString::fromUtf8(bytes);
            // Every copy has to count the same, also if the sender did not.
            content.resize(qsizetype(part)+run.length,QChar(QChar::ReplacementCharacter));
            content.remove(0,qsizetype(part));
            tame(content);
        }
        add(run,content,&edits);applied=true;
    },[&](Span span) {
        if (broken) return;
        const auto author=change.authors[span.author];
        span.author=places.value(author);
        const auto have=span.author?next[span.author]:0;
        if (span.number+span.length>have) {wait(author,std::max<quint64>(span.number,have));span.length=span.number<have?have-span.number:0;}
        if (!span.length) return;
        // Nobody deletes a character twice, but going over all of them again and again takes its time.
        if ((cut[span.author]+=span.length)>have) {broken=true;return;}
        applied|=remove(span,&edits,nullptr);
    });
    return broken?Arrival::Broken:waits?Arrival::Early:applied?Arrival::Applied:Arrival::Known;
}
QList<quint64> SharedText::authors(const QByteArray &data) const {
    QList<quint64> all;
    Change change;
    if (!change.walk(data,[&](const Run &run,QByteArrayView,bool) {
        const auto author=change.authors[run.author];
        const auto here=places.value(author);
        if (run.number+run.length>(here?next[here]:0) && !all.contains(author)) all.append(author);
    },[](const Span &){})) return {};
    return all;
}
bool SharedText::knows(const QByteArray &data) const {
    Change change;
    bool all=true;
    std::unordered_map<quint32,quint64> cut;
    const auto gone=[&](quint32 author,quint64 number,quint64 length){
        if ((cut[author]+=length)>next[author]) {all=false;return;}
        while (all && length) {
            const auto &run=runs[holder(author,number)];
            const auto n=std::min<quint64>(length,run.length-(number-run.number));
            all=run.gone;number+=n;length-=n;
        }
    };
    const bool good=change.walk(data,[&](const Run &run,QByteArrayView,bool) {
        const auto author=all?places.value(change.authors[run.author]):0;
        if (!author || run.number+run.length>next[author]) {all=false;return;}
        if (run.gone) gone(author,run.number,run.length);
    },[&](const Span &span) {
        const auto author=all?places.value(change.authors[span.author]):0;
        if (!author || span.number+span.length>next[author]) {all=false;return;}
        gone(author,span.number,span.length);
    });
    return good && all;
}
QByteArray SharedText::fingerprint() const {
    std::vector<std::pair<quint64,quint64>> has;
    for (quint32 a=1;a<ids.size();++a) if (next[a]) has.emplace_back(ids[a],next[a]);
    std::sort(has.begin(),has.end());
    QCryptographicHash known(QCryptographicHash::Sha1),says(QCryptographicHash::Sha1);
    for (const auto &[author,count]:has) {
        char b[16];qToLittleEndian(author,b);qToLittleEndian(count,b+8);
        known.addData(QByteArrayView(b,16));
    }
    for (auto r=first();r;r=following(r)) if (!runs[r].gone) says.addData(QByteArrayView(reinterpret_cast<const char *>(pool.utf16()+runs[r].at),qsizetype(runs[r].length)*2));
    return known.result().left(8)+says.result().left(8);
}
SharedText::Arrival SharedText::apply(const QByteArray &data,QList<Edit> &edits) {
    if (Change change;!change.walk(data,[](const Run &,QByteArrayView,bool){},[](const Span &){})) return Arrival::Broken;
    QList<Edit> done;
    bool news=false;
    Id lacks;
    auto result=merge(data,done,news,lacks);
    if (result==Arrival::Early) {
        // It can come round again while it waits, and is nothing new then.
        if (std::any_of(early.begin(),early.end(),[&](const Waiting &w){return w.change==data;})) result=Arrival::Known;
        else if (early.size()<patience && held+data.size()<=room) {early.append({data,lacks});held+=data.size();}
        else result=Arrival::Broken; // What is lost here would be missing for good, so nobody goes on as if nothing had happened.
    }
    // Others may have waited for this one, or for a part of it.
    while (std::exchange(news,false)) for (qsizetype i=early.size();i-->0;) {
        const auto author=places.value(early[i].until.author);
        if (!author || next[author]<=early[i].until.number) continue;
        bool more=false;
        if (merge(early[i].change,done,more,early[i].until)!=Arrival::Early) {held-=early[i].change.size();early.removeAt(i);}
        news|=more;
    }
    for (const auto &e:std::as_const(done)) if (e.at<caret) caret+=e.added.size()-std::min(e.removed,caret-e.at);
    edits+=done;
    tidy();
    return result;
}
}
