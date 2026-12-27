#include "tabwindow.h"
#include "design.h"
#include "language.h"
#include "log.h"
#include "parts.h"
#include "screenmap.h"
#include "shortcuts.h"
#include <QApplication>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QCursor>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabBar>
#include <QToolTip>
#include <functional>

namespace flux {
using namespace parts;
namespace {
QPointer<TabWindow> one; // There is never more than one.
enum class Sign { Shown, Heard, Watched, Silent, Away, Over };
// What a tab has before its name. News are a dot, so nothing depends on color alone.
QIcon sign(Sign what,bool news) {
    const auto &c=ui::colors();
    const auto glyph=what==Sign::Shown?Icon::Monitor:what==Sign::Heard?Icon::Microphone:what==Sign::Watched?Icon::Camera:what==Sign::Over?Icon::Alert:Icon::Refresh;
    QIcon icon;
    for (const bool front:{false,true}) {
        auto picture=ui::symbol(glyph,16,front?c.sideAccent:c.sideMuted);
        if (news) {
            QPainter p(&picture);p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(front?c.sideTint:c.side,1.6));p.setBrush(c.sideAccent);
            p.drawEllipse(QRectF(9,0.8,6.4,6.4));
        }
        icon.addPixmap(picture,QIcon::Normal,front?QIcon::On:QIcon::Off);
    }
    return icon;
}
class CloseMark final : public QAbstractButton {
public:
    explicit CloseMark(QWidget *parent):QAbstractButton(parent) {
        setFocusPolicy(Qt::NoFocus);setCursor(Qt::PointingHandCursor);setAttribute(Qt::WA_Hover);
        ui::fix(this,20,20);
    }
    QSize sizeHint() const override {return {ui::dp(20),ui::dp(20)};}
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const bool over=underMouse();
        if (over) p.fillRect(rect(),isDown()?ui::colors().sideLine:ui::colors().sideHover);
        const int side=ui::dp(12);
        p.drawPixmap(QRect((width()-side)/2,(height()-side)/2,side,side),ui::symbol(Icon::Close,side,over?ui::colors().sideText:ui::colors().sideMuted));
    }
};
// While a computer is away, and once a session is over while others go on.
class AbsentPage final : public QWidget {
public:
    AbsentPage(std::function<void()> again,std::function<void()> shut) {
        setObjectName("absentPage");setFocusPolicy(Qt::StrongFocus);
        // It scrolls where the window is small and the text large.
        auto *inside=new QWidget;column(this)->addWidget(scrolling(inside));
        auto *all=column(inside,18,0);all->addStretch(2);
        auto *card=frame("sshCard");card->setMaximumWidth(ui::dp(480));
        auto *line=horizontal(nullptr,0);line->addStretch(1);line->addWidget(card,20);line->addStretch(1);
        all->addLayout(line);all->addStretch(3);
        auto *c=column(card,24,10);
        title=label({},"heading");title->setWordWrap(true);c->addWidget(title);
        who=new Elided({},"rowTitle");c->addWidget(who);
        text=label({},"note");c->addWidget(text);
        busy=new QProgressBar;busy->setObjectName("sshBusy");busy->setRange(0,0);busy->setTextVisible(false);
        busy->setAccessibleName(tr("Reconnecting"));c->addWidget(busy);
        c->addSpacing(8);
        auto *choices=new Wrap(8);c->addLayout(choices);
        open=button(tr("Connect again"),"primary");this->shut=button({},"closeAbsent");
        choices->addWidget(open);choices->addWidget(this->shut);
        QObject::connect(open,&QPushButton::clicked,this,std::move(again));
        QObject::connect(this->shut,&QPushButton::clicked,this,std::move(shut));
    }
    void say(const QString &head,const QString &computer,const QString &words,bool waits,bool returns) {
        title->setText(head);who->say(computer);text->setText(words);text->setVisible(!words.isEmpty());
        busy->setVisible(waits);open->setVisible(returns);
        shut->setText(waits?tr("Stop trying"):tr("Close tab"));
        setAccessibleName(head+": "+computer);setAccessibleDescription(words);
        ui::announce(this,accessibleName());
    }
private:
    QLabel *title,*text;
    Elided *who;
    QProgressBar *busy;
    QPushButton *open,*shut;
};
bool within(QRect &area,const QScreen *screen) {
    if (!screen) return false;
    const auto room=screen->availableGeometry();
    area.setSize(area.size().boundedTo(room.size()));
    area.moveTopLeft({qBound(room.left(),area.left(),room.right()+1-area.width()),qBound(room.top(),area.top(),room.bottom()+1-area.height())});
    return true;
}
QRect ownPlace(const QWidget *w) {const auto area=w->normalGeometry();return area.isValid()?area:w->geometry();}
QElapsedTimer &goodbye() {static QElapsedTimer since;return since;}
}

