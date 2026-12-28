#include "codeeditor.h"
#include "design.h"
#include "language.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFontDatabase>
#include <QMenu>
#include <QMimeData>
#include <QNativeGestureEvent>
#include <QInputMethod>
#include <QGuiApplication>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QTextBlock>
#include <QTextLayout>
#include <algorithm>
#include <cmath>

namespace flux {
namespace {
constexpr int smallest=8,tallest=48;
constexpr int shownFor=2600;     // Milliseconds that a name stays at a cursor after it moved.
constexpr int mostMarked=200000; // Matches of a search.
qint64 clockNow() {return QDateTime::currentMSecsSinceEpoch();}
bool blankSign(QChar c) {return c==' ' || c=='\t';}

// The strip with the line numbers.
class Margin final : public QWidget {
public:
    explicit Margin(CodeEditor *editor):QWidget(editor),editor(editor) {setCursor(Qt::ArrowCursor);setAttribute(Qt::WA_OpaquePaintEvent);}
    QSize sizeHint() const override {return {editor->marginWidth(),0};}
protected:
    void paintEvent(QPaintEvent *event) override {editor->paintMargin(event);}
    void wheelEvent(QWheelEvent *event) override {QApplication::sendEvent(editor->viewport(),event);}
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button()!=Qt::LeftButton) return;
        const int line=editor->lineAt(int(event->position().y()));
        if (!(event->modifiers()&Qt::ShiftModifier)) from=line;
        editor->selectLines(from,line);editor->setFocus();
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (event->buttons()&Qt::LeftButton) editor->selectLines(from,editor->lineAt(int(event->position().y())));
    }
private:
    CodeEditor *const editor;
    int from=0;
};
CodeTheme make(const char *id,const QString &name,bool dark,std::array<const char *,11> parts,std::array<const char *,Syntax::looks> looks) {
    CodeTheme t;
    t.id=QString::fromLatin1(id);t.name=name;t.dark=dark;
    QColor *const all[]={&t.paper,&t.ink,&t.margin,&t.numbers,&t.line,&t.selection,&t.selected,&t.found,&t.current,&t.pair,&t.guide};
    for (size_t i=0;i<parts.size();++i) *all[i]=QColor(QLatin1String(parts[i]));
    for (size_t i=0;i<looks.size();++i) t.looks[i]=QColor(QLatin1String(looks[i]));
    return t;
}
}

// Text on its paper reaches 4.5:1 in every theme, see tests/codewindow.cpp.
// The colors stand in the order of CodeTheme and of Syntax::Look.
const QList<CodeTheme> &CodeTheme::all() {
    static const QList<CodeTheme> themes{
        make("light",tr("Light"),false,{"#ffffff","#0b1220","#e9edf4","#4d5b73","#eef2f9","#1d3f8f","#ffffff","#ffe27a","#ffab40","#bccdf2","#d5dbe6"},
             {"#0b1220","#0b3fc0","#04646b","#8a1c5a","#9a3a00","#0b6b2f","#a03c00","#566275","#6a2bb3","#8a4b00","#a3142b","#7a3e00","#6b5a00","#0b3fc0","#04646b","#0b6b2f","#a3142b"}),
        make("dark",tr("Dark"),true,{"#0a0a0b","#f2f2f4","#131315","#95959f","#1a1a1d","#55555f","#ffffff","#54470a","#805c08","#46464e","#2d2d32"},
             {"#f2f2f4","#ff9d5c","#f2d06b","#ff9ac1","#ffb86b","#9fe08a","#e6ff8a","#94949e","#7ee0c3","#ffd9a0","#ff8f8f","#f2d06b","#c9b458","#ffffff","#7ee0c3","#7fe39a","#ff97a6"}),
        make("strong-light",tr("High contrast, light"),false,{"#ffffff","#000000","#dfe5ee","#1c283d","#e6ecf6","#000000","#ffffff","#ffd83d","#ff9b2e","#a5bbea","#97a3b8"},
             {"#000000","#062c86","#003f44","#5e0a3c","#6b2600","#034a1c","#6b2600","#38435a","#43128a","#5c3000","#7a081a","#5c2c00","#463a00","#062c86","#003f44","#034a1c","#7a081a"}),
        make("strong-dark",tr("High contrast, dark"),true,{"#000000","#ffffff","#161616","#d0d0d8","#1f1f23","#ffffff","#000000","#5a4a00","#7d5600","#5a5a64","#4c4c54"},
             {"#ffffff","#ffb37a","#ffe27a","#ffb3d4","#ffc890","#b6f5a2","#eaffa0","#c2c2cc","#9ff5da","#ffe3b8","#ffb1bc","#ffe27a","#e6d27a","#ffffff","#9ff5da","#a6f5ba","#ffb1bc"}),
        make("sand",tr("Sand"),false,{"#faf3e3","#2b2118","#efe4cb","#6b5b42","#f3e8cf","#7a4a12","#ffffff","#ffdf8a","#f7b250","#e0cb97","#ded0ae"},
             {"#2b2118","#8a2f0a","#6b4a00","#8a1c5a","#9a3a00","#3f6212","#9a3a00","#6d5e47","#125e5a","#7c4a00","#9c1c2e","#6b4a00","#5c5200","#8a2f0a","#125e5a","#3f6212","#9c1c2e"}),
        make("ember",tr("Ember"),true,{"#1b1310","#f6e9df","#241a16","#ab988c","#2a1f1a","#8a4a24","#ffffff","#5c4310","#7d540f","#5a4034","#3d2e27"},
             {"#f6e9df","#ff9d6e","#f5c97a","#ff9ac1","#ffb86b","#b9d77c","#e8e08a","#b09d92","#f7d9a8","#ffc9a0","#ff9a9a","#f5c97a","#d6b35c","#ffe6c9","#8fdcc4","#a5dc8a","#ff9a9a"}),
        make("forest",tr("Forest"),true,{"#0d1511","#e6f2ea","#131e18","#8fa99b","#18261f","#2e6b4c","#ffffff","#4a4a10","#635d16","#2f4a3c","#263a2f"},
             {"#e6f2ea","#7ee0a0","#d9e27a","#f5b8a0","#f2cf7a","#c3e88d","#f0f0a0","#93ad9e","#8fe6d2","#e6dca0","#ff9e8f","#d9e27a","#c0c86a","#d8ffe6","#8fe6d2","#8fe89a","#ff9e8f"}),
        make("ocean",tr("Ocean"),true,{"#0b1424","#e3ecf8","#101c30","#8ea2c0","#15243d","#2b5aa8","#ffffff","#4f4a18","#6b5d18","#2b4066","#24364f"},
             {"#e3ecf8","#8fbcff","#7fdbe0","#f5a9c8","#ffc07a","#a9e28f","#ffe08a","#96abc9","#c0b0ff","#ffd6a0","#ff9aa5","#7fdbe0","#d9c27a","#ffffff","#7fdbe0","#9be89a","#ff9aa5"}),
        make("screen",tr("Green screen"),true,{"#020a04","#63f08a","#06140a","#49b86a","#0a1d10","#1f7a3c","#ffffff","#3c5a10","#4a6410","#17502a","#12351e"},
             {"#63f08a","#a8ffbe","#8af5a8","#d8ff9e","#d8ff9e","#5ae080","#c4ff8a","#4cbd6e","#b8ffd0","#8af5a8","#a8ffbe","#8af5a8","#66d687","#d0ffdc","#b8ffd0","#a8ffbe","#ffb86b"}),
        make("print",tr("Black on white"),false,{"#ffffff","#101010","#f0f0f0","#5a5a60","#f3f3f3","#2b2b2b","#ffffff","#ffe27a","#ffab40","#cccccc","#dcdcdc"},
             {"#101010","#101010","#101010","#101010","#101010","#101010","#101010","#5a5a60","#101010","#101010","#101010","#101010","#101010","#000000","#101010","#101010","#5a5a60"})};
    return themes;
}
const CodeTheme &CodeTheme::find(const QString &id) {
    const auto wanted=id.isEmpty()?(ui::highContrast()?ui::darkMode()?"strong-dark":"strong-light":ui::darkMode()?"dark":"light"):id;
    for (const auto &t:all()) if (t.id==wanted) return t;
    return find({});
}
QColor CodeTheme::person(int color) const {
    static constexpr const char *deep[]={"#c21f32","#147a3b","#b34a00","#7a2bbf","#00727a","#b3186f","#6b6a00","#1a4fc4","#7a4a1e","#3f7a00","#8a1240","#42526b"};
    static constexpr const char *bright[]={"#ff7b86","#62d98a","#ff9d4d","#c79bff","#4fd6dd","#ff86c3","#d6d24a","#8fb2ff","#e0a878","#a8e04a","#ff9fbc","#b6c3d8"};
    return QColor(QLatin1String((dark?bright:deep)[size_t(std::abs(color)%12)]));
}
CodeLook CodeLook::load() {
    const QSettings s;
    CodeLook l;
    l.theme=s.value("code/theme").toString();l.font=s.value("code/font").toString();l.size=qBound(smallest,s.value("code/size",14).toInt(),tallest);
    l.wrap=s.value("code/wrap",false).toBool();l.numbers=s.value("code/numbers",true).toBool();l.blanks=s.value("code/blanks",false).toBool();
    l.guides=s.value("code/guides",true).toBool();l.pairs=s.value("code/pairs",true).toBool();
    return l;
}
void CodeLook::save() const {
    QSettings s;
    s.setValue("code/theme",theme);s.setValue("code/font",font);s.setValue("code/size",size);s.setValue("code/wrap",wrap);
    s.setValue("code/numbers",numbers);s.setValue("code/blanks",blanks);s.setValue("code/guides",guides);s.setValue("code/pairs",pairs);
}

