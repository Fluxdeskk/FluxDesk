#pragma once
// Files copied on the host and pasted on the viewer, for shared.cpp. Both sides
// run in this process and share its clipboard: what the host remembers stays
// when the viewer makes room there, as with two clipboards. The messages pass
// through here, so each test can stop a transfer in the middle.
#include "copiedfiles.h"
#include "dropfolder.h"
#include <filesystem>
namespace {
QStringList places() {
    QStringList paths;
    if (const auto *m=qApp->clipboard()->mimeData()) for (const auto &url:m->urls()) paths.append(url.toLocalFile());
    return paths;
}
// Fetched files, not those that the host copied. Windows may know their folder by another way.
bool arrived(qsizetype count) {
    const auto paths=places();
    return paths.size()==count && std::all_of(paths.begin(),paths.end(),[](const QString &p){return p.contains("/copied/files-");});
}
bool nothing() {const auto *m=qApp->clipboard()->mimeData();return m && m->formats()==QStringList(ClipboardText::marker) && m->urls().isEmpty();}
QStringList folders() {return QDir(CopiedFolder::home()).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);}
QByteArray inside(const QString &path) {QFile f(path);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray("<missing>");}
void write(const QString &path,const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);check(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"a file for the test");
}
QByteArray noise(int size,quint32 seed) {
    QByteArray data(size,Qt::Uninitialized);QRandomGenerator random(seed);
    random.fillRange(reinterpret_cast<quint32 *>(data.data()),size/4);
    return data;
}
void setAge(const QString &path,int seconds) {
    std::filesystem::last_write_time(std::filesystem::path(path.toStdU16String()),std::filesystem::file_time_type::clock::now()-std::chrono::seconds(seconds));
}
void copyFiles(const QStringList &paths) {
    auto *m=new QMimeData;QList<QUrl> urls;
    for (const auto &p:paths) urls.append(QUrl::fromLocalFile(p));
    m->setUrls(urls);qApp->clipboard()->setMimeData(m);
}
struct Duo {
    struct End {
        Link link;
        Collaboration tools;
        QList<QByteArray> sent;
        QStringList said;
        explicit End(bool host):tools(&link,host) {}
        int count(const QByteArray &start) const {return int(std::count_if(sent.begin(),sent.end(),[&](const QByteArray &m){return m.startsWith(start);}));}
        bool told(const QString &words) const {return std::any_of(said.begin(),said.end(),[&](const QString &s){return s.contains(words);});}
    } viewer{false},host{true};
    QTemporaryDir saved;  // Where files go that nobody asked for.
    bool hold=false;      // The blocks of a file wait here.
    QList<QByteArray> held;
    // `skills` is what the host says that it can. 7 is version 1.0.1.
    explicit Duo(int skills=DragsOut|WideWindow|Bundles|CopiesOut) {
        for (auto *end:{&viewer,&host}) {
            QObject::connect(&end->tools,&Collaboration::outgoing,&end->tools,[end](const QByteArray &m){end->sent.append(m);});
            QObject::connect(&end->tools,&Collaboration::notice,&end->tools,[end](const QString &text){end->said.append(text);});
            end->tools.setSaveFolder(saved.path());
        }
        QObject::connect(&viewer.tools,&Collaboration::outgoing,&host.tools,[this](const QByteArray &m){emit host.link.toolReceived(m);},Qt::QueuedConnection);
        QObject::connect(&host.tools,&Collaboration::outgoing,&viewer.tools,[this,skills](QByteArray m){
            if (m.startsWith("\x04Z3")) m[3]=char(skills);
            if (hold && m.size()>10 && m[0]==char(Files) && QByteArrayView("DCH").contains(m[1])) return held.append(m);
            emit viewer.link.toolReceived(m);
        },Qt::QueuedConnection);
        Config cfg;cfg.control=true;
        for (auto *end:{&viewer,&host}) {emit end->link.extendedTools();emit end->link.started(cfg,end==&host);emit end->link.toolsChanged(Clipboard|Files);}
        check(until(3000,[&]{return viewer.tools.canPasteFiles() || (!(skills&CopiesOut) && viewer.count("\x02\xff+") && host.count("\x02\xff+") && host.count("\x04Z3"));}),"the two do not agree");
        rest(100);forget();
    }
    void forget() {viewer.sent.clear();host.sent.clear();viewer.said.clear();host.said.clear();}
    // Each side has a clipboard of its own from here on.
    void part() {LocalClipboard::shared().disconnect(&host.tools);}
    void copy(const QStringList &paths) {
        const int before=host.count("\x02\xffN");
        copyFiles(paths);
        check(until(3000,[&]{return host.count("\x02\xffN")>before;}),"the host does not tell about copied files");
        rest(30);
    }
    void leave() {viewer.tools.setFront(true);viewer.tools.setFront(false);}
    void release() {hold=false;for (const auto &m:std::exchange(held,{})) emit viewer.link.toolReceived(m);}
    void ask(quint32 serial,quint8 place) {
        QByteArray m("\x04Gc\0\0\0\0\0",8);qToBigEndian(serial,m.data()+3);m[7]=char(place);
        emit host.link.toolReceived(m);
    }
    quint32 serial() const {
        for (auto i=host.sent.size();i--;) if (host.sent[i].startsWith("\x02\xffN")) return qFromBigEndian<quint32>(host.sent[i].constData()+4);
        return 0;
    }
    bool untouched() const {return QDir(saved.path()).isEmpty();}
};
// The host as someone else would write it. It says what it likes.
struct Fake {
    Link link;
    Collaboration tools{&link,false};
    QList<QByteArray> sent;
    QStringList said;
    QTemporaryDir saved;
    explicit Fake(int skills=15) {
        QObject::connect(&tools,&Collaboration::outgoing,&tools,[this](const QByteArray &m){sent.append(m);});
        QObject::connect(&tools,&Collaboration::notice,&tools,[this](const QString &text){said.append(text);});
        tools.setSaveFolder(saved.path());
        Config cfg;cfg.control=true;
        emit link.extendedTools();emit link.started(cfg,false);emit link.toolsChanged(Clipboard|Files);
        for (const QByteArray &m:{QByteArray("\xff?"),QByteArray("\xffV\2"),QByteArray("\xff+")}) get(char(Clipboard)+m);
        file("Z1");file("Z2");file(QByteArray("Z3")+char(skills));
        rest(120);sent.clear();said.clear();
    }
    void get(const QByteArray &m) {emit link.toolReceived(m);}
    void file(const QByteArray &m) {get(char(Files)+m);}
    void copied(quint32 serial) {QByteArray m("\x02\xffN\3\0\0\0\0",8);qToBigEndian(serial,m.data()+4);get(m);}
    // The number of the newest question for this copy, or 0.
    quint8 asked(quint32 serial) const {
        for (auto i=sent.size();i--;) if (sent[i].startsWith("\x04Gc") && sent[i].size()==8 && qFromBigEndian<quint32>(sent[i].constData()+3)==serial) return quint8(sent[i][7]);
        return 0;
    }
    int questions() const {return int(std::count_if(sent.begin(),sent.end(),[](const QByteArray &m){return m.startsWith("\x04Gc");}));}
    void leave() {tools.setFront(true);tools.setFront(false);}
    static QByteArray offer(const QByteArray &id,qint64 size,const QByteArray &name) {QByteArray m('O'+id+QByteArray(8,0));qToBigEndian(size,m.data()+9);return m+name;}
    bool answered(char kind,const QByteArray &id) const {return std::any_of(sent.begin(),sent.end(),[&](const QByteArray &m){return m.startsWith(char(Files)+QByteArray(1,kind)+id);});}
};
// The host: what it gives away, to whom and when.
void lending() {
    QTemporaryDir dir;
    const auto report=dir.filePath("report.txt");
    Duo duo;
    // Copying alone looks at nothing and sends nothing but the number.
    duo.copy({report});
    check(!duo.host.count("\x04O") && !duo.host.count("\x04U") && duo.host.sent.size()==1 && duo.serial(),"a copy alone sent something");
    write(report,"made after the copy"); // Nobody looked for it so far.
    const auto serial=duo.serial();
    duo.forget();
    // Damaged questions get no answer, and wrong ones a refusal.
    for (const int size:{3,4,5,6,7,9,40}) {QByteArray m(size,'\1');m[0]=char(Files);m[1]='G';m[2]='c';emit duo.host.link.toolReceived(m);}
    duo.ask(serial,0);
    rest(100);check(duo.host.sent.isEmpty(),"a damaged question was answered");
    duo.ask(serial+1,5);duo.ask(0,6);duo.ask(0xffffffff,7);
    check(duo.host.sent==QList<QByteArray>{QByteArray("\x04Gx\5\1"),QByteArray("\x04Gx\6\1"),QByteArray("\x04Gx\7\1")},"an unknown number was not refused");
    duo.forget();
    // A crowd of questions keeps to a bound.
    duo.hold=true;
    for (int i=1;i<=30;++i) duo.ask(serial,quint8(100+i));
    check(until(3000,[&]{return duo.host.count("\x04O")==1;}) && duo.host.count("\x04Gx")>=20,"questions without end");
    emit duo.host.link.controlRevoked();
    check(until(3000,[&]{return duo.host.count("\x04Gx")>=29 && duo.host.tools.fileAction().startsWith("Send");}),"files leave after control ended");
    duo.forget();duo.ask(serial,9);
    check(duo.host.sent==QList<QByteArray>{QByteArray("\x04Gx\x09\1")},"files can be asked for without control");
    // Newer contents take the place of the files, also when they came from the viewer.
    for (int i=0;i<2;++i) {
        Duo next;
        next.copy({report});const auto old=next.serial();
        if (i) {
            ClipboardContents c;c.text.text="from the viewer";
            emit next.host.link.toolReceived(char(Clipboard)+Side::put(3,c.pack()));
        } else {qApp->clipboard()->setText("newer");check(until(2000,[&]{return next.host.count("\x02\xffP")==1;}),"no text after files");}
        next.forget();next.ask(old,4);
        check(next.host.sent==QList<QByteArray>{QByteArray("\x04Gx\4\1")},"files that are no longer the newest");
    }
    // The clipboard turned off by either side.
    for (const char *how:{"viewer","host"}) {
        Duo next;
        next.copy({report});
        if (*how=='v') emit next.host.link.toolReceived("\x02\xff-");
        else next.host.tools.findChild<QCheckBox *>("syncClipboard")->setChecked(false);
        next.forget();next.ask(next.serial()+1,4);next.ask(1,5);
        check(next.host.sent==QList<QByteArray>{QByteArray("\x04Gx\4\1"),QByteArray("\x04Gx\5\1")},"files without a shared clipboard");
    }
    // Too many, and gone since.
    QStringList crowd;for (int i=0;i<=mostPaths;++i) crowd.append(dir.filePath(QString("many/%1").arg(i)));
    duo.host.said.clear();
    Duo last;
    last.copy(crowd);last.forget();last.ask(1,2);
    check(last.host.sent==QList<QByteArray>{QByteArray("\x04Gx\2\2")},"too many files");
    last.copy({dir.filePath("never/there")});last.forget();last.ask(2,3);
    check(until(3000,[&]{return last.host.count(QByteArray("\x04Gx\3\3"))==1;}) && !last.host.count("\x04O"),"files that are gone");
    qInfo()<<"The host gives copied files away only when asked, and only with control, files and the clipboard";
}
// The whole way, with both sides as they are.
void fetching() {
    QTemporaryDir dir;
    const auto report=dir.filePath("there/report.pdf"),box=dir.filePath("there/Box"),other=dir.filePath("there/other.txt");
    const auto large=noise(700000,3);
    write(report,large);write(box+"/a/b.txt","deep");write(other,"other");
    setAge(report,86400*30);
    {
        Duo duo;
        auto &tools=duo.viewer.tools;
        qApp->clipboard()->setText("older");rest(200);
        tools.setFront(true);
        duo.copy({report,box});
        // In front of the session, nothing happens yet. A paste elsewhere does nothing.
        check(nothing() && !duo.viewer.count("\x04G") && tools.copiesAction()=="Get copied files","files came although nobody left the session");
        check(duo.viewer.said.isEmpty(),"every copy makes a message");
        QWidget window;
        check(tools.preparePaste(&window,{})==Collaboration::Paste::Now && !duo.viewer.count("\x04T"),"a paste over there is not its own any more");
        tools.setFront(false);
        check(duo.viewer.count("\x04Gc")==1 && duo.viewer.told("on their way") && tools.copiesUnderway() && tools.copiesAction().startsWith("Stop"),"leaving the session fetches nothing");
        check(until(8000,[]{return arrived(2);}),"the files did not arrive");
        auto paths=places();
        check(QFileInfo(paths[0]).fileName()=="Box" && inside(paths[0]+"/a/b.txt")=="deep" && inside(paths[1])==large,"the files are different");
        check(qAbs(QFileInfo(paths[1]).lastModified().secsTo(QFileInfo(report).lastModified()))<3,"the date of a file");
        check(duo.viewer.told("2 items from the other computer are on your clipboard") && !duo.viewer.told("Saved") && !duo.viewer.told(CopiedFolder::home()),"the messages: "+duo.viewer.said.join(" | ").toUtf8());
        check(tools.copiesAction().isEmpty() && duo.untouched() && folders().size()==1,"after the files arrived");
        const auto folder=QFileInfo(paths[0]).absolutePath();
#ifndef Q_OS_WIN
        check(!(QFileInfo(folder).permissions()&(QFileDevice::ReadGroup|QFileDevice::ReadOther|QFileDevice::ExeOther)),"others can read them");
#endif
        // Over there, a paste is still one of that computer.
        tools.setFront(true);
        check(tools.preparePaste(&window,{})==Collaboration::Paste::Now,"a paste over there took the files along");
        rest(150);check(!duo.viewer.count("\x04O"),"the files went back");
        // Once more out and in: they are here already.
        duo.forget();tools.setFront(false);rest(100);
        check(!duo.viewer.count("\x04Gc"),"fetched twice");
        // Text after it is as ever. The files stay for whoever copies them right now.
        qApp->clipboard()->setText("newer");rest(200);
        check(qApp->clipboard()->text()=="newer" && folders().size()==1 && inside(paths[1])==large,"the files went away under a file manager");
        CopiedFolder::sweep();rest(300);
        check(folders().size()==1,"the files went too early");
        setAge(folder,3600);CopiedFolder::sweep();
        check(until(3000,[]{return folders().isEmpty();}),"the files stay for good");
    }
    {
        // One file, and gone from the window before the copy was known here.
        Duo duo;
        duo.leave();duo.copy({other});
        check(until(8000,[]{return arrived(1);}) && inside(places().first())=="other" && duo.viewer.told("other.txt from the other computer is on your clipboard"),"a quick change of windows");
        // Text from there, and then files again.
        qApp->clipboard()->setText("words");rest(250);
        check(qApp->clipboard()->text()=="words","text after files");
        duo.leave();duo.copy({report});
        check(until(8000,[]{return arrived(1);}) && inside(places().first())==large,"files after text");
    }
    {
        // Someone at the host copies files while nobody here uses the session.
        Duo duo;
        duo.copy({other});rest(200);
        check(!duo.viewer.count("\x04Gc") && !nothing() && duo.viewer.told("Get copied files"),"files came that nobody here copied");
        duo.viewer.tools.fetchCopies();
        check(until(8000,[]{return arrived(1);}) && inside(places().first())=="other","files chosen in the menu");
    }
    {
        // Too many bytes to come by themselves. The folders of the cases before still wait for their time.
        Duo duo;
        auto &tools=duo.viewer.tools;
        const auto already=folders();
        tools.setFetchLimit(100000,0);
        tools.setFront(true);duo.copy({report});tools.setFront(false);
        check(until(5000,[&]{return duo.viewer.told("do not come by themselves");}),"nothing says that the files are large");
        check(until(5000,[&]{return duo.host.tools.fileAction().startsWith("Send") && duo.viewer.tools.fileAction().startsWith("Send");}),"a declined transfer goes on");
        check(nothing(),"something can be pasted although nothing came");
        check(folders()==already,"a declined copy made a folder: "+folders().join(' ').toUtf8()+" after "+already.join(' ').toUtf8());
        check(tools.copiesAction()==QString("Get copied files (%1)").arg(QLocale().formattedDataSize(700000+20+10+32+1)),"what the menu offers: "+tools.copiesAction().toUtf8());
        check(!duo.viewer.told("cancelled"),"messages about a transfer that nobody started: "+duo.viewer.said.join(" | ").toUtf8());
        tools.setFront(true);tools.setFront(false);rest(100);
        check(duo.viewer.count("\x04Gc")==1,"asked again by itself");
        // It has become much larger since: that is another question.
        write(report,large+large);duo.viewer.said.clear();
        tools.fetchCopies();
        check(until(5000,[&]{return duo.viewer.told("do not come by themselves");}) && nothing(),"more came than was shown");
        check(until(5000,[&]{return duo.viewer.tools.fileAction().startsWith("Send") && duo.host.tools.fileAction().startsWith("Send");}),"the second one goes on");
        tools.fetchCopies();
        check(until(8000,[]{return arrived(1);}) && inside(places().first())==large+large,"large files do not come when chosen");
        write(report,large);
    }
    {
        // A disk that is nearly full. Here more must stay free than any disk has.
        Duo duo;
        auto &tools=duo.viewer.tools;
        const auto already=folders();
        tools.setFetchLimit(1000000,qint64(1)<<60);
        tools.setFront(true);duo.copy({report});tools.setFront(false);
        check(until(5000,[&]{return duo.viewer.told("do not come by themselves");}) && nothing(),"a nearly full disk got fuller by itself");
        check(until(5000,[&]{return folders()==already && duo.host.tools.fileAction().startsWith("Send") && tools.fileAction().startsWith("Send");}),"a declined copy leaves its folder behind");
        tools.setFront(true);duo.copy({other});tools.setFront(false);
        check(until(8000,[]{return arrived(1);}) && inside(places().first())=="other","a small file does not come to a nearly full disk");
        tools.setFront(true);duo.copy({report});tools.setFront(false);
        check(until(5000,[&]{return tools.copiesAction().contains('(') && !tools.copiesUnderway() && tools.fileAction().startsWith("Send") && duo.host.tools.fileAction().startsWith("Send");}),"the second one goes on");
        tools.fetchCopies();
        check(until(8000,[]{return arrived(1);}) && inside(places().first())==large,"files chosen on a nearly full disk");
    }
    qInfo()<<"Copied files come when someone leaves the session, or when chosen";
}
// Everything that can come in between.
void interrupting() {
    QTemporaryDir dir;
    const auto big=dir.filePath("big.bin"),little=dir.filePath("little.txt");
    const auto data=noise(3000000,4);
    write(big,data);write(little,"little");
    const auto middle=[&](Duo &duo){
        duo.hold=true;duo.viewer.tools.setFront(true);duo.copy({big});duo.viewer.tools.setFront(false);
        check(until(5000,[&]{return duo.held.size()>=2;}) && folders().size()>=1,"nothing on its way");
        check(nothing(),"something old can be pasted meanwhile");
    };
    const auto over=[&](Duo &duo){return until(5000,[&]{return !duo.viewer.tools.copiesUnderway() && duo.viewer.tools.fileAction().startsWith("Send");});};
    const auto tidy=[]{return until(5000,[]{return folders().isEmpty();});};
    // What earlier tests left there is of no interest here.
    QDir(CopiedFolder::home()).removeRecursively();
    {
        Duo duo;middle(duo);
        duo.viewer.tools.stopCopies();duo.release();
        check(over(duo) && tidy() && nothing() && duo.viewer.told("Stopped") && !duo.viewer.told("did not arrive"),"stopped by hand");
        check(duo.viewer.tools.copiesAction().startsWith("Get copied files ("),"they cannot be had later");
        duo.leave();rest(80);check(duo.viewer.count("\x04Gc")==1,"came by themselves after someone stopped them");
        duo.viewer.tools.fetchCopies();
        check(until(8000,[]{return arrived(1);}) && inside(places().first())==data,"stopped once, and then for good");
        qApp->clipboard()->setText("x");rest(120);QDir(CopiedFolder::home()).removeRecursively();
    }
    {
        // Something newer there.
        Duo duo;middle(duo);
        duo.copy({little});duo.release();
        check(until(8000,[]{return arrived(1);}) && inside(places().first())=="little" && !duo.viewer.told("did not arrive"),"the newer files");
        check(until(5000,[]{return folders().size()==1;}),"the older ones stay");
        qApp->clipboard()->setText("x");rest(120);QDir(CopiedFolder::home()).removeRecursively();
    }
    {
        // Something newer here.
        Duo duo;middle(duo);
        duo.part();
        qApp->clipboard()->setText("mine");duo.release();
        check(over(duo) && tidy() && qApp->clipboard()->text()=="mine" && !duo.viewer.told("did not arrive"),"files came over a newer copy");
        check(duo.viewer.tools.copiesAction().isEmpty(),"the menu offers what is no longer there");
    }
    {
        // Something newer from another session.
        Duo duo;middle(duo);
        duo.part();
        QObject another;
        LocalClipboard::shared().place(ClipboardText{"theirs",{}}.mime(),&another);duo.release();
        check(over(duo) && tidy() && qApp->clipboard()->text()=="theirs","files came over a newer copy of another session");
    }
    // Taking back control, the files or the clipboard ends it at once, on either side.
    for (int how=0;how<6;++how) {
        Duo duo;middle(duo);
        auto &end=how%2?duo.host:duo.viewer;
        if (how<2) emit end.link.controlRevoked();
        else if (how<4) emit end.link.toolsChanged(0);
        else end.tools.findChild<QCheckBox *>("syncClipboard")->setChecked(false);
        duo.release();
        // Without the tools there is nobody to tell the other side. The connection does that, see Link::revokeTools().
        if (how==3) emit duo.viewer.link.toolsChanged(0);
        if (how==1) emit duo.viewer.link.controlRevoked();
        check(until(5000,[&]{return !duo.viewer.tools.copiesUnderway();}) && tidy() && nothing(),"files came without permission, "+QByteArray::number(how));
        check(duo.viewer.told("did not arrive"),"nobody says that the files do not come, "+QByteArray::number(how));
        if (how<2 || how>3) check(until(5000,[&]{return duo.host.tools.fileAction().startsWith("Send");}),"the host goes on sending, "+QByteArray::number(how));
        rest(60);check(nothing() && duo.untouched(),"something arrived after all, "+QByteArray::number(how));
    }
    {
        // The session ends.
        auto duo=std::make_unique<Duo>();middle(*duo);
        emit duo->viewer.link.finished({});
        check(until(5000,[&]{return !duo->viewer.tools.copiesUnderway();}) && tidy() && nothing(),"the end of a session");
        duo.reset();
        // Also without a word before.
        duo=std::make_unique<Duo>();middle(*duo);duo.reset();
        rest(300);CopiedFolder::sweep();
        for (const auto &name:folders()) check(QDir(QDir(CopiedFolder::home()).filePath(name)).isEmpty(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot),"half a file stays");
        QDir(CopiedFolder::home()).removeRecursively();
    }
    {
        // A file that is gone when it is its turn, next to one that is there.
        Duo duo;
        write(dir.filePath("gone.txt"),"gone");
        duo.viewer.tools.setFront(true);duo.copy({little,dir.filePath("gone.txt")});
        QFile::remove(dir.filePath("gone.txt"));duo.viewer.tools.setFront(false);
        check(until(8000,[]{return arrived(1);}) && inside(places().first())=="little","one of two");
        QFile::remove(little);duo.forget();
        duo.viewer.tools.setFront(true);duo.copy({little});duo.viewer.tools.setFront(false);
        check(until(5000,[&]{return duo.viewer.told("cannot read the copied files");}) && duo.viewer.tools.copiesAction().isEmpty() && nothing(),"a file that is gone");
        write(little,"little");
    }
    qApp->clipboard()->setText("x");rest(120);QDir(CopiedFolder::home()).removeRecursively();
    qInfo()<<"A newer copy, a stop, an end or a permission taken back leaves nothing behind";
}
// Pasted in another session while they are still on their way here.
void passing() {
    QTemporaryDir dir;
    QWidget window;
    const auto big=dir.filePath("big.bin");
    const auto data=noise(3000000,6);
    write(big,data);
    for (int how=0;how<3;++how) {
        const auto already=folders();
        Duo from,to;
        to.part(); // Both hosts have the same clipboard here. The second one hears nothing of it.
        from.hold=true;from.viewer.tools.setFront(true);from.copy({big});from.viewer.tools.setFront(false);
        check(until(5000,[&]{return from.held.size()>=2;}),"nothing on its way");
        check(to.viewer.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && to.viewer.told("on their way from the other session"),"a paste in the other session");
        // A newer copy here changes nothing for what was pasted already. The end of the permission does.
        if (how==1) {from.part();qApp->clipboard()->setText("mine");}
        if (how==2) emit from.viewer.link.controlRevoked();
        from.release();
        if (how==2) {
            check(until(5000,[&]{return to.viewer.told("did not arrive");}),"the other session does not hear of the end");
            check(until(5000,[&]{return folders()==already;}),"files that were stopped stay here");
            rest(200);check(to.untouched() && nothing(),"files went on without permission");
            continue;
        }
        check(until(8000,[&]{return inside(to.saved.filePath("big.bin"))==data;}),"files that were pasted in another session did not get there");
        check(how?qApp->clipboard()->text()=="mine":arrived(1),"the clipboard of this computer");
        check(until(3000,[&]{return to.viewer.tools.fileAction().startsWith("Send") && from.viewer.tools.fileAction().startsWith("Send");}),"still busy");
    }
    qInfo()<<"What is pasted in another session gets there, unless the permission ends";
}
// A host that lies, and versions that know nothing of this.
void lying() {
    const QByteArray id("12345678");
    QTemporaryDir dir;
    {
        // Version 1.0.1: as it was.
        Duo duo(7);
        duo.part();qApp->clipboard()->setText("mine");rest(150);duo.forget();
        QByteArray told("\x02\xffN\3\0\0\0\1",8);
        emit duo.viewer.link.toolReceived(told);
        duo.leave();rest(100);
        check(qApp->clipboard()->text()=="mine" && !duo.viewer.count("\x04G") && duo.viewer.told("Copied files stay on the other computer") && duo.viewer.tools.copiesAction().isEmpty(),"a host of an earlier version");
    }
    {
        Fake fake;
        qApp->clipboard()->setText("mine");rest(150);fake.sent.clear();
        fake.copied(1);fake.leave();
        // Not used just now, but the window was in front for a moment before the copy was known.
        const auto first=fake.asked(1);
        check(first && fake.questions()==1 && nothing(),"no question");
        // Answers to nothing, and damaged ones.
        for (const QByteArray &m:{QByteArray("Gx"),QByteArray("Gx\0",3),"Gx"+QByteArray(1,char(first+1)),"Gx"+QByteArray(1,char(first+1))+"\1",QByteArray("G"),QByteArray("Gc\0\0\0\1\1",7)}) fake.file(m);
        check(fake.tools.copiesUnderway(),"a refusal of something else");
        // A newer copy. The files of the older one are not wanted any more.
        fake.copied(2);
        const auto second=fake.asked(2);
        check(second && second!=first,"the newer copy");
        fake.file("U"+QByteArray(1,char(first)));fake.file(Fake::offer(id,100,"old.txt/1/"));
        check(until(3000,[&]{return fake.answered('X',id);}) && !fake.answered('W',id),"files of an older copy");
        fake.file("Gx"+QByteArray(1,char(second))+"\1xxxx");
        check(!fake.tools.copiesUnderway() && fake.tools.copiesAction().isEmpty() && fake.said.last().contains("no longer there"),"a refusal");
    }
    // Refused with every reason there is and is not.
    for (int why=-1;why<256;why+=why<5?1:50) {
        Fake fake;
        fake.leave();fake.copied(9);
        const auto place=fake.asked(9);
        check(place,"no question after a copy that came late");
        QByteArray m("Gx");m+=char(place);if (why>=0) m+=char(why);
        fake.file(m);
        check(!fake.tools.copiesUnderway() && !fake.said.isEmpty() && fake.tools.copiesAction().isEmpty()==(why>0),"a refusal without sense");
    }
    const auto entry=[](int kind,const QByteArray &path,const QByteArray &data){
        QByteArray e(20,0);e[0]=char(kind);qToBigEndian(quint16(path.size()),e.data()+2);qToBigEndian(qint64(data.size()),e.data()+4);
        return e+path+(kind==1?data+QCryptographicHash::hash(data,QCryptographicHash::Sha256):QByteArray());
    };
    const auto end=QCryptographicHash::hash(QByteArray(),QCryptographicHash::Sha256); // Each file in a bundle has a digest of its own.
    struct Lie {const char *what;QByteArray name,stream;qint64 size;bool offered;bool fine;};
    const auto good=entry(1,"fine.txt","fine")+QByteArray(1,0);
    const auto wide=[&]{QByteArray all;for (int i=0;i<97;++i) all+=entry(1,"f"+QByteArray::number(i),"x");return all+QByteArray(1,0);}();
    const QList<Lie> lies{
        {"what it should be","fine.txt/1/",good,good.size(),true,true},
        {"larger than comes by itself","fine.txt/1/",good,500'000'001,false,false},
        {"more files than go at once","f0/97/",wide,wide.size(),false,false},
        {"more files than it said","fine.txt/1/",entry(1,"a","a")+entry(1,"b","b")+QByteArray(1,0),2*(20+1+1+32)+1,true,false},
        {"a way out of the folder","fine.txt/1/",entry(1,"../out.txt","out")+QByteArray(1,0),20+10+3+32+1,true,false},
        {"a way out through a folder","fine.txt/1/",entry(1,"a/../../out.txt","out")+QByteArray(1,0),20+15+3+32+1,true,false},
        {"a whole path","fine.txt/1/",entry(1,"/tmp/fluxdesk-out.txt","out")+QByteArray(1,0),20+21+3+32+1,true,false},
        {"a name that hides","fine.txt/1/",entry(1,".out","out")+QByteArray(1,0),20+4+3+32+1,true,false},
        {"no files at all","fine.txt/1/",QByteArray(1,0),1,true,false},
        {"no bundle","fine.txt/1/",QByteArray(500,'\7'),500,true,false},
    };
    for (const auto &lie:lies) {
        QDir(CopiedFolder::home()).removeRecursively();
        Fake fake;
        fake.leave();fake.copied(5);
        const auto place=fake.asked(5);
        fake.file("U"+QByteArray(1,char(place)));fake.file(Fake::offer(id,lie.size,lie.name));
        check(until(3000,[&]{return fake.answered(lie.offered?'W':'X',id);}),QByteArray("the offer: ")+lie.what);
        if (lie.offered) {
            fake.file('D'+id+lie.stream);fake.file('H'+id+end);
            check(until(3000,[&]{return !fake.tools.copiesUnderway();}),QByteArray("no end: ")+lie.what);
        }
        rest(50);
        check(lie.fine?arrived(1) && inside(places().first())=="fine":nothing(),QByteArray("on the clipboard: ")+lie.what);
        check(lie.fine || until(3000,[]{return folders().isEmpty();}),QByteArray("left behind: ")+lie.what);
        check(!QFileInfo::exists(CopiedFolder::home()+"/out.txt") && !QFileInfo::exists(CopiedFolder::home()+"/../out.txt") && !QFileInfo::exists("/tmp/fluxdesk-out.txt") && QDir(fake.saved.path()).isEmpty(),QByteArray("out of the folder: ")+lie.what);
        // The number is used up. Another offer with it is one that nobody asked for.
        if (lie.fine) {
            fake.sent.clear();qApp->clipboard()->setText("now");
            fake.file("U"+QByteArray(1,char(place)));fake.file(Fake::offer("87654321",good.size(),"fine.txt/1/"));
            check(until(3000,[&]{return fake.answered('W',"87654321");}),"an ordinary file");
            fake.file("D87654321"+good);fake.file("H87654321"+end);
            check(until(3000,[&]{return QFileInfo::exists(fake.saved.filePath("fine.txt"));}) && qApp->clipboard()->text()=="now","an ordinary file goes to the folder for them");
        }
    }
    // A single file instead of a bundle, with a name that Windows keeps for itself.
    {
        Fake fake;fake.leave();fake.copied(6);
        fake.file("U"+QByteArray(1,char(fake.asked(6))));fake.file(Fake::offer(id,4,"nul.txt"));
        check(until(3000,[&]{return fake.answered('W',id);}),"a plain file");
        fake.file("D"+id+"data");fake.file("H"+id+QCryptographicHash::hash("data",QCryptographicHash::Sha256));
        check(until(3000,[]{return arrived(1);}) && inside(places().first())=="data" && QFileInfo(places().first()).fileName()=="download","a plain file with a bad name");
    }
    qApp->clipboard()->setText("x");rest(120);QDir(CopiedFolder::home()).removeRecursively();
    qInfo()<<"Lies of the host end the transfer, and nothing leaves the folder";
}
// Files of this computer that do not go, and must not make way for something old.
void refusing() {
    QTemporaryDir dir;
    QWidget window;
    Fake fake;
    QStringList crowd;for (int i=0;i<=mostPaths;++i) crowd.append(dir.filePath(QString("%1.txt").arg(i)));
    copyFiles(crowd);rest(150);
    fake.sent.clear();fake.said.clear();
    check(fake.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && fake.sent.isEmpty() && fake.said.last().contains("More than 96"),"too many files");
    copyFiles({"//server/share/report.txt"});rest(150);
    check(fake.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && fake.sent.isEmpty() && fake.said.last().contains("Copy them to a folder"),"files of a server");
    // Once for each copy, and the key stays here each time.
    const auto count=fake.said.size();
    check(fake.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && fake.said.size()==count && fake.sent.isEmpty(),"said twice");
    copyFiles(crowd);rest(150);
    check(fake.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && fake.said.size()==count+1,"not said for the next copy");
    {
        // A session with the clipboard, but without files.
        qApp->clipboard()->setText("theirs before");
        Side texts(false,2);
        QStringList said;QObject::connect(&texts.tools,&Collaboration::notice,&texts.tools,[&](const QString &t){said.append(t);});
        write(crowd.first(),"one");copyFiles({crowd.first()});rest(150);texts.sent.clear();
        for (int i=0;i<2;++i) check(texts.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && texts.sent.isEmpty(),"the key went to a computer that takes no files");
        check(said.size()==1 && said.first().contains("does not take files"),"what it says without permission for files: "+said.join(" | ").toUtf8());
        qApp->clipboard()->setText("words");
        check(texts.tools.preparePaste(&window,{})==Collaboration::Paste::Wait && Side::text(texts.last('P'))=="words","text without permission for files");
    }
    write(crowd.first(),"one");copyFiles({crowd.first()});rest(150);
    check(fake.tools.preparePaste(&window,{})==Collaboration::Paste::Taken && until(3000,[&]{return std::any_of(fake.sent.begin(),fake.sent.end(),[](const QByteArray &m){return m.startsWith("\x04O");});}),"one file goes as ever");
    qApp->clipboard()->setText("text");rest(150);
    check(fake.tools.preparePaste(&window,{})!=Collaboration::Paste::Taken,"text goes as ever");
    qInfo()<<"Files that cannot go are named instead of pasting something older";
}
// Wayland: only the program in front may place anything.
void waiting() {
    QTemporaryDir dir;
    write(dir.filePath("late.txt"),"late");
    auto &clip=LocalClipboard::shared();
    bool front=true;
    clip.setGate([&]{return front;});
    const auto normal=qScopeGuard([&]{clip.setGate({});});
    {
        Duo duo;
        duo.viewer.tools.setFront(true);duo.copy({dir.filePath("late.txt")});
        const auto *there=qApp->clipboard()->mimeData();
        const auto revision=clip.revision();
        check(there->hasUrls() && there->hasFormat("x-special/gnome-copied-files") && there->urls().isEmpty() && there->data("x-special/gnome-copied-files").isEmpty() && !there->hasImage() && there->text().isEmpty(),"the place for the files");
        front=false;duo.viewer.tools.setFront(false);
        check(until(8000,[]{return arrived(1);}) && qApp->clipboard()->mimeData()==there && clip.revision()==revision,"what is there does not name the files");
        check(inside(places().first())=="late" && there->data("x-special/gnome-copied-files")=="copy\n"+QUrl::fromLocalFile(places().first()).toEncoded() && duo.viewer.told("on your clipboard"),"the files");
        const auto paths=places();
        front=true;duo.viewer.tools.setFront(true);
        check(qApp->clipboard()->mimeData()!=there && places()==paths && inside(paths.first())=="late" && clip.author()==&duo.viewer.tools,"placed again with the window in front");
        QWidget window;
        check(duo.viewer.tools.preparePaste(&window,{})==Collaboration::Paste::Now,"a paste over there");
    }
    {
        // Gone before the copy was known: there is no place for them.
        Duo duo;
        duo.leave();front=false;
        duo.copy({dir.filePath("late.txt")});rest(100);
        check(!duo.viewer.count("\x04Gc") && duo.viewer.told("Get copied files"),"files came that cannot be pasted");
        front=true;duo.viewer.tools.fetchCopies();
        check(until(8000,[]{return arrived(1);}),"files chosen in the menu");
    }
    qApp->clipboard()->setText("x");rest(120);QDir(CopiedFolder::home()).removeRecursively();
    qInfo()<<"Where only the window in front may place something, its place answers later";
}
// Only what this app made goes, and only when its time is over.
void sweeping() {
    const auto base=CopiedFolder::home();
    QTemporaryDir outside;
    write(outside.filePath("precious.txt"),"precious");
    const auto at=[&](const char *name){return base+'/'+name;};
    write(at("files-old1/a.txt"),"a");write(at("files-old1/deep/er/b.txt"),"b");write(at("files-new1/a.txt"),"a");
    write(at("files-OTHER/a.txt"),"a");write(at("mine/a.txt"),"a");write(at("files-plain"),"a file");
    bool links=false;
#ifndef Q_OS_WIN
    links=QFile::link(outside.path(),at("files-link")) && QFile::link(outside.path(),at("files-old1/way")) && QFile::link(outside.filePath("precious.txt"),at("files-old1/one"));
    check(links,"links for the test");
#endif
    // Kept as long as it needs: a minute more for each 60 MB.
    write(at("files-big1/a.txt"),{});QFile(at("files-big1/a.txt")).resize(2'000'000'000);
    for (const char *name:{"files-old1","files-OTHER","mine","files-big1"}) setAge(at(name),1200);
    CopiedFolder::sweep();
    check(until(5000,[&]{return !QFileInfo::exists(at("files-old1"));}),"an old folder stays");
    rest(200);
    for (const char *name:{"files-new1","files-OTHER","mine","files-plain","files-big1"}) check(QFileInfo::exists(at(name)),QByteArray("removed: ")+name);
    check(inside(outside.filePath("precious.txt"))=="precious" && (!links || QFileInfo(at("files-link")).isSymLink()),"something outside of the folder is gone");
    // From the year 2050, as a clock that was wrong left it.
    setAge(at("files-new1"),-86400*365*20);setAge(at("files-big1"),7200);
    CopiedFolder::sweep();
    check(until(5000,[&]{return !QFileInfo::exists(at("files-new1")) && !QFileInfo::exists(at("files-big1"));}),"a folder from the future stays");
    // What an earlier run left on the clipboard can still be pasted.
    write(at("files-last1/a.txt"),"a");write(at("files-last2/a.txt"),"a");setAge(at("files-last1"),5000);setAge(at("files-last2"),6000);
    auto *left=new QMimeData;left->setData(ClipboardText::marker,"from an earlier run");qApp->clipboard()->setMimeData(left);
    CopiedFolder::sweep();
    check(until(5000,[&]{return !QFileInfo::exists(at("files-last2"));}) && QFileInfo::exists(at("files-last1")),"the files of an earlier run");
    qApp->clipboard()->setText("x");CopiedFolder::sweep();
    check(until(5000,[&]{return !QFileInfo::exists(at("files-last1"));}),"the files of an earlier run stay");
    // Made and never shown, and made and shown.
    auto one=CopiedFolder::make(),two=CopiedFolder::make();
    check(one && two && one->path()!=two->path() && one->files().isEmpty(),"new folders");
    write(one->path()+"/a.txt","a");write(two->path()+"/b.txt","b");write(two->path()+"/.hidden","b");
    check(two->files().size()==1 && QFileInfo(two->files().first()).fileName()=="b.txt","the files in a folder");
    const auto first=one->path(),second=two->path();
    setAge(second,9000);CopiedFolder::sweep();rest(200);
    check(QFileInfo::exists(second),"a folder in use is gone");
    two->show();one.reset();two.reset();
    check(until(5000,[&]{return !QFileInfo::exists(first);}) && QFileInfo::exists(second),"what nobody could paste stays, or the other one goes");
    QDir(base).removeRecursively();
    qInfo()<<"Old folders go, and nothing else";
}
// Each part stands for itself, so one that fails hides none of the others.
void copiedFiles() {
    int failed=0;
    for (const auto part:{&lending,&fetching,&interrupting,&passing,&lying,&refusing,&waiting,&sweeping}) {
        QDir(CopiedFolder::home()).removeRecursively();
        QElapsedTimer clock;clock.start();
        try {part();} catch (const std::exception &e) {++failed;qCritical()<<e.what();}
        qApp->clipboard()->setText("between two parts");rest(120);
        qInfo()<<"  took"<<clock.elapsed()<<"ms";
    }
    check(!failed,"copied files");
}
}