// The bar. A tab goes to another place in it, or out of it into a window of its own.
class SessionTabs final : public QTabBar {
public:
    std::function<void(int id,QPoint global)> pulled;
    std::function<void(int id)> closing;
    std::function<void(int index,QPoint global)> asked;
    std::function<void()> entered; // From the keyboard, on to what it shows.
    explicit SessionTabs(QWidget *parent):QTabBar(parent) {
        setObjectName("sessionTabs");setAccessibleName(tr("Open computers"));
        setMovable(true);setDocumentMode(true);setDrawBase(false);setExpanding(false);setUsesScrollButtons(true);setElideMode(Qt::ElideNone);
        setIconSize({16,16});setFocusPolicy(Qt::TabFocus);
        // Files go into the picture. Over another tab, that one opens for them.
        setAcceptDrops(true);setChangeCurrentOnDrag(true);
    }
    int idAt(int index) const {return index<0?0:tabData(index).toInt();}
    int indexOf(int id) const {
        for (int i=0;i<count();++i) if (idAt(i)==id) return i;
        return -1;
    }
    bool busy() const {return held || !note.isNull();}
protected:
    void mousePressEvent(QMouseEvent *e) override {
        held=e->button()==Qt::LeftButton?idAt(tabAt(e->position().toPoint())):0;
        QTabBar::mousePressEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        const auto at=e->position().toPoint();
        if (held && (e->buttons()&Qt::LeftButton) && !note && !rect().adjusted(-ui::dp(30),-ui::dp(22),ui::dp(30),ui::dp(22)).contains(at)) {
            // It leaves the bar, which has to forget that it was moving it.
            QMouseEvent end(QEvent::MouseButtonRelease,e->position(),e->globalPosition(),Qt::LeftButton,Qt::NoButton,e->modifiers());
            QTabBar::mouseReleaseEvent(&end);
            note=new QLabel(this,Qt::ToolTip|Qt::FramelessWindowHint|Qt::WindowTransparentForInput|Qt::WindowDoesNotAcceptFocus);
            note->setObjectName("tabNote");note->setAttribute(Qt::WA_ShowWithoutActivating);note->setAttribute(Qt::WA_TransparentForMouseEvents);
            note->setTextFormat(Qt::PlainText);note->setText(tabText(indexOf(held)).replace("&&","&"));note->adjustSize();
        }
        if (!note) return QTabBar::mouseMoveEvent(e);
        note->move(e->globalPosition().toPoint()+QPoint(14,16));
        note->setVisible(!rect().contains(at));
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        const auto at=e->position().toPoint();
        if (e->button()==Qt::MiddleButton) {
            if (const int id=idAt(tabAt(at));id && closing) closing(id);
            return;
        }
        const int id=e->button()==Qt::LeftButton?std::exchange(held,0):0;
        if (note && id) {
            delete note.data();
            // Back in the bar it stays where it was.
            if (!rect().contains(at) && pulled) pulled(id,e->globalPosition().toPoint());
            return;
        }
        QTabBar::mouseReleaseEvent(e);
    }
    void contextMenuEvent(QContextMenuEvent *e) override {
        const int at=e->reason()==QContextMenuEvent::Keyboard?currentIndex():tabAt(e->pos());
        if (at>=0 && asked) asked(at,e->reason()==QContextMenuEvent::Keyboard?mapToGlobal(tabRect(at).bottomLeft()):e->globalPos());
    }
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key()==Qt::Key_Delete && closing) return closing(idAt(currentIndex()));
        if ((e->key()==Qt::Key_Return || e->key()==Qt::Key_Enter || e->key()==Qt::Key_Space || e->key()==Qt::Key_Down) && entered) return entered();
        QTabBar::keyPressEvent(e);
    }
private:
    int held=0;
    QPointer<QLabel> note;
};

bool TabWindow::wanted() {return QSettings().value("openAsTabs",false).toBool();}
void TabWindow::setWanted(bool on) {QSettings().setValue("openAsTabs",on);}
TabWindow *TabWindow::here() {return one;}
TabWindow *TabWindow::of(const QWidget *part) {return part?qobject_cast<TabWindow *>(part->window()):nullptr;}
void TabWindow::quits() {goodbye().start();}