CodeEditor::CodeEditor(QWidget *parent):QPlainTextEdit(parent),grammar(&Syntax::find({})),colors(&CodeTheme::find({})),margin(new Margin(this)) {
    setObjectName("codeEditor");setAccessibleName(tr("Shared code"));
    setFrameShape(QFrame::NoFrame);setCursorWidth(2);setMouseTracking(true);
    // Undo belongs to the document, which knows whose change is whose.
    setLayoutDirection(Qt::LeftToRight); // Code runs that way in every language.
    setUndoRedoEnabled(false);setReadOnly(true);
    viewport()->setMouseTracking(true);
    connect(document(),&QTextDocument::contentsChange,this,&CodeEditor::typed);
    connect(this,&QPlainTextEdit::cursorPositionChanged,this,&CodeEditor::tellPlace);
    connect(this,&QPlainTextEdit::selectionChanged,this,&CodeEditor::tellPlace);
    connect(this,&QPlainTextEdit::blockCountChanged,this,[this]{setViewportMargins(marginWidth(),0,0,0);});
    connect(this,&QPlainTextEdit::updateRequest,this,[this](const QRect &rect,int dy){
        if (dy) margin->scroll(0,dy);
        else margin->update(0,rect.y(),margin->width(),rect.height());
    });
    connect(verticalScrollBar(),&QAbstractSlider::actionTriggered,this,[this]{if (following) {following=0;emit followEnded();}});
    coloring.setSingleShot(true);coloring.setInterval(0);
    connect(&coloring,&QTimer::timeout,this,[this]{if (colorTo(document()->blockCount(),clockNow()+8)<document()->blockCount()) coloring.start();});
    searching.setSingleShot(true);searching.setInterval(120);
    connect(&searching,&QTimer::timeout,this,&CodeEditor::findMatches);
    guessing.setSingleShot(true);guessing.setInterval(700);
    connect(&guessing,&QTimer::timeout,this,&CodeEditor::findLanguage);
    labels.setSingleShot(true);
    connect(&labels,&QTimer::timeout,this,&CodeEditor::labelTimer);
    applyLook();
}
CodeEditor::~CodeEditor() {
    if (shared) {shared->disconnect(this);shared->look(false);}
}
void CodeEditor::setDoc(SharedDoc *doc) {
    if (shared==doc) return;
    if (shared) {shared->disconnect(this);shared->look(false);}
    shared=nullptr;
    following=0;closers.clear();seen.clear();matches.clear();pairAt={-1,-1};
    applying=true;known=0;
    setPlainText(doc?doc->text():QString());
    applying=false;
    shared=doc;
    colorAll();
    if (!doc) {setRights();return;}
    doc->look(true);
    connect(doc,&SharedDoc::edited,this,qOverload<const QList<SharedText::Edit> &,qsizetype>(&CodeEditor::follow));
    connect(doc,&SharedDoc::accessChanged,this,&CodeEditor::setRights);
    connect(doc,&SharedDoc::sharingChanged,this,&CodeEditor::setRights);
    connect(doc,&QObject::destroyed,this,&CodeEditor::setRights);
    connect(doc,&SharedDoc::traitsChanged,this,[this]{applyLook();findLanguage();});
    const auto people=[this]{
        const auto now=clockNow();
        for (const auto &p:shared->people()) if (!p.me) {
            auto &s=seen[p.id];
            if (s.head!=p.moves) {s.head=p.moves;if (p.moves) s.moved=now;}
            if (p.id==following && p.head>=0) goToPerson(p.id);
        }
        labelTimer();
        viewport()->update();margin->update();
    };
    connect(doc,&SharedDoc::cursorsChanged,this,people);
    connect(doc,&SharedDoc::peopleChanged,this,people);
    applyLook();findLanguage();setRights();tellPlace();
    if (!wanted.text.isEmpty()) findMatches();
}
CodeEditor::Spot CodeEditor::spot() const {return {textCursor().position(),textCursor().anchor(),verticalScrollBar()->value()};}
void CodeEditor::setSpot(const Spot &spot) {
    const int most=document()->characterCount()-1;
    auto c=textCursor();
    c.setPosition(qBound(0,spot.tail,most));c.setPosition(qBound(0,spot.head,most),QTextCursor::KeepAnchor);
    setTextCursor(c);
    verticalScrollBar()->setValue(spot.top);
}
// What is on the screen is not what the document says, so it begins afresh.
void CodeEditor::reload() {
    reloading=false;
    if (!shared) return;
    const int at=textCursor().position(),top=verticalScrollBar()->value();
    applying=true;known=0;closers.clear();
    setPlainText(shared->text());
    applying=false;
    colorAll();
    auto c=textCursor();c.setPosition(std::min(at,document()->characterCount()-1));setTextCursor(c);
    verticalScrollBar()->setValue(top);
    if (!wanted.text.isEmpty()) findMatches();
}
void CodeEditor::setRights() {
    const bool writes=shared && shared->editable();
    if (isReadOnly()!=writes && shared) return;
    setReadOnly(!writes);
    // Reading along still means to select and to copy, with the keyboard too.
    if (!writes) {
        setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
        // Words that were being composed go nowhere.
        if (hasFocus()) QGuiApplication::inputMethod()->reset();
        QInputMethodEvent nothing;QPlainTextEdit::inputMethodEvent(&nothing);
    }
    if (writes) tellPlace();
}

