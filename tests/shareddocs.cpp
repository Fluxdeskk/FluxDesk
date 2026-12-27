// Documents that several FluxDesks share: every copy ends up the same however
// the messages cross, only those who may write do, and what was open together
// goes on after a lost connection, with the same people and nobody else.
#include "docrogue.h"
#include "docwire.h"
namespace {
void type(Mirror &m,int times=1) {
    static const QStringList words{"x","int ","\n","return;","  ","ü","👍","// note\n"};
    for (int i=0;i<times;++i) {
        const auto at=dice.bounded(m.shown.size()+1);
        m.type(at,dice.bounded(3)?0:dice.bounded(std::min<qsizetype>(m.shown.size()-at,5)+1),dice.bounded(4)?words[dice.bounded(words.size())]:QString());
    }
}
void same(const QList<Mirror *> &all,const char *reason) {for (auto *m:all) check(m->doc && m->shown==all[0]->shown && m->doc->text()==m->shown,reason);}

void together() {
    // A viewer begins, the host has it at once, and so does everyone who is or comes there.
    Someone host("Host"),anna("Anna"),ben("Ben"),cleo("Cleo");
    Joined a(host,anna),b(host,ben);
    calm();
    check(a->toHost.ready() && a->toViewer.ready() && b->toHost.ready(),"Nobody said hello");
    auto *doc=anna.docs->create("main.py","print('hello')\n");
    anna.docs->share(doc,&a->toHost,true);
    calm();
    check(host.arrived==QList{doc->id} && ben.arrived==QList{doc->id},"The document did not arrive everywhere");
    check(anna.arrived.isEmpty(),"The one who shares it hears of it as news");
    Mirror ma(doc),mh(host.doc(doc->id)),mb(ben.doc(doc->id));
    check(mh.shown=="print('hello')\n" && mb.shown==mh.shown && mb.doc->title()=="main.py","The text or its name is missing");
    check(!mh.doc->mine() && mh.doc->owner()=="Anna" && mb.doc->owner()=="Anna" && mb.doc->editable(),"The owner is wrong");
    check(host.docs->freshCount()==0 && host.docs->entries().value(0).from=="Anna","The list does not say whose it is");
    for (int i=0;i<60;++i) {type(ma);type(mh);type(mb);scatter(dice.bounded(20));}
    calm();same({&ma,&mh,&mb},"Three people who type at once end up with different texts");
    // Someone who comes later.
    Joined c(host,cleo);
    calm();
    check(cleo.arrived==QList{doc->id},"Whoever comes later does not get it");
    Mirror mc(cleo.doc(doc->id));
    for (int i=0;i<30;++i) {type(ma);type(mc);type(mb);scatter(dice.bounded(20));}
    calm();same({&ma,&mh,&mb,&mc},"Four people end up with different texts");
    // Everyone sees everyone, with a cursor and a color of their own.
    for (auto *m:{&ma,&mh,&mb,&mc}) {
        const auto people=m->doc->people();
        check(people.size()==4 && people[0].me,"Someone is missing in the list of people");
        QSet<int> colors;QStringList names;
        for (const auto &p:people) {colors.insert(p.color);names.append(p.name);check(p.looks && p.edits && (p.me || p.head>=0),"Someone has no cursor");check(p.owner==(p.name=="Anna"),"Someone else is the owner");}
        names.sort();
        check(colors.size()==4 && names==QStringList({"Anna","Ben","Cleo","Host"}),"Names or colors are wrong");
    }
    mb.doc->place(3,1);calm();
    for (const auto &p:mc.doc->people()) if (p.name=="Ben") check(p.head==3 && p.tail==1,"A cursor is somewhere else");
    // Name, language and indentation are the same for all.
    mc.doc->setTitle("  tool.rs ");mb.doc->setLanguage("rust");mh.doc->setIndent(2,true);calm();
    for (auto *m:{&ma,&mh,&mb,&mc}) check(m->doc->title()=="tool.rs" && m->doc->language()=="rust" && m->doc->indent()==2 && m->doc->tabs(),"A setting did not reach everyone");
    // Undo of one's own part only.
    const auto before=ma.shown;
    ma.doc->endStep();ma.type(0,0,"AAA");calm();mb.doc->endStep();mb.type(0,0,"BBB");calm();
    ma.doc->undo();calm();
    check(ma.shown=="BBB"+before,"Undo took something else");same({&ma,&mh,&mb,&mc},"Undo did not reach everyone");
    // Ben goes. The others go on.
    host.docs->share(mh.doc,nullptr,true);
    mb.doc->look(false);
    ben.docs->share(mb.doc,&b->toHost,false);calm();
    check(ma.doc->people().size()==3 && !ben.doc(doc->id)->live(),"Someone who left is still in the list");
    ma.type(0,0,"later ");calm();
    check(mc.shown.startsWith("later ") && !mb.shown.startsWith("later "),"The document goes on in the wrong place");
    // Anna stops it for everyone. Each keeps what there was.
    anna.docs->share(doc,&a->toHost,false);calm();
    check(!mh.doc->live() && !mc.doc->live() && !doc->live() && mc.shown==ma.shown,"The owner cannot end it");
}
void rules() {
    Someone host("Host"),anna("Anna"),ben("Ben"),cleo("Cleo");
    Joined a(host,anna),b(host,ben),c(host,cleo);
    calm();
    auto *doc=anna.docs->create({},"one\ntwo\nthree\n");
    anna.docs->share(doc,&a->toHost,true);calm();
    Mirror ma(doc),mh(host.doc(doc->id)),mb(ben.doc(doc->id)),mc(cleo.doc(doc->id));
    mb.doc->setEveryoneEdits(false);
    check(mb.doc->everyoneEdits(),"Someone else locked it");
    // Ben types while Anna turns it to view only. Whatever arrives first, all agree in the end.
    for (int turn=0;turn<12;++turn) {
        ma.doc->setEveryoneEdits(true);calm();
        for (int i=0;i<6;++i) {type(mb);type(mc);type(mh);scatter(dice.bounded(8));}
        ma.doc->setEveryoneEdits(false);
        for (int i=0;i<6;++i) {type(mb);type(mc);type(mh);type(ma);scatter(dice.bounded(8));}
        calm(9); // Longer than between two refusals.
        same({&ma,&mh,&mb,&mc},"Turning it to view only leaves different texts");
        for (auto *m:{&mh,&mb,&mc}) check(!m->doc->editable() && !m->doc->everyoneEdits(),"Someone may still write");
    }
    check(ma.doc->editable() && ma.refused==0,"The owner is locked out");
    // Only looking also means the name and the rest stay as they are.
    mb.doc->setTitle("mine now");calm();
    check(ma.doc->title()!="mine now" && mb.doc->title()==ma.doc->title(),"Someone who may only look renamed it");
    // One of them may.
    quint64 id=0;
    for (const auto &p:ma.doc->people()) if (p.name=="Cleo") id=p.id;
    ma.doc->setEdits(id,true);calm();
    check(mc.doc->editable() && !mb.doc->editable() && !mh.doc->editable(),"The wrong person may write");
    type(mc,10);type(ma,10);calm();same({&ma,&mh,&mb,&mc},"The one who may write is not heard");
    for (const auto &p:mb.doc->people()) check(p.edits==(p.name=="Cleo" || p.name=="Anna"),"The list says something else about who may write");
    ma.doc->setEdits(id,false);calm();
    check(!mc.doc->editable(),"The permission stays after it was taken back");
    // Anyone may take a copy, and that is theirs.
    auto *copy=ben.docs->duplicate(mb.doc);
    check(copy->mine() && copy->editable() && copy->text()==mb.shown && copy->id!=doc->id,"A copy is not a copy");
}
void apart() {
    Someone host("Host"),anna("Anna"),ben("Ben");
    QByteArray id;
    {
        Joined a(host,anna);calm();
        auto *doc=host.docs->create("notes","start\n");id=doc->id;
        host.docs->share(doc,nullptr,true);calm();
        check(anna.arrived.size()==1,"The host cannot share");
    }
    // The connection is gone. Both go on alone.
    {
        Mirror mh(host.doc(id)),ma(anna.doc(id));
        check(!mh.doc->live() && !ma.doc->live() && mh.doc->awaited()==QStringList{"Anna"} && ma.doc->awaited()==QStringList{"Host"},"Nobody waits for the other");
        type(mh,20);type(ma,20);calm();
        check(mh.shown!=ma.shown,"This test tests nothing");
        // Someone else connects, and gets nothing of it.
        {Joined b(host,ben);calm();check(ben.arrived.isEmpty() && ben.docs->entries().isEmpty() && !mh.doc->live(),"A stranger got a document of someone else");}
        // Anna again: it goes on by itself, with what both wrote.
        Joined a(host,anna);calm();
        check(mh.doc->live() && ma.doc->live() && anna.arrived.size()==1,"It does not go on by itself");
        same({&mh,&ma},"What was written apart does not come together");
        type(mh,5);type(ma,5);calm();same({&mh,&ma},"It goes on, but not together");
    }
    host.docs->saveAll();anna.docs->saveAll();
    // Both computers restart in between.
    host.docs.reset();anna.docs.reset();host.start();anna.start();
    check(host.docs->entries().size()==1 && host.docs->entries()[0].title=="notes" && anna.docs->entries().value(0).from=="Host","The list is empty after a restart");
    {
        Joined a(host,anna);calm();
        Mirror mh(host.doc(id)),ma(anna.doc(id));
        check(mh.doc->live() && ma.doc->live() && mh.doc->mine() && !ma.doc->mine(),"It does not go on after a restart");
        type(mh,9);type(ma,9);calm();same({&mh,&ma},"It goes on after a restart, but not together");
        // The owner is known by proof, and nobody else can say so.
        mh.doc->setEveryoneEdits(false);calm();
        check(!ma.doc->editable(),"The owner is not known anymore after a restart");
        mh.doc->setEveryoneEdits(true);
        host.docs->share(mh.doc,nullptr,false);calm();
    }
    {
        Joined a(host,anna);calm();
        check(!host.doc(id)->live() && host.doc(id)->awaited().isEmpty(),"It came back although it was ended");
    }
    // Deleted here, and still there.
    host.docs->remove(id);calm();
    check(host.docs->entries().isEmpty() && !QFile::exists(host.docs->path(id)) && anna.docs->entries().size()==1,"Deleting is wrong");
    // Nothing is kept of one that nobody did anything with.
    auto *empty=anna.docs->create();const auto unused=empty->id;
    empty->look(true);calm();empty->look(false);anna.docs->saveAll();calm();
    for (QElapsedTimer t;!t.isValid() || t.elapsed()<500;) {if (!t.isValid()) t.start();QCoreApplication::processEvents();QThread::msleep(5);}
    check(anna.docs->entries().size()==1 && !QFile::exists(anna.docs->path(unused)),"An empty new document is kept");
}
// People in a chain, in a star and in a circle, whose connections come and go
// while they write. Everyone passes the document on to whoever they are with.
void chaos(quint32 seed) {
    dice.seed(seed);
    const QList<std::pair<int,int>> tree{{0,1},{0,2},{1,3},{4,2}},circle{{0,1},{1,2},{2,0},{2,3}};
    const auto &edges=seed%2?tree:circle;
    std::vector<std::unique_ptr<Someone>> all;
    for (int i=0;i<(seed%2?5:4);++i) all.push_back(std::make_unique<Someone>(QString("Person %1").arg(i)));
    std::vector<std::unique_ptr<Joined>> open(size_t(edges.size()));
    const auto join=[&](int e){open[size_t(e)]=std::make_unique<Joined>(*all[size_t(edges[e].first)],*all[size_t(edges[e].second)]);};
    for (int e=0;e<edges.size();++e) join(e);
    calm();
    const auto id=all[1]->docs->create("chaos","one two three\n")->id;
    std::map<int,std::unique_ptr<Mirror>> shown;
    shown[1]=std::make_unique<Mirror>(all[1]->doc(id));
    const auto pass=[&]{
        for (int i=0;i<int(all.size());++i) {
            auto *doc=all[size_t(i)]->docs->open(id);
            if (!doc) continue;
            if (!shown.count(i)) shown[i]=std::make_unique<Mirror>(doc);
            for (int e=0;e<edges.size();++e) if (open[size_t(e)]) {
                if (edges[e].first==i) all[size_t(i)]->docs->share(doc,&(*open[size_t(e)])->toViewer,true);
                if (edges[e].second==i) all[size_t(i)]->docs->share(doc,&(*open[size_t(e)])->toHost,true);
            }
        }
    };
    for (int i=0;i<5;++i) {pass();calm(1);}
    check(shown.size()==all.size(),"It did not get to everyone");
    // In some rounds the owner changes who may write, over and over.
    auto *owners=all[1]->doc(id);
    const auto rule=[&]{
        if (dice.bounded(3)==0) return owners->setEveryoneEdits(dice.bounded(2));
        const auto people=owners->people();
        owners->setEdits(people[dice.bounded(people.size())].id,dice.bounded(2));
    };
    for (int n=0;n<250;++n) {
        type(*shown[dice.bounded(int(all.size()))]);
        scatter(dice.bounded(12));
        if (seed%3==0 && n%11==10) rule();
        if (n%17==16) {const int e=dice.bounded(int(edges.size()));if (open[size_t(e)]) open[size_t(e)].reset();else join(e);}
        if (n%40==39) pass();
    }
    for (int e=0;e<edges.size();++e) if (!open[size_t(e)]) join(e);
    for (int i=0;i<4;++i) {calm(1);pass();}
    // What someone may not write is taken back every quarter of a second at most, and what is left of a difference after some seconds.
    const auto settle=[&]{
        QElapsedTimer clock;clock.start();
        do calm(seed%3?3:10);while (clock.elapsed()<14000 && std::any_of(shown.begin(),shown.end(),[&](const auto &m){return m.second->shown!=shown[0]->shown;}));
    };
    settle();
    for (auto &m:shown) check(m.second->shown==shown[0]->shown && m.second->doc->text()==m.second->shown,"After all that, texts differ");
    for (auto &m:shown) {
        QStringList names;
        for (const auto &p:m.second->doc->people()) names.append(p.name);
        names.sort();
        check(names.size()==int(all.size()) && QSet<QString>(names.begin(),names.end()).size()==names.size(),"After all that, someone is missing or there twice");
    }
    // Whoever may write by what they see does, and it stays.
    std::map<int,int> before;
    for (auto &m:shown) before[m.first]=m.second->refused;
    for (auto &m:shown) if (m.second->doc->editable()) m.second->type(0,0,QString("[%1]").arg(m.first));
    settle();
    for (auto &m:shown) {
        check(m.second->refused==before[m.first],"Someone may write by what they see, and then may not");
        check(m.second->shown==shown[0]->shown,"What someone wrote in the end is not everywhere");
        if (m.second->doc->editable()) check(shown[0]->shown.contains(QString("[%1]").arg(m.first)),"What someone wrote in the end is lost");
    }
    shown.clear();
    open.clear();
}
// What someone's copy says that it should not, or nothing.
QString wrong(std::vector<std::unique_ptr<Someone>> &all,int owner,const QByteArray &id) {
    QStringList found;
    const auto *best=all[size_t(owner)]->doc(id);
    for (auto &one:all) {
        const auto *doc=one->docs->open(id);
        const auto say=[&](const QString &what){found.append(one->name+' '+what);};
        if (!doc) {say("has no document");continue;}
        if (!doc->live()) say("is alone");
        if (doc->loading()) say("still waits for the text");
        if (doc->text()!=best->text()) say(doc->editable()?"has another text":"has another text and only looks");
        if (doc->title()!=best->title()) say("has another title");
        if (doc->everyoneEdits()!=best->everyoneEdits()) say("has other rules");
        QStringList names;
        int owners=0;
        for (const auto &p:doc->people()) {names.append(p.name);owners+=p.owner;}
        names.sort();
        if (names.size()!=qsizetype(all.size()) || QSet<QString>(names.begin(),names.end()).size()!=names.size() || owners!=1) say("sees "+names.join('+')+QString(" with %1 owners").arg(owners));
    }
    return found.join("; ");
}
// People who connect in any direction, some of them twice, with a document that
// may begin empty, is deleted by some, and is open in programs that restart.
void trees(quint32 seed) {
    dice.seed(seed*7919);
    const int count=(seed<10000?3:6)+dice.bounded(3),owner=dice.bounded(count); // Larger groups from round 10000 on.
    const bool star=seed%2,rules=dice.bounded(2),deletes=dice.bounded(3)==0,restarts=dice.bounded(3)==0,twice=dice.bounded(2);
    struct Edge {int host,viewer;std::unique_ptr<Joined> line;};
    std::vector<std::unique_ptr<Someone>> all;
    for (int i=0;i<count;++i) all.push_back(std::make_unique<Someone>(QString("P%1").arg(i)));
    std::vector<Edge> edges;
    std::map<int,std::unique_ptr<Mirror>> shown;
    const auto id=all[size_t(owner)]->docs->create("trees",dice.bounded(2)?QString("one two three\n"):QString())->id;
    const auto look=[&]{for (int i=0;i<count;++i) if (auto *doc=all[size_t(i)]->docs->open(id);doc && (!shown.count(i) || !shown[i]->doc)) shown[i]=std::make_unique<Mirror>(doc);};
    const auto joined=[&](int a,int b){return int(std::count_if(edges.begin(),edges.end(),[&](const Edge &e){return (e.host==a && e.viewer==b) || (e.host==b && e.viewer==a);}));};
    const auto join=[&](int a,int b){edges.push_back({a,b,std::make_unique<Joined>(*all[size_t(a)],*all[size_t(b)])});};
    const auto either=[&](int a,int b){if (dice.bounded(2)) join(a,b);else join(b,a);};
    const auto pass=[&](Edge &e){
        for (auto [i,line]:{std::pair(e.host,&(*e.line)->toViewer),std::pair(e.viewer,&(*e.line)->toHost)})
            if (auto *doc=all[size_t(i)]->docs->open(id)) all[size_t(i)]->docs->share(doc,line,true);
    };
    look();
    for (int step=0;step<220;++step) {
        look();
        type(*std::next(shown.begin(),dice.bounded(int(shown.size())))->second);
        scatter(dice.bounded(14));
        if (step%6==0) {
            const int a=dice.bounded(count),b=dice.bounded(count);
            if (a!=b && joined(a,b)<(twice?2:1) && int(edges.size())<count+2) join(a,b);
            else if (!edges.empty()) edges.erase(edges.begin()+dice.bounded(int(edges.size())));
        }
        if (step%4==1 && !edges.empty()) pass(edges[size_t(dice.bounded(int(edges.size())))]);
        if (rules && step%9==8) {
            auto *doc=all[size_t(owner)]->doc(id);
            const auto people=doc->people();
            if (dice.bounded(3)==0) doc->setEveryoneEdits(dice.bounded(2));else doc->setEdits(people[dice.bounded(people.size())].id,dice.bounded(2));
        }
        const int one=dice.bounded(count);
        if (deletes && step%50==49 && one!=owner) {shown.erase(one);all[size_t(one)]->docs->remove(id);}
        if (restarts && step%60==59) {
            std::erase_if(edges,[&](const Edge &e){return e.host==one || e.viewer==one;});
            shown.erase(one);all[size_t(one)]->docs->saveAll();all[size_t(one)]->docs.reset();all[size_t(one)]->start();
        }
    }
    // In the end everyone is connected, with the owner or in some tree. There may be more connections than that.
    if (dice.bounded(2)) edges.clear();
    calm(1);
    for (int i=0;i<count;++i) {
        const int with=star?owner:i?dice.bounded(i):i;
        if (i!=with && !joined(i,with)) either(i,with);
    }
    const auto settle=[&]{
        for (int i=0;i<5;++i) {calm(1);for (auto &e:edges) pass(e);look();}
        // Differences heal within some seconds.
        QElapsedTimer clock;clock.start();
        do calm(rules?10:3);while (!wrong(all,owner,id).isEmpty() && clock.elapsed()<14000);
        look();
    };
    settle();
    QStringList how;
    for (const auto &e:edges) how.append(QString("%1>%2").arg(e.host).arg(e.viewer));
    if (auto bad=wrong(all,owner,id);!bad.isEmpty()) throw std::runtime_error(QString("After all that: %1 [owner P%2, host>viewer %3%4]").arg(bad).arg(owner).arg(how.join(' '),rules?", rules":"").toStdString());
    // Whoever may write by what they see does, and it stays.
    std::map<int,int> before;
    QStringList wrote;
    for (auto &m:shown) before[m.first]=m.second->refused;
    for (auto &m:shown) if (m.second->doc->editable()) {wrote.append(QString("[%1]").arg(m.first));m.second->type(0,0,wrote.last());}
    settle();
    const auto text=all[size_t(owner)]->doc(id)->text();
    QString bad=wrong(all,owner,id);
    for (auto &m:shown) if (m.second->refused!=before[m.first]) bad+=QString(" P%1 may write by what they see and may not.").arg(m.first);
    for (const auto &w:std::as_const(wrote)) if (!text.contains(w)) bad+=" What "+w+" wrote is lost.";
    if (!bad.isEmpty()) throw std::runtime_error(QString("After writing once more: %1 [owner P%2, host>viewer %3%4]").arg(bad).arg(owner).arg(how.join(' '),rules?", rules":"").toStdString());
    shown.clear();edges.clear();
}
void large() {
    // Five megabytes, while another document stays quick.
    Someone host("Host"),anna("Anna");
    Joined a(host,anna);calm();
    QByteArray noise;
    for (int i=0;i<5*1024*1024;++i) noise.append(char(' '+dice.bounded(90)));
    auto *big=anna.docs->create("big",QString::fromLatin1(noise)),*small=anna.docs->create("small","x");
    QElapsedTimer clock;clock.start();
    anna.docs->share(big,&a->toHost,true);anna.docs->share(small,&a->toHost,true);
    int steps=0;
    while (!host.docs->open(small->id) || host.docs->open(small->id)->loading()) {check(a->step(),"The small one never comes");++steps;}
    check(!host.docs->open(big->id) || host.docs->open(big->id)->loading(),"A large document holds up a small one");
    calm();
    check(host.docs->open(big->id)->text()==big->text() && a->pieces>100,"A large document did not arrive in pieces");
    big->edit(1000,3,"changed");calm();
    check(host.docs->open(big->id)->text()==big->text(),"A large document does not follow");
    host.docs->saveAll();
    check(SharedDocs::read(host.docs->path(big->id))==big->text(),"A large document is not saved as it is");
    qInfo().noquote()<<QString("5 MB to share: %1 ms, %2 kB in %3 pieces").arg(clock.elapsed()).arg(a->bytes/1024).arg(a->pieces);
}
void flow() {
    // A large document on lines with so many bytes a millisecond, and so many milliseconds
    // there and back. It uses the line, and what is typed meanwhile does not wait for long.
    for (const double rate:{125.,625.,2500.,12500.}) for (const double trip:{4.,30.,150.}) {
        DocFlow f;
        std::deque<std::pair<double,quint64>> way;
        std::vector<double> waits;
        double now=0,busy=0,next=0;
        quint64 sent=0,heard=0;
        const auto total=quint64(rate*60000);
        while (heard<total) {
            while (sent<total && sent-heard<f.room()) {
                const auto size=quint64(f.piece());
                sent+=size;f.sent(sent,qint64(now*1000));
                busy=std::max(busy,now)+double(size)/rate;way.push_back({busy+trip,sent});
            }
            if (now>=next) {waits.push_back(std::max(0.,busy-now));next=now+20;}
            now=std::max(now,std::min(way.front().first,next));
            while (!way.empty() && way.front().first<=now) {heard=way.front().second;way.pop_front();f.confirmed(heard,qint64(now*1000));}
        }
        // From the first second to the last, as nothing may add up over time.
        for (qsizetype from=0;from+500<=qsizetype(waits.size());from+=500) {
            std::vector<double> part(waits.begin()+from,waits.begin()+from+500);
            std::sort(part.begin(),part.end());
            if (qEnvironmentVariableIsSet("FLOW")) qInfo()<<rate*8<<"kbit/s"<<trip<<"ms, second"<<from/50<<":"<<int(part[475])<<"ms";
            else check(part[475]<100+trip/2,"What is typed waits behind a large document");
        }
        if (qEnvironmentVariableIsSet("FLOW")) qInfo()<<"   uses"<<int(6000000/now)<<"%";
        else check(60000>now*(trip<100?.9:.5),"A large document leaves too much of the line unused");
    }
}
void hostile(quint32 seed) {
    // Whatever another program sends, this one goes on.
    dice.seed(seed);
    Someone host("Host"),anna("Anna");
    QList<QByteArray> heard;
    {
        Joined a(host,anna);
        QObject::connect(&a->toHost,&DocLine::send,&a->here,[&](const QByteArray &m,bool){heard.append(m);});
        calm();
        auto *doc=anna.docs->create("a.txt","some text\n");
        anna.docs->share(doc,&a->toHost,true);calm();
        Mirror ma(doc),mh(host.doc(doc->id));
        type(ma,30);type(mh,10);doc->setTitle("b.txt");doc->setEveryoneEdits(false);calm();doc->setEveryoneEdits(true);calm();
        anna.docs->share(doc,&a->toHost,false);calm();
    }
    for (int n=0;n<400;++n) {
        DocLine line(host.docs.get(),n%2,"Someone else");
        line.setAble(true);
        for (int i=0;i<heard.size() && line.ready()==(i>0);++i) {
            auto m=heard[i];
            if (i && dice.bounded(3)==0) for (int k=dice.bounded(1,4);k--;) m[dice.bounded(m.size())]=char(dice.bounded(256));
            if (i && dice.bounded(20)==0) m.truncate(dice.bounded(m.size()));
            line.receive(m);
        }
    }
    auto *doc=host.docs->create("still","here");
    doc->edit(4,0,"!");host.docs->saveAll();
    check(SharedDocs::read(host.docs->path(doc->id))=="here!","Bad messages broke something");
}
void twice() {
    // The window of a visit before sign-in is another program with the same documents.
    Someone me("Me");
    auto *doc=me.docs->create("both","middle");me.docs->saveAll();
    SharedDocs other(me.folder.path());
    auto *there=other.open(doc->id);
    check(there && there->text()=="middle","The other program does not find it");
    doc->look(true);there->look(true); // Each in a window, so neither is put away however long this takes.
    doc->edit(0,0,"one ");there->edit(6,0," two");
    me.docs->saveAll();other.saveAll();
    check(there->text()=="one middle two","The last one to save wins");
    doc->edit(0,0,"* ");me.docs->saveAll();
    check(doc->text()=="* one middle two" && SharedDocs::read(me.docs->path(doc->id))==doc->text(),"Two programs do not come together");
    // A computer that was set up as a copy of another one.
    Someone copy("Copy");
    copy.docs.reset();me.docs->saveAll();
    QFile::copy(me.docs->path(doc->id),copy.folder.filePath(QString::fromLatin1(doc->id.toHex())+".fluxdoc"));
    copy.start();
    Joined a(me,copy);calm();
    me.docs->share(doc,nullptr,true);calm();
    const Page theirs(copy,doc->id);
    check(!theirs->live() && copy.docs->asking(theirs)==&a->toHost,"Two copies come together without a question");
    copy.docs->share(theirs,&a->toHost,true);calm();
    doc->edit(0,0,"a");theirs->edit(theirs->size(),0,"z");calm();
    check(theirs->live() && theirs->text()==doc->text() && doc->text()=="a* one middle twoz" && doc->people().size()==2,"A copied profile cannot take part");
    // Whatever one program finds from the other goes on to the people it has.
    Someone anna("Anna");Joined b(me,anna);calm();
    auto *hers=anna.doc(doc->id);
    check(hers && hers->text()==doc->text(),"Someone who joins the others gets nothing");
    there->edit(0,0,"new ");there->setTitle("Renamed");other.saveAll();
    doc->edit(doc->size(),0,"!");me.docs->saveAll();calm();
    check(doc->text().contains("new ") && doc->text().endsWith('!') && hers->text()==doc->text() && theirs->text()==doc->text(),"What another program wrote stays here");
    check(doc->title()=="Renamed" && hers->title()=="Renamed","Its name stays here");
    there->setEveryoneEdits(false);other.create("Elsewhere","x");other.saveAll();
    const auto before=me.docs->entries().size();
    me.docs->reload();calm();
    check(!doc->everyoneEdits() && !hers->editable() && hers->text()==doc->text(),"The rules of another program do not count");
    check(me.docs->entries().size()==before+1,"What another program made is not in the list");
}
void halfway() {
    // The connection breaks while a large document is on its way. It arrives over the next one.
    Someone host("Host"),anna("Anna");
    QString much;
    for (int i=0;i<900000;++i) much.append(QChar(' '+dice.bounded(90)));
    auto a=std::make_unique<Joined>(host,anna);calm();
    const Page doc(anna,anna.docs->create("large",much)->id);
    anna.docs->share(doc,&(*a)->toHost,true);
    for (int i=0;i<4000 && host.docs->entries().isEmpty();++i) {(*a)->step();QCoreApplication::processEvents();}
    for (int i=0;i<6;++i) (*a)->step();
    check(host.doc(doc.id) && host.doc(doc.id)->loading(),"It is there too early for this test, or not at all");
    host.docs->saveAll();
    a.reset();calm(12);
    a=std::make_unique<Joined>(host,anna);calm();
    auto *there=host.doc(doc.id);
    check(there && there->live() && !there->loading() && there->text()==much,"What was on its way is lost with the connection");
}
void refusal() {
    // Both have the document from another time. The one who is asked says no, and the one who asked takes it back.
    Someone me("Me"),copy("Copy");
    const Page doc(me,me.docs->create("both","text")->id);me.docs->saveAll();
    copy.docs.reset();QFile::copy(me.docs->path(doc->id),copy.folder.filePath(QString::fromLatin1(doc->id.toHex())+".fluxdoc"));copy.start();
    Joined a(me,copy);calm();
    const Page theirs(copy,doc.id);
    for (int round=0;round<2;++round) {
        me.docs->share(doc,nullptr,true);calm();
        check(copy.docs->asking(theirs)==&a->toHost && !me.docs->asked(doc).isEmpty(),"Nobody is asked");
        if (round) me.docs->share(doc,nullptr,false);else copy.docs->decline(theirs);
        calm();
        check(!copy.docs->asking(theirs) && me.docs->asked(doc).isEmpty() && !doc->live() && !theirs->live(),"A question stays after its answer");
    }
}
void rogue() {
    // Mallory may only look, and her program tries everything else.
    Someone anna("Anna"),ben("Ben"),cleo("Cleo"),dora("Dora");
    Joined b(anna,ben),d(anna,dora);calm();
    auto *doc=anna.docs->create("Plan","one\n");
    anna.docs->share(doc,nullptr,true);calm();
    auto *his=ben.doc(doc->id);
    his->edit(0,0,"Ben ");calm();
    doc->setEveryoneEdits(false);doc->setEdits(numberIn(doc,"Ben"),true);
    Rogue m(anna,true);
    anna.docs->share(doc,nullptr,true);m.read();
    m.answer(doc->id);calm();
    const auto bens=numberIn(doc,"Ben"),annas=numberIn(doc,"Anna");
    check(bens && annas && numberIn(doc,"Mallory")==m.number,"Someone is missing in the list");
    const auto text=doc->text();
    const auto count=doc->people().size();
    const auto same=[&](const char *reason){calm(9);check(doc->text()==text && his->text()==text && doc->title()=="Plan" && his->title()=="Plan" && !doc->everyoneEdits() && doc->people().size()==count,reason);};
    for (const auto who:{m.number,bens,annas,quint64(0),quint64(77)}) for (const quint8 flags:{0,2,4,6}) m.write(doc->id,who,typed("M ",doc),flags);
    same("Someone who may only look writes");
    for (const auto by:{m.number,bens,annas}) {
        QByteArray body(1,'\1');put(body,quint64(50));put(body,by);
        m.say(doc->id,'M',body+signature(m.secret,"FluxDesk document setting"+doc->id+body.left(9)+"M")+"M");
    }
    same("Someone who may only look gives it another name");
    QByteArray rules;put(rules,quint32(900));rules.append('\1');
    m.say(doc->id,'A',rules+signature(m.secret,"FluxDesk document rules"+doc->id+rules));
    SharedText other;other.replace(0,0,"M");
    m.say(doc->id,'R','\0'+other.everything());m.say(doc->id,'T',QCborArray().toCborValue().toCbor());
    QByteArray way;put(way,m.number);put(way,annas);
    m.say(doc->id,'O',way);m.say(doc->id,'R','\0'+other.everything());
    same("Someone who may only look decides about the document");
    // What Ben wrote once, said again.
    const auto heard=m.heard;
    for (const auto &one:heard) if (one.kind=='U') m.say(one.doc,'U',one.body);
    same("An old change counts twice");
    // Who is there. She cannot leave the list while she reads on, and nobody can be counted out of it.
    m.present(doc->id,m.key,1000,"Mallory",false);
    for (quint64 clock=quint64(1)<<20;clock<quint64(1)<<30;clock+=(quint64(1)<<20)-8) {QByteArray ask;put(ask,bens);put(ask,clock);m.say(doc->id,'N',ask);}
    for (const auto clock:{quint64(1)<<47,quint64(1)<<48,~quint64(0)}) {QByteArray ask;put(ask,bens);put(ask,clock);m.say(doc->id,'N',ask);}
    same("Someone reads along who is in no list, or someone else is counted out");
    his->edit(0,0,"still ");calm();
    check(doc->text()=="still "+text,"Someone who may write is not heard any more");
    // Someone she brings along is not there for good, once she may only look.
    {
        const auto friends=publicOf(token(32));
        doc->setEveryoneEdits(true);calm();
        m.present(doc->id,friends,1,"Friend");m.present(doc->id,friends,2,"Friend",false);
        doc->setEdits(m.number,false);calm();
        Rogue f(anna,true,"Friend");
        check(!doc->everyoneEdits() && his->editable(),"The others may no longer write");
        m.present(doc->id,friends,3,"Friend");
        bool listed=false;
        for (const auto &p:doc->people()) if (p.id==numberOf(friends)) {listed=true;check(!p.edits,"Someone who was planted may write");}
        check(listed,"Someone is in no list");
        m.present(doc->id,friends,4,"Friend",false);calm();
    }
    // Ben may write and is viewed by her. Without the owner she cannot lead him either.
    {
        b.wire->toHost.setAble(false);b.wire->toViewer.setAble(false);
        Rogue n(ben,true);
        ben.docs->share(his,nullptr,true);n.read();
        QByteArray lie;put(lie,n.number);put(lie,annas);
        n.answer(doc->id,{{"way",lie}});
        n.say(doc->id,'R','\0'+other.everything());n.write(doc->id,0,typed("M ",his),2);n.write(doc->id,annas,typed("M ",his));
        // He asks for it signed, and she can only sign herself.
        n.read();n.write(doc->id,n.number,other.everything(),6);n.write(doc->id,annas,other.everything(),6);
        calm(9);
        check(his->text()=="still "+text && his->editable(),"Someone who may only look leads someone who may write");
        check(n.times('Y')>0,"Nobody asks for the text that is said to be there");
        for (int i=0;i<3;++i) {
            b.wire->toHost.setAble(true);b.wire->toViewer.setAble(true);calm();
            check(numberIn(doc,"Ben")==bens && numberIn(his,"Anna")==annas && numberIn(dora.doc(doc->id),"Ben")==bens,"Someone is in no list any more after a new connection");
            if (i<2) {b.wire->toHost.setAble(false);b.wire->toViewer.setAble(false);calm();}
        }
    }
    // In the middle, she views Anna, is viewed by Cleo, and passes everything on. Their connections are not the same one.
    {
        {Joined c(anna,cleo);calm();doc->setEdits(numberIn(doc,"Cleo"),true);calm();}
        DocLine first(anna.docs.get(),true,"Visitor"),second(cleo.docs.get(),false,"Computer");
        std::deque<QByteArray> up,down;
        QByteArray annasNonce,cleosNonce;
        QObject here;
        QObject::connect(&first,&DocLine::send,&here,[&](const QByteArray &m,bool){if (m[0]=='H') annasNonce=m.mid(2,16);else down.push_back(m);});
        QObject::connect(&second,&DocLine::send,&here,[&](const QByteArray &m,bool){if (m[0]=='H') cleosNonce=m.mid(2,16);else up.push_back(m);});
        first.bind("Anna's certificate");second.bind("Mallory's certificate");
        first.setAble(true);second.setAble(true);
        first.receive("H\1"+cleosNonce+annasNonce);second.receive("H\1"+annasNonce+cleosNonce);
        for (int i=0;i<200;++i) {
            QCoreApplication::processEvents();
            if (!up.empty()) {const auto m=up.front();up.pop_front();first.receive(m);}
            if (!down.empty()) {const auto m=down.front();down.pop_front();second.receive(m);}
        }
        check(!cleo.doc(doc->id)->live() && !numberIn(doc,"Cleo"),"Someone in the middle passes as someone else");
        // The owner's own words, back at them.
        Rogue back(anna,false,"Computer");
        anna.docs->share(doc,&back.line,true);back.read();
        back.say(doc->id,'S',back.last('S',doc->id));calm();
        check(doc->mine() && numberIn(doc,"Anna")==annas,"The owner is no longer the owner");
    }
    // Someone who may only look too, and hosts her. She says she knows the way to Anna, who is away, and then that it is over.
    {
        Someone max("Max");
        auto way=std::make_unique<Joined>(anna,max);calm();
        const Page held(max,doc->id);
        check(held && !held->editable() && held->text()==doc->text(),"Someone new does not only look");
        way.reset();calm();
        Rogue n(max,true);Joined e(max,dora);calm();
        max.docs->share(held,nullptr,true);calm();n.read();
        dora.docs->share(dora.doc(doc->id),&e->toHost,true);calm(); // She has it already, and agrees.
        QByteArray lie;put(lie,n.number);put(lie,annas);
        n.answer(doc->id,{{"way",lie}});
        n.say(doc->id,'R','\0'+other.everything());n.write(doc->id,0,typed("M ",held),2);n.write(doc->id,n.number,other.everything(),6);
        calm(9);
        check(held->text()==doc->text(),"Someone who may only look changes what others see");
        check(held->live() && dora.doc(doc->id)->text()==doc->text(),"Two who are left do not go on together");
        n.say(doc->id,'X',{});calm();
        check(held->live(),"Someone who came along ends it for the others");
        // Signatures that are none, one after the other.
        max.docs->share(held,&n.line,true);n.read();n.answer(doc->id);
        for (int i=0;i<400 && !n.broken;++i) n.write(doc->id,annas,typed(QString::number(i),held));
        check(n.broken,"Someone may sign for others without end");
    }
    // Moves of a cursor for someone who takes nothing. Only the last one waits.
    Rogue slow(anna,true,"Slow");
    anna.docs->share(doc,nullptr,true);slow.read();slow.answer(doc->id);slow.takes=false;
    for (int i=0;i<20000;++i) {QByteArray at;put(at,m.number);for (int n=0;n<4;++n) put(at,quint64(i));m.say(doc->id,'C',at);}
    slow.heard.clear();slow.takes=true;slow.read();
    check(slow.line.ready() && slow.times('C')<400,"Everything waits for someone who takes nothing");
    // Pieces of documents without end.
    for (int i=0;i<200000 && !m.broken;++i) {QByteArray piece="F"+m.nonce.left(2);put(piece,quint64(i));put(piece,quint64(i));put(piece,quint32(0));piece.append('\0');m.line.receive(piece);m.inbox.clear();}
    check(m.broken && !m.line.ready(),"A connection may bring pieces without end");
}
void meanwhile() {
    // Ben writes for himself, and Anna turns it to view only before he is back.
    Someone anna("Anna"),ben("Ben"),cleo("Cleo"),dora("Dora");
    auto b=std::make_unique<Joined>(anna,ben),c=std::make_unique<Joined>(anna,cleo);calm();
    auto *doc=anna.docs->create("plan.md","one\n");
    anna.docs->share(doc,nullptr,true);calm();
    Mirror mine(doc),his(ben.doc(doc->id));
    QList<QByteArray> copies;
    QObject::connect(his.doc,&SharedDoc::refused,&his.here,[&](const QByteArray &copy){copies.append(copy);});
    b.reset();calm();
    his.type(0,0,"An hour of work\n");his.doc->endStep();
    ben.docs->saveAll();
    doc->setEveryoneEdits(false);calm();
    b=std::make_unique<Joined>(anna,ben);calm(9);
    check(his.shown=="one\n" && !his.doc->editable() && copies.size()==1 && !copies[0].isEmpty(),"What came too late counts, or nobody hears that it does not");
    const auto *copy=ben.doc(copies[0]);
    check(copy && copy->mine() && copy->text()=="An hour of work\none\n" && copy->title()=="Copy of plan.md","What someone wrote alone is lost");
    // The last letters of someone who was there are no document of their own.
    doc->setEveryoneEdits(true);calm();his.doc->look(true);
    QThread::msleep(20);his.type(0,0,"x");
    doc->setEveryoneEdits(false);calm(9);
    check(his.shown=="one\n" && copies.size()==2 && copies[1].isEmpty(),"The last letters become a document");
    // Whoever is away for a moment keeps what they may do when someone else may no longer write. Whoever is new only looks.
    doc->setEveryoneEdits(true);calm();
    const Page hers(cleo,doc->id);
    c.reset();calm();
    hers->edit(0,0,"Cleo ");
    for (const auto &p:doc->people()) if (p.name=="Ben") doc->setEdits(p.id,false);
    calm();c=std::make_unique<Joined>(anna,cleo);
    auto d=std::make_unique<Joined>(anna,dora);calm(9);
    check(hers->editable() && doc->text()=="Cleo one\n","Someone who was away for a moment may no longer write");
    check(!his.doc->editable() && !dora.doc(doc->id)->editable() && his.shown==doc->text(),"The wrong people may write");
    // Someone else with the same FluxDesk is no way around it.
    his.doc->look(false);const auto id=doc->id;
    b.reset();calm();ben.docs->remove(id);
    b=std::make_unique<Joined>(anna,ben);calm();
    check(ben.doc(id) && !ben.doc(id)->editable(),"Whoever deletes it and comes again may write");
    // While the owner is away, a host has what there is, also for someone who was not there when it was written.
    {
        Someone max("Max"),eva("Eva"),finn("Finn");
        auto e=std::make_unique<Joined>(max,eva),f=std::make_unique<Joined>(max,finn);calm();
        const Page hers(eva,eva.docs->create("News","one\n")->id);
        hers->setEveryoneEdits(false);eva.docs->share(hers,&(*e)->toHost,true);calm();
        const auto news=hers->id;
        check(finn.doc(news)->text()=="one\n" && !finn.doc(news)->editable(),"It does not get to someone who only looks");
        f.reset();calm();
        hers->edit(0,0,"two\n");calm();
        e.reset();calm();
        f=std::make_unique<Joined>(max,finn);calm();
        check(finn.doc(news)->text()=="two\none\n","Someone does not get what was written while they were away");
        // And the other way round: Finn takes it on to someone whose computer he views.
        Someone gina("Gina");
        auto g=std::make_unique<Joined>(gina,finn);calm();
        finn.docs->share(finn.doc(news),&(*g)->toHost,true);calm();
        g.reset();e=std::make_unique<Joined>(max,eva);calm();
        hers->edit(0,0,"three\n");calm();
        e.reset();f.reset();calm();
        g=std::make_unique<Joined>(gina,finn);calm();
        check(gina.doc(news)->text()=="three\ntwo\none\n","Whoever brought it does not bring what is new");
    }
    // The same once the owner's program began anew.
    doc->setEveryoneEdits(true);calm();
    b.reset();c.reset();d.reset();calm();
    mine.doc->look(false);anna.docs->saveAll();anna.docs.reset();anna.start();
    b=std::make_unique<Joined>(anna,ben);calm();
    doc=anna.doc(id);
    doc->setEdits(numberIn(doc,"Ben"),false);calm();
    c=std::make_unique<Joined>(anna,cleo);calm();
    check(cleo.doc(id)->editable() && !ben.doc(id)->editable(),"Someone who was away since before may no longer write");
}
void ring() {
    // Someone who is known here through another computer comes over a connection of their own as well.
    Someone host("Host"),anna("Anna"),ben("Ben");
    auto a=std::make_unique<Joined>(host,anna),b=std::make_unique<Joined>(anna,ben);calm();
    auto *doc=host.docs->create("Plan","start\n");
    doc->setEveryoneEdits(false);host.docs->share(doc,nullptr,true);calm();
    auto *hers=anna.doc(doc->id);anna.docs->share(hers,nullptr,true);calm();
    const Page his(ben,doc->id);
    check(his && his->live() && !his->editable() && doc->people().size()==3,"It does not go on through another computer");
    const auto number=[&](const QString &name){for (const auto &p:doc->people()) if (p.name==name) return p.id;return quint64(0);};
    const auto before=number("Ben");
    const auto person=[&](quint64 id){for (const auto &p:doc->people()) if (p.id==id) return p;return DocPerson();};
    // What he writes and signs counts, also through someone who may only look.
    doc->setEdits(before,true);calm();
    his->edit(0,0,"Ben: ");his->setTitle("Plan B");calm();
    check(his->editable() && !hers->editable() && person(before).edits && doc->text()=="Ben: start\n" && hers->text()==doc->text() && doc->title()=="Plan B","Someone behind a viewer may write and cannot");
    // Nobody knows who else is behind a viewer who may not write any more.
    doc->setEdits(number("Anna"),true);doc->setEdits(number("Anna"),false);calm();
    check(!his->editable() && !hers->editable() && !person(before).edits,"Someone behind a viewer still writes when the viewer may not");
    doc->setEdits(before,true);calm();
    auto c=std::make_unique<Joined>(host,ben);calm();
    ben.docs->share(his,&(*c)->toHost,true);calm();
    check(number("Ben")==before,"Someone is another person over their own connection");
    const auto all=[&]{return doc->people().size()==3 && hers->people().size()==3 && his->people().size()==3;};
    check(all() && his->editable() && !hers->editable(),"With the number goes what someone may do");
    his->edit(his->size(),0,"more\n");calm();
    check(doc->text()=="Ben: start\nmore\n" && hers->text()==doc->text(),"What they write does not arrive");
    // Whichever of the three connections ends, two are enough.
    b.reset();calm();
    check(all(),"Someone is missing without the first connection");
    doc->edit(0,0,"owner ");doc->setEdits(number("Ben"),false);calm();
    check(his->text()==doc->text() && !his->editable(),"The owner does not count on their own connection");
    c.reset();calm();c=std::make_unique<Joined>(host,ben);calm();
    doc->edit(0,0,"the ");calm();
    check(his->live() && his->text()==doc->text() && !his->editable(),"The owner does not count on their own connection the next time");
    doc->edit(0,10,{});doc->setEdits(number("Ben"),true);calm();
    b=std::make_unique<Joined>(anna,ben);calm();anna.docs->share(hers,nullptr,true);ben.docs->share(his,&(*b)->toHost,true);calm();
    a.reset();calm();
    check(all(),"Someone is missing without the second connection");
    a=std::make_unique<Joined>(host,anna);calm();host.docs->share(doc,nullptr,true);anna.docs->share(hers,&(*a)->toHost,true);calm();
    c.reset();calm();
    check(all() && his->editable() && !hers->editable(),"Someone is missing without the third connection, or may do something else");
    his->edit(0,0,"* ");calm();
    check(doc->text().startsWith("* Ben") && hers->text()==doc->text(),"What they write does not arrive any more");
}
void strangers() {
    // What someone writes for themselves goes to nobody who happens to come later.
    Someone host("Host"),anna("Anna"),ben("Ben");
    auto a=std::make_unique<Joined>(host,anna);calm();
    const Page shared(host,host.docs->create("Plan","for Anna\n")->id);
    host.docs->share(shared,nullptr,true);calm();
    const Page hers(anna,shared.id);
    check(hers && hers->live() && hers->text()=="for Anna\n","It does not arrive");
    a.reset();calm();
    const Page own(host,host.docs->create("Diary","mine\n")->id);
    host.docs->share(own,nullptr,true);
    shared->edit(0,0,"later ");
    {
        Joined b(host,ben);calm();
        check(ben.docs->entries().isEmpty() && !own->live() && !shared->live(),"The next one gets what was not for them");
        // Now it is, and it goes on with whoever comes while they are here.
        host.docs->share(own,nullptr,true);calm();
        Someone cleo("Cleo");Joined c(host,cleo);calm();
        check(ben.docs->entries().size()==1 && cleo.docs->entries().size()==1 && own->people().size()==3,"Someone who joins the others gets nothing");
    }
    calm();
    // The end of it is the end, until the person here says otherwise.
    Joined again(host,anna);calm();
    check(shared->live() && hers->text()=="later for Anna\n","It does not go on within a day");
    host.docs->share(shared,&again->toViewer,false);calm();
    check(!shared->live() && !hers->live(),"It cannot be ended");
    shared->edit(0,0,"secret ");hers->edit(hers->size(),0,"from Anna\n");
    anna.arrived.clear();host.arrived.clear();
    anna.docs->share(hers,&again->toHost,true);calm();
    check(!shared->live() && !hers->live() && !hers->text().contains("secret") && !shared->text().contains("from Anna"),"Someone else can go on with it alone");
    check(host.docs->asking(shared)==&again->toViewer && anna.docs->asked(hers)=="Host" && host.arrived==QList<QByteArray>{shared->id} && host.docs->news(nullptr) && shared->isNew(),
          "The person here is not asked, or Anna does not hear that");
    check(host.docs->latest(nullptr)==shared,"What they ask for does not come first");
    host.docs->share(shared,nullptr,true);calm();
    check(shared->live() && hers->live() && shared->text()==hers->text() && shared->text().contains("secret") && shared->text().contains("from Anna"),"It does not go on after both agreed");
    check(!host.docs->asking(shared) && anna.docs->asked(hers).isEmpty(),"The question stays");
    // Someone without such a FluxDesk, and someone about whom that is not clear yet.
    DocLine older(host.docs.get(),true,"Old one");
    check(host.docs->circles().size()==1,"Someone who is not there is in the list");
    older.setLive(true);
    const auto all=host.docs->circles();
    check(all.size()==2 && !all[1].able && all[1].pending && all[1].name=="Old one","Someone who just came is not in the list");
}
void plenty() {
    // Hundreds of documents go on at once. The way for small messages holds only so many.
    Someone host("Host"),anna("Anna");
    QList<QByteArray> ids;
    {
        Joined a(host,anna);calm();
        for (int i=0;i<300;++i) {auto *doc=host.docs->create(QString("Document %1").arg(i),QString("text %1\n").arg(i));host.docs->share(doc,&a->toViewer,true);ids.append(doc->id);}
        check(a->fullest<=140,"Too many messages are on their way at a time");
        calm();
        check(a->fullest<=140,"Too many messages are on their way at a time");
    }
    calm();
    for (const auto &id:ids) host.doc(id)->edit(0,0,"new ");
    Joined b(host,anna);calm();
    for (int i=0;i<ids.size();++i) check(anna.doc(ids[i])->live() && anna.doc(ids[i])->text()==QString("new text %1\n").arg(i),"Not all of them go on");
    check(b->fullest<=140,"Too many messages are on their way at a time after a new connection");
    qInfo()<<"300 documents went on together with at most"<<b->fullest<<"small messages on the way at a time";
}
void unsaved() {
    // A full disk, or a folder that cannot be made: that is said once, and it is tried again.
    QTemporaryDir outer;
    const auto place=outer.filePath("documents");
    {QFile inTheWay(place);check(inTheWay.open(QIODevice::WriteOnly),"The test cannot begin");}
    SharedDocs docs(place);
    auto *doc=docs.create("Notes","one\n");
    int told=0;
    QObject::connect(doc,&SharedDoc::problemChanged,doc,[&]{++told;});
    docs.saveAll();docs.saveAll();
    check(!doc->problem().isEmpty() && told==1,"Nobody hears that a document is not saved");
    doc->edit(0,0,"zero ");
    QFile::remove(place);docs.saveAll();
    check(doc->problem().isEmpty() && told==2 && SharedDocs::read(docs.path(doc->id))=="zero one\n","It is not saved once there is room");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    qSetMessagePattern("%{message}");
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("FluxDesk tests");QCoreApplication::setApplicationName("shared documents");
    try {
        // A name runs one part, and a number after it one round of that.
        const auto args=app.arguments();
        const auto runs=[&](const char *part){return args.size()<2 || args[1]==QLatin1String(part);};
        const quint32 from=args.size()>2?args[2].toUInt():1;
        if (runs("together")) together();
        if (runs("rules")) rules();
        if (runs("apart")) apart();
        if (runs("chaos")) for (auto seed=from;seed<=(args.size()>2?from:6);++seed) chaos(seed);
        if (runs("trees")) for (auto seed=from;seed<=(args.size()>2?from:4);++seed) trees(seed);
        if (runs("flow")) flow();
        if (runs("large")) large();
        if (runs("hostile")) for (auto seed=from;seed<=(args.size()>2?from:3);++seed) hostile(seed);
        if (runs("twice")) twice();
        if (runs("unsaved")) unsaved();
        if (runs("strangers")) strangers();
        if (runs("halfway")) halfway();
        if (runs("refusal")) refusal();
        if (runs("meanwhile")) meanwhile();
        if (runs("rogue")) rogue();
        if (runs("ring")) ring();
        if (runs("plenty")) plenty();
        qInfo()<<"Shared documents passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
