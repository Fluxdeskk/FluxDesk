#include "calendar.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSet>
#include <QTimeZone>
#include <algorithm>

namespace flux::Calendar {
namespace {
QByteArray stamp(qint64 seconds) {
    return QDateTime::fromSecsSinceEpoch(seconds,Qt::UTC).toString("yyyyMMdd'T'HHmmss'Z'").toLatin1();
}
qint64 parse(const QByteArray &value) {
    if (value.size()!=16) return 0;
    const auto date=QDate::fromString(QString::fromLatin1(value.first(8)),"yyyyMMdd");
    const auto clock=QTime::fromString(QString::fromLatin1(value.mid(9,6)),"HHmmss");
    if (!date.isValid() || !clock.isValid()) return 0;
    const QDateTime time(date,clock,QTimeZone::UTC);
    auto seconds=time.toSecsSinceEpoch();
    return time.isValid() && stamp(seconds)==value ? seconds : 0;
}
QByteArray uid(const QUrl &origin,int ticket,qint64 seconds) {
    const auto host=QCryptographicHash::hash(origin.toEncoded(),QCryptographicHash::Sha256).toHex().left(16);
    return host+"-"+QByteArray::number(ticket)+"-"+stamp(seconds)+"@fluxdesk";
}
}
QByteArray exportBookings(const QUrl &origin,int ticket,const QJsonArray &times) {
    QByteArray file="BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//FluxDesk//Support//EN\r\n";
    const auto now=stamp(QDateTime::currentSecsSinceEpoch());
    for (const auto item:times) {
        const auto start=item.toInteger();
        file+="BEGIN:VEVENT\r\nUID:"+uid(origin,ticket,start)+"\r\n";
        file+="DTSTAMP:"+now+"\r\nDTSTART:"+stamp(start)+"\r\n";
        file+="DTEND:"+stamp(start+1800)+"\r\nSUMMARY:FluxDesk support #"+QByteArray::number(ticket)+"\r\nEND:VEVENT\r\n";
    }
    return file+"END:VCALENDAR\r\n";
}
QJsonArray readEdits(const QByteArray &file,const QUrl &origin,int ticket,const QJsonArray &times) {
    if (file.isEmpty() || file.size()>65536 || file.contains('\0') || times.isEmpty() || times.size()>12) return {};
    QSet<QByteArray> expected;
    for (auto item:times) expected.insert(uid(origin,ticket,item.toInteger()));
    auto lines=file.trimmed().replace("\r\n","\n").replace("\n ","").replace("\n\t","").split('\n');
    if (lines.size()<3 || lines.takeFirst()!="BEGIN:VCALENDAR" || lines.takeLast()!="END:VCALENDAR") return {};
    QList<qint64> edits;
    bool event=false;
    QByteArray key;
    qint64 start=0,end=0;
    for (const auto &line:lines) {
        const auto split=line.indexOf(':');
        if (split<1) return {};
        auto field=line.left(split).toUpper();
        auto value=line.mid(split+1);
        auto name=field.split(';').first();
        if (field=="BEGIN" && value=="VEVENT" && !event) {
            event=true;key.clear();start=end=0;
        } else if (field=="END" && value=="VEVENT" && event) {
            if (!expected.remove(key) || start<=0 || end-start!=1800) return {};
            edits.append(start);event=false;
        } else if (name=="BEGIN" || name=="END" || name=="RRULE" || name=="RDATE" ||
                   name=="EXDATE" || name=="RECURRENCE-ID" || name=="DURATION" ||
                   (name=="STATUS" && value.toUpper()=="CANCELLED") ||
                   (name=="METHOD" && value.toUpper()=="CANCEL")) return {};
        else if (name=="UID" || name=="DTSTART" || name=="DTEND") {
            if (!event || name!=field) return {};
            if (name=="UID") {
                if (!key.isEmpty() || value.isEmpty()) return {};
                key=value;
            } else {
                auto &target=name=="DTSTART"?start:end;
                if (target || !(target=parse(value))) return {};
            }
        }
    }
    if (event || !expected.isEmpty() || edits.size()!=times.size()) return {};
    std::sort(edits.begin(),edits.end());
    QJsonArray result;
    for (auto t:edits) {
        if (!result.isEmpty() && t-result.last().toInteger()<1800) return {};
        result.append(t);
    }
    return result;
}
}