// ---- Between the screen and the document -----------------------------------
QString CodeEditor::textOf(int at,int length) const {
    QTextCursor c(document());
    c.setPosition(at);c.setPosition(at+length,QTextCursor::KeepAnchor);
    return SharedText::plain(c.selectedText());
}
void CodeEditor::typed(int at,int removed,int added) {
    const int size=document()->characterCount()-1;
    added=std::min(added,size-at);
    colorChanged(at,added);
    if (!wanted.text.isEmpty()) searching.start();
    if (shared && shared->language().isEmpty()) guessing.start();
    if (applying || !shared) return;
    // The right to write is gone, or it came past the keyboard, such as from a screen reader.
    if (!shared->editable()) {
        if (!std::exchange(reloading,true)) QMetaObject::invokeMethod(this,[this]{if (reloading) reload();},Qt::QueuedConnection);
        return void(emit locked());
    }
    removed=int(std::min<qsizetype>(removed,shared->size()-at));
    // More than what changed may be reported, such as the whole line.
    if (shared->size()-removed+added!=size) {at=0;removed=int(shared->size());added=size;}
    const auto now=textOf(at,added),before=removed?shared->text(at,removed):QString();
    qsizetype from=0,end=0;
    const auto most=std::min(before.size(),now.size());
    while (from<most && before[from]==now[from]) ++from;
    while (end<most-from && before[before.size()-1-end]==now[now.size()-1-end]) ++end;
    shared->edit(at+from,before.size()-from-end,now.mid(from,now.size()-from-end));
}
// What others changed, or undo. The cursor and the lines on the screen stay
// where they are in the text.
void CodeEditor::follow(const QList<SharedText::Edit> &edits,qsizetype caret) {
    if (reloading) return reload();
    for (const auto &e:edits) if (tooLong(e.added) || document()->findBlock(int(e.at)).length()+e.added.size()>longest) {
        // It cannot be shown in any reasonable time. Pieces that make one together count as well.
        if (tooLong(shared->text())) return void(emit overlong(true));
        break;
    }
    // What is being composed goes along with the cursor. It is in no text yet.
    auto *line=textCursor().block().layout();
    const auto composed=line->preeditAreaText();
    if (!composed.isEmpty()) line->setPreeditArea(-1,{});
    qsizetype head=textCursor().position(),tail=textCursor().anchor();
    const auto top=firstVisibleBlock();
    const int inside=verticalScrollBar()->value()-top.firstLineNumber();
    applying=true;
    QTextCursor c(document());
    c.beginEditBlock();
    for (const auto &e:edits) {
        c.setPosition(int(e.at));c.setPosition(int(e.at+e.removed),QTextCursor::KeepAnchor);
        c.insertText(e.added);
        for (auto *p:{&head,&tail}) if (*p>e.at) *p+=e.added.size()-std::min(e.removed,*p-e.at);
    }
    c.endEditBlock();
    applying=false;
    if (caret>=0) head=tail=caret;
    if (textCursor().position()!=head || textCursor().anchor()!=tail) {
        c.setPosition(int(tail));c.setPosition(int(head),QTextCursor::KeepAnchor);
        setTextCursor(c);
    }
    if (!composed.isEmpty()) {
        const auto at=textCursor().block();
        at.layout()->setPreeditArea(textCursor().positionInBlock(),composed);
        document()->markContentsDirty(at.position(),at.length());
    }
    if (caret>=0) ensureCursorVisible();
    else if (top.isValid() && top.firstLineNumber()+inside!=verticalScrollBar()->value()) verticalScrollBar()->setValue(top.firstLineNumber()+inside);
    viewport()->update();margin->update();
}
void CodeEditor::change(const QList<SharedText::Edit> &edits) {
    if (!shared || !shared->editable()) return void(emit locked());
    if (edits.isEmpty()) return;
    shared->endStep();
    for (qsizetype i=0;i<edits.size();++i) shared->edit(edits[i].at,edits[i].removed,edits[i].added,i>0);
    shared->endStep();
    follow(edits,-1);
}
void CodeEditor::undo() {if (!shared || !shared->editable()) emit locked();else shared->undo();}
void CodeEditor::redo() {if (!shared || !shared->editable()) emit locked();else shared->redo();}
void CodeEditor::tellPlace() {
    if (applying || !shared) return;
    const auto c=textCursor();
    shared->place(c.position(),c.anchor());
    closers.removeIf([&](const QTextCursor &k){return k.isNull() || k.block()!=c.block() || k.position()<=c.position();});
    findPair();
    viewport()->update();margin->update();
    emit moved();
}

// ---- How it looks ------------------------------------------------------------
void CodeEditor::setLook(const CodeLook &look) {
    style=look;style.size=qBound(smallest,style.size,tallest);
    applyLook();
}
void CodeEditor::refreshTheme() {if (&CodeTheme::find(style.theme)!=colors) applyLook();}
void CodeEditor::applyLook() {
    const bool repaint=std::exchange(colors,&CodeTheme::find(style.theme))!=colors || formats[1].foreground().color()!=colors->looks[1];
    auto f=ui::monoFont(style.size);
    if (!style.font.isEmpty() && QFontDatabase::hasFamily(style.font)) {f.setFamilies({style.font});f.setStyleHint(QFont::Monospace);}
#if QT_VERSION>=QT_VERSION_CHECK(6,7,0)
    // -> and == stay two signs, each as wide as all others.
    for (const auto tag:{"liga","calt","dlig"}) f.setFeature(*QFont::Tag::fromString(QLatin1String(tag)),0);
#endif
    if (f!=font()) setFont(f);
    if (repaint) {
        setStyleSheet(QString("QPlainTextEdit#codeEditor,QPlainTextEdit#codeEditor:focus{background:%1;color:%2;border:0;padding:0;selection-background-color:%3;selection-color:%4}")
                      .arg(colors->paper.name(),colors->ink.name(),colors->selection.name(),colors->selected.name()));
        for (size_t i=0;i<formats.size();++i) {
            formats[i]=QTextCharFormat();
            formats[i].setForeground(colors->looks[i]);
        }
        formats[size_t(Syntax::Look::Link)].setFontUnderline(true);
        std::fill(painted.begin(),painted.end(),0);
    }
    const auto wide=QFontMetricsF(f).horizontalAdvance(QLatin1Char(' '))*(shared?shared->indent():4);
    if (!qFuzzyCompare(tabStopDistance(),wide)) setTabStopDistance(wide);
    const auto wrap=style.wrap?WidgetWidth:NoWrap;
    if (lineWrapMode()!=wrap) setLineWrapMode(wrap);
    auto option=document()->defaultTextOption();
    const auto flags=style.blanks?option.flags()|QTextOption::ShowTabsAndSpaces:option.flags()&~QTextOption::ShowTabsAndSpaces;
    if (flags!=option.flags()) {option.setFlags(flags);document()->setDefaultTextOption(option);}
    setViewportMargins(marginWidth(),0,0,0);
    const auto area=contentsRect();
    margin->setGeometry(area.left(),area.top(),marginWidth(),area.height());
    viewport()->update();margin->update();
}
int CodeEditor::marginWidth() const {
    if (!style.numbers) return ui::dp(10);
    const int digits=std::max(3,int(QString::number(document()->blockCount()).size()));
    return int(std::ceil(QFontMetricsF(font()).horizontalAdvance(QLatin1Char('9'))*digits))+ui::dp(26);
}
void CodeEditor::findLanguage() {
    if (!shared) return;
    const auto chosen=shared->language();
    const auto &next=Syntax::find(chosen.isEmpty()?Syntax::guess(shared->title(),shared->text(0,8000)):chosen);
    if (&next==grammar) return;
    grammar=&next;
    colorAll();findPair();viewport()->update();
    emit languageChanged();
}

