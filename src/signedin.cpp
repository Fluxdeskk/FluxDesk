#include "signedin.h"
#include "hostcontrol.h"
#include "language.h"
#include <QHash>
#include <QStringDecoder>
#include <QtEndian>
#include <algorithm>

namespace flux::Sessions {
namespace {
// Accounts have ordinary names. Whatever else is in there does not travel.
QString tidy(const QString &name) {
    QString text;
    for (const auto c:name.simplified()) if (c.isPrint() || c.isSurrogate()) text+=c;
    while (text.toUtf8().size()>longestName) text.chop(text.size()>1 && text.back().isLowSurrogate()?2:1);
    return text;
}
}
QVector<SignedIn> listed(const QList<Found> &found,quint32 screen,quint32 shown,bool control) {
    QVector<SignedIn> list;
    QHash<QString,int> names;
    for (const auto &f:found) if (!f.name.isEmpty()) ++names[f.name.toLower()];
    for (const auto &f:found) {
        // The first is that of the services, and nobody is signed in to the ones that wait for a connection.
        if (!f.id || (f.name.isEmpty() && f.id!=screen)) continue;
        SignedIn one{f.id,tidy(names.value(f.name.toLower())>1 && !f.domain.isEmpty()?f.domain+'\\'+f.name:f.name),f.id==screen,f.active || f.id==screen,f.id==shown};
        if (one.name.isEmpty() && !one.screen) continue;
        if (one.asksPassword() && !control) continue;
        list.append(one);
    }
    // What is seen now and the computer's own screen first, so that the limit never leaves them out.
    std::stable_sort(list.begin(),list.end(),[](const SignedIn &a,const SignedIn &b){
        const auto rank=[](const SignedIn &s){return s.screen?0:s.shown?1:s.active?2:3;};
        return std::pair(rank(a),a.name.toLower())<std::pair(rank(b),b.name.toLower());
    });
    if (list.size()>most) list.resize(most);
    return list;
}
Plan plan(const QVector<SignedIn> &people,quint32 id,bool allowed,bool control,int visits) {
    if (!allowed) return {Refused};
    const auto it=std::find_if(people.begin(),people.end(),[id](const SignedIn &s){return s.id==id;});
    if (it==people.end()) return {Gone};
    if (it->shown) return {Here};
    if (it->asksPassword()) {
        if (!control) return {Refused};
        // The sign-in screen may be there already.
        if (std::any_of(people.begin(),people.end(),[](const SignedIn &s){return s.shown && s.screen && s.name.isEmpty();})) return {Here};
    }
    if (visits>1) return {Others};
    return {Moves,it->asksPassword()?Step::SignIn:it->screen?Step::Screen:Step::Session};
}
QString answerText(quint8 answer,const SignedIn &chosen) {
    switch (answer) {
    case Moves: return chosen.asksPassword()?tr("The sign-in screen there opens in a moment. Choose %1 and type the password.").arg(chosen.name):
        tr("That computer changes to the other screen. It takes a moment.");
    case Here: return chosen.asksPassword()?tr("You see the sign-in screen already. Choose %1 there and type the password.").arg(chosen.name):tr("You see this screen already.");
    case Others: return tr("Someone else is connected to that computer too and would move with you. Try again when you are alone there.");
    case Gone: return tr("That person is no longer signed in there.");
    case Refused: return tr("That computer no longer lets this one choose between the people who are signed in.");
    }
    return tr("That computer could not change to the other screen.");
}
QString describe(const SignedIn &one) {
    if (one.name.isEmpty()) return tr("Sign-in screen");
    return one.asksPassword()?tr("%1 · not on a screen, asks for the password of %1").arg(one.name):
           one.screen?tr("%1 · at the computer").arg(one.name):tr("%1 · over Remote Desktop").arg(one.name);
}
QString place(const SignedIn &one) {
    return one.asksPassword()?tr("On no screen now. The sign-in screen opens and asks for this person's password."):
           one.screen?tr("At the computer"):tr("Over Remote Desktop");
}
QList<QByteArray> pack(const QVector<SignedIn> &people) {
    QList<QByteArray> bodies(1);
    for (const auto &s:people.mid(0,most)) {
        const auto name=tidy(s.name).toUtf8();
        char id[4];
        qToBigEndian(s.id,id);
        QByteArray entry(id,4);
        entry.append(char((s.screen?AtScreen:0)|(s.active?Active:0)|(s.shown?Shown:0))).append(char(name.size())).append(name);
        if (4+bodies.last().size()+entry.size()>128) bodies.append(QByteArray());
        bodies.last()+=entry;
    }
    QList<QByteArray> parts;
    for (const auto &body:bodies) {
        QByteArray b;
        b.append(char(HostWire::Sessions)).append('\0').append(char(parts.size())).append(char(bodies.size()));
        parts.append(b+body);
    }
    return parts;
}
bool together(const QVector<SignedIn> &people) {
    if (people.size()>most) return false;
    int screens=0,shown=0;
    for (int i=0;i<people.size();++i) {
        screens+=people[i].screen;shown+=people[i].shown;
        for (int j=0;j<i;++j) if (people[i].id==people[j].id) return false;
    }
    return screens<2 && shown<2;
}
std::optional<Part> readPart(const QByteArray &b) {
    if (b.size()<4 || b.size()>128 || quint8(b[0])!=HostWire::Sessions || b[1]) return {};
    Part p{quint8(b[2]),quint8(b[3]),{}};
    if (p.parts<1 || p.parts>most || p.part>=p.parts) return {};
    for (int at=4;at<b.size();) {
        if (b.size()-at<6) return {};
        const int size=quint8(b[at+5]);
        const auto flags=quint8(b[at+4]);
        if (flags>(AtScreen|Active|Shown) || size>longestName || size>b.size()-at-6) return {};
        QStringDecoder text(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless);
        const QString name=text.decode(QByteArrayView(b).sliced(at+6,size));
        SignedIn s{qFromBigEndian<quint32>(b.constData()+at),name,bool(flags&AtScreen),bool(flags&Active),bool(flags&Shown)};
        if (!s.id || text.hasError() || (name.isEmpty() && !s.screen) ||
            !std::all_of(name.begin(),name.end(),[](QChar c){return c.isPrint() || c.isSurrogate();})) return {};
        p.people.append(s);
        at+=6+size;
    }
    // Only an empty list has an empty part.
    if ((p.people.isEmpty() && p.parts>1) || !together(p.people)) return {};
    return p;
}
QByteArray wish(quint32 id) {
    QByteArray b(1,char(HostWire::AskSession));
    char number[4];
    qToBigEndian(id,number);
    return id?b.append(number,4):b;
}
std::optional<quint32> readWish(const QByteArray &b) {
    if ((b.size()!=1 && b.size()!=5) || quint8(b[0])!=HostWire::AskSession) return {};
    if (b.size()==1) return 0;
    const auto id=qFromBigEndian<quint32>(b.constData()+1);
    return id?std::optional(id):std::nullopt;
}
}
