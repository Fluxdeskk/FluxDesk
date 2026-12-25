#include "arrange.h"
#include "log.h"
#include <QCryptographicHash>
#include <QSettings>
#include <QThread>
#include <limits>

namespace flux {
namespace Arrange {
namespace {
// QRect names the last pixel. Edges are easier to compare as the next one.
int right(const QRect &r) {return r.x()+r.width();}
int bottom(const QRect &r) {return r.y()+r.height();}
// How far two displays run beside each other. Negative when they do not.
int shared(int a,int aEnd,int b,int bEnd) {return qMin(aEnd,bEnd)-qMax(a,b);}
bool clear(const QRect &r,const QVector<QRect> &others) {
    return std::none_of(others.begin(),others.end(),[&](const QRect &o){return o.intersects(r);});
}
qint64 distance(QPoint a,QPoint b) {
    const qint64 x=a.x()-b.x(),y=a.y()-b.y();
    return x*x+y*y;
}
// The position beside one of the others that is closest to where it is. The
// pointer needs some length of edge to cross. Nearly level becomes level.
QPoint nearest(const QRect &r,const QVector<QRect> &others) {
    static constexpr int contact=64;
    QPoint best=r.topLeft();
    qint64 least=std::numeric_limits<qint64>::max();
    const auto consider=[&](QPoint p){
        const auto far=distance(p,r.topLeft());
        if (far<least && clear({p,r.size()},others)) {least=far;best=p;}
    };
    // Along one edge of `o`, from `low` to `high`, wanted at `now`.
    const auto along=[](int now,int size,int from,int length){
        const int keep=qMin(contact,qMin(size,length));
        const int low=from-size+keep,high=from+length-keep,snap=size/12;
        QVector<int> places{qBound(low,now,high)};
        if (qAbs(places[0]-from)<=snap) places[0]=from;
        else if (qAbs(places[0]+size-from-length)<=snap) places[0]=from+length-size;
        places<<from<<from+length-size<<low<<high;
        return places;
    };
    for (const auto &o:others) {
        auto ys=along(r.y(),r.height(),o.y(),o.height()),xs=along(r.x(),r.width(),o.x(),o.width());
        // Beside a third one that is in the way.
        for (const auto &q:others) {
            for (const int y:{bottom(q),q.y()-r.height()}) if (shared(y,y+r.height(),o.y(),bottom(o))>0) ys<<y;
            for (const int x:{right(q),q.x()-r.width()}) if (shared(x,x+r.width(),o.x(),right(o))>0) xs<<x;
        }
        for (const int y:std::as_const(ys)) {consider({right(o),y});consider({o.x()-r.width(),y});}
        for (const int x:std::as_const(xs)) {consider({x,bottom(o)});consider({x,o.y()-r.height()});}
    }
    return best;
}
}
bool touching(const QRect &a,const QRect &b) {
    if (a.intersects(b)) return false;
    const int x=shared(a.x(),right(a),b.x(),right(b)),y=shared(a.y(),bottom(a),b.y(),bottom(b));
    return (x==0 && y>=0) || (y==0 && x>=0);
}
bool fits(const QVector<QRect> &areas) {
    if (areas.isEmpty()) return false;
    for (int i=0;i<areas.size();++i) {
        if (areas[i].isEmpty()) return false;
        for (int k=0;k<i;++k) if (areas[i].intersects(areas[k])) return false;
    }
    QVector<int> reached{0};
    for (int next=0;next<reached.size();++next) for (int i=0;i<areas.size();++i)
        if (!reached.contains(i) && touching(areas[reached[next]],areas[i])) reached.append(i);
    return reached.size()==areas.size();
}
QVector<QRect> settle(QVector<QRect> areas,int moved) {
    if (areas.size()<2) return areas;
    const int first=moved>=0 && moved<areas.size() ? moved : 0;
    QVector<int> waiting;
    QVector<QRect> others;
    for (int i=0;i<areas.size();++i) if (i!=first) {waiting.append(i);others.append(areas[i]);}
    if (first==moved) areas[first].moveTopLeft(nearest(areas[first],others));
    QVector<QRect> placed{areas[first]};
    while (!waiting.isEmpty()) {
        auto next=std::find_if(waiting.begin(),waiting.end(),[&](int i){
            return clear(areas[i],placed) && std::any_of(placed.begin(),placed.end(),[&](const QRect &p){return touching(p,areas[i]);});
        });
        if (next==waiting.end()) {
            // None hangs on any more. The one with the shortest way comes over.
            next=std::min_element(waiting.begin(),waiting.end(),[&](int a,int b){
                return distance(nearest(areas[a],placed),areas[a].topLeft())<distance(nearest(areas[b],placed),areas[b].topLeft());
            });
            areas[*next].moveTopLeft(nearest(areas[*next],placed));
        }
        placed.append(areas[*next]);
        waiting.erase(next);
    }
    return areas;
}
QVector<QRect> around(QVector<QRect> areas,int main) {
    if (main<0 || main>=areas.size()) return areas;
    const auto origin=areas[main].topLeft();
    for (auto &area:areas) area.translate(-origin);
    return areas;
}
QPoint beside(const QVector<Display> &displays) {
    const Display *last=nullptr;
    // Of several that end there, the one most level with the main display.
    for (const auto &d:displays)
        if (!last || right(d.bounds)>right(last->bounds) ||
            (right(d.bounds)==right(last->bounds) && qAbs(d.bounds.y())<qAbs(last->bounds.y()))) last=&d;
    return last ? QPoint(right(last->bounds),last->bounds.y()) : QPoint();
}
Landing land(const QVector<Spot> &spots,int from,QPoint at,const QVector<int> &open) {
    Landing result;
    qint64 least=std::numeric_limits<qint64>::max();
    for (const auto &spot:spots) {
        if (spot.display<0 || spot.area.isEmpty() || (spot.display!=from && !open.contains(spot.display))) continue;
        const QPoint inside(qBound(spot.area.left(),at.x(),spot.area.right()),qBound(spot.area.top(),at.y(),spot.area.bottom()));
        // At the same distance it stays where it was.
        const auto far=2*distance(inside,at)+(spot.display!=from);
        if (far<least) {least=far;result={spot.display,inside};}
    }
    return result;
}

namespace {
QString keyOf(const QVector<Display> &displays) {
    QStringList names;
    for (const auto &d:displays) {
        // Without a lasting name, another display could get its place.
        if (d.portal || d.hardwareId.isEmpty()) return {};
        names<<d.hardwareId+QString("|%1x%2").arg(d.bounds.width()).arg(d.bounds.height());
    }
    names.sort();
    // Two that look the same cannot be told apart later.
    if (names.size()<2 || names.removeDuplicates()) return {};
    return "arrangements/"+QString::fromLatin1(QCryptographicHash::hash(names.join('\n').toUtf8(),QCryptographicHash::Sha256).toHex().left(32));
}
}
Door beyond(const QVector<QRect> &areas,int from,QPoint push,double part,const QVector<int> &closed) {
    if (from<0 || from>=areas.size() || (push.x()!=0)==(push.y()!=0)) return {};
    // Everything as if it went to the right.
    const auto turned=[&](const QRect &r){
        const QRect side=push.y()?QRect(r.y(),r.x(),r.height(),r.width()):r;
        return (push.x()+push.y())<0?QRect(-side.x()-side.width(),side.y(),side.width(),side.height()):side;
    };
    const auto home=turned(areas[from]);
    const double at=home.y()+qBound(0.,part,1.)*home.height();
    Door best;
    double least=1e18;
    for (int i=0;i<areas.size();++i) {
        if (i==from || closed.contains(i)) continue;
        const auto r=turned(areas[i]);
        // Displays that were put down a little inside each other still count.
        const int gap=r.x()-(home.x()+home.width());
        if (gap<-home.width()/8 || r.y()>=home.y()+home.height() || home.y()>=r.y()+r.height()) continue;
        const double off=at<r.y()?r.y()-at:qMax(0.,at-(r.y()+r.height()));
        // One that is right there comes before one that is nearer but not level.
        const double price=qMax(0,gap)+off*4+(off>0?home.height():0);
        if (price<least) {least=price;best={i,qBound(0.,(at-r.y())/r.height(),1.)};}
    }
    return best;
}
QPoint dock(const QVector<QRect> &some,const QVector<QRect> &others) {
    if (some.isEmpty() || others.isEmpty()) return {};
    const auto free=[&](QPoint by){
        bool meets=false;
        for (const auto &a:some) for (const auto &b:others) {
            const auto r=a.translated(by);
            if (r.intersects(b)) return false;
            meets|=touching(r,b);
        }
        return meets;
    };
    if (free({})) return {};
    // Against every side of every other, level with it or as they were.
    QPoint best;
    qint64 least=-1;
    const auto look=[&](QPoint by){
        const qint64 far=qint64(by.x())*by.x()+qint64(by.y())*by.y();
        if ((least<0 || far<least) && free(by)) {least=far;best=by;}
    };
    for (const auto &a:some) for (const auto &b:others) {
        const int left=b.x()-a.width()-a.x(),right=b.x()+b.width()-a.x(),above=b.y()-a.height()-a.y(),below=b.y()+b.height()-a.y();
        const int tops[]{0,b.y()-a.y(),b.y()+b.height()-a.height()-a.y(),above+1,below-1};
        const int sides[]{0,b.x()-a.x(),b.x()+b.width()-a.width()-a.x(),left+1,right-1};
        for (const int x:{left,right}) for (const int y:tops) look({x,y});
        for (const int y:{above,below}) for (const int x:sides) look({x,y});
    }
    if (least>=0) return best;
    // Right of all of them there always is room.
    QRect all,mine;
    for (const auto &b:others) all|=b;
    for (const auto &a:some) mine|=a;
    int reach=all.x()+all.width();
    QPoint by(reach-mine.x(),all.y()-mine.y());
    return by;
}
QVector<QRect> joined(const QVector<QRect> &areas,int main) {
    if (areas.isEmpty()) return {};
    return around(fits(areas)?areas:settle(areas),qBound(0,main,int(areas.size())-1));
}
void remember(const QVector<Display> &displays) {
    const auto key=keyOf(displays);
    if (key.isEmpty()) return;
    QVariantMap places;
    for (const auto &d:displays) places.insert(d.hardwareId,d.bounds.topLeft());
    QSettings settings;
    if (settings.value(key).toMap()!=places) settings.setValue(key,places);
}
QVector<Display> recall(const QVector<Display> &displays) {
    const auto key=keyOf(displays);
    if (key.isEmpty()) return {};
    const auto places=QSettings().value(key).toMap();
    if (places.isEmpty()) return {};
    auto wanted=displays;
    QVector<QRect> areas;
    bool same=true,main=false;
    for (auto &d:wanted) {
        const auto place=places.value(d.hardwareId);
        if (!place.canConvert<QPoint>()) return {};
        const auto at=place.toPoint();
        same&=at==d.bounds.topLeft();main|=at.isNull();
        d.bounds.moveTopLeft(at);areas.append(d.bounds);
    }
    return same || !main || !fits(areas) ? QVector<Display>{} : wanted;
}
}

QVector<Display> Arranger::arrange(const QVector<Display> &wanted) {
    const auto before=displays();
    if (!place(wanted)) return {};
    const auto matches=[&](const QVector<Display> &now){
        return std::all_of(wanted.begin(),wanted.end(),[&](const Display &d){
            return std::any_of(now.begin(),now.end(),[&](const Display &n){return n.id==d.id && n.bounds==d.bounds;});
        });
    };
    // The system reports the new places a moment later, and may correct them.
    auto now=displays();
    for (int wait=0;wait<30 && !matches(now);++wait) {
        QThread::msleep(100);
        now=displays();
    }
    if (!matches(now)) {
        QStringList places;
        for (const auto &d:now) places<<QString("%1 at %2,%3").arg(d.id).arg(d.bounds.x()).arg(d.bounds.y());
        qCInfo(lcCapture).noquote()<<"The system chose places of its own for the displays:"<<places.join("; ")+".";
    }
    return now;
}
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
std::shared_ptr<Arranger> arranger() {return {};}
#endif
}
