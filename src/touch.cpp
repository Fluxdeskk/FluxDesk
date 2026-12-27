#include "touch.h"
#include "language.h"
#ifdef FLUX_MOBILE
#include "phone.h"
#include "phonewidgets.h"
#endif
#include "design.h"
#include <QAbstractButton>
#include <QGuiApplication>
#include <QInputDevice>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QPainter>
#include <QSettings>
#include <QStyleHints>
#include <QTouchEvent>
#include <cmath>
#include <tuple>

namespace flux {
namespace {
// Fingers that land within this time make one gesture. Until then a direct
// touch presses no button over there, because that could not be taken back.
constexpr int settleMs=90;
// A finger that rests this long is no tap, for another touch screen.
constexpr int restMs=200;
// Both fingers lifted within this time after the second landed are a tap.
constexpr int pairTapMs=350;
// Wheel units per point of finger travel. A notch of 120 takes 40 points.
constexpr double wheelPerPoint=3;
double length(QPointF v) {return std::hypot(v.x(),v.y());}
// Shown while a held finger can click the right button or drags.
class Ring final : public QWidget {
public:
    explicit Ring(QWidget *parent) : QWidget(parent) {
        setObjectName("touchRing");setAttribute(Qt::WA_TransparentForMouseEvents);resize(54,54);hide();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const auto box=rect().adjusted(5,5,-5,-5);
        for (const auto &[color,width]:{std::pair{ui::colors().onAccent,7},std::pair{ui::colors().accent,3}}) {
            p.setPen(QPen(color,width,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.drawRect(box);
        }
    }
};
class Key final : public QAbstractButton {
public:
    explicit Key(QWidget *parent) : QAbstractButton(parent) {
        setFocusPolicy(Qt::NoFocus);setCursor(Qt::PointingHandCursor);
    }
    QSize sizeHint() const override {
#ifdef FLUX_MOBILE
        return {40,42}; // TouchBar::place() gives the width.
#else
        auto f=font();f.setPixelSize(13);
        return {icon().isNull()?qMax(42,QFontMetrics(f).horizontalAdvance(text())+20):46,38};
#endif
    }
#ifdef FLUX_MOBILE
    Drawing draw;
    // A key that stays down is filled, so that nobody forgets about it.
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::nightColors();
        const bool on=isChecked();
        p.setPen(Qt::NoPen);p.setBrush(on?c.accent:isDown()?c.outline:c.selected);p.drawRect(rect());
        auto look=c;look.ink=on?c.onAccent:c.ink;
        if (draw) {
            const auto picture=draw(look);const auto size=picture.deviceIndependentSize().toSize();
            p.drawPixmap((width()-size.width())/2,(height()-size.height())/2,picture);
            return;
        }
        p.setFont(phoneFont(14,QFont::Medium));p.setPen(look.ink);p.drawText(rect(),Qt::AlignCenter,text());
    }
#else
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::colors();
        const bool on=isDown() || isChecked();
        p.setPen(QPen(on?c.accent:c.outline,1));p.setBrush(on?c.tint:c.surface);
        p.drawRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5));
        if (!icon().isNull()) {
            icon().paint(&p,QRect((width()-26)/2,7,26,height()-14),Qt::AlignCenter,isEnabled()?QIcon::Normal:QIcon::Disabled,
                         on?QIcon::On:QIcon::Off);
            return;
        }
        auto f=font();f.setPixelSize(13);f.setWeight(QFont::Medium);p.setFont(f);
        p.setPen(!isEnabled()?c.disabled:on?c.onTint:c.ink);
        p.drawText(rect(),Qt::AlignCenter,text());
    }
#endif
};
}