// ---- Colors ------------------------------------------------------------------
QList<Syntax::Part> CodeEditor::parts(const QTextBlock &block) const {
    QList<Syntax::Part> all;
    const auto before=block.previous();
    Syntax::color(*grammar,block.text(),before.isValid()?std::max(0,before.userState()):0,all);
    return all;
}
void CodeEditor::colorAll() {
    known=0;painted.assign(size_t(document()->blockCount()),0);
    coloring.start();
}
// What each line leaves open for the next, until a line or a moment.
int CodeEditor::colorTo(int line,qint64 until) {
    if (known>=line) return known;
    auto block=document()->findBlockByNumber(known);
    int state=known?std::max(0,block.previous().userState()):0;
    QList<Syntax::Part> unused;
    for (int n=0;block.isValid() && known<line;block=block.next(),++known) {
        unused.clear();
        state=Syntax::color(*grammar,block.text(),state,unused);
        block.setUserState(state);
        if (until && ++n%256==0 && clockNow()>=until) {++known;break;}
    }
    return known;
}
void CodeEditor::colorChanged(int at,int added) {
    const int count=document()->blockCount();
    auto block=document()->findBlock(at);
    const auto last=document()->findBlock(at+added);
    const int from=block.blockNumber(),to=last.isValid()?last.blockNumber():count-1;
    if (const int more=count-int(painted.size());more) {
        const auto place=painted.begin()+std::min<int>(from+1,int(painted.size()));
        if (more>0) painted.insert(place,size_t(more),0);
        else painted.erase(place,place+std::min<int>(-more,int(painted.end()-place)));
        painted.resize(size_t(count));
        if (known>from) known=qBound(from+1,known+more,count);
    }
    for (int n=from;n<=to;++n) painted[size_t(n)]=0;
    if (from>=known) return;
    // On until a line leaves open what it did before. The rest is still right.
    int state=from?std::max(0,block.previous().userState()):0;
    QList<Syntax::Part> unused;
    for (int n=from;block.isValid();block=block.next(),++n) {
        unused.clear();
        const int next=Syntax::color(*grammar,block.text(),state,unused);
        const bool same=block.userState()==next;
        block.setUserState(next);painted[size_t(n)]=0;
        if (n>=to && same) {known=std::max(known,n+1);return;}
        state=next;
        if (n-from>3000) {
            // What comes after may look different now, also where it was painted before.
            known=n+1;std::fill(painted.begin()+std::min(painted.size(),size_t(n)),painted.end(),0);coloring.start();
            return;
        }
    }
    known=count;
}
void CodeEditor::colorShown() {
    auto block=firstVisibleBlock();
    if (!block.isValid() || painted.size()!=size_t(document()->blockCount())) return;
    auto top=blockBoundingGeometry(block).translated(contentOffset()).top();
    int n=block.blockNumber();
    for (;block.isValid() && top<viewport()->height();block=block.next(),++n) {
        top+=blockBoundingRect(block).height();
        // Words that are still being composed have a look of their own.
        if (painted[size_t(n)] || !block.layout()->preeditAreaText().isEmpty()) continue;
        colorTo(n+1,0);
        QList<QTextLayout::FormatRange> ranges;
        for (const auto &p:parts(block)) ranges.append({p.at,p.length,formats[size_t(p.look)]});
        painted[size_t(n)]=1;
        if (ranges.isEmpty() && block.layout()->formats().isEmpty()) continue;
        block.layout()->setFormats(ranges);
        document()->markContentsDirty(block.position(),block.length());
    }
}
// The bracket that belongs to one at `at`, or -1. Those in text and comments
// do not count, and it looks through some thousand lines at most.
int CodeEditor::partner(int at,bool forward,QChar own,QChar other) const {
    auto block=document()->findBlock(at);
    int i=at-block.position(),depth=0;
    for (int lines=0;block.isValid() && lines<4000;++lines) {
        const auto text=block.text();
        QList<Syntax::Part> looks;
        bool looked=false;
        for (;i>=0 && i<text.size();i+=forward?1:-1) {
            if (text[i]!=own && text[i]!=other) continue;
            if (!std::exchange(looked,true)) looks=parts(block);
            const bool quiet=std::any_of(looks.begin(),looks.end(),[i](const Syntax::Part &p){
                return i>=p.at && i<p.at+p.length && (p.look==Syntax::Look::String || p.look==Syntax::Look::Comment || p.look==Syntax::Look::Escape);
            });
            if (quiet) continue;
            depth+=text[i]==own?1:-1;
            if (!depth) return block.position()+i;
        }
        block=forward?block.next():block.previous();
        i=forward?0:int(block.text().size())-1;
    }
    return -1;
}
void CodeEditor::findPair() {
    pairAt={-1,-1};
    const int at=textCursor().position();
    if (textCursor().hasSelection() || grammar->id.isEmpty()) return;
    for (const int i:{at-1,at}) {
        if (i<0) continue;
        const auto c=document()->characterAt(i);
        const auto open=QStringView(u"([{").indexOf(c),close=QStringView(u")]}").indexOf(c);
        if (open<0 && close<0) continue;
        if (const int other=partner(i,open>=0,c,open>=0?u")]}"[open]:u"([{"[close]);other>=0) {pairAt={i,other};return;}
    }
}

// ---- Painting ----------------------------------------------------------------
// Which part of a line can be seen, with a little on both sides.
std::pair<int,int> CodeEditor::shownOf(const QTextBlock &block,const QRectF &box,const QRectF &area) const {
    if (block.length()<2000) return {0,block.length()};
    int from=block.length(),to=0;
    const auto *layout=block.layout();
    for (int i=0;i<layout->lineCount();++i) {
        const auto line=layout->lineAt(i);
        if (box.top()+line.y()+line.height()<area.top() || box.top()+line.y()>area.bottom()) continue;
        from=std::min(from,line.xToCursor(area.left()-box.left())-2);to=std::max(to,line.xToCursor(area.right()-box.left())+2);
    }
    return {std::max(0,from),std::min(to,block.length())};
}
void CodeEditor::paintRange(QPainter &p,const QTextBlock &block,const QRectF &box,int from,int to,const QColor &color) const {
    const auto *layout=block.layout();
    for (int i=0;i<layout->lineCount();++i) {
        const auto line=layout->lineAt(i);
        const int start=line.textStart(),end=start+line.textLength();
        const bool last=i+1==layout->lineCount();
        if (from>(last?end:end-1) || to<=start) continue;
        const auto left=line.cursorToX(std::max(from,start));
        // The end of the line is a character too.
        const auto right=line.cursorToX(std::min(to,end))+(to>end && last?QFontMetricsF(font()).horizontalAdvance(QLatin1Char(' '))*.6:0);
        p.fillRect(QRectF(box.left()+left,box.top()+line.y(),std::max(right-left,1.),line.height()),color);
    }
}
QRectF CodeEditor::caretRect(int at) const {
    const auto block=document()->findBlock(at);
    if (!block.isValid() || block.blockNumber()<firstVisibleBlock().blockNumber()) return {};
    // Lines below the window would have to be laid out first.
    if (block.blockNumber()>firstVisibleBlock().blockNumber()+viewport()->height()/std::max(1,fontMetrics().height())+1) return {};
    const auto box=blockBoundingGeometry(block).translated(contentOffset());
    const auto line=block.layout()->lineForTextPosition(at-block.position());
    if (!line.isValid()) return {};
    return {box.left()+line.cursorToX(at-block.position()),box.top()+line.y(),2,line.height()};
}
void CodeEditor::paintEvent(QPaintEvent *event) {
    colorShown();
    const auto people=shared?shared->people():QList<DocPerson>();
    {
        QPainter p(viewport());
        p.setClipRect(event->rect());
        const auto cursor=textCursor();
        const int selected=matchIndex()-1;
        const auto step=QFontMetricsF(font()).horizontalAdvance(QLatin1Char(' '))*(shared?shared->indent():4);
        auto block=firstVisibleBlock();
        auto match=std::lower_bound(matches.begin(),matches.end(),block.position(),[](const QPair<int,int> &m,int at){return m.first+m.second<=at;});
        for (auto box=blockBoundingGeometry(block).translated(contentOffset());block.isValid() && box.top()<=event->rect().bottom();) {
            const int begin=block.position(),end=begin+block.length();
            if (block==cursor.block() && !cursor.hasSelection()) p.fillRect(QRectF(0,box.top(),viewport()->width(),box.height()),colors->line);
            if (style.guides && !grammar->id.isEmpty()) {
                // A blank line belongs to the block around it.
                auto from=block;
                for (int n=0;n<200 && from.isValid() && QStringView(from.text()).trimmed().isEmpty();++n) from=from.next();
                const auto text=from.text();
                int deep=0;while (deep<text.size() && blankSign(text[deep])) ++deep;
                const int levels=(widthOf(QStringView(text).left(deep))-1)/std::max(1,shared?shared->indent():4);
                for (int i=1;i<=levels;++i) p.fillRect(QRectF(std::floor(box.left()+document()->documentMargin()+i*step),box.top(),1,box.height()),colors->guide);
            }
            for (const auto &person:people) if (!person.me && person.head>=0 && person.head!=person.tail) {
                const auto from=std::min(person.head,person.tail),to=std::max(person.head,person.tail);
                if (from>=end || to<=begin) continue;
                auto color=colors->person(person.color);color.setAlphaF(.3f);
                paintRange(p,block,box,int(std::max<qsizetype>(from-begin,0)),int(std::min<qsizetype>(to-begin,block.length())),color);
            }
            // Only those that can be seen. A long line may have very many.
            const auto [seenFrom,seenTo]=shownOf(block,box,QRectF(event->rect()));
            if (match!=matches.end() && match->first<begin+seenFrom) match=std::lower_bound(match,matches.end(),begin+seenFrom,[](const QPair<int,int> &m,int at){return m.first+m.second<at;});
            for (;match!=matches.end() && match->first<end;++match) {
                if (match->first>begin+seenTo) {match=std::lower_bound(match,matches.end(),end,[](const QPair<int,int> &m,int at){return m.first<at;});break;}
                paintRange(p,block,box,std::max(0,match->first-begin),std::min(block.length(),match->first+match->second-begin),match-matches.begin()==selected?colors->current:colors->found);
                if (match->first+match->second>end) break; // It goes on in the next line.
            }
            for (const int at:{pairAt.first,pairAt.second}) if (at>=begin && at<end) paintRange(p,block,box,at-begin,at-begin+1,colors->pair);
            const auto bottom=box.bottom();
            block=block.next();
            if (block.isValid()) box=QRectF(box.left(),bottom,box.width(),blockBoundingRect(block).height());
        }
    }
    QPlainTextEdit::paintEvent(event);
    QPainter p(viewport());
    const auto now=clockNow();
    for (const auto &person:people) if (!person.me && person.head>=0) {
        const auto caret=caretRect(int(person.head));
        if (caret.isNull()) continue;
        const auto color=colors->person(person.color);
        p.fillRect(caret,color);
        p.fillRect(QRectF(caret.left()-2,caret.top()-2,6,4),color);
        if (now-seen.value(person.id).moved>shownFor && person.id!=pointed) continue;
        // Their name, above the line or below the first one.
        p.setFont(ui::font(11,QFont::DemiBold));
        const auto name=p.fontMetrics().elidedText(person.name,Qt::ElideRight,ui::dp(180));
        QRectF flag(caret.left()-2,0,p.fontMetrics().horizontalAdvance(name)+ui::dp(12),p.fontMetrics().height()+2);
        flag.moveBottom(caret.top());
        if (flag.top()<0) flag.moveTop(caret.bottom());
        flag.moveRight(std::min(flag.right(),qreal(viewport()->width())));
        p.fillRect(flag,color);
        p.setPen(colors->dark?Qt::black:Qt::white);
        p.drawText(flag,Qt::AlignCenter,name);
    }
}
void CodeEditor::labelTimer() {
    qint64 next=0;
    const auto now=clockNow();
    for (const auto &s:std::as_const(seen)) if (const auto left=s.moved+shownFor-now;left>0) next=next?std::min(next,left):left;
    if (next) labels.start(int(next)+10);
    viewport()->update();
}
void CodeEditor::paintMargin(QPaintEvent *event) {
    QPainter p(margin);
    p.fillRect(event->rect(),colors->margin);
    p.fillRect(QRect(margin->width()-1,event->rect().top(),1,event->rect().height()),colors->guide);
    const int current=textCursor().blockNumber();
    QHash<int,QColor> there;
    if (shared) for (const auto &person:shared->people()) if (!person.me && person.head>=0) there.insert(document()->findBlock(int(person.head)).blockNumber(),colors->person(person.color));
    p.setFont(font());
    auto block=firstVisibleBlock();
    int n=block.blockNumber();
    auto top=blockBoundingGeometry(block).translated(contentOffset()).top();
    for (;block.isValid() && top<=event->rect().bottom();block=block.next(),++n) {
        const auto height=blockBoundingRect(block).height();
        if (const auto mark=there.constFind(n);mark!=there.cend()) p.fillRect(QRectF(0,top,4,height),*mark);
        if (style.numbers) {
            const auto line=block.layout()->lineCount()?block.layout()->lineAt(0).height():height;
            p.setPen(n==current?colors->ink:colors->numbers);
            p.drawText(QRectF(0,top,margin->width()-ui::dp(12),line),Qt::AlignRight|Qt::AlignAbsolute|Qt::AlignVCenter,QString::number(n+1));
        }
        top+=height;
    }
}
int CodeEditor::lineAt(int y) const {return cursorForPosition(QPoint(0,y)).blockNumber();}
void CodeEditor::selectLines(int from,int to) {
    const auto a=document()->findBlockByNumber(from),b=document()->findBlockByNumber(to);
    if (!a.isValid() || !b.isValid()) return;
    QTextCursor c(document());
    const auto end=[this](const QTextBlock &block){return std::min(block.position()+block.length(),document()->characterCount()-1);};
    c.setPosition(from<=to?a.position():end(a));
    c.setPosition(from<=to?end(b):b.position(),QTextCursor::KeepAnchor);
    setTextCursor(c);
}
void CodeEditor::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    const auto area=contentsRect();
    margin->setGeometry(area.left(),area.top(),marginWidth(),area.height());
}
void CodeEditor::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type()==QEvent::PaletteChange || event->type()==QEvent::StyleChange) QMetaObject::invokeMethod(this,&CodeEditor::refreshTheme,Qt::QueuedConnection);
}

