// Text that several people change at once: copies that know the same changes
// are equal, whatever order these came in, and undo takes back only what was
// changed in that copy. See src/sharedtext.h. A number repeats one round.
#include "sharedtext.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <memory>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
namespace {
// A copy, what a window beside it shows, and what is on its way to it.
struct Copy {
    SharedText text;
    QString shown;
    QList<QList<QByteArray>> coming; // From each of the others, in order.
    void follow(const QList<SharedText::Edit> &edits) {
        for (const auto &e:edits) {
            check(e.at>=0 && e.removed>=0 && e.at+e.removed<=shown.size(),"A step is outside of the text");
            shown.replace(e.at,e.removed,e.added);
        }
        check(shown==text.text(),"The steps do not lead to the text");
    }
};
QString words(QRandomGenerator &r) {
    static const QStringList some{"a","b","if (x) ","\n","    ","return 1;\n","Grüße","नमस्ते","👩‍💻","\t","}","long enough to be cut in the middle ",
                                  QString(QChar(0xd83d))};
    QString s;
    for (int i=r.bounded(1,4);i--;) s+=some[r.bounded(some.size())];
    return s;
}
void change(Copy &c,QRandomGenerator &r) {
    const auto size=c.shown.size();
    const int what=r.bounded(100);
    QList<SharedText::Edit> edits;
    if (what<12) {c.text.undo(edits);return c.follow(edits);}
    if (what<20) {c.text.redo(edits);return c.follow(edits);}
    if (what<25) return c.text.endStep();
    const auto at=r.bounded(size+1);
    const auto removed=what<60?0:r.bounded(std::min<qsizetype>(size-at,what<95?6:200)+1);
    const auto added=what>=60 && what<80?QString():words(r);
    c.text.replace(at,removed,added,what%7==0);
    c.follow({{at,removed,added}});
}
void round(quint32 seed,int people,int steps,bool ordered) {
    QRandomGenerator r(seed);
    std::vector<std::unique_ptr<Copy>> all;
    for (int i=0;i<people;++i) {all.push_back(std::make_unique<Copy>());all.back()->coming.resize(people);}
    int early=0;
    const auto deliver=[&](Copy &c) {
        auto &from=c.coming[r.bounded(people)];
        if (from.isEmpty()) return;
        const auto next=from.takeAt(ordered?0:r.bounded(from.size()));
        QList<SharedText::Edit> edits;
        const auto result=c.text.apply(next,edits);
        check(result!=SharedText::Arrival::Broken,"A change of an honest copy was refused");
        early+=result==SharedText::Arrival::Early;
        c.follow(edits);
        if (r.bounded(9)==0) {edits.clear();check(c.text.apply(next,edits)!=SharedText::Arrival::Applied && edits.isEmpty(),"The same change counted twice");}
    };
    const auto send=[&](int i) {
        const auto news=all[i]->text.take();
        if (news.isEmpty()) return;
        check(!all[i]->text.changed() && all[i]->text.take().isEmpty(),"A change was given out twice");
        for (int k=0;k<people;++k) if (k!=i) all[k]->coming[i].append(news);
    };
    for (int n=0;n<steps;++n) {
        const int i=r.bounded(people);
        change(*all[i],r);
        if (r.bounded(3)==0) send(i);
        for (int k=r.bounded(4);k--;) deliver(*all[r.bounded(people)]);
        // A place in the text finds its way back.
        auto &c=*all[i];
        const auto at=r.bounded(c.shown.size()+1);
        check(c.text.place(c.text.before(at))==at,"A place moved by itself");
        check(c.text.text(at,7)==c.shown.mid(at,7),"A part of the text is wrong");
    }
    for (int i=0;i<people;++i) send(i);
    for (auto &c:all) for (bool more=true;more;) {
        more=false;
        for (const auto &from:c->coming) more|=!from.isEmpty();
        deliver(*c);
    }
    for (auto &c:all) check(c->text.text()==all[0]->text.text(),"Copies differ");
    // Someone new, and someone who missed a part.
    Copy late;
    QList<SharedText::Edit> edits;
    check(late.text.apply(all[1]->text.everything(),edits)!=SharedText::Arrival::Early,"A whole text is not whole");
    late.follow(edits);
    check(late.shown==all[0]->shown,"A new copy differs");
    check(late.text.since(all[0]->text.known())==late.text.since(late.text.known()),"Both know the same, but not by their own account");
    for (int n=0;n<20;++n) {change(late,r);change(*all[0],r);}
    const auto theirs=late.text.known(),ours=all[0]->text.known();
    edits.clear();all[0]->text.apply(late.text.since(ours),edits);all[0]->follow(edits);
    edits.clear();late.text.apply(all[0]->text.since(theirs),edits);late.follow(edits);
    check(late.shown==all[0]->shown,"Two copies that met again differ");
    if (!ordered && people>2 && steps>200) check(early>0,"No change ever came too early, so this round tests nothing");
}
// One person alone: back to the start and forward again.
void history(quint32 seed) {
    QRandomGenerator r(seed);
    Copy c;
    QList<SharedText::Edit> edits;
    c.text.replace(0,0,"The first line\nand the second one.\n");c.text.endStep();
    c.shown=c.text.text();
    const auto begin=c.shown;
    const auto start=[&]{edits.clear();while (c.text.text()!=begin) {check(c.text.undo(edits)>=0,"Undo ran out before the start");}c.follow(edits);};
    for (int n=0;n<120;++n) {
        const auto at=r.bounded(c.shown.size()+1),removed=r.bounded(std::min<qsizetype>(c.shown.size()-at,9)+1);
        const auto added=r.bounded(3)?words(r):QString();
        c.text.replace(at,removed,added);
        c.follow({{at,removed,added}});
        if (r.bounded(3)==0) c.text.endStep();
    }
    const auto end=c.shown;
    for (int turn=0;turn<3;++turn) {
        start();
        edits.clear();while (c.text.redo(edits)>=0) {}
        c.follow(edits);
        check(c.shown==end,"Redo does not lead to where undo began");
    }
}
void typing() {
    // What is typed or deleted in one go is one step.
    SharedText t;
    QList<SharedText::Edit> edits;
    for (const auto c:QString("hello")) t.replace(t.size(),0,c);
    check(t.pieces()==1,"Typing in a row makes several runs");
    for (int i=0;i<3;++i) t.replace(t.size()-1,1,{});
    check(t.text()=="he","Deleting is wrong");
    check(t.undo(edits)==5 && t.text()=="hello","Three deleted characters are not one step");
    t.undo(edits);
    check(t.text().isEmpty() && !t.canUndo(),"Five typed characters are not one step");
    t.redo(edits);
    check(t.text()=="hello" && t.canRedo(),"Redo of typing is wrong");
    // Undo leaves alone what others wrote, also in the middle of it.
    SharedText a,b;
    a.replace(0,0,"one three");
    b.apply(a.take(),edits);
    b.replace(4,0,"two ");
    a.apply(b.take(),edits);
    check(a.text()=="one two three" && a.canUndo(),"Two authors do not fit together");
    a.undo(edits);
    check(a.text()=="two ","Undo took what someone else wrote");
    b.apply(a.take(),edits);
    b.undo(edits);
    check(b.text().isEmpty(),"The other side cannot take back its own part");
    // Two people type at the same place. Neither text ends up inside the other.
    SharedText c,d;
    c.replace(0,0,"[]");d.apply(c.take(),edits);
    for (const auto x:QString("AAAA")) c.replace(1+c.text().count('A'),0,x);
    for (const auto x:QString("BBBB")) d.replace(1+d.text().count('B'),0,x);
    const auto fromC=c.take(),fromD=d.take();
    c.apply(fromD,edits);d.apply(fromC,edits);
    check(c.text()==d.text() && (c.text()=="[AAAABBBB]" || c.text()=="[BBBBAAAA]"),"Two people who type at once mix their words");
    check(SharedText::plain(QString("a\r\nb\rc")+QChar(0x2029)+"d")=="a\nb\nc\nd","Line ends differ");
}
void broken(quint32 seed) {
    // Whatever arrives, it is refused or it is text. Nothing else happens.
    QRandomGenerator r(seed);
    SharedText from;
    QList<SharedText::Edit> edits;
    for (int i=0;i<40;++i) {const auto at=r.bounded(from.size()+1);from.replace(at,r.bounded(std::min<qsizetype>(from.size()-at,5)+1),words(r));}
    const auto good=from.everything();
    for (int n=0;n<3000;++n) {
        auto bad=good;
        for (int k=r.bounded(1,5);k--;) bad[r.bounded(bad.size())]=char(r.bounded(256));
        if (r.bounded(4)==0) bad.truncate(r.bounded(bad.size()));
        Copy to;
        edits.clear();
        if (r.bounded(2)) {to.text.apply(good,edits);to.follow(edits);edits.clear();}
        to.text.apply(bad,edits);
        to.follow(edits);
        to.text.replace(0,0,"still works");
        check(to.text.text().startsWith("still works"),"A broken change broke the text");
        to.text.since(bad);
    }
}
void large() {
    // Five megabytes in one go, and then a long day of work.
    QElapsedTimer clock;clock.start();
    QRandomGenerator r(7);
    QString line="    for (int i = 0; i < count; ++i) total += values[i]; // and so on\n";
    SharedText a,b;
    QList<SharedText::Edit> edits;
    a.replace(0,0,line.repeated(5*1024*1024/line.size()));
    b.apply(a.take(),edits);
    const auto paste=clock.restart();
    for (int i=0;i<100000;++i) {
        a.replace(r.bounded(a.size()),i%3?0:4,i%3?"word ":QString());
        if (i%10==9) {edits.clear();b.apply(a.take(),edits);}
    }
    const auto work=clock.restart();
    check(a.text()==b.text(),"Large copies differ");
    const auto all=a.everything();
    const auto save=clock.restart();
    SharedText c;
    edits.clear();c.apply(all,edits);
    const auto load=clock.restart();
    check(c.text()==a.text(),"A large text did not survive");
    qInfo().noquote()<<QString("5 MB: paste %1 ms, 100000 changes on both sides %2 ms, save %3 ms (%4 kB), open %5 ms, %6 pieces")
        .arg(paste).arg(work).arg(save).arg(all.size()/1024).arg(load).arg(c.pieces());
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    quint32 seed=0;
    try {
        if (argc>1) {
            seed=QString(argv[1]).toUInt();
            round(seed,4,600,seed%2);history(seed);broken(seed);
            return 0;
        }
        typing();
        for (seed=1;seed<=60;++seed) {
            round(seed,2+seed%4,seed%5?300:1500,seed%2);
            history(seed);
        }
        for (seed=1;seed<=4;++seed) broken(seed);
        large();
        qInfo()<<"Shared text passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what()<<QString("(round %1)").arg(seed);
        return 1;
    }
}