TabWindow::TabWindow():bar(new SessionTabs(nullptr)),stage(new QStackedWidget(this)),strip(new QFrame(this)) {
    setObjectName("tabWindow");setWindowTitle(qApp->applicationName());
    setMinimumSize(340,260);
    strip->setObjectName("sessionStrip");
    auto *row=horizontal(strip,0);row->addWidget(bar,1);
    connect(bar,&QTabBar::currentChanged,this,[this]{used=true;turn();});
    connect(bar,&QTabBar::tabMoved,this,&TabWindow::number);
    bar->closing=[this](int id){closeTab(id);};
    bar->pulled=[this](int id,QPoint global){if (auto *tab=find(id);tab && tab->view) takeOut(tab->view,global);};
    bar->asked=[this](int index,QPoint global){menu(index,global);};
    bar->entered=[this]{if (shown) shown->setFocus();};
    reveal.setSingleShot(true);reveal.setInterval(600);
    connect(&reveal,&QTimer::timeout,this,[this]{
        if (isFullScreen() && QCursor::pos().y()<=screen()->geometry().top() && !QApplication::mouseButtons()) peek(900);
    });
    cover.setSingleShot(true);
    connect(&cover,&QTimer::timeout,this,[this]{
        const auto at=QCursor::pos()-screen()->geometry().topLeft();
        const bool there=QRect(0,-1,screen()->geometry().width(),edge()+strip->height()+1).contains(at);
        if (there || bar->busy() || QApplication::activePopupWidget()) return cover.start(300);
        peeking=false;arrangeParts();
    });
}

TabWindow::Tab *TabWindow::find(const QWidget *page) {
    for (auto &t:tabs) if (page && t.page==page) return &t;
    return nullptr;
}
TabWindow::Tab *TabWindow::find(int id) {
    for (auto &t:tabs) if (id && t.id==id) return &t;
    return nullptr;
}
int TabWindow::indexOf(int id) const {return bar->indexOf(id);}
QList<Viewer *> TabWindow::views() const {
    QList<Viewer *> all;
    for (int i=0;i<bar->count();++i) if (const auto *t=const_cast<TabWindow *>(this)->find(bar->idAt(i));t && t->view) all.append(t->view);
    return all;
}
Viewer *TabWindow::front() const {return qobject_cast<Viewer *>(shown.data());}
bool TabWindow::onlyHas(const QList<Viewer *> &some) const {
    return std::all_of(tabs.begin(),tabs.end(),[&](const Tab &t){return t.view && some.contains(t.view.data());});
}
Viewer *TabWindow::pictureAt(QPoint global) const {
    auto *v=front();
    const bool barred=strip->isVisible() && strip->rect().contains(strip->mapFromGlobal(global));
    return v && !barred && v->rect().contains(v->mapFromGlobal(global))?v:nullptr;
}
Viewer *TabWindow::tabAt(QPoint global) const {
    if (!strip->isVisible()) return nullptr;
    const auto *t=const_cast<TabWindow *>(this)->find(bar->idAt(bar->tabAt(bar->mapFromGlobal(global))));
    return t?t->view.data():nullptr;
}

// ---- Which tabs there are