// ---- Keys --------------------------------------------------------------------
QString CodeEditor::unit() const {return shared && shared->tabs()?QString("\t"):QString(shared?shared->indent():4,' ');}
int CodeEditor::widthOf(QStringView space) const {
    const int step=shared?shared->indent():4;
    int width=0;
    for (const auto c:space) width+=c=='\t'?step-width%step:1;
    return width;
}
QString CodeEditor::space(int width) const {
    if (!shared || !shared->tabs()) return QString(std::max(0,width),' ');
    return QString(width/shared->indent(),'\t')+QString(width%shared->indent(),' ');
}
bool CodeEditor::pressEnter() {
    auto c=textCursor();
    const auto block=document()->findBlock(c.selectionStart());
    const auto line=block.text();
    const int column=c.selectionStart()-block.position();
    int depth=0;while (depth<column && blankSign(line[depth])) ++depth;
    const auto fill=line.left(depth);
    const auto before=QStringView(line).left(column).trimmed();
    const auto last=before.isEmpty()?QChar():before.last(),next=document()->characterAt(c.selectionEnd());
    QString text="\n"+fill;
    int back=0;
    const auto open=last.isNull()?-1:QStringView(u"([{").indexOf(last);
    if (!grammar->id.isEmpty() && (open>=0 || (grammar->colon && last==':'))) {
        text+=unit();
        // Between two brackets the second one gets a line of its own.
        if (open>=0 && next==u")]}"[open]) {text+="\n"+fill;back=1+int(fill.size());}
    }
    c.insertText(text);
    if (back) {c.setPosition(c.position()-back);setTextCursor(c);}
    ensureCursorVisible();
    return true;
}
bool CodeEditor::pressPair(QChar c) {
    if (!style.pairs || grammar->id.isEmpty()) return false;
    auto cursor=textCursor();
    const auto block=cursor.block();
    const int at=cursor.position(),column=at-block.position();
    const auto open=QStringView(u"([{").indexOf(c),close=QStringView(u")]}").indexOf(c);
    const bool quote=c=='"' || c=='\'' || c=='`';
    const auto end=open>=0?QChar(u")]}"[open]):c;
    if (cursor.hasSelection() && (open>=0 || quote)) {
        // Around what is selected, which stays selected.
        const int from=cursor.selectionStart(),to=cursor.selectionEnd();
        const bool forward=cursor.position()==to;
        change({{to,0,QString(end)},{from,0,QString(c)}});
        cursor.setPosition(forward?from+1:to+1);cursor.setPosition(forward?to+1:from+1,QTextCursor::KeepAnchor);
        setTextCursor(cursor);
        return true;
    }
    if (cursor.hasSelection()) return false;
    const auto next=document()->characterAt(at),before=column?block.text().at(column-1):QChar();
    // Over the one that came by itself.
    if ((close>=0 || quote) && next==c) for (auto &k:closers) if (k.position()==at+1) {
        cursor.setPosition(at+1);setTextCursor(cursor);
        return true;
    }
    if (close>=0) {
        // The end of a block stands as far in as its beginning.
        const auto text=block.text();
        if (!column || !QStringView(text).left(column).trimmed().isEmpty()) return false;
        // This one is not there yet, so the search begins one deep.
        int found=-1;
        {
            int depth=1;
            auto b=block;int i=column-1;
            for (int lines=0;b.isValid() && lines<4000 && found<0;++lines) {
                const auto t=b.text();
                const auto looks=parts(b);
                for (;i>=0 && found<0;--i) if (t[i]==c || t[i]==u"([{"[close]) {
                    if (std::any_of(looks.begin(),looks.end(),[i](const Syntax::Part &p){return i>=p.at && i<p.at+p.length && (p.look==Syntax::Look::String || p.look==Syntax::Look::Comment);})) continue;
                    depth+=t[i]==c?1:-1;
                    if (!depth) found=b.position()+i;
                }
                b=b.previous();i=int(b.text().size())-1;
            }
        }
        if (found<0) return false;
        const auto line=document()->findBlock(found).text();
        int deep=0;while (deep<line.size() && blankSign(line[deep])) ++deep;
        cursor.setPosition(block.position(),QTextCursor::KeepAnchor);
        cursor.insertText(line.left(deep)+c);
        return true;
    }
    if (open<0 && !quote) return false;
    if (!next.isNull() && next!=QChar::ParagraphSeparator && !next.isSpace() && !QStringView(u")]},;:").contains(next)) return false;
    if (quote) {
        if (before.isLetterOrNumber() || before==c || before=='\\' || grammar->id=="markdown") return false;
        // One that ends a text, such as f"…", is on its own. So is ' where names have it.
        static const QStringList named{"rust","lisp","clojure","scheme","ocaml","fsharp","haskell","elm"};
        if (c=='\'' && named.contains(grammar->id)) return false;
        const auto line=block.text();
        int same=0;
        for (int i=0;i<column && i<line.size();++i) {if (line[i]=='\\') ++i;else same+=line[i]==c;}
        if (same%2) return false;
        for (const auto &p:parts(block)) if (column>p.at && column<=p.at+p.length && (p.look==Syntax::Look::Comment || (p.look==Syntax::Look::String && column<p.at+p.length))) return false;
    }
    cursor.insertText(QString(c)+end);
    auto behind=cursor;behind.setKeepPositionOnInsert(true);
    closers.append(behind);
    cursor.setPosition(at+1);setTextCursor(cursor);
    return true;
}
bool CodeEditor::pressBackspace() {
    auto c=textCursor();
    if (c.hasSelection() || !c.position()) return false;
    const int at=c.position(),column=c.positionInBlock();
    const auto before=document()->characterAt(at-1),next=document()->characterAt(at);
    const auto open=QStringView(u"([{\"'`").indexOf(before);
    if (open>=0 && next==u")]}\"'`"[open]) for (const auto &k:std::as_const(closers)) if (k.position()==at+1) {
        c.setPosition(at-1);c.setPosition(at+1,QTextCursor::KeepAnchor);c.removeSelectedText();
        return true;
    }
    // Back by one step in front of the text.
    const auto text=c.block().text().left(column);
    if (!column || text.count(' ')!=column || !shared) return false;
    c.setPosition(at-((column-1)%shared->indent()+1),QTextCursor::KeepAnchor);
    c.removeSelectedText();
    return true;
}
QPair<int,int> CodeEditor::chosenLines() const {
    const auto c=textCursor();
    const auto first=document()->findBlock(c.selectionStart());
    auto last=document()->findBlock(c.selectionEnd());
    // Not the line in front of which the selection ends.
    if (last!=first && last.position()==c.selectionEnd()) last=last.previous();
    return {first.blockNumber(),last.blockNumber()};
}
void CodeEditor::indent(bool more) {
    if (!shared) return;
    const auto [from,to]=chosenLines();
    QList<SharedText::Edit> edits;
    for (int n=to;n>=from;--n) {
        const auto block=document()->findBlockByNumber(n);
        const auto text=block.text();
        if (more) {if (!text.isEmpty() || from==to) edits.append({block.position(),0,unit()});continue;}
        int count=0;
        if (text.startsWith('\t')) count=1;
        else while (count<shared->indent() && count<text.size() && text[count]==' ') ++count;
        if (count) edits.append({block.position(),count,{}});
    }
    change(edits);
}
bool CodeEditor::pressTab(bool back) {
    auto c=textCursor();
    const auto [from,to]=chosenLines();
    // A whole line that is selected, with its end, is meant to be moved in, not to be replaced.
    if (back || from!=to || document()->findBlock(c.selectionStart())!=document()->findBlock(c.selectionEnd())) {indent(!back);return true;}
    const auto text=shared && shared->tabs()?QString("\t"):QString((shared?shared->indent():4)-widthOf(QStringView(c.block().text()).left(document()->findBlock(c.selectionStart()).blockNumber()==c.blockNumber()?c.selectionStart()-c.block().position():0))%(shared?shared->indent():4),' ');
    c.insertText(text);ensureCursorVisible();
    return true;
}
bool CodeEditor::pressHome(bool select) {
    auto c=textCursor();
    // A long line that is wrapped has more than one start.
    if (style.wrap && c.block().layout()->lineForTextPosition(c.positionInBlock()).lineNumber()>0) return false;
    const auto text=c.block().text();
    int first=0;while (first<text.size() && blankSign(text[first])) ++first;
    c.setPosition(c.block().position()+(c.positionInBlock()==first?0:first),select?QTextCursor::KeepAnchor:QTextCursor::MoveAnchor);
    setTextCursor(c);ensureCursorVisible();
    return true;
}
void CodeEditor::keyPressEvent(QKeyEvent *event) {
    const auto mods=event->modifiers()&~Qt::KeypadModifier;
    const bool plain=!(mods&~Qt::ShiftModifier);
    if (following && event->key()!=Qt::Key_Shift && event->key()!=Qt::Key_Control && event->key()!=Qt::Key_Meta && event->key()!=Qt::Key_Alt) {following=0;emit followEnded();}
    if (event->matches(QKeySequence::Undo)) return undo();
    if (event->matches(QKeySequence::Redo) || (event->key()==Qt::Key_Y && mods==Qt::ControlModifier)) return redo();
    if (isReadOnly()) {
        const bool writes=(plain && !event->text().isEmpty() && event->text()[0].isPrint()) || event->key()==Qt::Key_Return || event->key()==Qt::Key_Backspace ||
            event->key()==Qt::Key_Delete || event->matches(QKeySequence::Paste) || event->matches(QKeySequence::Cut);
        if (writes) {emit locked();return event->accept();}
        if (event->key()==Qt::Key_Tab || event->key()==Qt::Key_Backtab) return QWidget::keyPressEvent(event);
        return QPlainTextEdit::keyPressEvent(event);
    }
    bool done=false;
    if (event->key()==Qt::Key_Return || event->key()==Qt::Key_Enter) done=plain && pressEnter();
    else if (event->matches(QKeySequence::InsertLineSeparator)) done=pressEnter(); // Nobody else would see that as a line.
    else if (event->key()==Qt::Key_Tab && !mods) done=pressTab(false);
    else if (event->key()==Qt::Key_Backtab || (event->key()==Qt::Key_Tab && mods==Qt::ShiftModifier)) done=pressTab(true);
    else if (event->key()==Qt::Key_Backspace && plain) done=pressBackspace();
    else if (event->matches(QKeySequence::MoveToStartOfLine)) done=pressHome(false);
    else if (event->matches(QKeySequence::SelectStartOfLine)) done=pressHome(true);
    else if (event->text().size()==1 && event->text()[0].isPrint() && (!(mods&(Qt::ControlModifier|Qt::MetaModifier))
#ifdef Q_OS_WIN
             || (mods&(Qt::ControlModifier|Qt::AltModifier))==(Qt::ControlModifier|Qt::AltModifier) // AltGr, which has { [ ] } on many keyboards.
#endif
             )) done=pressPair(event->text()[0]);
    if (done) return event->accept();
    QPlainTextEdit::keyPressEvent(event);
}
bool CodeEditor::event(QEvent *event) {
    // On a Mac the text would take these keys, which copy lines everywhere.
    if (event->type()==QEvent::ShortcutOverride) {
        const auto *key=static_cast<QKeyEvent *>(event);
        if ((key->key()==Qt::Key_Up || key->key()==Qt::Key_Down) && (key->modifiers()&~Qt::KeypadModifier)==(Qt::AltModifier|Qt::ShiftModifier)) {event->ignore();return true;}
    }
    // Another size of text in FluxDesk changes the room for the line numbers.
    if (event->type()==QEvent::StyleChange && colors) QMetaObject::invokeMethod(this,[this]{applyLook();},Qt::QueuedConnection);
    // Two fingers on a trackpad.
    if (event->type()==QEvent::NativeGesture) {
        auto *g=static_cast<QNativeGestureEvent *>(event);
        if (g->gestureType()==Qt::ZoomNativeGesture) {
            wheel+=int(g->value()*600);
            if (std::abs(wheel)>=60) {style.size=qBound(smallest,style.size+(wheel>0?1:-1),tallest);wheel=0;applyLook();emit lookChanged();}
            return true;
        }
    }
    return QPlainTextEdit::event(event);
}
void CodeEditor::inputMethodEvent(QInputMethodEvent *event) {
    if (isReadOnly()) {if (!event->commitString().isEmpty()) emit locked();return event->ignore();}
    // Only what the document can hold, as from any other source.
    QInputMethodEvent plain(event->preeditString(),event->attributes());
    plain.setCommitString(SharedText::plain(event->commitString()),event->replacementStart(),event->replacementLength());
    QPlainTextEdit::inputMethodEvent(&plain);
    event->accept();
    // The line lost its colors while words were composed in it.
    if (const auto n=size_t(textCursor().blockNumber());n<painted.size()) painted[n]=0;
    viewport()->update();
}
void CodeEditor::wheelEvent(QWheelEvent *event) {
    if (event->modifiers()&Qt::ControlModifier) {
        wheel+=event->angleDelta().y();
        if (std::abs(wheel)>=120) {style.size=qBound(smallest,style.size+wheel/120,tallest);wheel%=120;applyLook();emit lookChanged();}
        return event->accept();
    }
    if (following) {following=0;emit followEnded();}
    QPlainTextEdit::wheelEvent(event);
}
void CodeEditor::mousePressEvent(QMouseEvent *event) {
    if (following) {following=0;emit followEnded();}
    if (shared) shared->endStep();
    QPlainTextEdit::mousePressEvent(event);
}
void CodeEditor::mouseMoveEvent(QMouseEvent *event) {
    QPlainTextEdit::mouseMoveEvent(event);
    if (event->buttons() || !shared) return;
    quint64 under=0;
    for (const auto &p:shared->people()) if (!p.me && p.head>=0 && caretRect(int(p.head)).adjusted(-5,-3,5,3).contains(event->position())) under=p.id;
    if (std::exchange(pointed,under)!=under) viewport()->update();
}
void CodeEditor::contextMenuEvent(QContextMenuEvent *event) {
    // It goes by itself, also when the window closes under it.
    auto *all=new QMenu(this);all->setAttribute(Qt::WA_DeleteOnClose);
    auto &menu=*all;
    const bool writes=!isReadOnly(),selected=textCursor().hasSelection();
    const auto add=[&](const QString &text,QKeySequence keys,bool on,auto run) {
        auto *a=menu.addAction(text,this,run);a->setShortcut(keys);a->setEnabled(on);
    };
    add(tr("Undo"),QKeySequence::Undo,writes && shared->canUndo(),[this]{undo();});
    add(tr("Redo"),QKeySequence::Redo,writes && shared->canRedo(),[this]{redo();});
    menu.addSeparator();
    add(tr("Cut"),QKeySequence::Cut,writes && selected,[this]{cut();});
    add(tr("Copy"),QKeySequence::Copy,selected,[this]{copy();});
    add(tr("Paste"),QKeySequence::Paste,writes && canPaste(),[this]{paste();});
    add(tr("Select all"),QKeySequence::SelectAll,true,[this]{selectAll();});
    if (writes && (!grammar->line.isEmpty() || !grammar->open.isEmpty())) {
        menu.addSeparator();
        add(tr("Comment on or off"),QKeySequence(Qt::CTRL|Qt::Key_Slash),true,[this]{toggleComment();});
    }
    menu.popup(event->globalPos());
}