TouchControl::TouchControl(QWidget *surface,TouchView *view)
    : QObject(surface),surface(surface),view(view),mark(new Ring(surface)) {
    // Phone screens are small for a desktop, so the pointer helps there.
#if defined(Q_OS_IOS) || defined(Q_OS_ANDROID)
    const QString usual="trackpad";
#else
    const QString usual="direct";
#endif
    current=QSettings().value("touchMode",usual).toString()=="trackpad"?Trackpad:Direct;
    surface->setAttribute(Qt::WA_AcceptTouchEvents);
    timer.setSingleShot(true);
    connect(&timer,&QTimer::timeout,this,&TouchControl::expired);
    clock.start();
}
bool TouchControl::available() {
#if defined(Q_OS_IOS) || defined(Q_OS_ANDROID)
    return true;
#endif
    const auto devices=QInputDevice::devices();
    return std::any_of(devices.begin(),devices.end(),[](const QInputDevice *d){
        return d->type()==QInputDevice::DeviceType::TouchScreen;
    });
}
void TouchControl::setMode(Mode mode) {
    if (mode==current) return;
    abandon();current=mode;
    QSettings().setValue("touchMode",mode==Trackpad?"trackpad":"direct");
    emit modeChanged(mode);
}
void TouchControl::setPlain(bool on) {
    if (plain==on) return;
    abandon();plain=on;
}
bool TouchControl::trackpad() const {
    return current==Trackpad && !plain && view->touchUse()==TouchView::Use::Control;
}
double TouchControl::slop() const {
    return qMax(8,QGuiApplication::styleHints()->startDragDistance());
}
bool TouchControl::handle(QEvent *event) {
    const auto type=event->type();
    if (type!=QEvent::TouchBegin && type!=QEvent::TouchUpdate && type!=QEvent::TouchEnd && type!=QEvent::TouchCancel)
        return false;
    auto *e=static_cast<QTouchEvent *>(event);
    // A touch pad moves the mouse, which sends its own events.
    if (!e->device() || e->device()->type()!=QInputDevice::DeviceType::TouchScreen) return false;
    e->accept();
    if (type==QEvent::TouchBegin || type==QEvent::TouchCancel) abandon();
    if (type!=QEvent::TouchCancel) touch(e);
    return true;
}
void TouchControl::abandon() {
    timer.stop();ring({});
    if (down) view->input(Action::Up,trackpad()?spotPoint():last,1);
    down=false;phase=Phase::Idle;finger=other=-1;active.clear();
}
void TouchControl::touch(const QTouchEvent *e) {
    const bool begins=e->type()==QEvent::TouchBegin;
    if (begins) active.clear();
    QList<int> lifted;
    for (const auto &p:e->points()) {
        if (p.state()==QEventPoint::State::Released) {active.remove(p.id());lifted.append(p.id());}
        else active.insert(p.id(),p.position());
    }
    // Some systems leave resting fingers out of an update. At the end all are up.
    if (e->type()==QEvent::TouchEnd) {lifted.append(active.keys());active.clear();}
    const int fingers=int(active.size());
    const auto at=[&](int id) {
        for (const auto &p:e->points()) if (p.id()==id) return p.position();
        return active.value(id,last);
    };
    const auto now=clock.elapsed();
    if (phase==Phase::Idle && begins && trackpad()) {
        // Start where the pointer is, also when someone over there moved it.
        const auto r=view->picture();
        if (const auto there=view->remotePointer(); there && !r.isEmpty())
            spot={qBound(0.,(there->x()-r.x())/r.width(),1.),qBound(0.,(there->y()-r.y())/r.height(),1.)};
        else if (spot.x()<0) spot={.5,.5};
        view->showPointer(spotPoint());
    }
    switch (phase) {
    case Phase::Idle:
        // The rest of a touch that something else took, such as an open menu.
        if (!begins) {if (fingers) phase=Phase::Done;return;}
        if (fingers==2) return pair();
        if (fingers!=1) {if (fingers) phase=Phase::Done;return;}
        finger=active.firstKey();start=last=active.first();
        began=now;beyond=false;phase=Phase::Pending;
        timer.start(plain?restMs:holdMs);
        return;
    case Phase::Pending: {
        if (fingers>=2) {timer.stop();if (fingers==2) pair();else phase=Phase::Done;return;}
        const auto here=at(finger);
        if (lifted.contains(finger)) {
            timer.stop();phase=Phase::Idle;
            if (!beyond) return tap(here);
            commit(here);   // A quick stroke.
            if (down) view->input(Action::Up,trackpad()?spotPoint():here,1);
            down=false;phase=Phase::Idle;return;
        }
        last=here;
        if (beyond || length(here-start)<=slop()) return;
        if (!trackpad() && view->touchUse()!=TouchView::Use::Look && now-began<settleMs) {
            beyond=true;timer.start(int(settleMs-(now-began)));return;
        }
        return commit(here);
    }
    case Phase::Holding: {
        if (fingers>=2) {ring({});if (fingers==2) pair();else phase=Phase::Done;return;}
        const auto here=at(finger);
        if (lifted.contains(finger)) {
            ring({});phase=Phase::Idle;
            return click(trackpad()?spotPoint():start,2);
        }
        if (length(here-start)<=slop()) return;
        phase=Phase::Dragging;down=true;
        if (trackpad()) {
            view->input(Action::Down,spotPoint(),1);moveSpot(here-start);
        } else {
            view->input(Action::Move,start,0);view->input(Action::Down,start,1);view->input(Action::Move,here,0);
        }
        last=here;ring(trackpad()?spotPoint():here);
        return;
    }
    case Phase::Moving: case Phase::Dragging: {
        const auto here=at(finger);
        if (lifted.contains(finger)) {
            if (down) view->input(Action::Up,trackpad()?spotPoint():here,1);
            down=false;ring({});phase=fingers?Phase::Done:Phase::Idle;return;
        }
        // A second finger turns a pointer move into a scroll or a pinch. A
        // drag that was started on purpose keeps going.
        if (phase==Phase::Moving && fingers==2) {
            if (down) view->input(Action::Up,trackpad()?spotPoint():last,1);
            down=false;return pair();
        }
        if (here!=last) follow(here);
        return;
    }
    case Phase::Two: {
        if (fingers>2 || (fingers && !active.contains(finger) && !active.contains(other))) {phase=Phase::Done;return;}
        if (!fingers) {
            phase=Phase::Idle;
            if (!moved && view->touchUse()==TouchView::Use::Control && now-pairedAt<=pairTapMs)
                click(trackpad()?spotPoint():origin,2);
            return;
        }
        if (fingers!=2 || !active.contains(finger) || !active.contains(other)) return;  // One is up. A tap is still possible.
        const auto a=active.value(finger),b=active.value(other),c=(a+b)/2;
        const double d=length(a-b),dc=length(c-origin),dd=std::abs(d-startSpread);
        if (qMax(dc,dd)<=slop()) return;
        moved=true;
        // Fingers that spread or close zoom. Fingers that move together scroll.
        const bool zoom=view->touchUse()!=TouchView::Use::Control || dd>dc*0.6;
        phase=zoom?Phase::Pinching:Phase::Scrolling;
        // The wheel turns whatever is under the fingers.
        if (!zoom && !trackpad()) view->input(Action::Move,origin,0);
        [[fallthrough]];
    }
    case Phase::Scrolling: case Phase::Pinching: {
        if (fingers!=2 || !active.contains(finger) || !active.contains(other)) {phase=fingers?Phase::Done:Phase::Idle;return;}
        const auto a=active.value(finger),b=active.value(other),c=(a+b)/2;
        const double d=length(a-b);
        if (phase==Phase::Pinching) view->zoomView(centroid,c,spread>1 && d>1?d/spread:1);
        else {
            wheel+=(c.y()-centroid.y())*wheelPerPoint;
            // Small turns follow the fingers. Some hosts only count whole notches.
            const int least=view->wholeNotches()?120:15;
            if (const int turns=int(wheel/least)) {
                wheel-=turns*least;
                view->input(Action::Scroll,trackpad()?spotPoint():origin,qBound(-2400,turns*least,2400));
            }
        }
        centroid=c;spread=d;
        return;
    }
    case Phase::Done:
        if (!fingers) phase=Phase::Idle;
        return;
    }
}
void TouchControl::pair() {
    timer.stop();ring({});
    if (active.size()!=2) {phase=Phase::Done;return;}
    finger=active.firstKey();other=active.lastKey();
    const auto a=active.first(),b=active.last();
    origin=centroid=(a+b)/2;
    spread=startSpread=length(a-b);
    pairedAt=clock.elapsed();moved=false;wheel=0;phase=Phase::Two;
}
void TouchControl::expired() {
    if (phase!=Phase::Pending) return;
    if (beyond) return commit(last);
    // Only a mouse for the other computer has a right button and drags.
    if (view->touchUse()!=TouchView::Use::Control) return;
    if (plain) {
        // The touch screen there decides what a long touch means.
        view->input(Action::Move,start,0);view->input(Action::Down,start,1);down=true;
        phase=Phase::Dragging;last=start;
        return;
    }
    phase=Phase::Holding;
    ring(trackpad()?spotPoint():start);
#ifdef FLUX_MOBILE
    if (QSettings().value("vibrate",true).toBool()) Phone::buzz(); // A finger covers the ring.
#endif
}
void TouchControl::commit(QPointF at) {
    timer.stop();phase=Phase::Moving;
    if (view->touchUse()==TouchView::Use::Look) view->zoomView(start,at,1);
    else if (trackpad()) moveSpot(at-start);
    else {
        view->input(Action::Move,start,0);view->input(Action::Down,start,1);down=true;
        view->input(Action::Move,at,0);
    }
    last=at;
}
void TouchControl::follow(QPointF at) {
    if (view->touchUse()==TouchView::Use::Look) view->zoomView(last,at,1);
    else if (trackpad()) moveSpot(at-last);
    else view->input(Action::Move,at,0);
    last=at;
    if (phase==Phase::Dragging) ring(trackpad()?spotPoint():at);
}
void TouchControl::tap(QPointF at) {
    if (view->touchUse()==TouchView::Use::Look) return;
    const auto now=clock.elapsed();
    if (trackpad()) at=spotPoint();
    // Two taps never land on the same spot. Systems want both clicks in one.
    else if (now-tappedAt<=QGuiApplication::styleHints()->mouseDoubleClickInterval() && length(at-tapped)<=3*slop()) at=tapped;
    tapped=at;tappedAt=now;
    click(at,1);
}
void TouchControl::click(QPointF at,int button) {
    view->input(Action::Move,at,0);view->input(Action::Down,at,button);view->input(Action::Up,at,button);
}
void TouchControl::ring(std::optional<QPointF> at) {
    if (!at) return mark->hide();
    mark->move((*at-QPointF(mark->width(),mark->height())/2).toPoint());
    mark->show();mark->raise();
}
QPointF TouchControl::spotPoint() const {
    const auto r=view->picture();
    // Inside the last column and row of pixels, where a click still counts.
    return {r.x()+qBound(0.,spot.x()*r.width(),qMax(0.,r.width()-1)),r.y()+qBound(0.,spot.y()*r.height(),qMax(0.,r.height()-1))};
}
void TouchControl::moveSpot(QPointF by) {
    const auto r=view->picture();
    if (r.isEmpty()) return;
    spot={qBound(0.,spot.x()+by.x()/r.width(),1.),qBound(0.,spot.y()+by.y()/r.height(),1.)};
    auto at=spotPoint();
    // A zoomed picture follows the pointer, so that it stays in sight.
    const auto room=QRectF(surface->rect()).adjusted(24,24,-24,-24);
    if (room.isValid() && !room.contains(at) && (r.width()>surface->width() || r.height()>surface->height())) {
        view->zoomView(at,{qBound(room.left(),at.x(),room.right()),qBound(room.top(),at.y(),room.bottom())},1);
        at=spotPoint();
    }
    view->input(Action::Move,at,0);view->showPointer(at);
}