TabWindow *TabWindow::make() {
    one=new TabWindow;
    return one;
}
void TabWindow::appear(Qt::WindowStates state) {
    if (state&Qt::WindowFullScreen) showFullScreen();
    else if (state&Qt::WindowMaximized) showMaximized();
    else showNormal();
    qCInfo(lcSession)<<"Displays open as tabs of one window now.";
}
void TabWindow::add(Viewer *view,Way way,QScreen *screen) {
    if (auto *w=of(view)) {
        if (way==Front) w->bar->setCurrentIndex(w->indexOf(w->find(view)->id));
        return;
    }
    if (one) return one->insert(view,way,view->tabbed?view->lastTab:-1);
    // As large as the window of this display is or would have been, with the bar on top.
    const auto state=view->isVisible()?view->windowState():Qt::WindowStates();
    auto *w=make();
    auto area=ownPlace(view);
    w->insert(view,Front,-1);
    w->bar->ensurePolished();
    area.setHeight(area.height()+w->strip->sizeHint().height());
    auto *at=screen?screen:QApplication::screenAt(area.center());
    if (!at) at=QApplication::primaryScreen();
    if (screen && !screen->geometry().contains(area.center())) area.moveCenter(screen->availableGeometry().center());
    within(area,at);
    w->setScreen(at);w->setGeometry(area);
    // Windows can open a new window on another monitor than it was asked for.
    w->create();
    if (w->geometry()!=area) w->setGeometry(area);
    w->appear(state);
}
void TabWindow::insert(Viewer *view,Way way,int rank) {
    // One that was over is open again.
    if (rank<0 && !view->computerKey.isEmpty()) for (auto &t:tabs) if (!t.view && !t.waits && t.computer==view->computerKey) {
        const int id=t.id;
        fill(t,view);
        if (way==Front) bar->setCurrentIndex(indexOf(id));
        return;
    }
    int index=bar->count();
    if (rank>=0) for (index=0;index<bar->count() && find(bar->idAt(index))->rank<=rank;) ++index;
    // Beside the other displays of the same computer.
    else for (int i=bar->count();i-->0;) if (const auto *t=find(bar->idAt(i));t->view && t->session==view->session) {index=i+1;break;}
    const bool between=rank<0 && index<bar->count();
    Tab tab;
    tab.id=++next;tab.rank=rank>=0?rank:index?find(bar->idAt(index-1))->rank+1:0;
    tabs.append(tab);
    {
        const QSignalBlocker quiet(bar);
        bar->insertTab(index,QString());bar->setTabData(index,tab.id);
        auto *mark=new CloseMark(bar);
        connect(mark,&QAbstractButton::clicked,this,[this,id=tab.id]{closeTab(id);});
        bar->setTabButton(index,QTabBar::RightSide,mark);
        if (way==Front) bar->setCurrentIndex(index);
    }
    if (between) number();
    fill(*find(tab.id),view);
}
// The display goes into this tab, in place of what says that it is away.
void TabWindow::fill(Tab &tab,Viewer *view) {
    const int id=tab.id;
    const QPointer<QWidget> before=tab.page;
    tab.own=ownPlace(view);
    view->leaveWindow();
    view->awaited.reset();
    tab.view=view;tab.page=view;tab.session=view->session;tab.waits=false;tab.computer=view->computerKey;
    view->tabbed=true;
    stage->addWidget(view);
    view->enterWindow();
    view->installEventFilter(this);
    if (auto *picture=view->findChild<QWidget *>("desktop")) picture->installEventFilter(this);
    connect(view,&Viewer::described,this,[this,id]{if (const auto *t=find(id)) name(*t);});
    connect(view,&QWidget::windowTitleChanged,this,[this,view]{if (shown==view) setWindowTitle(view->windowTitle());});
    connect(view,&Viewer::happened,this,[this,id]{note(id);});
    connect(view,&QObject::destroyed,this,[this,id]{take(id);});
    turn();
    // One that was never shown does not notice that it is hidden, and the host sends until it hears otherwise.
    if (shown!=view) view->updateRate();
    if (before) {stage->removeWidget(before);before->deleteLater();}
    // Whoever looks at another tab hears of it.
    if (before && shown!=view) note(id);
    name(*find(id));
}
Viewer *TabWindow::take(int id) {
    const auto *found=find(id);
    if (!found) return nullptr;
    const auto tab=*found;
    const int index=indexOf(id);
    tabs.removeIf([id](const Tab &t){return t.id==id;});
    {const QSignalBlocker quiet(bar);bar->removeTab(index);}
    turn(); // The next one is there first, so nothing shows through.
    if (shown==tab.page) shown=nullptr;
    if (auto *view=tab.view.data()) {
        view->lastTab=tab.rank;
        detach(view);
        view->setGeometry(tab.own);
    } else if (tab.page) {stage->removeWidget(tab.page);tab.page->deleteLater();}
    if (tabs.isEmpty() && one==this) {
        one=nullptr;
        hide();deleteLater();
        emit left();
    }
    return tab.view;
}
void TabWindow::detach(Viewer *view) {
    view->disconnect(this);view->removeEventFilter(this);
    if (auto *picture=view->findChild<QWidget *>("desktop")) picture->removeEventFilter(this);
    const bool front=view->inFront();
    view->leaveWindow();
    view->hide();
    if (front) {QEvent e(QEvent::WindowDeactivate);QCoreApplication::sendEvent(view,&e);} // Its session may have no other.
    stage->removeWidget(view);
    view->setParent(nullptr);
    repolish(view); // It has a frame of its own from now on.
    view->enterWindow();
}
void TabWindow::number() {
    for (int i=0;i<bar->count();++i) if (auto *t=find(bar->idAt(i))) t->rank=i;
}
void TabWindow::release(Viewer *view) {
    if (auto *w=of(view)) if (const auto *t=w->find(view)) w->take(t->id);
    view->tabbed=false;
}
void TabWindow::shut(Viewer *view) {if (const auto *t=find(view)) take(t->id);}
void TabWindow::takeOut(Viewer *view,std::optional<QPoint> at) {
    const auto *t=find(view);
    if (!t) return;
    auto area=t->own;
    // Its title bar comes under the pointer, and the picture keeps its size.
    if (at) {
        if (!isFullScreen() && !isMaximized()) area.setSize(stage->size());
        area.moveTopLeft(*at-QPoint(qMin(ui::dp(110),area.width()/2),ui::dp(12)));
    } else if ((area.topLeft()-pos()).manhattanLength()<ui::dp(60)) area.translate(ui::dp(36),ui::dp(36));
    auto *there=at?QApplication::screenAt(*at):screen();
    within(area,there?there:screen());
    release(view);
    if (at) {view->resize(area.size());view->move(area.topLeft());}
    else view->setGeometry(area);
    view->showNormal();view->raise();view->activateWindow();view->setFocus();
}
void TabWindow::sort(const QList<Viewer *> &order) {
    QList<int> ids,places;
    for (auto *v:order) if (const auto *t=find(v)) ids.append(t->id);
    for (int i=0;i<bar->count();++i) if (ids.contains(bar->idAt(i))) places.append(i);
    for (int i=0;i<ids.size();++i) if (const int from=indexOf(ids[i]);from!=places[i]) bar->moveTab(from,places[i]);
    number();
}

