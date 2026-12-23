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
