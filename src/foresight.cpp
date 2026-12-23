#include "foresight.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace flux {
namespace {
const QRgb *row(const QImage &image,int y) {return reinterpret_cast<const QRgb *>(image.constScanLine(y));}
bool close(QRgb a,QRgb b,int limit) {
    return std::abs(qRed(a)-qRed(b))<=limit && std::abs(qGreen(a)-qGreen(b))<=limit && std::abs(qBlue(a)-qBlue(b))<=limit;
}
bool uniform(const QImage &image,int x,int top,int bottom,QRgb color) {
    for (int y=top;y<=bottom;++y) if ((row(image,y)[x]&0xffffff)!=(color&0xffffff)) return false;
    return true;
}
constexpr qint64 patience=400000;
}
QRect Foresight::difference(const QImage &a,const QImage &b,QRect area) {
    QRect box;
    for (int y=area.top();y<=area.bottom();++y) {
        const auto *p=row(a,y),*q=row(b,y);
        int x=area.left(),end=area.right();
        while (x<=end && !((p[x]^q[x])&0xffffff)) ++x;
        if (x>end) continue;
        while (!((p[end]^q[end])&0xffffff)) --end;
        box|=QRect(QPoint(x,y),QPoint(end,y));
    }
    return box;
}
void Foresight::reset() {
    pending.clear();line.clear();
    caret={};trust=0;
    ++run;proof=0;
}
// A caret is an upright bar or block of one color at the trailing end of what
// changed, with plain background right behind it.
bool Foresight::findCaret(const QImage &picture,QRect d,Caret &found) const {
    if (d.height()<8 || d.height()>96 || d.right()+3>=picture.width()) return false;
    // The tallest uniform column near the right edge of the change.
    for (int x=d.right();x>=std::max(d.left(),d.right()-1);--x) {
        for (int top=d.top();top<=d.top()+d.height()/3;++top) {
            const QRgb ink=row(picture,top)[x];
            int bottom=top;
            while (bottom<d.bottom() && (row(picture,bottom+1)[x]&0xffffff)==(ink&0xffffff)) ++bottom;
            if (bottom-top+1<std::max(8,d.height()*2/3)) continue;
            const QRgb paper=row(picture,(top+bottom)/2)[x+2];
            if (close(ink,paper,40) || !uniform(picture,x+2,top,bottom,paper)) break;
            int left=x;
            while (left>d.left() && x-left<24 && uniform(picture,left-1,top,bottom,ink)) --left;
            found.bar=QRect(QPoint(left,top),QPoint(x,bottom));
            found.ink=ink;found.paper=paper;
            return true;
        }
    }
    return false;
}
bool Foresight::blank(QRect area) const {
    if (!before.rect().contains(area)) return false;
    for (int y=area.top();y<=area.bottom();++y) for (int x=area.left();x<=area.right();++x)
        if ((row(before,y)[x]&0xffffff)!=(caret.paper&0xffffff)) return false;
    return true;
}
// Compare shapes rather than exact colors. An editor may recolor a word as it
// is completed, and letters can sit at a fraction of a pixel.
int Foresight::compare(const QImage &picture,const Press &p) const {
    // After Backspace the caret stands at the start of the emptied place.
    const int w=p.cell.width(),skip=p.advance<0?caret.bar.width()+1:0;
    for (int shift:{0,1,-1}) {
        if (!picture.rect().contains(p.cell.translated(shift,0))) continue;
        const int left=p.cell.x()+shift;
        int ink=0,miss=0;
        for (int y=0;y<p.cell.height();++y) {
            const auto *a=row(picture,p.cell.y()+y),*b=row(p.look,y);
            const auto here=[&](int x){x+=left;return x>=0 && x<picture.width() && !close(a[x],caret.paper,56);};
            const auto there=[&](int x){return x>=0 && x<w && !close(b[x],caret.paper,56);};
            for (int x=skip;x<w;++x) {
                const bool m=here(x),n=there(x);
                ink+=m || n;
                // One pixel to either side is the same stroke.
                if (m && !n) miss+=!(there(x-1) || there(x+1) || x==0 || x==w-1);
                if (n && !m) miss+=!(here(x-1) || here(x+1));
            }
        }
        if (miss*4<=ink || miss<=2) return shift;
    }
    return unlike;
}
void Foresight::predict(Press &p) {
    if (caret.bar.isEmpty() || before.isNull()) return;
    double x=caret.bar.x();
    for (const auto &earlier:pending) {
        if (earlier.cell.isEmpty()) return;
        x+=earlier.advance;
    }
    const int top=caret.bar.y(),height=caret.bar.height(),width=caret.bar.width(),at=int(std::lround(x));
    if (p.text=="\b") {
        QList<int> widths=line;
        for (const auto &earlier:pending) {
            if (earlier.advance>0) widths.append(int(std::lround(earlier.advance)));
            else if (!widths.isEmpty()) widths.removeLast();
        }
        if (widths.isEmpty()) return;
        p.advance=-widths.last();
        p.cell=QRect(at-widths.last(),top,widths.last()+width,height);
        p.look=QImage(p.cell.size(),QImage::Format_RGB32);
        p.look.fill(caret.paper);
    } else {
        const auto known=glyphs.constFind(p.text);
        if (known==glyphs.constEnd() || known->pixels.height()!=height || known->paper!=caret.paper) return;
        const int advance=known->pixels.width();
        // Only at the end of a line. Text to the right would have to move.
        if (!blank(QRect(std::max(at,caret.bar.right()+1),top,advance+width+2,height))) return;
        p.advance=known->advance;
        p.cell=QRect(at,top,advance,height);
        p.look=known->pixels;
    }
    const bool local=p.text=="\b" || glyphs.value(p.text).run==run;
    p.visible=slow && trust>=2 && (local || proof>=2);
}
void Foresight::remember(const QString &text,const QImage &pixels,double advance,QRgb paper) {
    if (glyphs.size()>400) glyphs.clear();
    auto &g=glyphs[text];
    if (g.pixels.height()!=pixels.height() || g.paper!=paper || std::abs(g.advance-advance)>1.5) g.seen=0;
    g.seen=std::min(g.seen+1,32);
    g.advance=g.seen==1?advance:g.advance+(advance-g.advance)/g.seen;
    g.pixels=pixels.convertToFormat(QImage::Format_RGB32);g.paper=paper;g.run=run;
}
QRegion Foresight::press(const QString &text,quint32 number,qint64 now) {
    if (text.isEmpty()) return interrupt();
    if (text=="\x0e") return {};
    Press p;
    p.text=text;p.number=number;p.at=now;
    predict(p);
    if (p.visible) ++drawn;
    pending.push_back(std::move(p));
    if (pending.size()>64) reset();
    return refresh();
}
void Foresight::learn(const QImage &picture,const Press &p,const Caret &next) {
    if (p.text=="\b") {
        if (!line.isEmpty()) line.removeLast();
        return;
    }
    const int advance=next.bar.x()-caret.bar.x();
    if (advance<2 || advance>96 || next.bar.y()!=caret.bar.y()) return;
    remember(p.text,picture.copy(caret.bar.x(),next.bar.y(),advance,next.bar.height()),advance,next.paper);
    line.append(advance);
}
// Separate places that changed, so that a status bar or a video elsewhere
// doesn't blend with a line of text.
QList<QRect> Foresight::places(const QImage &picture,QRect area) const {
    QList<QRect> found;
    constexpr int gap=5;
    for (int y=area.top();y<=area.bottom();) {
        auto band=difference(before,picture,QRect(area.x(),y,area.width(),1));
        if (band.isEmpty()) {++y;continue;}
        int last=y;
        for (int next=y+1;next<=area.bottom() && next-last<=gap;++next) {
            const auto more=difference(before,picture,QRect(area.x(),next,area.width(),1));
            if (!more.isEmpty()) {band|=more;last=next;}
        }
        int start=-1,end=-1;
        for (int x=band.left();x<=band.right()+49;++x) {
            bool changed=false;
            for (int v=band.top();v<=band.bottom() && x<=band.right() && !changed;++v)
                changed=(row(before,v)[x]^row(picture,v)[x])&0xffffff;
            if (changed) {if (start<0) start=x;end=x;}
            else if (start>=0 && x-end>48) {
                const auto box=difference(before,picture,QRect(QPoint(start,band.top()),QPoint(end,band.bottom())));
                if (box.height()<=96) found.append(box);
                start=-1;
                if (found.size()>=12) return found;
            }
        }
        y=last+1;
    }
    return found;
}
QRegion Foresight::observe(const QImage &picture,QRect area,quint32 keys,qint64 now) {
    area&=picture.rect();
    if (before.size()!=picture.size()) {
        before=picture.copy();
        reset();
        return refresh();
    }
    for (auto &p:pending) if (!p.handled && int(keys-p.number)>=0) p.handled=now;
    Caret next;
    bool placed=false;
    QRect changed;
    if (!caret.bar.isEmpty()) {
        int back=8;
        for (const auto &p:pending) back+=int(std::max(0.0,-p.advance));
        int ahead=40;
        for (const auto &p:pending) ahead+=p.cell.isEmpty()?40:int(std::abs(p.advance))+1;
        // The part that belongs to the caret, up to the first wide gap.
        // Something else on the same line has nothing to do with typing.
        const QRect line=area&caret.bar.adjusted(-back,-2,ahead,2);
        changed=difference(before,picture,line);
        for (int x=changed.left(),quiet=0;x<=changed.right();++x) {
            const bool same=difference(before,picture,QRect(x,changed.y(),1,changed.height())).isEmpty();
            quiet=same?quiet+1:0;
            if (quiet>24 && x>caret.bar.right()+24) {changed.setRight(x-quiet);break;}
        }
        placed=!changed.isEmpty() && findCaret(picture,changed,next);
    } else for (const auto &place:places(picture,area)) if (findCaret(picture,place,next)) {
        // Without a key press, only a lone bar is sure to be a caret.
        if (pending.empty() && place!=next.bar) continue;
        changed=place;placed=true;
        break;
    }
    const auto accept=[&]{
        for (int y=area.top();y<=area.bottom();++y)
            std::memcpy(before.scanLine(y)+4*area.x(),picture.constScanLine(y)+4*area.x(),size_t(area.width())*4);
    };
    if (changed.isEmpty()) {accept();return expire(now);}
    if (pending.empty()) {
        if (placed && changed==next.bar) {
            // A blinking caret gives itself away. One that moved by itself
            // starts a new run of typing.
            if (caret.bar!=next.bar) {reset();caret=next;}
        } else if (!caret.bar.contains(changed)) reset();
        accept();
        return refresh();
    }
    // Predictions come true, or don't, in the order they were made.
    bool settled=false;
    while (!pending.empty()) {
        auto &p=pending.front();
        if (p.cell.isEmpty() || !p.handled || !changed.intersects(p.cell)) break;
        // The host has the key, but the caret still waits where it was. The
        // application has yet to draw the answer.
        if (placed && next.bar.y()==caret.bar.y() && std::abs(next.bar.x()-caret.bar.x())<=1) break;
        const int shift=compare(picture,p);
        if (shift==unlike) {
            if (p.visible) ++wrong;
            accept();
            reset();
            if (placed) caret=next;
            return refresh();
        }
        ++right;
        trust=std::min(trust+1,8);
        if (p.advance>0 && glyphs.value(p.text).run!=run) ++proof;
        // If this was the last key the picture answers, the caret in it tells
        // exactly how far this letter reached.
        int step=int(std::lround(p.advance))+shift;
        const bool last=pending.size()==1 || !pending[1].handled;
        if (placed && last && next.bar.y()==caret.bar.y() && std::abs(next.bar.x()-caret.bar.x()-step)<=3) step=next.bar.x()-caret.bar.x();
        if (p.advance>0 && step>0) {
            line.append(step);
            remember(p.text,picture.copy(caret.bar.x(),p.cell.y(),step,p.cell.height()),step,caret.paper);
        } else if (p.advance<0 && !line.isEmpty()) line.removeLast();
        caret.bar.translate(step,0);
        pending.pop_front();
        settled=true;
    }
    if (!settled && pending.front().cell.isEmpty() && pending.front().handled) {
        // The first time for this key. One answer to one key shows its shape.
        const auto answered=std::count_if(pending.begin(),pending.end(),[](const Press &p){return p.handled!=0;});
        const bool same=placed && !caret.bar.isEmpty() && next.bar.y()==caret.bar.y() && next.bar.height()==caret.bar.height();
        if (same && answered==1) learn(picture,pending.front(),next);
        else line.clear();
        while (!pending.empty() && pending.front().handled) pending.pop_front();
        if (placed) caret=next;
        else reset();
        settled=true;
    } else if (settled && placed && (pending.empty() || !pending.front().handled) &&
               next.bar.y()==caret.bar.y() && std::abs(next.bar.x()-caret.bar.x())<=4) caret=next;
    accept();
    if (settled) {
        // Later keys were placed from an older caret. Place them again.
        auto later=std::exchange(pending,{});
        for (auto &p:later) {
            const bool visible=p.visible;
            p.cell={};p.visible=false;p.look={};p.advance=0;
            predict(p);
            // Don't take back a letter that is on view because of this.
            p.visible|=visible && !p.cell.isEmpty();
            if (p.visible && !visible) ++drawn;
            pending.push_back(std::move(p));
        }
    }
    return refresh();
}
QRegion Foresight::expire(qint64 now) {
    if (pending.empty()) return refresh();
    const auto &p=pending.front();
    if ((p.handled && now-p.handled>patience) || now-p.at>5000000) {
        if (p.visible) ++wrong;
        reset();
    }
    return refresh();
}
QRegion Foresight::refresh() {
    QList<Ghost> next;
    double x=caret.bar.x();
    for (const auto &p:pending) {
        if (!p.visible || p.cell.isEmpty()) break;
        next.append({p.cell,p.look});
        x+=p.advance;
    }
    if (!next.isEmpty()) {
        QImage bar(caret.bar.size(),QImage::Format_RGB32);
        bar.fill(caret.ink);
        next.append({QRect(QPoint(int(std::lround(x)),caret.bar.y()),caret.bar.size()),bar});
    }
    QRegion dirty;
    for (const auto &g:shown) dirty|=g.area;
    for (const auto &g:next) dirty|=g.area;
    const bool same=shown.size()==next.size() && std::equal(shown.begin(),shown.end(),next.begin(),[](const Ghost &a,const Ghost &b){
        return a.area==b.area && a.pixels.cacheKey()==b.pixels.cacheKey();
    });
    shown=std::move(next);
    return same?QRegion():dirty;
}
}