// ---- Which one is in front

void TabWindow::turn() {
    auto *tab=find(bar->idAt(bar->currentIndex()));
    auto *page=tab?tab->page.data():nullptr;
    auto *before=front();
    if (!page || page==shown) return;
    reveal.stop();
    shown=page;
    stage->setCurrentWidget(page);
    if (std::exchange(tab->news,false)) name(*tab);
    setWindowTitle(tab->view?tab->view->windowTitle():tab->name);
    // For their sessions this is as if one window went behind another.
    const auto tell=[](QWidget *w,QEvent::Type type) {QEvent e(type);QCoreApplication::sendEvent(w,&e);};
    auto *now=front();
    if (isActiveWindow()) {
        if (before && of(before)==this) tell(before,QEvent::WindowDeactivate);
        if (now) {tell(now,QEvent::WindowActivate);tell(now,QEvent::ActivationChange);}
    } else if (now) ScreenMap::here().turned(before,now);
    // Whoever goes along the tabs with the arrow keys stays there.
    if (!bar->hasFocus()) page->setFocus();
    arrangeParts();
    if (isFullScreen() && now) peek(1400); // To see whose screen this is.
}
void TabWindow::showTab(Viewer *view) {
    if (!of(view)) add(view,Front);
    auto *w=one.data();
    const auto *t=w?w->find(view):nullptr;
    if (!t) return;
    w->bar->setCurrentIndex(w->indexOf(t->id));
    if (w->isMinimized()) w->setWindowState(w->windowState()&~Qt::WindowMinimized);
    w->raise();w->activateWindow();view->setFocus();
}
void TabWindow::turnTo(Viewer *view) {
    // Someone may type in the one that is in front.
    const auto *now=one?one->front():nullptr;
    if (!now || now->session!=view->session) return;
    if (!of(view)) add(view,Behind);
    if (const auto *t=one->find(view)) one->bar->setCurrentIndex(one->indexOf(t->id));
}
bool TabWindow::had(const QByteArray &computer) {
    return one && !computer.isEmpty() && std::any_of(one->tabs.begin(),one->tabs.end(),[&](const Tab &t){return !t.view && !t.waits && t.computer==computer;});
}
void TabWindow::tidy(const QByteArray &computer) {
    while (had(computer)) one->take(std::find_if(one->tabs.begin(),one->tabs.end(),[&](const Tab &t){return !t.view && !t.waits && t.computer==computer;})->id);
}
void TabWindow::step(int by) {
    if (const int n=bar->count();n>1) bar->setCurrentIndex((bar->currentIndex()+by+n)%n);
}
void TabWindow::note(int id) {
    auto *t=find(id);
    if (!t || t->news || (t->page==shown && isVisible() && !isMinimized())) return;
    t->news=true;name(*t);
}
void TabWindow::name(const Tab &t) {
    const int at=indexOf(t.id);
    if (at<0) return;
    const auto who=t.view?t.view->computerName():t.name,which=t.view?t.view->displayName():t.display;
    const auto what=!t.view?t.waits?Sign::Away:Sign::Over:t.view->isStalled()?Sign::Silent:t.view->watched()?Sign::Watched:t.view->heard()?Sign::Heard:Sign::Shown;
    // Which display it is stays readable when the name is long or the window small.
    auto text=bar->fontMetrics().elidedText(who,Qt::ElideRight,room());
    if (!which.isEmpty()) text+=QString::fromUtf8(" · ")+which;
    bar->setTabText(at,text.replace("&","&&"));
    bar->setTabIcon(at,sign(what,t.news));
    const auto full=which.isEmpty()?who:who+QString::fromUtf8(" · ")+which;
    QStringList states;
    if (what==Sign::Away) states<<tr("Reconnecting");
    if (what==Sign::Over) states<<tr("The session has ended");
    if (what==Sign::Silent) states<<tr("Does not answer");
    if (t.view && t.view->heard()) states<<tr("Your microphone is on there");
    if (t.view && t.view->watched()) states<<tr("Your camera is on there");
    if (t.view && t.news) states<<tr("Something happened here");
    states.prepend(full);
    // The bar shows it by itself, so nothing else keeps a name from being read as HTML.
    bar->setTabToolTip(at,ui::plainTip(states.join('\n')));
    bar->setAccessibleTabName(at,states.join(", "));
    if (auto *mark=bar->tabButton(at,QTabBar::RightSide)) {
        mark->setAccessibleName(tr("Close %1").arg(full));mark->setToolTip(tr("Close tab"));
    }
}
void TabWindow::say(Viewer *view,const QString &text,int ms) {
    const auto *t=find(view);
    if (!t || !isVisible() || isMinimized()) return;
    if (isFullScreen()) peek(ms);
    const auto r=bar->tabRect(indexOf(t->id));
    QToolTip::showText(bar->mapToGlobal(QPoint(qBound(0,r.left()+12,qMax(0,bar->width()-40)),bar->height()+4)),ui::plainTip(view->computerName()+": "+text),bar,{},ms);
}

