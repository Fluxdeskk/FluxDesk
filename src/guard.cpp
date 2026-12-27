#include "guard.h"
#include "log.h"
#include <QNetworkInterface>
#include <QRegularExpression>
#include <QSettings>

extern "C" {
int fx_guard(const uint8_t *text,size_t size,int check);
int fx_guard_admits(const uint8_t *address,size_t size);
int fx_guard_kinds();
}
namespace flux::Guard {
namespace {
constexpr auto where="addresses";
constexpr auto nobody="only\n";
const uint8_t *bytes(const QByteArray &b) {return reinterpret_cast<const uint8_t *>(b.constData());}
int transport(const QByteArray &text,bool check) {return fx_guard(bytes(text),size_t(text.size()),check);}
}
QByteArray Rules::text() const {
    return who==Everyone?QByteArray():(who==Only?"only\n":"not\n")+places.join('\n').toUtf8()+'\n';
}
std::optional<Rules> Rules::read(const QByteArray &text) {
    Rules rules;
    if (text.isEmpty()) return rules;
    auto lines=QString::fromUtf8(text).split('\n',Qt::SkipEmptyParts);
    if (lines.isEmpty() || lines.size()>mostPlaces+1) return {};
    const auto first=lines.takeFirst();
    if (first!="only" && first!="not") return {};
    rules.who=first=="only"?Only:Except;rules.places=std::move(lines);
    if (wrong(rules.places)>=0) return {};
    return rules;
}
QStringList Rules::split(const QString &typed) {
    static const QRegularExpression between("[\\s,;]+");
    auto parts=typed.split(between,Qt::SkipEmptyParts);
    parts.removeDuplicates();
    return parts;
}
int wrong(const QStringList &places) {
    for (int i=0;i<places.size();++i) {
        // The words that start a list are no address either.
        const auto one=places[i].toUtf8();
        if (one.contains('\n') || one=="only" || one=="not" || one.trimmed().isEmpty() || transport("only\n"+one,true)!=0) return i;
    }
    return -1;
}
Rules kept() {
    const auto rules=Rules::read(QSettings().value(where).toString().toUtf8());
    if (rules) return *rules;
    qCWarning(lcAccess)<<"The list of addresses that may connect is damaged. Nobody can connect until it is set again.";
    return {Rules::Only,{}};
}
bool keep(const Rules &rules) {
    QSettings prefs;
    if (rules.who==Rules::Everyone) prefs.remove(where);
    else prefs.setValue(where,QString::fromUtf8(rules.text()));
    prefs.sync();
    enforce({rules.text()});
    qCInfo(lcAccess).noquote()<<(rules.who==Rules::Everyone?QString("Connections may come from every address."):
        QString("Connections may come from %1 %2 address(es) or network(s).").arg(rules.who==Rules::Only?"only":"all but").arg(rules.places.size()));
    return prefs.status()==QSettings::NoError;
}
void enforce(const QList<QByteArray> &lists) {
    QByteArray all;
    for (const auto &list:lists) {
        const auto rules=Rules::read(list);
        if (!rules) qCWarning(lcAccess)<<"A list of addresses that may connect is damaged, so nobody can connect.";
        all+=rules?rules->text():QByteArray(nobody);
    }
    if (transport(all,false)!=0) transport(nobody,false);
}
bool admits(const QHostAddress &address) {
    const auto text=address.toString().toUtf8();
    return fx_guard_admits(bytes(text),size_t(text.size()));
}
int kinds() {return fx_guard_kinds();}
QStringList networks() {
    QStringList found;
    for (const auto &face:QNetworkInterface::allInterfaces()) {
        if (!face.flags().testFlags(QNetworkInterface::IsUp|QNetworkInterface::IsRunning) || face.flags()&QNetworkInterface::IsLoopBack) continue;
        for (const auto &entry:face.addressEntries()) {
            const auto ip=entry.ip();
            // Tailscale gives its addresses out one by one, from one network for all of them.
            static const auto tailscale=QHostAddress::parseSubnet("100.64.0.0/10"),tailscale6=QHostAddress::parseSubnet("fd7a:115c:a1e0::/48");
            QString net;
            if (ip.isInSubnet(tailscale)) net="100.64.0.0/10";
            else if (ip.isInSubnet(tailscale6)) net="fd7a:115c:a1e0::/48";
            else if (ip.isPrivateUse() && entry.prefixLength()>=8 && entry.prefixLength()<=(ip.protocol()==QAbstractSocket::IPv4Protocol?30:126)) {
                // The first address of the network names it.
                if (ip.protocol()==QAbstractSocket::IPv4Protocol)
                    net=QHostAddress(ip.toIPv4Address() & (~0u<<(32-entry.prefixLength()))).toString()+'/'+QString::number(entry.prefixLength());
                else {
                    auto six=ip.toIPv6Address();
                    for (int bit=entry.prefixLength();bit<128;++bit) six[bit/8]&=quint8(~(0x80>>(bit%8)));
                    net=QHostAddress(six).toString()+'/'+QString::number(entry.prefixLength());
                }
            }
            if (!net.isEmpty() && !found.contains(net)) found.append(net);
        }
    }
    return found;
}
}
