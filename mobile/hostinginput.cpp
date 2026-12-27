#include "hostinginput.h"
#include <QTextBoundaryFinder>
#include <algorithm>
#include <cmath>

namespace flux {
// For src/sharedinput.cpp, which counts who holds which key.
int nativeKey(int code) {return hosting::androidKey(code);}

namespace hosting {
namespace {
constexpr int maxStrokes=24;     // A person is never this far ahead of a finger.
constexpr int maxPoints=48;
constexpr int tapMs=40;          // How long a click that came all at once is.
constexpr int apartMs=50;        // Android takes two taps for one if they are closer than 40.
constexpr int restMs=60;         // After this, letting go gives no swing. Android's limit is 40.
constexpr double notch=64;       // What a notch of a wheel scrolls in Android's own lists, in dp.
constexpr double slop=8;         // A finger moves this far before content follows, in dp.
double length(QPointF p) {return std::hypot(p.x(),p.y());}
}
QSize pictureSize(QSize display,int most) {
    if (display.width()<1 || display.height()<1) return {};
    if (display.width()>display.height()) return pictureSize(display.transposed(),most).transposed();
    const double w=display.width(),h=display.height(),widest=w*std::min(1.,std::sqrt(most/(w*h)));
    QSize best;
    double missed=1;
    for (int across=int(widest)/16*16;across>=64 && across>=widest*.88;across-=16) {
        const double down=across*h/w;
        const int near=qRound(down/16)*16;
        if (qint64(across)*near>most) continue;
        // A smaller picture has to fit clearly better.
        if (const double off=std::abs(near-down)/down;off<missed-.0005) {missed=off;best={across,near};}
    }
    if (best.isEmpty()) best=QSize(qMax(64,int(widest)&~1),qMax(64,int(widest*h/w)&~1));
    return best;
}
QRectF placeIn(QSize picture,QSize display) {
    if (picture.isEmpty() || display.isEmpty()) return {};
    const double scale=std::min(double(picture.width())/display.width(),double(picture.height())/display.height());
    const QSizeF size=QSizeF(display)*scale;
    return {(picture.width()-size.width())/2,(picture.height()-size.height())/2,size.width(),size.height()};
}
QPointF spotIn(quint16 x,quint16 y,QSize picture,QSize display) {
    const auto place=placeIn(picture,display);
    if (place.isEmpty()) return {};
    // The middle of the pixel that the viewer points at.
    const double px=x*(picture.width()-1)/65535.+.5,py=y*(picture.height()-1)/65535.+.5;
    return {qBound(0.,(px-place.x())*display.width()/place.width(),display.width()-1.),
            qBound(0.,(py-place.y())*display.height()/place.height(),display.height()-1.)};
}
bool Shape::set(QSize size,int dpi,qint64 now) {
    if (size==own && dpi==dots) return false;
    if (size!=own) {own=size;since=now;}
    dots=dpi;
    return true;
}
QSize Shape::seen(qint64 now) {
    if (given!=own && (given.isEmpty() || (now-since>=stays && now-givenAt>=lasts))) {given=own;givenAt=now;}
    return given;
}

void Finger::setScreen(QSize now,double pixels) {
    if (now!=size) letGo(); // What was under it is somewhere else.
    size=now;density=pixels>0?pixels:1;
}
// Whole pixels, as Android counts them.
QPointF Finger::inside(QPointF at) const {
    return {qBound(0.,std::round(at.x()),qMax(0.,size.width()-1.)),qBound(0.,std::round(at.y()),qMax(0.,size.height()-1.))};
}
void Finger::press(QPointF at,qint64 now) {
    // Whatever the finger did before ends first.
    if (!strokes.isEmpty()) {strokes.last().ended=true;strokes.last().left={};}
    if (strokes.size()>=maxStrokes) return;
    Stroke s;
    s.number=++made;s.points.append(inside(at));s.movedAt=now;
    strokes.append(s);
}
void Finger::move(QPointF at,qint64 now) {
    if (strokes.isEmpty() || strokes.last().kind!=Kind::Drag || strokes.last().ended) return;
    auto &s=strokes.last();
    at=inside(at);
    if (at==(s.points.isEmpty()?s.here:s.points.last())) return;
    // The way between is what counts least.
    if (s.points.size()>=maxPoints) s.points.removeAt(s.points.size()/2);
    s.points.append(at);s.movedAt=now;
}
void Finger::lift(QPointF at,qint64 now) {
    if (strokes.isEmpty() || strokes.last().kind!=Kind::Drag || strokes.last().ended) return;
    move(at,now);
    strokes.last().ended=true;
}
void Finger::wheel(QPointF at,int turn,bool sideways,qint64 now) {
    // While someone drags, the finger is taken.
    if (!turn || size.isEmpty() || (!strokes.isEmpty() && strokes.last().kind==Kind::Drag && !strokes.last().ended)) return;
    const double by=qBound(-20.,turn/120.,20.)*dp(notch);
    const QPointF way=sideways?QPointF(by,0):QPointF(0,by);
    auto *s=strokes.isEmpty()?nullptr:&strokes.last();
    const bool same=s && s->kind==Kind::Wheel && !s->ended && length(s->from-inside(at))<dp(48) && (s->left.isNull() || (s->left.x()!=0)==sideways);
    if (!same) {
        if (s) {s->ended=true;s->left={};}
        if (strokes.size()>=maxStrokes) return;
        Stroke next;
        next.number=++made;next.kind=Kind::Wheel;next.from=inside(at);
        strokes.append(next);
        s=&strokes.last();
    }
    s->left+=way;s->movedAt=now;
    // Someone who turns back means it.
    const double most=(sideways?size.width():size.height())*3.;
    s->left={qBound(-most,s->left.x(),most),qBound(-most,s->left.y(),most)};
}
void Finger::pinch(QPointF at,int turn) {
    if (!turn || size.isEmpty() || strokes.size()>=maxStrokes/4) return;
    if (!strokes.isEmpty()) {
        if (strokes.last().kind==Kind::Drag && !strokes.last().ended) return;
        strokes.last().ended=true;strokes.last().left={};
    }
    Stroke s;
    s.number=++made;s.kind=Kind::Pinch;s.here=inside(at);s.factor=std::pow(1.25,qBound(-3.,turn/120.,3.));
    strokes.append(s);
}
void Finger::letGo() {
    // Only what has begun has to end. Nobody waits for the rest.
    while (strokes.size()>1) strokes.removeLast();
    if (strokes.isEmpty()) return;
    auto &s=strokes.first();
    if (!s.begun) return strokes.clear();
    s.points.clear();s.left={};s.ended=true;
}
std::optional<Piece> Finger::drag(Stroke &s,qint64 now) {
    Piece p;
    p.begins=!s.begun;
    if (s.begun) p.path.append(s.here);
    else if (s.points.isEmpty()) return {};
    p.path+=std::exchange(s.points,{});
    const bool still=p.path.size()==1;
    // A finger that is down and does not get anywhere is no gesture for
    // Android. It would give up on the whole stroke, and leave the finger there.
    if (!p.begins && !s.ended && p.path.last()==s.here) return {};
    // As long as it took over there, so that a quick stroke stays quick.
    p.ms=still ? (p.begins && s.ended ? tapMs : 1) : int(qMin<qint64>(40,qMax<qint64>(8,now-sentAt)));
    // Pressed, moved and let go in one message: a stroke has to be longer than nothing.
    if (p.begins && !still) p.ms=qMax(p.ms,16);
    s.here=p.path.last();s.begun=true;
    p.goesOn=!s.ended;
    return p;
}
// The finger drags the content as far as the wheel turned.
std::optional<Piece> Finger::roll(Stroke &s,qint64 now,int &wait) {
    const double edge=dp(40); // Closer to it, Android takes a stroke for one of its own.
    const QRectF room(edge,edge,qMax(1.,size.width()-2*edge),qMax(1.,size.height()-2*edge));
    const auto within=[&](QPointF at){return QPointF(qBound(room.left(),at.x(),room.right()),qBound(room.top(),at.y(),room.bottom()));};
    Piece p;
    if (!s.begun) {
        if (s.left.isNull()) return {};
        // From where the pointer is, or as far back as a turn needs.
        const auto way=s.left/length(s.left);
        const double need=qMin(length(s.left)+dp(slop),(way.x()!=0?room.width():room.height())/3);
        const auto from=within(within(within(s.from)+way*need)-way*need);
        p.begins=true;p.goesOn=true;p.path={from,within(from+way*dp(slop))};p.ms=10;
        s.here=p.path.last();s.begun=true;s.movedAt=now;
        return p;
    }
    p.path={s.here};
    const auto to=within(s.here+s.left);
    const auto step=to-s.here;
    if (length(step)>=1) {
        s.left-=step;
        if (length(s.left)<1) s.left={};
        p.path.append(to);p.goesOn=true;
        p.ms=int(qBound(16.,length(step)/dp(2.4),90.));
        s.here=to;s.movedAt=now+p.ms;
        return p;
    }
    // Nothing more to do, or no more room. It rests before it lifts.
    if (const auto rest=s.movedAt+restMs-now;rest>0 && !s.ended) {wait=int(rest);return {};}
    if (length(s.left)>=1 && !s.ended) {
        Stroke next;
        next.number=s.number;next.kind=Kind::Wheel;next.left=s.left;next.from=s.from;next.movedAt=now;
        strokes.insert(1,next); // `s` may have moved.
    }
    strokes.first().left={};strokes.first().ended=true;
    return p;
}
Piece Finger::squeeze(const Stroke &s) const {
    // Up and down, where most screens have more room.
    const double reach=qMin<double>(size.height()/3.,dp(120)),near=reach/qMax(s.factor,1/s.factor);
    const double from=s.factor>1?near:reach,to=s.factor>1?reach:near;
    const auto y=qBound(reach+1,s.here.y(),qMax(reach+1,size.height()-reach-2.));
    const auto at=[&](double off){return inside({s.here.x(),y+off});};
    Piece p;
    p.begins=true;p.ms=120;
    p.path={at(-from),at(-to)};p.other={at(from),at(to)};
    return p;
}
std::optional<Piece> Finger::next(qint64 now,int &wait,bool mayBegin) {
    wait=-1;
    if (running) return {};
    while (!strokes.isEmpty()) {
        auto &s=strokes.first();
        if (!s.begun && !mayBegin) return {};
        if (!s.begun && now-liftedAt<apartMs) {wait=int(apartMs-(now-liftedAt));return {};}
        std::optional<Piece> p;
        if (s.kind==Kind::Pinch) p=squeeze(s);
        else p=s.kind==Kind::Drag?drag(s,now):roll(s,now,wait);
        if (!p) {
            // A wheel that was stopped before its finger came down.
            if (!strokes.first().begun && strokes.first().ended) {strokes.removeFirst();continue;}
            return {};
        }
        running=true;sentAt=now;last=!p->goesOn;
        return p;
    }
    return {};
}
void Finger::done(bool well,qint64 now) {
    if (!running) return;
    running=false;
    if (last || !well) {
        // Somebody at the phone touched it, which ends a stroke of ours. The
        // rest of it would start somewhere else.
        if (!strokes.isEmpty()) {
            const bool open=!well && strokes.first().kind==Kind::Drag && !strokes.first().ended;
            strokes.removeFirst();
            // The button is still down over there. What it drags is gone.
            if (open && strokes.isEmpty()) return void(liftedAt=now);
        }
        liftedAt=now;
    }
}

int androidKey(int code) {
    code&=~keypadFlag;
    if (code>=Qt::Key_A && code<=Qt::Key_Z) return Key::A+code-Qt::Key_A;
    if (code>=Qt::Key_0 && code<=Qt::Key_9) return Key::Digit0+code-Qt::Key_0;
    if (code>=Qt::Key_F1 && code<=Qt::Key_F12) return Key::F1+code-Qt::Key_F1;
    switch (code) {
    case Qt::Key_Up: return Key::Up;
    case Qt::Key_Down: return Key::Down;
    case Qt::Key_Left: return Key::Left;
    case Qt::Key_Right: return Key::Right;
    case Qt::Key_Return: case Qt::Key_Enter: return Key::Enter;
    case Qt::Key_Backspace: return Key::Backspace;
    case Qt::Key_Delete: return Key::Delete;
    case Qt::Key_Tab: case Qt::Key_Backtab: return Key::Tab;
    case Qt::Key_Space: return Key::Space;
    case Qt::Key_Home: return Key::Home;
    case Qt::Key_End: return Key::End;
    case Qt::Key_PageUp: return Key::PageUp;
    case Qt::Key_PageDown: return Key::PageDown;
    case Qt::Key_Insert: return Key::Insert;
    case Qt::Key_Escape: return 111;
    case Qt::Key_Back: return 4;
    case Qt::Key_HomePage: return 3;
    case Qt::Key_Menu: return 82;
    case Qt::Key_VolumeUp: return 24;
    case Qt::Key_VolumeDown: return 25;
    case Qt::Key_Shift: return 59;
    case Qt::Key_Control: return 113;
    case Qt::Key_Alt: return 57;
    case Qt::Key_AltGr: return 58;
    case Qt::Key_Meta: return 117;
    case Qt::Key_CapsLock: return 115;
    }
    // Signs have no key that every keyboard shares. Any number of their own does.
    return code>0x20 && code<0x7f ? 1000+code : -1;
}
QList<KeyAct> Keyboard::take(const Input &e) {
    if (e.action==Action::Release) {letGo();return {};}
    if (e.action==Action::Text) {
        const char32_t c=char32_t(e.code);
        return textScalar(e.code)?QList<KeyAct>{KeyAct::write(QString::fromUcs4(&c,1))}:QList<KeyAct>{};
    }
    if (e.action!=Action::KeyDown && e.action!=Action::KeyUp) {
        alone=alone && e.action!=Action::Down && e.action!=Action::Scroll;
        return {};
    }
    const bool down=e.action==Action::KeyDown,pad=e.code&keypadFlag;
    const int code=e.code&~keypadFlag;
    switch (code) {
    case Qt::Key_Shift: shift=down;alone=false;return {};
    case Qt::Key_Control: control=down;alone=false;return {};
    case Qt::Key_Alt: alt=down;alone=false;return {};
    case Qt::Key_AltGr: return {};
    case Qt::Key_Meta: {
        const bool tap=!down && alone;
        system=alone=down;
        return tap?QList<KeyAct>{KeyAct::act(PhoneAct::Home)}:QList<KeyAct>{};
    }
    case Qt::Key_CapsLock: if (down) caps=!caps;return {};
    }
    if (!down) return {};
    alone=false;
    switch (code) {
    case Qt::Key_Escape: case Qt::Key_Back: return {KeyAct::act(PhoneAct::Back)};
    case Qt::Key_HomePage: return {KeyAct::act(PhoneAct::Home)};
    case Qt::Key_VolumeUp: return {KeyAct::act(PhoneAct::VolumeUp)};
    case Qt::Key_VolumeDown: return {KeyAct::act(PhoneAct::VolumeDown)};
    case Qt::Key_Tab: case Qt::Key_Backtab: if (alt || system) return {KeyAct::act(PhoneAct::Recents)};break;
    }
    if (system) return {}; // Shortcuts of the other computer's own system.
    const int meta=(shift?int(Key::Shift):0)|(alt?int(Key::Alt):0)|(control?int(Key::Control):0);
    const int key=androidKey(code);
    // Earlier viewers send letters and signs as keys, with Shift apart.
    if (!control && !alt && (code>=0x20 && code<0x7f)) {
        QChar c(code);
        if (c.isLetter()) c=shift!=caps?c.toUpper():c.toLower();
        else if (shift && !pad) {
            // As on a keyboard with English letters. Others send the sign itself.
            static constexpr char plain[]="1234567890-=[]\\;',./`",shifted[]="!@#$%^&*()_+{}|:\"<>?~";
            if (const auto *at=std::find(std::begin(plain),std::end(plain)-1,char(code));at!=std::end(plain)-1) c=QChar(shifted[at-plain]);
        }
        return {KeyAct::write(QString(c))};
    }
    if (key<0 || key>=1000) return {};
    return {KeyAct::press(key,code==Qt::Key_Backtab?meta|Key::Shift:meta)};
}

bool edit(Field &f,const KeyAct &act) {
    const int size=int(f.text.size());
    int from=qBound(0,qMin(f.from,f.to),size),to=qBound(0,qMax(f.from,f.to),size);
    const auto put=[&](const QString &text) {
        f.text.replace(from,to-from,text);
        f.from=f.to=from+int(text.size());
        return true;
    };
    if (act.what==KeyAct::What::Text) return put(act.text);
    if (act.what!=KeyAct::What::Key) return false;
    const bool words=act.meta&0x1000,more=act.meta&1;
    // One character as people count them, or a word.
    const auto away=[&](int at,bool back) {
        QTextBoundaryFinder find(words?QTextBoundaryFinder::Word:QTextBoundaryFinder::Grapheme,f.text);
        find.setPosition(at);
        int next=int(back?find.toPreviousBoundary():find.toNextBoundary());
        // The space beside a word goes with it.
        while (words && next>0 && next<size && f.text.mid(back?next:at,qAbs(next-at)).trimmed().isEmpty()) {
            const int beyond=int(back?find.toPreviousBoundary():find.toNextBoundary());
            if (beyond<0) break;
            next=beyond;
        }
        return next<0?(back?0:size):next;
    };
    const auto go=[&](int at,bool back) {
        // With Shift the other end of the selection stays.
        if (more) {if (back) f.from=at,f.to=to;else f.from=from,f.to=at;}
        else f.from=f.to=at;
        return true;
    };
    switch (act.key) {
    case Key::Backspace: if (from==to) from=away(from,true);return put({});
    case Key::Delete: if (from==to) to=away(to,false);return put({});
    case Key::Enter: return f.lines && put("\n");
    case Key::Space: return put(" ");
    case Key::Left: return go(from!=to && !more?from:away(from,true),true);
    case Key::Right: return go(from!=to && !more?to:away(to,false),false);
    case Key::Home: return go(words?0:from?int(f.text.lastIndexOf('\n',from-1))+1:0,true);
    case Key::End: {
        const int line=int(f.text.indexOf('\n',to));
        return go(words || line<0?size:line,false);
    }
    case Key::A: if (words) {f.from=0;f.to=size;return true;}
    }
    return false;
}
}
}