// ---- Whole lines ---------------------------------------------------------------
void CodeEditor::toggleComment() {
    const auto [from,to]=chosenLines();
    QList<SharedText::Edit> edits;
    if (!grammar->line.isEmpty()) {
        const auto mark=grammar->line;
        bool all=true,any=false;
        int least=INT_MAX;
        for (int n=from;n<=to;++n) {
            const auto text=document()->findBlockByNumber(n).text();
            int deep=0;while (deep<text.size() && blankSign(text[deep])) ++deep;
            if (deep==text.size() && from!=to) continue;
            any=true;least=std::min(least,deep);
            all&=QStringView(text).mid(deep).startsWith(mark,Qt::CaseInsensitive);
        }
        for (int n=to;n>=from && any;--n) {
            const auto block=document()->findBlockByNumber(n);
            const auto text=block.text();
            int deep=0;while (deep<text.size() && blankSign(text[deep])) ++deep;
            if (deep==text.size() && from!=to) continue;
            if (!all) edits.append({block.position()+least,0,mark+' '});
            else edits.append({block.position()+deep,mark.size()+(text.mid(deep+mark.size()).startsWith(' ')?1:0),{}});
        }
    } else if (!grammar->open.isEmpty()) {
        const auto first=document()->findBlockByNumber(from),last=document()->findBlockByNumber(to);
        const auto text=textOf(first.position(),last.position()+last.length()-1-first.position());
        const auto bare=QStringView(text).trimmed();
        const auto at=first.position()+text.indexOf(bare);
        const auto &open=grammar->open,&close=grammar->close;
        if (bare.startsWith(open) && bare.endsWith(close) && bare.size()>=open.size()+close.size()) {
            const auto inner=bare.mid(open.size(),bare.size()-open.size()-close.size());
            const auto lead=inner.startsWith(' ')?1:0,trail=inner.size()>1 && inner.endsWith(' ')?1:0;
            edits.append({at+bare.size()-close.size()-trail,close.size()+trail,{}});
            edits.append({at,open.size()+lead,{}});
        } else {
            edits.append({at+bare.size(),0,' '+close});
            edits.append({at,0,open+' '});
        }
    } else return;
    change(edits);
}
void CodeEditor::moveLines(bool down) {
    const auto [from,to]=chosenLines();
    const auto first=document()->findBlockByNumber(from),last=document()->findBlockByNumber(to);
    const auto other=down?last.next():first.previous();
    if (!other.isValid()) return;
    // The line beside them moves, so that what others do in these lines stays with them.
    const auto text=other.text();
    const int shift=down?int(text.size())+1:-int(text.size())-1,end=last.position()+last.length()-1;
    const auto c=textCursor();
    const int head=c.position()+shift,tail=c.anchor()+shift;
    if (down) change({{end,text.size()+1,{}},{first.position(),0,text+'\n'}});
    else change({{end,0,'\n'+text},{other.position(),text.size()+1,{}}});
    if (isReadOnly()) return;
    auto next=textCursor();
    next.setPosition(tail);next.setPosition(head,QTextCursor::KeepAnchor);setTextCursor(next);ensureCursorVisible();
}
void CodeEditor::copyLines(bool down) {
    const auto [from,to]=chosenLines();
    const auto first=document()->findBlockByNumber(from),last=document()->findBlockByNumber(to);
    const int end=last.position()+last.length()-1;
    const auto text=textOf(first.position(),end-first.position());
    const auto c=textCursor();
    const int shift=down?int(text.size())+1:0,head=c.position()+shift,tail=c.anchor()+shift;
    change({{end,0,'\n'+text}});
    if (isReadOnly()) return;
    auto next=textCursor();
    next.setPosition(tail);next.setPosition(head,QTextCursor::KeepAnchor);setTextCursor(next);ensureCursorVisible();
}
void CodeEditor::deleteLines() {
    const auto [from,to]=chosenLines();
    const auto first=document()->findBlockByNumber(from),last=document()->findBlockByNumber(to);
    int begin=first.position(),end=last.position()+last.length();
    // The last line has no end of its own, so the one before it goes.
    if (!last.next().isValid()) {--end;if (begin) --begin;}
    if (end>begin) change({{begin,end-begin,{}}});
}
void CodeEditor::goTo(int line,int column) {
    const auto block=document()->findBlockByNumber(qBound(1,line,document()->blockCount())-1);
    QTextCursor c(document());
    c.setPosition(block.position()+qBound(0,column-1,block.length()-1));
    setTextCursor(c);centerCursor();
}
void CodeEditor::goToPerson(quint64 id) {
    if (!shared) return;
    for (const auto &p:shared->people()) if (p.id==id && p.head>=0) {
        const auto block=document()->findBlock(int(p.head));
        const int lines=viewport()->height()/std::max(1,fontMetrics().height()),top=verticalScrollBar()->value();
        const int at=block.firstLineNumber();
        if (id!=following || at<top+1 || at>top+lines-3) verticalScrollBar()->setValue(at-lines/3);
        seen[id].moved=clockNow();labelTimer();
    }
}
void CodeEditor::follow(quint64 id) {
    following=id;
    if (id) goToPerson(id);
}