// ---- Closing

void TabWindow::closeTab(int id) {
    const auto *t=find(id);
    if (!t) return;
    // Its session knows whether this was its last display.
    if (t->view) {t->view->close();return;}
    const bool waited=t->waits;
    take(id);
    if (waited) emit givenUp(id);
}
void TabWindow::closeAll() {
    QList<int> ids;
    for (const auto &t:std::as_const(tabs)) ids.append(t.id);
    for (const int id:ids) closeTab(id);
}
void TabWindow::closeEvent(QCloseEvent *e) {
    // A click too much here would end them all. Not while the app quits.
    QMap<int,QString> ending;
    for (const auto *v:views()) ending.insert(v->session,v->computerName());
    for (auto *w:QApplication::topLevelWidgets()) if (const auto *v=qobject_cast<Viewer *>(w);v && !v->isHidden()) ending.remove(v->session);
    if (ending.size()<2 || (goodbye().isValid() && goodbye().elapsed()<10000)) {
        closeAll();
        e->setAccepted(tabs.isEmpty());
        return;
    }
    e->ignore();
    if (findChild<QMessageBox *>("closeTabs")) return;
    auto *box=new QMessageBox(QMessageBox::Question,qApp->applicationName(),tr("Close all tabs?"),QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setObjectName("closeTabs");box->setAttribute(Qt::WA_DeleteOnClose);
    box->setInformativeText(tr("This ends the sessions with these computers: %1").arg(ending.values().join(", ")));
    box->button(QMessageBox::Yes)->setText(tr("Close all"));box->setDefaultButton(QMessageBox::Cancel);
    connect(box,&QDialog::finished,this,[this](int result){if (result==QMessageBox::Yes) closeAll();});
    box->open();
}
void TabWindow::menu(int index,QPoint global) {
    const int id=bar->idAt(index);
    const auto *t=find(id);
    if (!t) return;
    auto *m=new QMenu(this);m->setObjectName("tabMenu");m->setAttribute(Qt::WA_DeleteOnClose);
    m->addAction(ui::glyph(Icon::Close),tr("Close tab"),this,[this,id]{closeTab(id);})->setObjectName("closeTab");
    auto *rest=m->addAction(tr("Close other tabs"),this,[this,id]{
        const auto all=tabs;
        for (const auto &t:all) if (t.id!=id) closeTab(t.id);
    });
    rest->setObjectName("closeOthers");rest->setEnabled(count()>1);
    if (t->view) {
        m->addSeparator();
        m->addAction(ui::glyph(Icon::Window),tr("Show in a window of its own"),this,[this,view=t->view]{if (view) takeOut(view);})->setObjectName("ownWindow");
    }
    m->popup(global);
}

// ---- Computers that are away

void TabWindow::empty(Tab &tab,const QString &title,const QString &text) {
    const int id=tab.id;
    if (tab.view) {
        const QPointer<Viewer> view=tab.view;
        tab.name=view->computerName();tab.display=view->displayName();tab.computer=view->computerKey;
        auto *page=new AbsentPage([this,id]{if (const auto *t=find(id)) emit reopenWanted(t->computer);},[this,id]{closeTab(id);});
        stage->addWidget(page);
        tab.view=nullptr;tab.page=page;tab.session=0;tab.news=false;
        turn();
        detach(view);
    }
    static_cast<AbsentPage *>(tab.page.data())->say(title,tab.name,text,tab.waits,!tab.waits && !tab.computer.isEmpty());
    if (tab.page!=shown) tab.news=true;
    name(tab);
}
int TabWindow::keep(Viewer *view,const QString &why) {
    auto *t=find(view);
    if (!t) return 0;
    t->waits=true;
    empty(*t,tr("Reconnecting"),why);
    return t->id;
}
void TabWindow::keepEnd(const QList<Viewer *> &ended,const QString &why) {
    if (onlyHas(ended)) return;
    Tab *stays=nullptr;
    for (auto *v:ended) if (auto *t=find(v);t && (!stays || v==front())) stays=t;
    if (!stays) return;
    stays->waits=false;
    empty(*stays,tr("The session has ended"),why);
}
void TabWindow::settle(const QList<int> &waiting) {
    for (auto &t:tabs) if (t.waits && !waiting.contains(t.id)) {
        t.waits=false;
        empty(t,tr("The session has ended"),tr("The connection was lost."));
    }
}
void TabWindow::drop(int kept) {if (const auto *t=find(kept);t && !t->view) take(kept);}
bool TabWindow::tells() const {
    return isVisible() && !isMinimized() && std::any_of(tabs.begin(),tabs.end(),[](const Tab &t){return t.waits;});
}

// ---- Where the window is

WindowPlace TabWindow::place() const {
    return {ownPlace(this),true,isFullScreen(),isMaximized(),false,{}};
}
WindowPlace TabWindow::home() const {
    const auto now=place();
    return awaited && now.area==stand.area && now.full==stand.full && now.maximized==stand.maximized?*awaited:now;
}
WindowPlace TabWindow::placeOf(const Viewer *view) {
    if (const auto *w=of(view)) if (const auto *t=w->find(view)) {
        auto p=w->home();
        p.tab=t->rank;p.front=w->shown==view;
        return p;
    }
    WindowPlace p{ownPlace(view),false,false,false,false,{}};
    p.tab=qMax(0,view->lastTab);
    return p;
}
void TabWindow::restore(Viewer *view,const WindowPlace &p) {
    if (!p.shown) {
        release(view);
        view->hide();view->tabbed=true;view->lastTab=p.tab;
        view->updateRate();
        return;
    }
    if (auto *w=of(view)) {
        // Somebody opened it before it came back by itself.
        const auto *waits=w->find(p.kept);
        const int rank=waits?waits->rank:p.tab;
        w->find(view)->rank=rank;
        w->drop(p.kept);
        int to=0;
        const int from=w->indexOf(w->find(view)->id);
        for (int i=0;i<w->bar->count();++i) if (i!=from && w->find(w->bar->idAt(i))->rank<=rank) ++to;
        const QSignalBlocker quiet(w->bar);
        w->bar->moveTab(from,to);
        return;
    }
    if (one) {
        one->lookForMonitor();
        if (auto *waits=one->find(p.kept);waits && !waits->view) return one->fill(*waits,view);
        return one->insert(view,p.front && !one->used?Front:Behind,p.tab);
    }
    auto *w=make();
    w->insert(view,Front,p.tab);
    w->used=false;
    const auto screens=QApplication::screens();
    const bool there=std::any_of(screens.begin(),screens.end(),[&](QScreen *s){return s->geometry().contains(p.area.center());});
    auto area=p.area;
    auto *other=there?nullptr:Viewer::freeMonitors({view}).value(0);
    if (other) {
        area=QRect(QPoint(),area.size().boundedTo(other->availableGeometry().size()*0.9));
        area.moveCenter(other->availableGeometry().center());
        w->setScreen(other);
    }
    w->setGeometry(area);
    w->appear(p.full?Qt::WindowFullScreen:p.maximized?Qt::WindowMaximized:Qt::WindowNoState);
    w->raise();w->activateWindow();view->setFocus();
    if (!there) {w->awaited=p;w->stand=w->place();}
}
void TabWindow::openOn(Viewer *view,QScreen *screen,bool fullScreen) {
    if (!of(view)) add(view,Front,screen);
    auto *w=one.data();
    if (!w) return;
    if (screen && w->screen()!=screen) w->moveToMonitor(screen);
    showTab(view);
    if (fullScreen && !w->isFullScreen()) w->toggleFull();
}
void TabWindow::moveToMonitor(QScreen *s) {
    if (!s || !QApplication::screens().contains(s)) return;
    const bool full=isFullScreen(),maximized=isMaximized();
    const auto room=s->availableGeometry();
    setWindowState(Qt::WindowNoState);
    setScreen(s);
    auto area=QRect(QPoint(),size().boundedTo(room.size()*0.9));
    area.moveCenter(room.center());
    setGeometry(area);
    if (full) showFullScreen();
    else if (maximized) showMaximized();
    else showNormal();
    raise();activateWindow();
    if (shown) shown->setFocus();
}
void TabWindow::leaveMonitor(QScreen *gone) {
    if (screen()!=gone || isMinimized()) return;
    if (!awaited) awaited=place();
    moveToMonitor(Viewer::freeMonitors(views(),gone).value(0,QApplication::primaryScreen()));
    stand=place();
}
void TabWindow::lookForMonitor() {
    if (!awaited) return;
    const auto now=place();
    if (now.area!=stand.area || now.full!=stand.full || now.maximized!=stand.maximized) return awaited.reset();
    const auto screens=QApplication::screens();
    if (std::none_of(screens.begin(),screens.end(),[this](QScreen *s){return s->geometry().contains(awaited->area.center());})) return;
    const auto back=*std::exchange(awaited,std::nullopt);
    setWindowState(Qt::WindowNoState);
    setGeometry(back.area);
    if (back.full) showFullScreen();
    else if (back.maximized) showMaximized();
    else showNormal();
}

// ---- The bar

void TabWindow::toggleFull() {
    // Maximized before, it is so again afterwards.
    setWindowState(windowState()^Qt::WindowFullScreen);
}
// A Mac slides its menu bar and the title of the window in at the top. The bar
// comes below them, where it can be seen.
int TabWindow::edge() const {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName()=="cocoa") return qMax(menuBar,24)+30;
#endif
    return 0;
}
void TabWindow::arrangeParts() {
    const int tall=strip->sizeHint().height();
    if (!isFullScreen()) menuBar=screen()->availableGeometry().top()-screen()->geometry().top();
    // In full screen the picture has all of the monitor, and the bar is over it for a moment.
    const bool whole=isFullScreen() && front(),barred=!whole || peeking;
    strip->setGeometry(0,whole?edge():0,width(),tall);
    stage->setGeometry(whole?rect():rect().adjusted(0,tall,0,0));
    if (barred) strip->raise();
    strip->setVisible(barred);
}
void TabWindow::peek(int ms) {
    peeking=true;arrangeParts();
    cover.start(ms);
}
void TabWindow::look(QPoint global,bool pressed) {
    if (!isFullScreen() || peeking) return;
    const auto *v=front();
    const bool top=global.y()<=screen()->geometry().top() && !pressed && v && !v->menuOpen() && !QApplication::activePopupWidget();
    if (!top) reveal.stop();
    else if (!reveal.isActive()) reveal.start();
}
int TabWindow::room() const {return qBound(ui::dp(50),width()/4,ui::dp(170));}
void TabWindow::resizeEvent(QResizeEvent *) {
    arrangeParts();
    if (std::exchange(named,room())!=room()) for (const auto &t:std::as_const(tabs)) name(t);
}
void TabWindow::changeEvent(QEvent *e) {
    QWidget::changeEvent(e);
    // Qt tells only the window.
    if (e->type()==QEvent::ActivationChange || e->type()==QEvent::WindowStateChange) {
        if (e->type()==QEvent::WindowStateChange) {peeking=false;arrangeParts();}
        if (auto *v=front()) QCoreApplication::sendEvent(v,e);
    }
    if (e->type()==QEvent::StyleChange || e->type()==QEvent::FontChange)
        QMetaObject::invokeMethod(this,[this]{for (const auto &t:std::as_const(tabs)) name(t);arrangeParts();},Qt::QueuedConnection);
}
void TabWindow::keyPressEvent(QKeyEvent *e) {
    // Only while no display is in front, which takes them all.
    const auto action=Shortcuts::match(e);
    if (action==Shortcuts::NextTab || action==Shortcuts::NextComputer) return step(1);
    if (action==Shortcuts::PreviousTab || action==Shortcuts::PreviousComputer) return step(-1);
    if (action==Shortcuts::FullScreen || (e->key()==Qt::Key_Escape && isFullScreen())) return toggleFull();
    QWidget::keyPressEvent(e);
}
bool TabWindow::eventFilter(QObject *object,QEvent *event) {
    switch (event->type()) {
    case QEvent::MouseMove: {
        const auto *move=static_cast<QMouseEvent *>(event);
        look(move->globalPosition().toPoint(),move->buttons());
        break;
    }
    case QEvent::KeyPress: case QEvent::MouseButtonPress: case QEvent::TouchBegin: case QEvent::Wheel: used=true;break;
    default: break;
    }
    return QWidget::eventFilter(object,event);
}
}
