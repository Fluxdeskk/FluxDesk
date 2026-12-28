// The window for shared code: what is on the screen is what is in the document,
// for everyone and at every moment, and each key does what an editor's does.
// With --pictures FOLDER it only draws staged windows to look at.
#include "docwire.h"
#include "codewindow.h"
#include "saveddevices.h"
#include "design.h"
#include "language.h"
#include <QAbstractListModel>
#include <QApplication>
#include <QTextLayout>
#include <QElapsedTimer>
#include <QShortcut>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QContextMenuEvent>
#include <QEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QTextBlock>
#include <cmath>
namespace {
void press(QWidget *w,int key,Qt::KeyboardModifiers mods={},const QString &text={}) {
    QKeyEvent down(QEvent::KeyPress,key,mods,text);QApplication::sendEvent(w,&down);
    QKeyEvent up(QEvent::KeyRelease,key,mods,text);QApplication::sendEvent(w,&up);
}
void write(CodeEditor &e,const QString &text) {
    for (const auto c:text) {
        if (c=='\n') press(&e,Qt::Key_Return,{},"\r");
        else if (c=='\t') press(&e,Qt::Key_Tab,{},"\t");
        else press(&e,c.toUpper().unicode(),{},c);
    }
}
void put(CodeEditor &e,int at,int anchor=-1) {
    QTextCursor c(e.document());c.setPosition(anchor<0?at:anchor);c.setPosition(at,QTextCursor::KeepAnchor);e.setTextCursor(c);
}
QString shown(const CodeEditor &e) {return e.toPlainText();}
void same(const CodeEditor &e,const QString &text,const char *reason) {
    if (shown(e)!=text) qWarning().noquote()<<"Shown:"<<shown(e)<<"\nWanted:"<<text;
    check(shown(e)==text && e.doc()->text()==text,reason);
}
double bright(QColor c) {
    const auto f=[](double v){return v<=.03928?v/12.92:std::pow((v+.055)/1.055,2.4);};
    return .2126*f(c.redF())+.7152*f(c.greenF())+.0722*f(c.blueF());
}
double contrast(QColor a,QColor b) {const auto x=bright(a),y=bright(b);return (std::max(x,y)+.05)/(std::min(x,y)+.05);}
void themes() {
    for (const auto &t:CodeTheme::all()) {
        const auto fine=[&](QColor a,QColor b,double least,const QString &what){
            if (contrast(a,b)<least) {qWarning().noquote()<<t.name<<what<<contrast(a,b);check(false,"A color cannot be read well");}
        };
        for (int i=0;i<Syntax::looks;++i) {fine(t.looks[size_t(i)],t.paper,4.5,QString("look %1").arg(i));fine(t.looks[size_t(i)],t.line,4.4,QString("look %1 on the line").arg(i));}
        fine(t.ink,t.paper,7,"ink");fine(t.numbers,t.margin,4.5,"numbers");fine(t.selected,t.selection,4.5,"selection");
        fine(t.ink,t.found,4.5,"found");fine(t.ink,t.current,4.5,"current");
        QSet<QRgb> people;
        for (int i=0;i<12;++i) {fine(t.person(i),t.paper,3,"person");fine(t.person(i),t.dark?Qt::black:Qt::white,4.5,"name");people.insert(t.person(i).rgb());}
        check(people.size()==12,"Two people have the same color");
    }
}
void keysOf() {
    SharedDocs docs(QDir::temp().filePath("flux-code-keys"));
    CodeEditor e;e.resize(700,400);
    auto *doc=docs.create("a.cpp");
    e.setDoc(doc);
    check(e.language().id=="cpp" && !e.isReadOnly(),"The language or the right to write is wrong");
    write(e,"int f(");same(e,"int f()","A bracket does not close");
    write(e,") {\nreturn \"a");
    same(e,"int f() {\n    return \"a\"\n}","Enter between brackets, or quotes, are wrong");
    write(e,"\";");same(e,"int f() {\n    return \"a\";\n}","Typing over the closing quote is wrong");
    press(&e,Qt::Key_Down);press(&e,Qt::Key_End);write(e,"\nif (x) {\n");
    same(e,"int f() {\n    return \"a\";\n}\nif (x) {\n    \n}","A second block is wrong");
    press(&e,Qt::Key_Backspace);same(e,"int f() {\n    return \"a\";\n}\nif (x) {\n\n}","Backspace does not go back one step");
    e.setDoc(nullptr);
    doc=docs.create("b.cpp","one\n  two\nthree\n");e.setDoc(doc);
    put(e,1,8);e.toggleComment();same(e,"// one\n//   two\nthree\n","Comments are wrong");
    e.toggleComment();same(e,"one\n  two\nthree\n","Comments do not go away");
    e.undo();e.undo();same(e,"one\n  two\nthree\n","Undo of comments is not one step each");
    put(e,1,8);e.indent(true);same(e,"    one\n      two\nthree\n","Indenting is wrong");
    e.indent(false);same(e,"one\n  two\nthree\n","Indenting less is wrong");
    put(e,1);e.moveLines(true);same(e,"  two\none\nthree\n","Moving a line down is wrong");
    check(e.textCursor().position()==7,"The cursor does not move along");
    e.moveLines(false);same(e,"one\n  two\nthree\n","Moving a line up is wrong");
    e.copyLines(true);same(e,"one\none\n  two\nthree\n","Copying a line is wrong");
    e.deleteLines();same(e,"one\n  two\nthree\n","Deleting a line is wrong");
    put(e,int(shown(e).size()));e.deleteLines();same(e,"one\n  two\nthree","Deleting the last line is wrong");
    put(e,4);press(&e,Qt::Key_Home);check(e.textCursor().positionInBlock()==2,"Home does not go to the text");
    press(&e,Qt::Key_Home);check(e.textCursor().positionInBlock()==0,"Home does not go to the start");
    put(e,0,3);write(e,"(");same(e,"(one)\n  two\nthree","A selection is not put in brackets");check(e.textCursor().selectedText()=="one","The selection is lost");
    e.undo();
    // Paste with other line ends is one step.
    e.setDoc(nullptr);doc=docs.create("c.txt","x");e.setDoc(doc);put(e,1);
    QApplication::clipboard()->setText("a\r\nb\rc");e.paste();same(e,"xa\nb\nc","Pasted line ends are wrong");
    e.undo();same(e,"x","Paste is not one step");e.redo();same(e,"xa\nb\nc","Redo is wrong");
    check(e.textCursor().position()==6,"The cursor is not where redo took place");
    e.copyLines(true);
    // Tabs.
    doc->setIndent(4,true);put(e,0);write(e,"\t");check(shown(e).startsWith("\tx"),"Tab does not write a tab");
    // Find and replace.
    e.setDoc(nullptr);doc=docs.create("d.txt","cat Cat concat\ncat 12 34\n");e.setDoc(doc);
    e.search({"cat"});check(e.matchCount()==4,"Finding is wrong");
    e.search({"cat",true});check(e.matchCount()==3,"Capital letters do not count");
    e.search({"cat",true,true});check(e.matchCount()==2,"Whole words are wrong");
    check(e.step(false) && e.matchIndex()==1 && e.step(false) && e.matchIndex()==2 && e.step(false) && e.matchIndex()==1 && e.step(true) && e.matchIndex()==2,"Going through the matches is wrong");
    check(e.replaceAll("dog")==2,"Replacing all is wrong");same(e,"dog Cat concat\ndog 12 34\n","Replacing all is wrong");
    e.undo();same(e,"cat Cat concat\ncat 12 34\n","Replacing all is not one step");
    e.search({"(\\d+) (\\d+)",false,false,true});check(e.matchCount()==1 && e.replaceAll("$2-$1")==1,"An expression is wrong");same(e,"cat Cat concat\ncat 34-12\n","Parts of what was found are wrong");
    e.search({"(",false,false,true});check(e.badPattern() && !e.matchCount(),"A broken expression is not noticed");
    e.search({});
    e.setDoc(nullptr);
}
// Two people in one document, each in a window, while the messages cross.
void twoWindows(quint32 seed) {
    dice.seed(seed);
    Someone anna("Anna"),ben("Ben");
    Joined a(anna,ben);calm();
    QString start;for (int i=0;i<60;++i) start+=QString("line %1 { a; /* b */ }\n").arg(i);
    auto *doc=anna.docs->create("x.cpp",start);
    anna.docs->share(doc,nullptr,true);calm();
    CodeEditor ea,eb;ea.resize(600,300);eb.resize(600,300);
    ea.show();eb.show();
    ea.setDoc(doc);eb.setDoc(ben.doc(doc->id));
    auto look=ea.look();look.pairs=false;ea.setLook(look);eb.setLook(look);
    for (int n=0;n<220;++n) {
        auto &e=dice.bounded(2)?ea:eb;
        const int size=int(shown(e).size());
        switch (dice.bounded(12)) {
        case 0: e.undo();break;
        case 1: e.redo();break;
        case 2: put(e,dice.bounded(size+1),dice.bounded(size+1));break;
        case 3: put(e,dice.bounded(size+1));break;
        case 4: e.toggleComment();break;
        case 5: e.moveLines(dice.bounded(2));break;
        case 6: press(&e,Qt::Key_Backspace);break;
        case 7: write(e,"\n");break;
        case 8: e.indent(dice.bounded(2));break;
        case 9: {const auto at=e.textCursor().selectionStart();put(e,std::min(size,at+dice.bounded(80)),at);write(e,"*/");break;}
        default: write(e,QString("ab{(\"/*")[dice.bounded(7)]);
        }
        check(shown(e)==e.doc()->text(),"A key changes the screen and the document differently");
        scatter(dice.bounded(10));
        check(shown(ea)==ea.doc()->text() && shown(eb)==eb.doc()->text(),"A change from the other side shows wrong");
        if (n%20==0) {ea.grab();eb.grab();}
    }
    calm();
    check(shown(ea)==shown(eb),"Two windows end up with different texts");
    // What one reads stays in place while the other writes above it, and so does the cursor.
    QApplication::clipboard()->setText(QString("filler\n").repeated(80));put(ea,int(shown(ea).size()));ea.paste();calm();
    const auto text=shown(ea);
    eb.goTo(60);calm();eb.grab();
    const auto before=eb.cursorRect().top(),place=eb.textCursor().position();
    put(ea,0);write(ea,"new\nnew\nnew\n");calm();eb.grab();
    check(eb.textCursor().position()==place+12 && eb.cursorRect().top()==before,"The text jumps when someone writes above");
    check(shown(eb)=="new\nnew\nnew\n"+text,"What was written above is wrong");
    // Only looking.
    doc->setEveryoneEdits(false);calm();
    int locked=0;QObject::connect(&eb,&CodeEditor::locked,&eb,[&]{++locked;});
    const auto kept=shown(eb);
    write(eb,"x\n");press(&eb,Qt::Key_Backspace);eb.undo();eb.toggleComment();eb.paste();
    check(eb.isReadOnly() && shown(eb)==kept && locked>=4,"Someone who only looks can write, or is not told");
    doc->setEveryoneEdits(true);calm();put(eb,0);write(eb,"y");calm();
    check(!eb.isReadOnly() && shown(ea)=="y"+kept,"The right to write does not come back");
    ea.setDoc(nullptr);eb.setDoc(nullptr);
}
template<class T> T *child(QWidget &w,const char *name) {auto *c=w.findChild<T *>(name);if (!c) qFatal("No %s",name);return c;}
void windowOf() {
    Someone anna("Anna"),host("Office-PC");
    CodeWindow w(anna.docs.get());w.show();
    check(!w.doc() && !child<QPushButton>(w,"codeShare")->isVisible(),"An empty window shows a document");
    Joined a(host,anna);calm();
    auto *doc=w.begin();
    check(!doc->live(),"A new document goes to someone it was not opened for");
    anna.docs->share(doc,&a->toHost,true);calm();
    write(*w.editor(),"def f():\nreturn 1");calm();
    auto *there=host.doc(doc->id);
    check(there && there->text()==doc->text() && doc->text().endsWith("return 1"),"It did not arrive");
    auto *about=w.findChild<QLabel *>("codeAbout");
    check(about && about->accessibleName().contains("Office-PC"),"The window does not say with whom");
    auto *name=child<QLineEdit>(w,"codeTitle");
    name->setText("tool.py");name->setModified(true);emit name->editingFinished();calm();
    check(there->title()=="tool.py" && w.windowTitle().startsWith("tool.py"),"The name does not reach the other side");
    child<QCheckBox>(w,"codeViewOnly")->click();calm();
    check(!there->editable(),"View only does not reach the other side");
    {
        CodeWindow other(host.docs.get());other.show();other.setDoc(there);
        {
            // Another viewer whose FluxDesk is older gets nothing of it, and nobody is led to believe so.
            DocLine::grace=0;
            DocLine older(host.docs.get(),true,"Ben");older.setLive(true);calm();
            // Next to a name is the number of that computer, which may have any digit.
            const auto with=other.findChild<QLabel *>("codeAbout")->accessibleName().remove(Saved::ownId());
            check(with.contains("Anna") && !with.contains("Ben") && !with.contains("2"),
                qPrintable("Someone who is left out counts as being there: "+with));
            child<QPushButton>(other,"codeShare")->click();
            QStringList rows;for (auto *m:other.findChildren<QMenu *>()) if (m->isVisible()) {for (auto *a:m->actions()) rows.append(QString("%1 %2 %3").arg(a->text()).arg(a->isChecked()).arg(a->isEnabled()));m->close();}
            DocLine::grace=6000;
            check(rows.size()==2 && rows[0]=="Anna ("+Saved::ownId()+") 1 1" && rows[1].startsWith("Ben (") && rows[1].endsWith(" 0 0"),qPrintable("The Share menu is wrong: "+rows.join(" | ")));
        }
        auto *notice=other.findChild<QFrame *>("sshNotice");
        check(notice->isVisible() && notice->findChild<QLabel *>("text")->text().contains("Anna") && !child<QCheckBox>(other,"codeViewOnly")->isEnabled(),"Someone who only looks is not told why");
        notice->findChild<QPushButton *>()->click();calm();
        check(other.doc()!=there && other.doc()->mine() && other.doc()->text()==there->text() && !notice->isVisible(),"There is no way to a copy");
        other.setDoc(nullptr);
    }
    // Files, with the line ends they had.
    QTemporaryDir files;
    const auto path=files.filePath("win.ini");
    {QFile f(path);f.open(QIODevice::WriteOnly);f.write("\xef\xbb\xbf[a]\r\nb=\xc3\xa4\r\n");}
    w.openFiles({path});
    check(w.doc()->text()=="[a]\nb=ä\n" && w.doc()->crlf() && !w.doc()->live() && w.editor()->language().id=="ini","A file is not opened as it is, or shared at once");
    put(*w.editor(),0);write(*w.editor(),";");
    check(w.saveTo(path),"A file cannot be saved");
    {QFile f(path);f.open(QIODevice::ReadOnly);const auto data=f.readAll();check(data=="\xef\xbb\xbf;[a]\r\nb=\xc3\xa4\r\n" || data=="\xef\xbb\xbf;;[a]\r\nb=\xc3\xa4\r\n","A file is not saved as it was");}
    QString text;
    check(!CodeWindow::decode(QByteArray("\x89PNG\r\n\0\0",8),text) && CodeWindow::decode("caf\xe9",text) && text=="café" && CodeWindow::decode(QByteArray("\xff\xfe" "a\0b\0",6),text) && text=="ab","Reading text is wrong");
    // Not saved here is not called saved.
    {
        QTemporaryDir outer;const auto place=outer.filePath("documents");
        {QFile inTheWay(place);inTheWay.open(QIODevice::WriteOnly);}
        SharedDocs full(place);CodeWindow other(&full);other.resize(1100,700);other.show();other.setDoc(full.create("plan.txt","one"));
        const auto says=[&](const QString &words){for (auto *l:other.findChildren<QLabel *>()) if (l->isVisible() && l->text().contains(words)) return true;return false;};
        check(says("Saved on this computer"),"The window does not say where a document is");
        full.saveAll();
        check(says("Could not save plan.txt") && !says("Saved on this computer"),"The window calls saved what is not");
        QFile::remove(place);full.saveAll();
        check(says("Saved on this computer") && !says("Could not save"),"The window does not see that it could be saved after all");
        other.setDoc(nullptr);
    }
    // The list, by name and by what is inside.
    auto *list=child<QListView>(w,"codeList");
    anna.docs->saveAll();calm();
    const auto names=[&]{QStringList all;for (int i=0;i<list->model()->rowCount();++i) all.append(list->model()->index(i,0).data().toString());all.sort();return all;};
    // It follows a moment after a change.
    const auto shows=[&](const QStringList &wanted){QElapsedTimer t;t.start();while (names()!=wanted && t.elapsed()<4000) {QCoreApplication::processEvents();QThread::msleep(5);}return names()==wanted;};
    check(shows({"tool.py","win.ini"}),qPrintable("The list is wrong: "+names().join(", ")));
    child<QLineEdit>(w,"codeFilter")->setText("tool");check(names()==QStringList{"tool.py"},"Names are not searched");
    child<QLineEdit>(w,"codeFilter")->setText("return 1");
    check(names().isEmpty() && shows({"tool.py"}),"Texts are not searched");
    child<QLineEdit>(w,"codeFilter")->clear();check(names().size()==2,"The whole list does not come back");
    w.setDoc(nullptr);
}
// Whom a page is for, whoever is there or comes later.
void whose() {
    auto &mine=SharedDocs::here();
    const auto window=[]()->CodeWindow & {return *CodeWindow::now();};
    const auto says=[&](const char *words){for (auto *l:window().findChildren<QLabel *>()) if (l->isVisible() && (l->text()+l->accessibleName()).contains(QLatin1String(words))) return true;return false;};
    const auto connect=[&](Someone &to,bool hosting,const QString &name){
        struct Line {QObject here;DocLine near,far;std::deque<QByteArray> there,back;Line(Someone &to,bool hosting,const QString &name):near(&SharedDocs::here(),hosting,name),far(to.docs.get(),!hosting,"Me") {
            QObject::connect(&near,&DocLine::send,&here,[this](const QByteArray &m,bool){there.push_back(m);});QObject::connect(&far,&DocLine::send,&here,[this](const QByteArray &m,bool){back.push_back(m);});}
            void carry() {for (int i=0;i<400;++i) {QCoreApplication::processEvents();while (!there.empty()) {auto m=there.front();there.pop_front();far.receive(m);}while (!back.empty()) {auto m=back.front();back.pop_front();near.receive(m);}if (i%40==39) QThread::msleep(10);}}
            void ready() {near.setLive(true);far.setLive(true);near.setAble(true);far.setAble(true);carry();}};
        auto line=std::make_unique<Line>(to,hosting,name);
        line->near.setName(name,true); // As someone here calls it.
        return line;
    };
    Someone one("One"),two("Two"),ben("Ben");
    {
        // Two computers at once: each gets what the window was opened for.
        auto a=connect(one,false,"One"),b=connect(two,false,"Two");a->ready();b->ready();
        CodeWindow::open(&a->near);a->carry();
        auto *first=window().doc();
        CodeWindow::open(&b->near);b->carry();
        check(window().doc()!=first,"A page for one computer is shown as one for the other");
        write(*window().editor(),"for two");b->carry();a->carry();
        check(two.docs->entries().size()==1 && two.doc(window().doc()->id)->text()=="for two" && one.doc(first->id)->text().isEmpty(),"It went to the wrong computer");
        // Something new from one of them comes before what is open.
        auto *news=one.docs->create("News.txt","look");one.docs->share(news,&a->far,true);a->carry();
        CodeWindow::open(&a->near);
        check(window().doc()->id==news->id && !mine.news(&a->near),"News do not come first, or stay news");
        window().close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
    {
        // Opened before the other side has said what it can.
        auto a=connect(one,false,"One, seen first");a->near.setLive(true);a->far.setLive(true);
        CodeWindow::open(&a->near);
        auto *page=window().doc();
        write(*window().editor(),"early");
        check(says("Waiting for One") && !says("cannot take part"),"The window does not say that it waits");
        a->near.setAble(true);a->far.setAble(true);a->carry();
        check(page->live() && one.doc(page->id) && one.doc(page->id)->text()=="early","It does not go to them once they are ready");
        // The connection breaks and comes back. New pages are for the same computer again.
        a.reset();QCoreApplication::processEvents();
        a=connect(one,false,"One, seen first");a->ready();
        auto *next=window().begin();a->carry();
        check(next->live() && one.doc(next->id),"After a new connection new pages go nowhere");
        window().close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
    {
        // Viewers of this computer: what is written while nobody is there is for nobody.
        auto a=connect(one,true,"Anna");a->ready();
        CodeWindow::open(nullptr);a->carry();
        check(window().doc()->live(),"A viewer does not get the page");
        a.reset();QCoreApplication::processEvents();
        auto *own=window().begin();
        write(*window().editor(),"private");
        check(says("Only on this computer"),"The window does not say that it is private");
        auto b=connect(ben,true,"Ben");b->ready();
        check(!own->live() && ben.docs->entries().isEmpty(),"The next viewer gets what was private");
        window().close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
    {
        // Someone else has it already: whoever is here decides.
        auto a=connect(one,false,"One");a->ready();
        // By its number, as nobody looks at it until the window does. See Page.
        const auto id=mine.create("Plan.txt","both\n")->id;
        mine.share(mine.open(id),&a->near,true);a->carry();
        mine.share(mine.open(id),&a->near,false);a->carry();
        mine.open(id)->edit(0,0,"mine ");
        one.docs->share(one.doc(id),&a->far,true);a->carry();
        CodeWindow::open(&a->near);
        const auto *plan=window().doc();
        check(plan && plan->id==id && !plan->live() && says("wants to go on with this document"),"Nobody asks");
        window().findChild<QFrame *>("sshNotice")->findChild<QPushButton *>()->click();a->carry();
        check(window().doc()==plan && plan->live() && one.doc(id)->text()=="mine both\n","They do not go on together");
        window().close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
    const auto shut=[&]{window().close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);};
    {
        // It goes on where someone left off: the page, the selection, and no page more every time.
        Someone uno("Uno"),due("Due");
        auto a=connect(uno,false,"Uno");a->ready();
        CodeWindow::open(&a->near);a->carry();
        const auto page=window().doc()->id;
        QByteArray text;for (int i=0;i<400;++i) text+="line "+QByteArray::number(i)+"\n";
        write(*window().editor(),text);a->carry();
        window().editor()->setSpot({3012,3020,300});
        const auto spot=window().editor()->spot();
        check(spot.head==3012 && spot.tail==3020 && spot.top>0,"The place cannot be set");
        check(window().windowTitle().contains(Saved::ownId()) && says(qPrintable("Uno ("+Saved::ownId()+")")),"Nobody can tell whose window this is");
        const auto pages=mine.entries().size();
        for (int i=0;i<3;++i) {
            shut();CodeWindow::open(&a->near);a->carry();
            const auto now=window().editor()->spot();
            check(window().doc()->id==page && mine.entries().size()==pages,"Opening it again begins another page");
            check(now.head==spot.head && now.tail==spot.tail && now.top==spot.top,"The selection or the place is gone");
        }
        // Another computer has its own page, and the first one keeps its own.
        auto b=connect(due,false,"Due");b->ready();
        CodeWindow::open(&b->near);b->carry();
        const auto other=window().doc()->id;
        check(other!=page && due.doc(other) && !due.doc(page),"The other computer gets what is not for it");
        CodeWindow::open(&a->near);a->carry();
        check(window().doc()->id==page && window().editor()->spot().head==spot.head,"The first computer has another page now");
        CodeWindow::open(&b->near);b->carry();
        check(window().doc()->id==other,"The second computer has another page now");
        // The connection ends, and another one begins.
        shut();a.reset();QCoreApplication::processEvents();
        a=connect(uno,false,"Uno");a->ready();
        CodeWindow::open(&a->near);a->carry();
        check(window().doc()->id==page && window().doc()->live() && window().editor()->spot().head==spot.head,"After a new connection it does not go on");
        // Days later: what was written alone goes to nobody without a click.
        shut();a.reset();QCoreApplication::processEvents();
        mine.open(page)->stopWaiting();mine.open(page)->edit(0,0,"private ");
        a=connect(uno,false,"Uno");a->ready();
        CodeWindow::open(&a->near);a->carry();
        check(window().doc()->id==page && !window().doc()->live() && says("does not see this page now") && !uno.doc(page)->text().startsWith("private"),"It went there without a word");
        QStringList all;for (const auto &e:mine.entries()) all.append(e.title+" "+QString::number(e.size)+" "+e.from);
        check(mine.entries().size()<=pages+1,qPrintable(QString("There should be %1 pages at most: ").arg(pages+1)+all.join(", ")));
        shut();
    }
    {
        // Someone whose FluxDesk is older: the page stays here, and it is the same one every time.
        DocLine::grace=60;
        Someone old("Old");
        auto a=connect(old,false,"Old");a->near.setLive(true);
        CodeWindow::open(&a->near);
        const auto page=window().doc()->id;write(*window().editor(),"stays here");calm();
        const auto pages=mine.entries().size();
        for (int i=0;i<3;++i) {shut();CodeWindow::open(&a->near);check(window().doc()->id==page && mine.entries().size()==pages,"There is a new page every time");}
        shut();DocLine::grace=6000;
    }
    {
        // The viewers of this computer see its screen. A page for one is not shown to the next.
        Someone eva("Eva"),max("Max");
        auto a=connect(eva,true,"Eva");a->ready();
        CodeWindow::open(nullptr);a->carry();
        const auto page=window().doc()->id;write(*window().editor(),"for Eva");a->carry();
        shut();a.reset();QCoreApplication::processEvents();
        auto b=connect(max,true,"Max");b->ready();
        CodeWindow::open(nullptr);b->carry();
        check(window().doc()->id!=page && !max.doc(page),"The next viewer sees what was for another");
        shut();b.reset();QCoreApplication::processEvents();
        a=connect(eva,true,"Eva");a->ready();
        CodeWindow::open(nullptr);a->carry();
        check(window().doc()->id==page && window().doc()->live(),"The first viewer does not go on");
        shut();
    }
}
// Files as other programs write them, and what one key or another may not do.
void habits() {
    Someone anna("Anna");
    CodeWindow w(anna.docs.get());w.resize(900,600);w.show();
    QTemporaryDir files;
    const auto put=[&](const QString &name,const QByteArray &data){QFile f(files.filePath(name));f.open(QIODevice::WriteOnly);f.write(data);return f.fileName();};
    const auto get=[](const QString &path){QFile f(path);f.open(QIODevice::ReadOnly);return f.readAll();};
    // Whatever new documents begin with, a file stays as it is.
    SharedDocs::setDefaults({"python",2,false,true,true});
    for (const auto &[name,data,text]:{std::tuple{"plain.sh",QByteArray("echo\n"),"echo\n"},{"mark.txt",QByteArray("\xef\xbb\xbf" "a\n"),"a\n"},{"wide.txt",QByteArray("\xff\xfe" "a\0\r\0\n\0",8),"a\n"},
                                       {"old.txt",QByteArray("5 \x80 \x96 caf\xe9\n"),"5 € – café\n"},{"index.html",QByteArray("<!DOCTYPE html>\n"),"<!DOCTYPE html>\n"}}) {
        const auto path=put(name,data);
        w.openFiles({path});
        check(w.doc()->text()==QString::fromUtf8(text) && w.saveTo(path) && get(path)==data,qPrintable(QString("A file changes by being opened and saved: ")+name));
    }
    check(w.editor()->language().id=="html","A file is taken for what new documents begin with");
    SharedDocs::setDefaults({});
    // Something else wrote the file meanwhile.
    const auto shared=put("config.yaml","a: 1\n");
    w.openFiles({shared});
    QThread::msleep(20);put("config.yaml","a: 2 # newer\n");
    write(*w.editor(),"#");
    w.save(false);
    auto *ask=w.findChild<QMessageBox *>();
    check(ask && get(shared)=="a: 2 # newer\n","A newer file is written over without a question");
    ask->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    // No text, and a good file after it.
    w.openFiles({put("film.mp4",QByteArray(20000,'\0')),put("good.txt","good\n")});
    bool told=false;for (auto *l:w.findChildren<QLabel *>()) told|=l->isVisible() && l->text().contains("film.mp4");
    check(told && w.doc()->text()=="good\n","Nobody hears about the file that is no text");
    // A name is for the document it was typed for.
    auto *first=w.doc();
    auto *title=child<QLineEdit>(w,"codeTitle");
    title->setFocus();title->selectAll();title->insert("mine.txt");
    w.begin();
    check(first->title()=="mine.txt" && w.doc()->title()!="mine.txt","A typed name lands on another document");
    // Tab with a whole line, quotes that end, and a picture on the clipboard.
    auto &e=*w.editor();
    write(e,"one\ntwo\n");
    QTextCursor c(e.document());c.setPosition(0);c.setPosition(4,QTextCursor::KeepAnchor);e.setTextCursor(c);
    press(&e,Qt::Key_Tab);
    check(w.doc()->text().contains("one\n") && w.doc()->text().contains("two"),"Tab deletes a line that is selected");
    w.doc()->setLanguage("python");w.begin();w.doc()->setLanguage("python");
    write(e,"print(f\"{name}\")");
    check(w.doc()->text()=="print(f\"{name}\")",qPrintable("Closing quotes leave something: "+w.doc()->text()));
    e.selectAll();
    auto *picture=new QMimeData;picture->setImageData(QImage(4,4,QImage::Format_RGB32));
    QApplication::clipboard()->setMimeData(picture);e.paste();
    check(w.doc()->text()=="print(f\"{name}\")","A picture on the clipboard deletes the text");
    // An expression that never ends, and thousands of texts in one line.
    w.begin();QApplication::clipboard()->setText(QString(30000,'a'));e.paste();
    QElapsedTimer t;t.start();
    e.search({"(a*)*b",false,false,true});
    check(t.elapsed()<4000,"A search takes for ever");
    w.begin();w.doc()->setLanguage("rust");
    QApplication::clipboard()->setText(QString("r\"\"").repeated(20000));e.paste();QCoreApplication::processEvents();
    // The window goes while a menu is open.
    auto *other=new CodeWindow(anna.docs.get());other->show();other->setDoc(anna.docs->create("menu.txt","x"));
    QContextMenuEvent menu(QContextMenuEvent::Mouse,{5,5},other->editor()->mapToGlobal(QPoint(5,5)));
    QApplication::sendEvent(other->editor(),&menu);
    delete other;
    w.setDoc(nullptr);
}
void pictures(const QString &folder) {
    QDir().mkpath(folder);
    Someone anna("Anna Berg"),host("Office-PC"),cleo("Cleo");
    Joined a(host,anna),b(host,cleo);calm();
    const QString code="from dataclasses import dataclass\n\n\n@dataclass\nclass Invoice:\n    \"\"\"One bill, with its lines.\"\"\"\n    number: int\n    lines: list[float]\n    paid: bool = False\n\n    def total(self) -> float:\n        # Rounded once, at the end.\n        return round(sum(self.lines), 2)\n\n\ndef unpaid(invoices: list[Invoice]) -> float:\n    due = 0.0\n    for invoice in invoices:\n        if not invoice.paid:\n            due += invoice.total()\n    return due\n\n\nif __name__ == \"__main__\":\n    print(f\"Due: {unpaid([Invoice(1, [19.99, 5.0])])} €\")\n";
    for (const auto &[name,text]:{std::pair{"Notes for Monday.md","# Monday\n- call Ben\n"},{"schema.sql","SELECT * FROM users;\n"},{"nginx.conf","server {\n    listen 80;\n}\n"},{"deploy.sh","#!/bin/bash\nset -e\n"}}) {auto *d=anna.docs->create(name,text);d->setTitle(name);}
    anna.docs->saveAll();
    auto *doc=anna.docs->create("invoices.py",code);
    anna.docs->share(doc,&a->toHost,true);calm();
    for (auto [who,at]:{std::pair{&host,code.indexOf("due += ")+7},{&cleo,code.indexOf("round(")}}) {auto *d=who->doc(doc->id);d->look(true);d->place(at,who==&cleo?at+20:at);}
    calm();
    CodeWindow w(anna.docs.get());w.resize(1120,700);
    const auto shot=[&](const QString &name){for (int i=0;i<8;++i) {QCoreApplication::processEvents();QThread::msleep(15);}w.grab().save(folder+"/"+name+".png");};
    w.show();shot("empty");
    w.setDoc(doc);put(*w.editor(),int(code.indexOf("def total"))+4);calm();
    for (auto *who:{&host,&cleo}) {auto *d=who->doc(doc->id);const auto p=d->people()[0];d->place(p.head+1,p.tail);}
    calm();shot("light");
    w.findBar(true,true);child<QLineEdit>(w,"codeFilter")->clear();w.editor()->search({"invoice"});
    for (auto *l:w.findChildren<QLineEdit *>()) if (l->placeholderText()=="Find") l->setText("invoice");
    w.editor()->step(false);shot("find");w.findBar(false);
    ui::setDarkMode(true);styleApp();shot("dark");
    w.resize(620,560);shot("narrow-dark");
    ui::setDarkMode(false);styleApp();shot("narrow-light");
    w.resize(1120,700);ui::setTextSize(150);shot("large");ui::setTextSize(100);
    {
        // Made again, as after a change of the text size: the smallest window with the largest text.
        ui::setTextSize(150);
        CodeWindow least(host.docs.get());least.resize(480,340);least.show();least.setDoc(host.doc(doc->id));
        for (int i=0;i<8;++i) {QCoreApplication::processEvents();QThread::msleep(15);}
        least.grab().save(folder+"/least.png");least.setDoc(nullptr);
        ui::setTextSize(100);
    }
    auto look=w.editor()->look();look.theme="sand";w.editor()->setLook(look);shot("sand");look.theme={};w.editor()->setLook(look);
    w.settings();for (int i=0;i<10;++i) {QCoreApplication::processEvents();QThread::msleep(20);}
    if (auto *d=w.findChild<QDialog *>("codeSettings")) {d->grab().save(folder+"/settings.png");d->close();}
    doc->setEveryoneEdits(false);calm();
    CodeWindow other(host.docs.get());other.resize(1000,560);other.show();other.setDoc(host.doc(doc->id));for (int i=0;i<8;++i) {QCoreApplication::processEvents();QThread::msleep(15);}
    other.grab().save(folder+"/view-only.png");
    other.setDoc(nullptr);w.setDoc(nullptr);
}
}
// What the second look at the window found.
void second() {
    const auto wait=[](int ms){QElapsedTimer t;t.start();while (t.elapsed()<ms) QCoreApplication::processEvents(QEventLoop::AllEvents,5);};
    QTemporaryDir files;
    const auto file=[&](const QString &name,const QByteArray &data){QFile f(files.filePath(name));check(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"A file cannot be made");return f.fileName();};
    {
        // A page waits for one computer while the window turns to another.
        auto &mine=SharedDocs::here();
        Someone anna("Anna"),bob("Bob");
        struct Way {QObject here;DocLine near,far;std::deque<QByteArray> there,back;Way(SharedDocs &mine,Someone &to):near(&mine,false,to.name),far(to.docs.get(),true,"Me") {
            QObject::connect(&near,&DocLine::send,&here,[this](const QByteArray &m,bool){there.push_back(m);});QObject::connect(&far,&DocLine::send,&here,[this](const QByteArray &m,bool){back.push_back(m);});near.setLive(true);far.setLive(true);}
            void carry() {for (int i=0;i<200;++i) {QCoreApplication::processEvents();while (!there.empty()) {auto m=there.front();there.pop_front();far.receive(m);}while (!back.empty()) {auto m=back.front();back.pop_front();near.receive(m);}}}
            void ready() {near.setAble(true);far.setAble(true);carry();}};
        DocLine::grace=60000;
        auto a=std::make_unique<Way>(mine,anna),b=std::make_unique<Way>(mine,bob);b->ready();
        CodeWindow::open(&a->near);
        auto &w=*CodeWindow::now();
        QPointer<SharedDoc> page=w.doc();write(*w.editor(),"for Anna only");
        const auto id=page->id;
        CodeWindow::open(&a->near);
        check(w.doc()==page,"Opening it again leaves the page that waits");
        CodeWindow::open(&b->near);b->carry();
        check(w.doc()->id!=id,"A page for one computer is shown as one for the other");
        // Nobody looks at it, so it is put away after two seconds. It goes there all the same.
        QElapsedTimer away;away.start();while (page && away.elapsed()<20000) wait(50);
        check(!page,"A page that nobody looks at is never put away");
        a->ready();b->carry();
        check(anna.docs->entries().size()==1 && anna.doc(id)->text()=="for Anna only" && !bob.doc(id),"What was written for one goes to another, or to nobody");
        // Someone who cannot take part. Whoever comes next gets nothing of it.
        DocLine::grace=60;
        a.reset();b.reset();
        Someone carl("Carl"); // Anna's page would go on with her.
        auto c=std::make_unique<Way>(mine,carl);
        CodeWindow::open(&c->near);
        const auto left=w.doc()->id;write(*w.editor(),"stays here");calm();wait(120);w.begin();
        c->ready();
        check(!carl.doc(left),"It goes to someone after the window said that it stays here");
        w.close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    }
    Someone me("Me");
    CodeWindow w(me.docs.get());w.show();
    // Files.
    const auto open=[&](const QString &path){w.openFiles({path});return w.doc();};
    auto *mixed=open(file("mixed.txt","a\r\nb\nc\n"));
    check(mixed && mixed->file.isEmpty() && !mixed->crlf(),"Save would change a file with two kinds of line ends without a word");
    auto *plain=open(file("plain.txt","a\r\nb\r\n"));
    check(plain && plain->crlf() && CodeWindow::encode(plain)=="a\r\nb\r\n" && plain->file.endsWith("plain.txt"),"A file does not come back as it was");
    check(open(file("Makefile","all:\n\tcc a.c\n"))->tabs(),"A Makefile gets spaces");
    const auto all=me.docs->entries().size();
    open(file("long.json",QByteArray(600000,'x')));
    check(me.docs->entries().size()==all && w.doc()->title()=="Makefile","A line that takes minutes to show is opened");
    // What was saved is known the next time as well, and another document can be open by then.
    auto *diary=me.docs->create("diary","dear diary"),*news=me.docs->create("news","news");
    w.setDoc(news);
    check(w.saveTo(files.filePath("diary.txt"),diary) && news->file.isEmpty() && diary->file.endsWith("diary.txt"),"The file belongs to what is open by chance");
    QFile written(files.filePath("diary.txt"));
    check(written.open(QIODevice::ReadOnly) && written.readAll()=="dear diary","Another document was written");
    me.docs->saveAll();
    {SharedDocs later(me.folder.path());auto *d=later.open(diary->id);check(d && d->file==diary->file && d->mark==diary->mark && !d->mark.isEmpty(),"The next time it takes its own file for one that someone else changed");}
    // The name stays with Escape.
    auto *name=child<QLineEdit>(w,"codeTitle");w.activateWindow();
    for (int i=0;i<100 && !name->hasFocus();++i) {name->setFocus();wait(10);}
    check(name->hasFocus(),"The window does not get the keyboard");
    name->setText("nonsense");name->setModified(true);
    int escapes=0;
    for (auto *s:w.findChildren<QShortcut *>()) escapes+=s->key()==QKeySequence(Qt::Key_Escape);
    for (auto *a:w.QWidget::actions()) if (a->shortcut()==QKeySequence(Qt::Key_Escape)) {++escapes;a->trigger();}
    check(escapes==1,"Two things want the same key, so neither gets it");
    check(news->title()=="news" && name->text()=="news","Escape does not leave the name alone");
    // Expressions that also match nothing.
    write(*w.editor()," one\ntwo  \n");
    for (const char *p:{".*","\\s*$","[ \\t]*$","\\w*"}) {
        w.editor()->search({p,false,false,true});wait(150);
        check(!w.editor()->hardPattern() && !w.editor()->badPattern(),"An everyday expression is too complex");
    }
    check(w.editor()->replaceAll("x")>0,"It replaces nothing");
    // What is being composed goes along when someone breaks the line in front of it.
    auto *both=me.docs->create("both","ab");w.setDoc(both);
    QTextCursor at(w.editor()->document());at.movePosition(QTextCursor::End);w.editor()->setTextCursor(at);
    QInputMethodEvent compose("ni",{});QApplication::sendEvent(w.editor(),&compose);
    Someone other("Other");Joined line(me,other);calm();me.docs->share(both,nullptr,true);calm();
    other.doc(both->id)->edit(1,0,"\n");calm();
    const auto first=w.editor()->document()->firstBlock();
    check(first.layout()->preeditAreaText().isEmpty() && first.next().layout()->preeditAreaText()=="ni" && w.editor()->toPlainText()=="a\nb","What is being composed stays in the line above");
    QInputMethodEvent commit;commit.setCommitString(QString(QChar(0x2028))+"y");QApplication::sendEvent(w.editor(),&commit);
    check(w.editor()->toPlainText()==both->text(),"The window shows something else than the document");
    // Someone makes a line that nobody can look at.
    other.doc(both->id)->edit(0,0,QString(600000,'z'));calm();
    check(!w.doc(),"A line without end stays in the window");
    w.setDoc(both);check(!w.doc(),"It is opened again");
    {
        // What was written here alone while the owner turned it to view only is a document of its own, and the window leads there.
        Someone olga("Olga");
        auto with=std::make_unique<Joined>(olga,me);calm();
        const Page hers(olga,olga.docs->create("Rules","start\n")->id);olga.docs->share(hers,nullptr,true);calm();
        w.setDoc(me.doc(hers.id));
        with.reset();calm();
        put(*w.editor(),0);write(*w.editor(),"alone\n");
        hers->setEveryoneEdits(false);
        with=std::make_unique<Joined>(olga,me);calm(9);
        const auto *notice=w.findChild<QFrame *>("sshNotice");
        check(w.editor()->toPlainText()=="start\n" && !notice->isHidden() && notice->findChild<QLabel *>()->text().contains("Copy of Rules"),"Nobody hears where their text is");
        notice->findChild<QPushButton *>()->click();calm();
        check(w.doc() && w.doc()->mine() && w.editor()->toPlainText()=="alone\nstart\n","The notice does not lead to the text");
        w.setDoc(nullptr);with.reset();calm();
    }
    DocLine::grace=6000;
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    qSetMessagePattern("%{message}");
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("FluxDesk tests");QCoreApplication::setApplicationName("code window");
    QSettings().clear();
    if (qEnvironmentVariableIsSet("FLUXDESK_LANGUAGE")) Language::start();
    styleApp();ui::setDarkMode(false);
    try {
        const auto args=app.arguments();
        if (args.value(1)=="--pictures") {pictures(args.value(2,"pictures"));return 0;}
        const auto runs=[&](const char *part){return args.size()<2 || args[1]==QLatin1String(part);};
        if (runs("themes")) themes();
        if (runs("keys")) keysOf();
        if (runs("two")) for (quint32 seed=args.size()>2?args[2].toUInt():1,last=args.size()>2?seed:4;seed<=last;++seed) twoWindows(seed);
        if (runs("window")) windowOf();
        if (runs("whose")) whose();
        if (runs("habits")) habits();
        if (runs("second")) second();
        qInfo()<<"Code window passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        delete CodeWindow::now();
        return 1;
    }
}