// ---- Find and replace ------------------------------------------------------------
static QRegularExpression expression(const CodeEditor::Search &what) {
    auto text=what.pattern?what.text:QRegularExpression::escape(what.text);
    if (what.words) text="\\b(?:"+text+")\\b";
    // Some expressions try every way there is. They get so many steps, and then it is enough.
    if (what.pattern && QRegularExpression(text).isValid()) text.prepend("(*LIMIT_MATCH=300000)");
    return QRegularExpression(text,QRegularExpression::MultilineOption|QRegularExpression::UseUnicodePropertiesOption|
                                   (what.cases?QRegularExpression::NoPatternOption:QRegularExpression::CaseInsensitiveOption));
}
// $1 or \1 stands for a part of what was found, $0 for all of it.
static QString filled(const QString &with,const QRegularExpressionMatch &match) {
    QString out;
    for (qsizetype i=0;i<with.size();++i) {
        const auto c=with[i],next=i+1<with.size()?with[i+1]:QChar();
        if ((c=='$' || c=='\\') && next.isDigit()) {out+=match.captured(next.digitValue());++i;}
        else if (c=='\\' && next=='n') {out+='\n';++i;}
        else if (c=='\\' && next=='t') {out+='\t';++i;}
        else if ((c=='$' || c=='\\') && next==c) {out+=c;++i;}
        else out+=c;
    }
    return out;
}
void CodeEditor::search(const Search &what) {
    if (what==wanted) return;
    wanted=what;
    findMatches();
}
// The iterator is not valid either after the last match at the very end. An
// expression that takes too long fails when it goes on from there.
static bool gaveUp(const QRegularExpressionMatchIterator &it,const QRegularExpression &pattern,const QString &text,qsizetype end) {
    return !it.isValid() && end<text.size() && !pattern.match(text,end).isValid();
}
void CodeEditor::findMatches() {
    searching.stop();
    matches.clear();badSearch=hardSearch=false;
    if (shared && !wanted.text.isEmpty()) {
        const auto pattern=expression(wanted);
        badSearch=!pattern.isValid();
        const auto text=shared->text();
        const auto until=clockNow()+1000;
        if (!badSearch) {
            auto it=pattern.globalMatch(text);
            qsizetype end=0;
            while (it.hasNext() && matches.size()<mostMarked) {
                const auto m=it.next();
                end=m.capturedEnd();
                if (m.capturedLength()) matches.append({int(m.capturedStart()),int(m.capturedLength())});
                if (clockNow()>until) {hardSearch=true;break;}
            }
            hardSearch=hardSearch || gaveUp(it,pattern,text,end);
        }
    }
    viewport()->update();
    emit matchesChanged();
}
int CodeEditor::matchIndex() const {
    const auto c=textCursor();
    if (!c.hasSelection() || matches.isEmpty()) return 0;
    const QPair<int,int> now(c.selectionStart(),c.selectionEnd()-c.selectionStart());
    const auto it=std::lower_bound(matches.begin(),matches.end(),now);
    return it!=matches.end() && *it==now?int(it-matches.begin())+1:0;
}
bool CodeEditor::step(bool back) {
    if (searching.isActive()) findMatches();
    if (matches.isEmpty()) return false;
    const auto c=textCursor();
    qsizetype i;
    if (back) {
        i=std::lower_bound(matches.begin(),matches.end(),c.selectionStart(),[](const QPair<int,int> &m,int at){return m.first<at;})-matches.begin()-1;
        if (i<0) i=matches.size()-1;
    } else {
        i=std::lower_bound(matches.begin(),matches.end(),c.selectionEnd(),[](const QPair<int,int> &m,int at){return m.first<at;})-matches.begin();
        if (i==matches.size()) i=0;
    }
    QTextCursor to(document());
    to.setPosition(matches[i].first);to.setPosition(matches[i].first+matches[i].second,QTextCursor::KeepAnchor);
    setTextCursor(to);
    if (!viewport()->rect().adjusted(0,20,0,-20).contains(cursorRect().center())) centerCursor();
    ensureCursorVisible();
    emit matchesChanged();
    return true;
}
bool CodeEditor::replaceOne(const QString &with) {
    if (isReadOnly()) {emit locked();return false;}
    if (searching.isActive()) findMatches();
    if (!matchIndex()) return step(false);
    const auto c=textCursor();
    const int at=c.selectionStart(),length=c.selectionEnd()-at;
    const auto text=wanted.pattern?filled(with,expression(wanted).match(shared->text(),at,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption)):with;
    change({{at,length,text}});
    auto next=textCursor();next.setPosition(at+int(text.size()));setTextCursor(next);
    findMatches();
    step(false);
    return true;
}
int CodeEditor::replaceAll(const QString &with) {
    if (isReadOnly()) {emit locked();return 0;}
    const auto pattern=expression(wanted);
    if (!shared || wanted.text.isEmpty() || !pattern.isValid()) return 0;
    QList<SharedText::Edit> edits;
    const auto text=shared->text();
    auto it=pattern.globalMatch(text);
    qsizetype end=0;
    while (it.hasNext()) {
        const auto m=it.next();
        end=m.capturedEnd();
        if (m.capturedLength()) edits.append({m.capturedStart(),m.capturedLength(),wanted.pattern?filled(with,m):with});
    }
    if (gaveUp(it,pattern,text,end)) {hardSearch=true;emit matchesChanged();return -1;} // Not all of them, so none.
    // From the end, so that the places before stay where they are.
    std::reverse(edits.begin(),edits.end());
    if (!edits.isEmpty()) change(edits);
    findMatches();
    return int(edits.size());
}