TouchBar::TouchBar(QWidget *viewer,KeyboardHost host,bool securityKeys,bool textInput)
    : QFrame(viewer),unicode(textInput) {
    setObjectName("touchBar");setAccessibleName(tr("Touch keys"));
    setAttribute(Qt::WA_NoMousePropagation);
    board=addKey("touchKeyboard",{},tr("On-screen keyboard"));
    board->setIcon(ui::glyph(ui::Icon::Keyboard,ui::Tone::Muted,ui::Tone::Accent));
    board->setCheckable(true);
    connect(board,&QAbstractButton::toggled,this,&TouchBar::keyboardToggled);
    // Qt calls the shortcut key Control. On a Mac that is Command.
    const bool apple=host==KeyboardHost::Apple;
    const QList<std::tuple<int,QString,QString>> held{
        {apple?Qt::Key_Meta:Qt::Key_Control,"touchCtrl","Ctrl"},{Qt::Key_Alt,"touchAlt",apple?"Option":"Alt"},
        {apple?Qt::Key_Control:Qt::Key_Meta,"touchSystem",apple?"Cmd":host==KeyboardHost::Windows?"Win":"Super"},
        {Qt::Key_Shift,"touchShift","Shift"}};
    for (const auto &[key,name,text]:held) {
        auto *k=addKey(name,text,tr("%1, stays down until the next key").arg(text));
        k->setCheckable(true);modifiers.insert(key,k);
        connect(k,&QAbstractButton::clicked,this,[this,key](bool on){latch(key,on);});
    }
    const QList<std::tuple<int,QString,QString,QString>> plain{
        {Qt::Key_Escape,"touchEscape","Esc","Escape"},{Qt::Key_Tab,"touchTab","Tab","Tab"},
        {Qt::Key_Left,"touchLeft",QString::fromUtf8("\u2190"),tr("Left arrow")},{Qt::Key_Up,"touchUp",QString::fromUtf8("\u2191"),tr("Up arrow")},
        {Qt::Key_Down,"touchDown",QString::fromUtf8("\u2193"),tr("Down arrow")},
        {Qt::Key_Right,"touchRight",QString::fromUtf8("\u2192"),tr("Right arrow")}};
    for (const auto &[key,name,text,spoken]:plain) {
        auto *k=addKey(name,text,spoken);
        if (key!=Qt::Key_Escape) {k->setAutoRepeat(true);k->setAutoRepeatDelay(400);k->setAutoRepeatInterval(70);}
        connect(k,&QAbstractButton::clicked,this,[this,key]{press(key);});
        usual.append(k);
    }
    // The rest of a keyboard takes the place of those keys, not more room.
    moreKey=addKey("touchMore","Fn",tr("More keys, such as F1 and Delete"));
    moreKey->setCheckable(true);
    connect(moreKey,&QAbstractButton::toggled,this,[this](bool on){
#ifndef FLUX_MOBILE // There place() knows which ones have a spot.
        for (auto *k:std::as_const(usual)) k->setVisible(!on);
        for (auto *k:std::as_const(rare)) k->setVisible(on);
#else
        Q_UNUSED(on);
#endif
        place();
    });
    QList<std::tuple<int,QString,QString,QString>> more{
        {Qt::Key_Delete,"touchDelete","Del","Delete"},{Qt::Key_Home,"touchHome","Home","Home"},{Qt::Key_End,"touchEnd","End","End"},
        {Qt::Key_PageUp,"touchPageUp","PgUp",tr("Page up")},{Qt::Key_PageDown,"touchPageDown","PgDn",tr("Page down")},
        {Qt::Key_Insert,"touchInsert","Ins","Insert"}};
    if (!apple) more.append({Qt::Key_Print,"touchPrint","PrtSc",tr("Print screen")});
    for (int i=0;i<12;++i) more.append({Qt::Key_F1+i,QString("touchF%1").arg(i+1),QString("F%1").arg(i+1),QString("F%1").arg(i+1)});
    for (const auto &[key,name,text,spoken]:std::as_const(more)) {
        auto *k=addKey(name,text,spoken);k->hide();rare.append(k);
        if (key==Qt::Key_Delete || key==Qt::Key_PageUp || key==Qt::Key_PageDown) {
            k->setAutoRepeat(true);k->setAutoRepeatDelay(400);k->setAutoRepeatInterval(70);
        }
        connect(k,&QAbstractButton::clicked,this,[this,key]{press(key);});
    }
    if (host==KeyboardHost::Windows && securityKeys)
        connect(addKey("touchSecurity","Ctrl+Alt+Del",tr("Send Ctrl+Alt+Del")),&QAbstractButton::clicked,this,&TouchBar::securityRequested);
    modeKey=addKey("touchMode",{},{});
    usual.append(modeKey);
    connect(modeKey,&QAbstractButton::clicked,this,[this]{
        emit modeToggled(modeKey->property("mode").toInt()==TouchControl::Trackpad?TouchControl::Direct:TouchControl::Trackpad);
    });
#ifdef FLUX_MOBILE
    auto *enter=addKey("touchEnter",{},"Enter");
    enter->setAutoRepeat(true);enter->setAutoRepeatDelay(400);enter->setAutoRepeatInterval(70);
    connect(enter,&QAbstractButton::clicked,this,[this]{press(Qt::Key_Return);});
    const auto picture=[this](const char *name,Drawing draw){static_cast<Key *>(findChild<QAbstractButton *>(name))->draw=std::move(draw);};
    const auto arrow=[](int turn){return [turn](const ui::Colors &c){return ui::symbol(ui::Icon::Arrow,18,c.ink).transformed(QTransform().rotate(turn));};};
    picture("touchRight",arrow(0));picture("touchDown",arrow(90));picture("touchLeft",arrow(180));picture("touchUp",arrow(270));
    picture("touchKeyboard",[](const ui::Colors &c){return ui::symbol(ui::Icon::Keyboard,22,c.ink);});
    if (apple) findChild<QAbstractButton *>("touchAlt")->setText(tr("Opt")); // As narrow as the others.
    picture("touchEnter",[](const ui::Colors &c){return phoneSymbol(PhoneIcon::Enter,20,c.ink);});
    picture("touchMode",[this](const ui::Colors &c){
        return phoneSymbol(modeKey->property("mode").toInt()==TouchControl::Trackpad?PhoneIcon::Trackpad:PhoneIcon::Finger,22,c.ink);});
#endif
    setMode(TouchControl::Direct);
    viewer->installEventFilter(this);
    auto *method=QGuiApplication::inputMethod();
    connect(method,&QInputMethod::keyboardRectangleChanged,this,&TouchBar::place);
    connect(method,&QInputMethod::visibleChanged,this,[this,method]{
        // The system hid its keyboard, for example with a key of its own.
        if (!method->isVisible()) setKeyboard(false);
        place();
    });
}
QAbstractButton *TouchBar::addKey(const QString &name,const QString &text,const QString &accessible) {
    auto *k=new Key(this);k->setObjectName(name);k->setText(text);k->setAccessibleName(accessible);
    keys.append(k);
    return k;
}
void TouchBar::setMode(int mode) {
    modeKey->setProperty("mode",mode);
    modeKey->setText(mode==TouchControl::Trackpad?tr("Trackpad"):tr("Direct"));
    modeKey->setAccessibleName(mode==TouchControl::Trackpad?tr("Touch moves the pointer. Switch to direct touch"):
                                                            tr("Touch acts where you touch. Switch to trackpad"));
    place();
}
void TouchBar::dropModes() {
    if (!keys.removeOne(modeKey)) return;
    usual.removeOne(modeKey);modeKey->hide();place();
}
bool TouchBar::keyboard() const {return board->isChecked();}
void TouchBar::setKeyboard(bool shown) {board->setChecked(shown);}
void TouchBar::press(int key) {
    emit input({Action::KeyDown,0,0,key});
    emit input({Action::KeyUp,0,0,key});
}
void TouchBar::latch(int key,bool on) {
    if (on==latched.contains(key)) return;
    if (on) latched.append(key);else latched.removeOne(key);
    modifiers.value(key)->setChecked(on);
    emit input({on?Action::KeyDown:Action::KeyUp,0,0,key});
}
void TouchBar::releaseLatched() {
    while (!latched.isEmpty()) latch(latched.last(),false);
}
void TouchBar::sent(const flux::Input &e) {
    // Over there everything was let go, or someone let go of a modifier.
    if (e.action==Action::Release || (e.action==Action::KeyUp && latched.contains(e.code))) {
        for (int key:e.action==Action::Release?std::exchange(latched,{}):QList<int>{e.code}) {
            latched.removeOne(key);modifiers.value(key)->setChecked(false);
        }
        return;
    }
    if ((e.action==Action::KeyUp && !modifiers.contains(e.code)) || e.action==Action::Text) releaseLatched();
}
void TouchBar::type(const QString &text) {
    for (const char32_t c:text.toUcs4()) {
        if (c=='\n' || c=='\r') press(Qt::Key_Return);
        else if (c=='\t') press(Qt::Key_Tab);
        else if (c=='\b') press(Qt::Key_Backspace);
        // A held modifier needs the key itself. Typed text would ignore it.
        else if (unicode && latched.isEmpty() && textScalar(qint32(c))) emit input({Action::Text,0,0,qint32(c)});
        else stroke(c);
    }
}
void TouchBar::edit(const QInputMethodEvent *e) {
    // Some keyboards delete the text before the cursor instead of pressing a key.
    if (e->commitString().isEmpty() && e->replacementStart()<0)
        for (int i=0;i<qMin(-e->replacementStart(),64);++i) press(Qt::Key_Backspace);
    else type(e->commitString());
}
// Without text input over there, the keys of a US layout.
void TouchBar::stroke(char32_t c) {
    static const QByteArray shifted("~!@#$%^&*()_+{}|:\"<>?"),plain("`1234567890-=[]\\;',./");
    int key=0;
    bool shift=false;
    if (c>='a' && c<='z') key=Qt::Key_A+int(c-'a');
    else if (c>='A' && c<='Z') {key=Qt::Key_A+int(c-'A');shift=latched.isEmpty();}
    else if (c<128 && shifted.contains(char(c))) {key=plain[shifted.indexOf(char(c))];shift=true;}
    else if (c>=' ' && c<127) key=int(c);
    if (!key) return;
    shift=shift && !latched.contains(Qt::Key_Shift);
    if (shift) emit input({Action::KeyDown,0,0,Qt::Key_Shift});
    press(key);
    if (shift) emit input({Action::KeyUp,0,0,Qt::Key_Shift});
}
void TouchBar::place() {
    auto *viewer=parentWidget();
    QList<QRect> spots;
    QList<QAbstractButton *> shown;
#ifdef FLUX_MOBILE
    const auto area=viewer->contentsRect(); // From edge to edge, like the keyboard below it.
    constexpr int gap=6,pad=8,apart=0,height=42;
    const bool wide=area.width()>=600,more=moreKey->isChecked();
    // Every key has its place, as on a keyboard. The held ones never move.
    const QStringList function[2]{{"touchF1","touchF2","touchF3","touchF4","touchF5","touchF6"},{"touchF7","touchF8","touchF9","touchF10","touchF11","touchF12"}},
        held{"touchCtrl","touchAlt","touchSystem","touchShift","touchMore"},moves{"touchLeft","touchUp","touchDown","touchRight","touchEnter"};
    QList<QStringList> lines;
    if (wide && !more) lines={QStringList{"touchKeyboard","touchMode","touchEscape","touchTab"}+held+moves};
    else if (wide) lines={QStringList{"touchDelete","touchInsert","touchHome","touchEnd"}+held+QStringList{"touchPageUp","touchPageDown","touchPrint","touchSecurity"},function[0]+function[1]};
    else if (!more) lines={QStringList{"touchEscape","touchTab"}+held,QStringList{"touchKeyboard","touchMode"}+moves};
    else lines={QStringList{"touchDelete","touchInsert"}+held,{"touchHome","touchEnd","touchPageUp","touchPageDown","touchPrint","touchSecurity"},function[0],function[1]};
    int y=pad;
    const int widest=area.width();
    for (const auto &line:std::as_const(lines)) {
        QList<QAbstractButton *> row;
        double parts=0;
        const auto part=[](const QAbstractButton *k){return k->objectName()=="touchSecurity"?2.2:1.;};
        for (const auto &name:line) for (auto *k:std::as_const(keys)) if (k->objectName()==name) {row.append(k);parts+=part(k);}
        const double unit=(widest-2*pad-gap*(row.size()-1))/parts;
        double x=pad;
        for (auto *k:std::as_const(row)) {
            const double next=x+unit*part(k);
            spots.append(QRect(QPoint(qRound(x),y),QPoint(qRound(next)-1,y+height-1)));shown.append(k);
            x=next+gap;
        }
        y+=height+gap;
    }
    y-=height+gap;
    for (auto *k:std::as_const(keys)) k->setVisible(shown.contains(k));
#else
    const auto area=viewer->contentsRect().adjusted(8,8,-8,-8);
    constexpr int gap=4,pad=6,apart=8;
    // Rows as wide as the window allows.
    int x=pad,y=pad,widest=0,height=0;
    const auto &hidden=moreKey && moreKey->isChecked()?usual:rare;
    for (auto *k:std::as_const(keys)) {
        if (hidden.contains(k)) continue;
        shown.append(k);
        const auto size=k->sizeHint();
        if (x>pad && x+size.width()+pad>area.width()) {x=pad;y+=height+gap;}
        spots.append({QPoint(x,y),size});
        x+=size.width()+gap;widest=qMax(widest,x-gap+pad);height=size.height();
    }
#endif
    const QSize size(widest,y+height+pad);
    int bottom=area.bottom()+1;
    // Above the on-screen keyboard, which covers the window instead of shrinking it.
    auto *method=QGuiApplication::inputMethod();
    auto cover=method->keyboardRectangle();
#ifdef Q_OS_ANDROID
    // Qt passes on the pixels of the screen there, not those of its windows.
    if (const auto ratio=viewer->devicePixelRatioF();ratio>0) cover=QRectF(cover.topLeft()/ratio,cover.size()/ratio);
#endif
    if (viewer->hasFocus() && method->isVisible() && cover.height()>0) bottom=qMin(bottom,int(cover.top())-apart);
    const auto before=geometry();
    setGeometry(area.x()+(area.width()-size.width())/2,qMax(area.top(),bottom-size.height()),size.width(),size.height());
    for (int i=0;i<shown.size();++i) shown[i]->setGeometry(spots[i]);
    raise();
    if (geometry()!=before) emit placed();
}
bool TouchBar::eventFilter(QObject *object,QEvent *event) {
    if (object==parentWidget() && (event->type()==QEvent::Resize || event->type()==QEvent::Show)) place();
    return QFrame::eventFilter(object,event);
}
void TouchBar::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
#ifdef FLUX_MOBILE
    p.fillRect(rect(),ui::nightColors().field);
#else
    auto fill=ui::colors().field;fill.setAlpha(236);
    p.setPen(QPen(ui::colors().outline,1));p.setBrush(fill);
    p.drawRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5));
#endif
}
}
