#include "terminal.h"
#include "language.h"
#include "design.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QScrollBar>
#include <QSettings>
#include <QStyleHints>
#include <cstring>

namespace flux {
namespace {
// Bits of a cell, see net/src/ssh/screen.rs.
enum Flag : quint32 { Inverse=1, Bold=2, Italic=4, Underline=8, Wide=32, Spacer=64, Dim=128, Hidden=256, Strike=512, Lead=1024,
                      Double=2048, Curl=4096, Dotted=8192, Dashed=16384, Selected=1<<16, Found=1<<17, Linked=1<<18 };
constexpr int margin=6;
#ifdef Q_OS_MACOS
constexpr auto controlKey=Qt::MetaModifier,commandKey=Qt::ControlModifier;
#else
constexpr auto controlKey=Qt::ControlModifier,commandKey=Qt::ControlModifier;
#endif
// The Latin letter on this key where the layout writes another alphabet, so
// that Ctrl+C is the same key everywhere. Otherwise the key itself.
int plainKey(const QKeyEvent *e) {
    const int key=e->key();
    if (key<0x80 || key>=0x01000000) return key;
#if defined(Q_OS_WIN)
    const auto code=e->nativeVirtualKey();
    return code>='A' && code<='Z'?int(code):key;
#elif defined(Q_OS_MACOS)
    static const char row[]="asdfhgzxcv\0bqweryt";
    const auto code=e->nativeVirtualKey();
    if (code<sizeof row-1 && row[code]) return Qt::Key_A+row[code]-'a';
    switch (code) {
    case 31: return Qt::Key_O; case 32: return Qt::Key_U; case 34: return Qt::Key_I; case 35: return Qt::Key_P; case 37: return Qt::Key_L;
    case 38: return Qt::Key_J; case 40: return Qt::Key_K; case 45: return Qt::Key_N; case 46: return Qt::Key_M; default: return key;
    }
#else
    const auto code=e->nativeScanCode();
    const auto in=[&](quint32 first,const char *letters){const auto n=code-first;return code>=first && n<qstrlen(letters)?Qt::Key_A+letters[n]-'a':0;};
    if (const int k=in(24,"qwertyuiop")) return k;
    if (const int k=in(38,"asdfghjkl")) return k;
    if (const int k=in(52,"zxcvbnm")) return k;
    return key;
#endif
}
// What belongs to this window rather than to the program there.
bool copies(const QKeyEvent *e) {
#ifdef Q_OS_MACOS
    return e->matches(QKeySequence::Copy) || ((e->modifiers()&~Qt::KeypadModifier)==Qt::ControlModifier && plainKey(e)==Qt::Key_C);
#else
    const auto m=e->modifiers()&~Qt::KeypadModifier;
    return (plainKey(e)==Qt::Key_C && m==(Qt::ControlModifier|Qt::ShiftModifier)) || (e->key()==Qt::Key_Insert && m==Qt::ControlModifier);
#endif
}
bool pastes(const QKeyEvent *e) {
#ifdef Q_OS_MACOS
    return e->matches(QKeySequence::Paste) || ((e->modifiers()&~Qt::KeypadModifier)==Qt::ControlModifier && plainKey(e)==Qt::Key_V);
#else
    const auto m=e->modifiers()&~Qt::KeypadModifier;
    return (plainKey(e)==Qt::Key_V && m==(Qt::ControlModifier|Qt::ShiftModifier)) || (e->key()==Qt::Key_Insert && m==Qt::ShiftModifier);
#endif
}
QRgb mix(QRgb a,QRgb b,int percent) {
    const auto one=[&](int x,int y){return (x*(100-percent)+y*percent)/100;};
    return qRgb(one(qRed(a),qRed(b)),one(qGreen(a),qGreen(b)),one(qBlue(a),qBlue(b)));
}
}
QVector<QRgb> TerminalView::palette(bool dark) {
    static const QRgb night[16]{0x2b303b,0xf07178,0xa5d16a,0xf5c26b,0x6cb6ff,0xc792ea,0x5fd7d7,0xc9d1d9,
                                0x6b7689,0xff8b92,0xbfe58a,0xffd68a,0x93ccff,0xdcb2ff,0x8aefef,0xffffff};
    static const QRgb day[16]{0x24292f,0xc4262e,0x1a7f37,0x8a6100,0x0a62c9,0x8f3fc4,0x0f7886,0x6e7781,
                              0x57606a,0xa40e26,0x116329,0x6b4a00,0x0550ae,0x6f2da8,0x0a5d68,0x24292f};
    QVector<QRgb> c(269);
    for (int i=0;i<16;++i) c[i]=dark?night[i]:day[i];
    for (int i=0;i<216;++i) {
        const auto step=[](int n){return n?55+40*n:0;};
        c[16+i]=qRgb(step(i/36),step(i/6%6),step(i%6));
    }
    for (int i=0;i<24;++i) c[232+i]=qRgb(8+10*i,8+10*i,8+10*i);
    const QRgb ink=dark?0xd7dde6:0x24292f,paper=dark?0x111214:0xffffff;
    c[256]=ink;c[257]=paper;c[258]=dark?0x7fd4ff:0x0a62c9;
    for (int i=0;i<8;++i) c[259+i]=mix(c[i],paper,35);
    c[267]=dark?0xffffff:0x000000;c[268]=mix(ink,paper,35);
    for (auto &one:c) one|=0xff000000u;
    return c;
}
TerminalView::TerminalView(SshSession *session,QWidget *parent):QAbstractScrollArea(parent),link(session),colors(palette(ui::darkMode())) {
    setObjectName("terminal");setAccessibleName(tr("Terminal"));
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    useMeta();
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    viewport()->setMouseTracking(true);viewport()->setCursor(Qt::IBeamCursor);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    size=qBound(8,QSettings().value("sshFontSize",13).toInt(),40);
    measure();
    connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){
        if (following || !link) return;
        link->act(shell,SshSession::ScrollTo,verticalScrollBar()->maximum()-value);
        refresh();
    });
    connect(session,&SshSession::pictured,this,[this](quint32 which){
        if (which!=shell || !shell) return;
        // At most one picture per frame, however fast it writes.
        stale=true;
        if (!frame.isActive()) {refresh();frame.start(15,this);}
    });
}
// Option with some letters begins an accent. As Meta it must not.
void TerminalView::useMeta() {
#ifdef Q_OS_MACOS
    setAttribute(Qt::WA_InputMethodEnabled,!QSettings().value("sshOptionIsMeta",false).toBool());
#else
    setAttribute(Qt::WA_InputMethodEnabled);
#endif
}
void TerminalView::start(const QString &command) {
    if (!link) return;
    shell=link->openShell(cells(),cell,command);
    refresh();
}
void TerminalView::measure() {
    face=ui::monoFont();
    if (const auto name=QSettings().value("sshFont").toString();!name.isEmpty()) face.setFamily(name);
    face.setPixelSize(size);face.setStyleHint(QFont::Monospace);face.setKerning(false);
    face.setLetterSpacing(QFont::AbsoluteSpacing,0);
    const QFontMetricsF exact(face);
    const auto advance=exact.horizontalAdvance(QStringLiteral("MMMMMMMMMM"))/10;
    cell={qMax(3,qRound(advance)),qMax(6,int(std::ceil(exact.ascent()+exact.descent())))};
    ascent=int(std::ceil(exact.ascent()));
    // Whole pixels keep long runs of text on the grid.
    face.setLetterSpacing(QFont::AbsoluteSpacing,cell.width()-advance);
    bold=face;bold.setBold(true);
    italic=face;italic.setItalic(true);
    both=bold;both.setItalic(true);
}
QSize TerminalView::cells() const {
    return {qBound(2,(viewport()->width()-2*margin)/cell.width(),1000),qBound(1,(viewport()->height()-2*margin)/cell.height(),500)};
}
void TerminalView::fit() {
    if (link && shell) link->resizeShell(shell,cells(),cell);
    refresh(true);
}
void TerminalView::setZoom(int pixels) {
    pixels=qBound(8,pixels,40);
    if (pixels==size) return;
    size=pixels;QSettings().setValue("sshFontSize",size);
    measure();fit();
    emit zoomed(size);
}
void TerminalView::refresh(bool whole) {
    stale=false;
    if (link && shell && link->picture(shell,next)) present(whole);
    else if (whole) viewport()->update();
}
void TerminalView::present(const TermPicture &picture) {next=picture;present(false);}
// Only rows that differ from what is on the screen are painted again, unless
// everything looks different now, as after a new size or with the focus gone.
void TerminalView::present(bool whole) {
    std::swap(shown,next);
    const auto &old=next.info,&now=shown.info;
    whole=whole || old.columns!=now.columns || old.lines!=now.lines || next.cells.size()!=shown.cells.size() || next.marks!=shown.marks;
    const bool moved=old.cursorColumn!=now.cursorColumn || old.cursorLine!=now.cursorLine || old.cursorShape!=now.cursorShape;
    auto *bar=verticalScrollBar();
    following=true;
    const int history=int(shown.info.history);
    bar->setRange(0,history);bar->setPageStep(int(shown.info.lines));bar->setSingleStep(1);
    bar->setValue(history-int(shown.info.offset));
    following=false;
    const bool blinks=shown.info.cursorBlinks && hasFocus();
    if (blinks!=blinker.isActive()) {
        if (blinks) blinker.start(QApplication::cursorFlashTime()>0?QApplication::cursorFlashTime()/2:530,this);
        else {blinker.stop();blink=true;}
        whole=true;
    }
    if (whole) viewport()->update();
    else {
        const auto columns=qsizetype(now.columns);
        QRegion changed;
        for (int y=0;y<int(now.lines);++y)
            if ((moved && (y==old.cursorLine || y==now.cursorLine)) ||
                memcmp(shown.cells.constData()+y*columns,next.cells.constData()+y*columns,size_t(columns)*sizeof(TermPicture::Cell)))
                changed+=reach(y);
        if (!changed.isEmpty()) viewport()->update(changed);
    }
    if (hasFocus() && (whole || moved)) updateMicroFocus();
}
// The cell under the cursor with those around it, as its letter may be larger.
QRect TerminalView::aroundCursor() const {
    const auto box=cursorBox();
    return box.isEmpty()?box:box.adjusted(-cell.width(),-cell.height(),cell.width(),cell.height());
}
// A row with the ones beside it, as accents and tall letters go beyond their own.
QRect TerminalView::reach(int row) const {
    return {0,margin+(row-1)*cell.height(),viewport()->width(),3*cell.height()};
}
QRect TerminalView::cursorBox() const {
    const int x=shown.info.cursorColumn,y=shown.info.cursorLine;
    const auto at=qsizetype(y)*shown.info.columns+x;
    if (x<0 || y<0 || x>=int(shown.info.columns) || y>=int(shown.info.lines) || at>=shown.cells.size()) return {};
    return {margin+x*cell.width(),margin+y*cell.height(),cell.width()*(shown.cells[at].flags&Wide?2:1),cell.height()};
}
QRgb TerminalView::color(quint32 code) const {
    if (code>>24==2) return code|0xff000000u;
    return colors.value(int(code&0xffff),colors[256]);
}
// Block elements fill their cell to the edge, which fonts rarely do.
void TerminalView::block(QPainter &p,const QRect &b,quint32 ch,QColor ink) const {
    const auto part=[](int whole,int eighths){return qRound(whole*eighths/8.0);};
    const int w=b.width(),h=b.height();
    if (ch==0x2580) p.fillRect(b.x(),b.y(),w,part(h,4),ink);
    else if (ch>=0x2581 && ch<=0x2588) {const int n=part(h,int(ch-0x2580));p.fillRect(b.x(),b.y()+h-n,w,n,ink);}
    else if (ch>=0x2589 && ch<=0x258f) p.fillRect(b.x(),b.y(),part(w,int(0x2590-ch)),h,ink);
    else if (ch==0x2590) p.fillRect(b.x()+part(w,4),b.y(),w-part(w,4),h,ink);
    else if (ch<=0x2593) {ink.setAlphaF(float(ch-0x2590)/4);p.fillRect(b,ink);}
    else if (ch==0x2594) p.fillRect(b.x(),b.y(),w,part(h,1),ink);
    else if (ch==0x2595) p.fillRect(b.x()+w-part(w,1),b.y(),part(w,1),h,ink);
    else {
        // Quadrants: upper left, upper right, lower left, lower right.
        static const quint8 parts[]{4,8,1,13,9,7,11,2,6,14};
        const auto bits=parts[ch-0x2596];
        const int x=part(w,4),y=part(h,4);
        if (bits&1) p.fillRect(b.x(),b.y(),x,y,ink);
        if (bits&2) p.fillRect(b.x()+x,b.y(),w-x,y,ink);
        if (bits&4) p.fillRect(b.x(),b.y()+y,x,h-y,ink);
        if (bits&8) p.fillRect(b.x()+x,b.y()+y,w-x,h-y,ink);
    }
}
void TerminalView::paintEvent(QPaintEvent *e) {
    QPainter p(viewport());
    const auto due=e->region();
    const auto paper=QColor::fromRgb(colors[257]);
    p.fillRect(viewport()->rect(),paper);
    const int columns=int(shown.info.columns),lines=int(shown.info.lines);
    if (!columns || shown.cells.size()<qsizetype(columns)*lines) return;
    const bool focus=hasFocus() && open;
    const auto &marked=ui::colors();
    struct Look {QRgb ink,back;quint32 style;bool operator==(const Look &) const=default;};
    const auto look=[&](const TermPicture::Cell &c) {
        Look l{color(c.fg),color(c.bg),c.flags&(Bold|Italic|Underline|Strike|Double|Curl|Dotted|Dashed|Linked)};
        if (c.flags&Dim) l.ink=mix(l.ink,l.back,40);
        if (c.flags&Inverse) std::swap(l.ink,l.back);
        if (c.flags&Hidden) l.ink=l.back;
        if (c.flags&Found) {l.back=qRgb(0xf5,0xc2,0x6b);l.ink=qRgb(0x10,0x14,0x1b);}
        else if (c.flags&Selected) l.back=mix(colors[257],marked.accent.rgb(),focus?45:28);
        return l;
    };
    QString text;
    qsizetype mark=0;
    for (int y=0;y<lines;++y) {
        if (!due.intersects(reach(y))) continue;
        const auto *row=shown.cells.constData()+qsizetype(y)*columns;
        const int top=margin+y*cell.height();
        // Backgrounds first, so that a wide or slanted glyph is not cut off.
        for (int x=0;x<columns;) {
            const auto back=look(row[x]).back;
            int end=x+1;
            while (end<columns && look(row[end]).back==back) ++end;
            if (back!=colors[257]) p.fillRect(margin+x*cell.width(),top,(end-x)*cell.width(),cell.height(),QColor::fromRgb(back));
            x=end;
        }
        for (int x=0;x<columns;) {
            const auto &c=row[x];
            const auto style=look(c);
            const bool wide=c.flags&Wide;
            const QRect box(margin+x*cell.width(),top,cell.width()*(wide?2:1),cell.height());
            const QColor ink=QColor::fromRgb(style.ink);
            int end=x+1;
            text.clear();
            if (c.ch>=0x2580 && c.ch<=0x259f) block(p,box,c.ch,ink);
            else if (c.ch>' ' && !(c.flags&(Spacer|Lead))) {
                const char32_t one=c.ch;
                text=QString::fromUcs4(&one,1);
                const auto index=quint32(y*columns+x);
                while (mark<shown.marks.size() && shown.marks[mark].cell<index) ++mark;
                bool alone=wide || c.ch>0x7e;
                for (;mark<shown.marks.size() && shown.marks[mark].cell==index;++mark) {
                    const char32_t extra=shown.marks[mark].ch;
                    text+=QString::fromUcs4(&extra,1);alone=true;
                }
                // Plain letters go in one piece. Anything else sits in its own cell.
                while (!alone && end<columns && row[end].ch>=' ' && row[end].ch<=0x7e && look(row[end])==style &&
                       !(mark<shown.marks.size() && shown.marks[mark].cell==quint32(y*columns+end))) text+=QChar(row[end++].ch);
                p.setPen(ink);
                p.setFont(style.style&Bold?(style.style&Italic?both:bold):style.style&Italic?italic:face);
                p.drawText(QPoint(box.x(),top+ascent),text);
            }
            const int width=wide?box.width():(end-x)*cell.width();
            const auto under=style.style&(Underline|Double|Curl|Dotted|Dashed|Linked);
            if (under || style.style&Strike) {
                const int at=qMin(top+ascent+2,top+cell.height()-1);
                p.setPen(QPen(ink,1,under&(Dotted|Linked)?Qt::DotLine:under&Dashed?Qt::DashLine:Qt::SolidLine));
                if (under&Curl) {
                    QPolygon wave;
                    for (int i=0;i<=width;i+=2) wave<<QPoint(box.x()+i,at-(i/2)%2);
                    p.drawPolyline(wave);
                } else if (under) p.drawLine(box.x(),at,box.x()+width-1,at);
                if (under&Double) p.drawLine(box.x(),at-2,box.x()+width-1,at-2);
                if (style.style&Strike) {p.setPen(ink);p.drawLine(box.x(),top+cell.height()/2,box.x()+width-1,top+cell.height()/2);}
            }
            x=wide?x+1:end;
        }
    }
    if (const auto box=cursorBox();!box.isEmpty() && open) {
        const auto &c=shown.cells[qsizetype(shown.info.cursorLine)*columns+shown.info.cursorColumn];
        const auto ink=QColor::fromRgb(colors[258]);
        if (!composing.isEmpty()) {
            // Text an input method has not finished yet.
            p.setFont(face);
            const QRect area(box.x(),box.y(),qMax(cell.width(),p.fontMetrics().horizontalAdvance(composing)),cell.height());
            p.fillRect(area,paper);p.setPen(ink);
            p.drawText(QPoint(area.x(),area.y()+ascent),composing);
            p.drawLine(area.bottomLeft(),area.bottomRight());
        } else if (!focus) {p.setPen(ink);p.drawRect(box.adjusted(0,0,-1,-1));}
        else if (blink) {
            if (shown.info.cursorShape==2) p.fillRect(box.x(),box.y(),qMax(1,cell.width()/6),box.height(),ink);
            else if (shown.info.cursorShape==1) p.fillRect(box.x(),box.bottom()-1,box.width(),2,ink);
            else {
                p.fillRect(box,ink);
                if (c.ch>' ') {
                    const char32_t one=c.ch;
                    p.setPen(paper);p.setFont(c.flags&Bold?bold:face);
                    p.drawText(QPoint(box.x(),box.y()+ascent),QString::fromUcs4(&one,1));
                }
            }
        }
    }
}
QByteArray TerminalView::keyBytes(int key,const QString &text,bool shift,bool ctrl,bool alt,quint32 mode) {
    const int modifiers=1+int(shift)+2*int(alt)+4*int(ctrl);
    const auto held=QByteArray::number(modifiers);
    const auto escape=[&](QByteArray bytes){return alt?"\x1b"+bytes:bytes;};
    const auto letter=[&](char c) { // Arrows, Home, End and F1 to F4.
        if (modifiers>1) return "\x1b[1;"+held+c;
        const bool plain=c>='P' && c<='S';
        return QByteArray(plain || mode&AppCursor?"\x1bO":"\x1b[")+c;
    };
    const auto tilde=[&](int n){return "\x1b["+QByteArray::number(n)+(modifiers>1?";"+held:QByteArray())+"~";};
    switch (key) {
    case Qt::Key_Up: return letter('A');
    case Qt::Key_Down: return letter('B');
    case Qt::Key_Right: return letter('C');
    case Qt::Key_Left: return letter('D');
    case Qt::Key_Home: return letter('H');
    case Qt::Key_End: return letter('F');
    case Qt::Key_Insert: return tilde(2);
    case Qt::Key_Delete: return tilde(3);
    case Qt::Key_PageUp: return tilde(5);
    case Qt::Key_PageDown: return tilde(6);
    case Qt::Key_Escape: return escape("\x1b");
    case Qt::Key_Return: case Qt::Key_Enter: return escape("\r");
    case Qt::Key_Backspace: return escape(ctrl?"\b":"\x7f");
    case Qt::Key_Tab: return shift?QByteArray("\x1b[Z"):escape("\t");
    case Qt::Key_Backtab: return "\x1b[Z";
    default: break;
    }
    if (key>=Qt::Key_F1 && key<=Qt::Key_F4) return letter(char('P'+key-Qt::Key_F1));
    if (key>=Qt::Key_F5 && key<=Qt::Key_F20) {
        static const int numbers[]{15,17,18,19,20,21,23,24,25,26,28,29,31,32,33,34};
        return tilde(numbers[key-Qt::Key_F5]);
    }
    if (ctrl) {
        // The control characters, by the letter on the key.
        if (key>=Qt::Key_A && key<=Qt::Key_Z) return escape(QByteArray(1,char(key-Qt::Key_A+1)));
        switch (key) {
        case Qt::Key_Space: case Qt::Key_At: case Qt::Key_2: return escape(QByteArray(1,'\0'));
        case Qt::Key_BracketLeft: case Qt::Key_3: return escape("\x1b");
        case Qt::Key_Backslash: case Qt::Key_4: return escape("\x1c");
        case Qt::Key_BracketRight: case Qt::Key_5: return escape("\x1d");
        case Qt::Key_AsciiCircum: case Qt::Key_6: return escape("\x1e");
        case Qt::Key_Underscore: case Qt::Key_Minus: case Qt::Key_Slash: case Qt::Key_7: return escape("\x1f");
        case Qt::Key_Question: case Qt::Key_8: return escape("\x7f");
        default: break;
        }
    }
    if (text.isEmpty() || (text.size()==1 && !text[0].isPrint() && text[0].unicode()<0x80 && !ctrl)) return {};
    return escape(text.toUtf8());
}
QByteArray TerminalView::mouseBytes(int button,QPoint at,bool down,bool motion,Qt::KeyboardModifiers m,quint32 mode) {
    int code=button+(motion?32:0)+(m&Qt::ShiftModifier?4:0)+(m&Qt::AltModifier?8:0)+(m&controlKey?16:0);
    if (mode&Sgr) return "\x1b[<"+QByteArray::number(code)+";"+QByteArray::number(at.x()+1)+";"+QByteArray::number(at.y()+1)+(down?"M":"m");
    // The old form has one byte for each and no button on release.
    if (!down) code=(code&~3)|3;
    if (at.x()>222 || at.y()>222) return {};
    return QByteArray("\x1b[M")+char(32+code)+char(33+at.x())+char(33+at.y());
}
QByteArray TerminalView::pasteBytes(QString text,bool bracketed) {
    text.replace("\r\n","\r").replace('\n','\r');
    text.removeIf([](QChar c){return (c.unicode()<0x20 && c!='\r' && c!='\t') || c.unicode()==0x7f || (c.unicode()>=0x80 && c.unicode()<0xa0);});
    const auto bytes=text.toUtf8();
    return bracketed?"\x1b[200~"+bytes+"\x1b[201~":bytes;
}
void TerminalView::send(const QByteArray &bytes) {
    if (bytes.isEmpty() || !link) return;
    if (!open) {emit typedAfterEnd();return;}
    if (shown.info.offset) link->act(shell,SshSession::ScrollTo,0);
    link->type(shell,bytes);
    if (!blink) {blink=true;viewport()->update(aroundCursor());}
    if (blinker.isActive()) blinker.start(530,this);
    if (shown.info.offset) refresh();
}
bool TerminalView::event(QEvent *event) {
    // Every key belongs to the program there, except those of the menu that
    // use Command on a Mac or Ctrl with Shift elsewhere.
    if (event->type()==QEvent::ShortcutOverride) {
        const auto *key=static_cast<QKeyEvent *>(event);
#ifdef Q_OS_MACOS
        const bool ours=key->modifiers()&Qt::ControlModifier;
#else
        const auto m=key->modifiers();
        const bool ours=(m&Qt::ControlModifier && m&Qt::ShiftModifier) || copies(key) || pastes(key);
#endif
        if (!ours) event->accept();
        return !ours;
    }
    if (event->type()==QEvent::KeyPress) {
        auto *key=static_cast<QKeyEvent *>(event);
        if (key->key()==Qt::Key_Tab || key->key()==Qt::Key_Backtab) {keyPressEvent(key);return true;}
    }
    return QAbstractScrollArea::event(event);
}
void TerminalView::keyPressEvent(QKeyEvent *e) {
    if (copies(e)) return copy();
    if (pastes(e)) return paste(QApplication::clipboard()->text());
    refresh(); // What a key sends depends on the mode the program is in now.
    const auto m=e->modifiers();
    const bool shift=m&Qt::ShiftModifier,ctrl=m&controlKey;
    bool alt=m&Qt::AltModifier;
    const bool page=e->key()==Qt::Key_PageUp || e->key()==Qt::Key_PageDown;
    if (link && shift && !(shown.info.mode&Alternate) && (page || e->key()==Qt::Key_Home || e->key()==Qt::Key_End) && !ctrl && !alt) {
        const int step=qMax(1,int(shown.info.lines)-1);
        if (page) link->act(shell,SshSession::Scroll,e->key()==Qt::Key_PageUp?step:-step);
        else link->act(shell,SshSession::ScrollTo,e->key()==Qt::Key_Home?int(shown.info.history):0);
        return refresh();
    }
    auto text=e->text();
#ifdef Q_OS_MACOS
    if (m&Qt::ControlModifier) return e->ignore(); // Command.
    // Option writes characters such as @ and {, unless it is wanted as Meta.
    if (alt && QSettings().value("sshOptionIsMeta",false).toBool()) {
        if (e->key()>=0x20 && e->key()<0x7f) text=QChar(e->key()).toLower();
        if (shift) text=text.toUpper();
    } else if (alt && !text.isEmpty() && text[0].isPrint()) alt=false;
#else
    // AltGr arrives as Ctrl and Alt on Windows, with the character it writes.
    if (ctrl && alt && !text.isEmpty() && text[0].isPrint()) return send(text.toUtf8());
    if (m&Qt::GroupSwitchModifier) alt=false;
#endif
    const auto bytes=keyBytes(ctrl?plainKey(e):e->key(),text,shift,ctrl,alt,shown.info.mode);
    if (bytes.isEmpty()) return e->ignore();
    send(bytes);
}
void TerminalView::inputMethodEvent(QInputMethodEvent *e) {
    composing=e->preeditString();
    if (!e->commitString().isEmpty()) send(e->commitString().toUtf8());
    viewport()->update();
    e->accept();
}
QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query==Qt::ImEnabled) return true;
    if (query==Qt::ImHints) return int(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhMultiLine);
    if (query==Qt::ImCursorRectangle)
        return QRect(margin+qMax(0,shown.info.cursorColumn)*cell.width(),margin+qMax(0,shown.info.cursorLine)*cell.height(),cell.width(),cell.height());
    if (query==Qt::ImFont) return face;
    return QAbstractScrollArea::inputMethodQuery(query);
}
void TerminalView::copy() {
    if (!link) return;
    if (const auto text=link->text(shell,SshSession::Text::Selection);!text.isEmpty()) QApplication::clipboard()->setText(text);
}
void TerminalView::paste(QString text,bool ask) {
    if (text.isEmpty()) return;
    refresh();
    const bool bracketed=shown.info.mode&Bracketed;
    // A lone return runs a line as well as a new line does.
    text.replace("\r\n","\n").replace('\r','\n');
    const auto lines=text.trimmed().count('\n')+1;
    // Each line would run at once. A shell that knows about pasting waits.
    if (ask && open && !bracketed && lines>1 && QMessageBox::question(this,tr("Paste several lines"),
            tr("Paste %1 lines? The program there may run each line as soon as it arrives.").arg(lines),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Yes)!=QMessageBox::Yes) return;
    send(pasteBytes(std::move(text),bracketed));
}
bool TerminalView::find(const QString &text,bool up) {
    const bool found=link && link->find(shell,text,up);
    refresh();
    return found;
}
void TerminalView::clearHistory() {if (link) {link->act(shell,SshSession::ClearHistory);refresh();}}
void TerminalView::reset() {
    if (!link) return;
    link->act(shell,SshSession::Reset);
    composing.clear();
    fit();setFocus();
}
QPoint TerminalView::at(QPointF p,bool *right) const {
    const double x=(p.x()-margin)/cell.width(),y=(p.y()-margin)/cell.height();
    if (right) *right=x-std::floor(x)>0.5 || x>=shown.info.columns;
    return {qBound(0,int(std::floor(x)),qMax(0,int(shown.info.columns)-1)),qBound(0,int(std::floor(y)),qMax(0,int(shown.info.lines)-1))};
}
// Programs that use the mouse get it. Shift keeps it here, as in every terminal.
bool TerminalView::reports(const QMouseEvent *e) const {
    return open && shown.info.mode&(Clicks|Motion|Drags) && !(e->modifiers()&Qt::ShiftModifier);
}
void TerminalView::report(const QMouseEvent *e,bool down,bool motion) {
    const auto button=motion?pressed:e->button();
    const int code=button==Qt::LeftButton?0:button==Qt::MiddleButton?1:button==Qt::RightButton?2:3;
    link->type(shell,mouseBytes(code,at(e->position()),down,motion,e->modifiers(),shown.info.mode));
}
void TerminalView::select(QPointF position,int kind) {
    bool right=false;
    const auto p=at(position,&right);
    link->act(shell,SshSession::Select,p.y(),p.x(),kind*2+int(right));
    refresh();
}
void TerminalView::mousePressEvent(QMouseEvent *e) {
    if (!link || !shell) return;
    refresh();
    setFocus(Qt::MouseFocusReason);
    if (e->button()==Qt::LeftButton && e->modifiers()&commandKey) {
        if (const auto url=link->text(shell,SshSession::Text::Link,at(e->position()));!url.isEmpty()) {emit linkActivated(url);return;}
    }
    if (reports(e)) {pressed=e->button();last=at(e->position());return report(e,true,false);}
    if (e->button()==Qt::MiddleButton) {
        if (QApplication::clipboard()->supportsSelection()) paste(QApplication::clipboard()->text(QClipboard::Selection));
        return;
    }
    if (e->button()!=Qt::LeftButton) return;
    // Three quick clicks take the line. Qt reports the second as a double click.
    const auto now=QDateTime::currentMSecsSinceEpoch();
    const bool third=clicks==2 && now-clickedAt<QApplication::doubleClickInterval() && at(e->position())==last;
    clicks=third?3:1;clickedAt=now;last=at(e->position());selecting=true;
    if (third) return select(e->position(),2);
    if (e->modifiers()&Qt::ShiftModifier && shown.info.selected) {
        bool right=false;const auto p=at(e->position(),&right);
        link->act(shell,SshSession::Extend,p.y(),p.x(),int(right));
        return refresh();
    }
    link->act(shell,SshSession::Deselect);
    select(e->position(),e->modifiers()&Qt::AltModifier?3:0);
}
void TerminalView::mouseDoubleClickEvent(QMouseEvent *e) {
    if (!link || e->button()!=Qt::LeftButton || reports(e)) return mousePressEvent(e);
    clicks=2;clickedAt=QDateTime::currentMSecsSinceEpoch();last=at(e->position());selecting=true;
    select(e->position(),1);
}
void TerminalView::mouseMoveEvent(QMouseEvent *e) {
    if (!link) return;
    const auto where=at(e->position());
    if (selecting) {
        bool right=false;
        const auto p=at(e->position(),&right);
        link->act(shell,SshSession::Extend,p.y(),p.x(),int(right));
        // Beyond the edge it goes on by itself.
        pull=e->position();
        const bool outside=pull.y()<0 || pull.y()>viewport()->height();
        if (outside && !puller.isActive()) puller.start(50,this);
        else if (!outside) puller.stop();
        return refresh();
    }
    if (reports(e) && where!=last) {
        const auto mode=shown.info.mode;
        if (mode&Motion || (mode&Drags && pressed!=Qt::NoButton)) {last=where;report(e,true,true);}
    }
    hover(e->position(),e->modifiers());
}
void TerminalView::hover(QPointF position,Qt::KeyboardModifiers modifiers) {
    const bool link_=modifiers&commandKey && link && !link->text(shell,SshSession::Text::Link,at(position)).isEmpty();
    const auto shape=link_?Qt::PointingHandCursor:shown.info.mode&(Clicks|Motion|Drags)?Qt::ArrowCursor:Qt::IBeamCursor;
    if (viewport()->cursor().shape()!=shape) viewport()->setCursor(shape);
}
void TerminalView::mouseReleaseEvent(QMouseEvent *e) {
    puller.stop();
    if (!link) return;
    if (selecting && e->button()==Qt::LeftButton) {
        selecting=false;
        if (QApplication::clipboard()->supportsSelection())
            if (const auto text=link->text(shell,SshSession::Text::Selection);!text.isEmpty()) QApplication::clipboard()->setText(text,QClipboard::Selection);
        return;
    }
    if (pressed!=Qt::NoButton && open && shown.info.mode&(Clicks|Motion|Drags)) report(e,false,false);
    pressed=Qt::NoButton;
}
void TerminalView::wheelEvent(QWheelEvent *e) {
    if (!link) return;
    const auto mode=shown.info.mode;
    wheel+=e->angleDelta().y();
    const int step=40; // Three lines per notch.
    const int lines=wheel/step;
    if (e->modifiers()&commandKey) {
        if (qAbs(wheel)>=120) {setZoom(size+(wheel>0?1:-1));wheel=0;}
    } else if (lines) {
        wheel-=lines*step;
        const bool shift=e->modifiers()&Qt::ShiftModifier;
        if (open && mode&(Clicks|Motion|Drags) && !shift) {
            QByteArray all;
            const auto one=mouseBytes(lines>0?64:65,at(e->position()),true,false,e->modifiers(),mode);
            for (int i=0;i<qMin(qAbs(lines),20);++i) all+=one;
            link->type(shell,all);
        } else if (open && mode&Alternate && mode&AlternateScroll && !shift) {
            link->type(shell,keyBytes(lines>0?Qt::Key_Up:Qt::Key_Down,{},false,false,false,mode).repeated(qMin(qAbs(lines),20)));
        } else {link->act(shell,SshSession::Scroll,lines);refresh();}
    }
    e->accept();
}
void TerminalView::contextMenuEvent(QContextMenuEvent *e) {
    if (!link || (open && shown.info.mode&(Clicks|Motion|Drags) && !(e->modifiers()&Qt::ShiftModifier) && e->reason()==QContextMenuEvent::Mouse)) return;
    const auto url=link->text(shell,SshSession::Text::Link,at(QPointF(viewport()->mapFrom(this,e->pos()))));
    QMenu menu(this);
    if (!url.isEmpty()) {
        menu.addAction(tr("Open link"),this,[this,url]{emit linkActivated(url);});
        menu.addAction(tr("Copy link"),this,[url]{QApplication::clipboard()->setText(url);});
        menu.addSeparator();
    }
    menu.addAction(tr("Copy"),this,&TerminalView::copy)->setEnabled(hasSelection());
    menu.addAction(tr("Paste"),this,[this]{paste(QApplication::clipboard()->text());})->setEnabled(open && !QApplication::clipboard()->text().isEmpty());
    menu.addAction(tr("Select all"),this,[this]{link->act(shell,SshSession::SelectAll);refresh();});
    menu.addSeparator();
    menu.addAction(tr("Clear history"),this,&TerminalView::clearHistory);
    menu.addAction(tr("Reset terminal"),this,&TerminalView::reset);
    menu.exec(e->globalPos());
}
bool TerminalView::viewportEvent(QEvent *e) {
    if (e->type()==QEvent::Resize) {const bool done=QAbstractScrollArea::viewportEvent(e);fit();return done;}
    return QAbstractScrollArea::viewportEvent(e);
}
void TerminalView::resizeEvent(QResizeEvent *e) {QAbstractScrollArea::resizeEvent(e);}
void TerminalView::focusInEvent(QFocusEvent *e) {
    QAbstractScrollArea::focusInEvent(e);
    blink=true;
    if (link && open && shown.info.mode&FocusReports) link->type(shell,"\x1b[I");
    refresh(true);
}
void TerminalView::focusOutEvent(QFocusEvent *e) {
    QAbstractScrollArea::focusOutEvent(e);
    if (link && open && shown.info.mode&FocusReports) link->type(shell,"\x1b[O");
    refresh(true);
}
void TerminalView::changeEvent(QEvent *e) {
    QAbstractScrollArea::changeEvent(e);
    if (e->type()==QEvent::PaletteChange || e->type()==QEvent::StyleChange) {
        const auto next=palette(ui::darkMode());
        if (next!=colors) {
            colors=next;
            if (link) link->setPalette(colors);
            viewport()->update();
        }
    }
}
void TerminalView::timerEvent(QTimerEvent *e) {
    if (e->timerId()==blinker.timerId()) {blink=!blink;viewport()->update(aroundCursor());}
    else if (e->timerId()==frame.timerId()) {
        if (stale) refresh();
        else frame.stop();
    } else if (e->timerId()==puller.timerId() && link) {
        const bool up=pull.y()<0;
        link->act(shell,SshSession::Scroll,up?1:-1);
        link->act(shell,SshSession::Extend,up?0:int(shown.info.lines)-1,at(pull).x(),0);
        refresh();
    } else QAbstractScrollArea::timerEvent(e);
}
}