// ---- Clipboard and files ------------------------------------------------------------
bool CodeEditor::tooLong(QStringView text) {
    for (qsizetype at=0;text.size()-at>longest;) {
        const auto next=text.indexOf(QChar('\n'),at);
        if ((next<0?text.size():next)-at>longest) return true;
        at=next+1;
    }
    return false;
}
bool CodeEditor::canInsertFromMimeData(const QMimeData *source) const {return !source->hasUrls() && source->hasText();}
void CodeEditor::insertFromMimeData(const QMimeData *source) {
    if (isReadOnly() || !shared) return void(emit locked());
    if (!source->hasText()) return; // A picture takes no text away.
    const auto text=SharedText::plain(source->text());
    const auto first=text.indexOf('\n');
    if (tooLong(text) || textCursor().block().length()+(first<0?text.size():first)>longest) return void(emit overlong(false));
    shared->endStep();
    textCursor().insertText(text);
    shared->endStep();
    ensureCursorVisible();
}
QMimeData *CodeEditor::createMimeDataFromSelection() const {
    auto *data=new QMimeData;
    data->setText(SharedText::plain(textCursor().selectedText()));
    return data;
}
void CodeEditor::dragEnterEvent(QDragEnterEvent *event) {if (event->mimeData()->hasUrls()) event->acceptProposedAction();else QPlainTextEdit::dragEnterEvent(event);}
void CodeEditor::dragMoveEvent(QDragMoveEvent *event) {if (event->mimeData()->hasUrls()) event->acceptProposedAction();else QPlainTextEdit::dragMoveEvent(event);}
void CodeEditor::dropEvent(QDropEvent *event) {
    if (!event->mimeData()->hasUrls()) return QPlainTextEdit::dropEvent(event);
    QStringList files;
    for (const auto &url:event->mimeData()->urls()) if (url.isLocalFile()) files.append(url.toLocalFile());
    event->acceptProposedAction();
    if (!files.isEmpty()) emit filesDropped(files);
}
}
