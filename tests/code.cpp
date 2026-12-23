// Connection codes: the digits people type, and two sides that find each other
// on this network. With --internet they meet through relays only, which needs
// FLUXDESK_RELAY_URL or --public-relays.
#include "code.h"
#include "link.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QNetworkInterface>
#include <QSet>
#include <QTimer>
#include <QDebug>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
static bool until(int limit,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>limit) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        QThread::msleep(2);
    }
    return true;
}
static void digits() {
    QSet<QString> seen;
    for (int i=0;i<400;++i) {
        const auto code=Code::create();
        check(code.size()==Code::length && Code::valid(code) && code[0]!='0' && Code::trouble(code).isEmpty(),"A new code is not valid");
        check(Code::digits(Code::grouped(code))==code,"A code did not survive its spaces");
        seen.insert(code);
        // One wrong digit, or two neighbors in the wrong order.
        for (int at=0;at<code.size();++at) {
            auto slip=code;slip[at]=QChar('0'+(code[at].digitValue()+1+i%9)%10);
            check(!Code::valid(slip) && !Code::trouble(slip).isEmpty(),"A wrong digit went unnoticed");
            if (at && code[at]!=code[at-1]) {
                auto swapped=code;std::swap(swapped[at],swapped[at-1]);
                check(!Code::valid(swapped),"Swapped digits went unnoticed");
            }
        }
    }
    check(seen.size()==400,"Codes repeat");
    const auto code=Code::create();
    check(Code::grouped(code).size()==14 && Code::grouped(code)[4]==' ' && Code::grouped("48210")=="4821 0","Wrong groups");
    // What people paste or type on other keyboards.
    check(Code::digits(" 4821-0937 5516\n")=="482109375516","Dashes and spaces");
    check(Code::digits(QString::fromUtf8("٤٨٢١ ٠٩٣٧ ٥٥١٦"))=="482109375516","Arabic digits");
    check(Code::digits(QString::fromUtf8("४८२१ ०९३७ ५५१६"))=="482109375516","Devanagari digits");
    check(Code::digits(QString::fromUtf8("4821\u00a00937\u20135516"))=="482109375516","Typographic spaces and dashes");
    for (const char *other:{"flux://auto/abc","192.168.1.20","ana@server","4821 0937 551x"})
        check(Code::digits(other).isEmpty(),"Something else was taken for a code");
    check(!Code::valid("") && !Code::valid("48210937551") && !Code::trouble("4821093755160").isEmpty() && Code::trouble("4821").isEmpty(),"Lengths");
    // Around midnight, or with clocks that differ, both sides still agree.
    check(Code::days(86400*20000+100)==QList<qint64>({20000,19999}) && Code::days(86400*20000+80000)==QList<qint64>({20000,20001}),"Days");
}
static void secrets() {
    QElapsedTimer clock;clock.start();
    const auto one=Code::secret("482109375516",20000);
    qInfo()<<"A guess takes"<<clock.elapsed()<<"ms";
    // Both computers must always agree, also with another version. Never change this.
    check(one.size()==64 && one==Code::secret("482109375516",20000),"The secret is not stable");
    check(one.toHex().left(32)=="54eaa39ab706d43a05cbcd6f13e17c0e","The secret of a known code changed");
    check(one!=Code::secret("482109375516",20001) && one!=Code::secret("482109375525",20000),"Secrets repeat");
}
struct Result {
    QString invitation;
    std::optional<CodeSearch::Problem> problem;
    bool done() const {return problem || !invitation.isEmpty();}
};
static void meet(RelayAccess relays,bool nearby) {
    CodeDesk desk(relays);
    CodeSearch search;Result result;
    QObject::connect(&search,&CodeSearch::found,&search,[&](QString text){result.invitation=text;});
    QObject::connect(&search,&CodeSearch::failed,&search,[&](CodeSearch::Problem p){result.problem=p;});
    const QString link="flux://auto/just-an-example";
    // The other person types at once, before the invitation is ready.
    if (nearby) until(1500,[]{return false;});
    QElapsedTimer clock;clock.start();
    search.start(desk.code(),relays);
    until(nearby?900:200,[]{return false;});
    check(!result.done(),"An answer came before there was one");
    desk.offer(link);
    check(until(20000,[&]{return result.done();}),"No answer at all");
    check(result.invitation==link,"The code did not lead to its invitation");
    qInfo()<<"Found after"<<clock.elapsed()<<"ms"<<(nearby?"on this network":"over the internet");
    // Once more: codes are not used up by the first try.
    result={};clock.restart();search.start(desk.code(),relays);
    check(until(20000,[&]{return result.done();}) && result.invitation==link,"The code worked only once");
    qInfo()<<"Found again after"<<clock.elapsed()<<"ms";
}
static void nobody() {
    CodeSearch search;Result result;
    QObject::connect(&search,&CodeSearch::found,&search,[&](QString text){result.invitation=text;});
    QObject::connect(&search,&CodeSearch::failed,&search,[&](CodeSearch::Problem p){result.problem=p;});
    search.start(Code::create(),RelayAccess::Disabled);
    check(until(8000,[&]{return result.done();}) && result.problem==CodeSearch::Problem::NoWay,"A code nobody shows was found");
    // Whoever gives up hears nothing more.
    result={};search.start(Code::create(),RelayAccess::Disabled);
    until(100,[]{return false;});search.cancel();
    until(1800,[]{return false;});
    check(!result.done(),"A canceled search still answered");
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxCodeCheck");
    try {
        const bool internet=app.arguments().contains("--internet");
        if (internet) {
            if (app.arguments().contains("--public-relays")) qputenv("FLUXDESK_PUBLIC_RELAYS","1");
            else check(qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL"),"--internet needs FLUXDESK_RELAY_URL or --public-relays");
            qputenv("FLUXDESK_RELAY_ONLY","1");
            meet(app.arguments().contains("--public-relays")?RelayAccess::Automatic:RelayAccess::Configured,false);
            qInfo()<<"Codes over the internet passed";
            return 0;
        }
        digits();secrets();
        bool adapter=false;
        for (const auto &ip:QNetworkInterface::allAddresses()) adapter=adapter || ip.isPrivateUse();
        if (adapter) meet(RelayAccess::Disabled,true);
        else qInfo()<<"SKIPPED: two sides on this network, which needs a private IPv4 address";
        nobody();
        qInfo()<<"Connection codes passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        return 1;
    }
}
