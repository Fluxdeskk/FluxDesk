// Anonymous usage statistics against a server on loopback, with settings in a
// temporary folder. Holds the exact contents of a report, so that nothing is
// added to it unnoticed. With --live <relay address> it sends one report that
// is marked as a test there and shows whether that accepted it.
#include "stats.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QTimer>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimeZone>
#include <cstdio>
#include <stdexcept>
using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
void pass(int ms) {QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
void wait(const std::function<bool()> &done,const char *why,int ms=5000) {
    for (QDeadlineTimer end(ms);!done() && !end.hasExpired();) pass(5);
    check(done(),why);
}
// Whether each report counted, in order.
std::shared_ptr<QList<bool>> watch(Stats &stats) {
    auto results=std::make_shared<QList<bool>>();
    QObject::connect(&stats,&Stats::settled,&stats,[results](bool counted){results->append(counted);});
    return results;
}
struct Request {QByteArray head;QJsonObject body;};
// Answers one request per connection.
class Server final : public QTcpServer {
public:
    QByteArray status="204 No Content",extra;
    bool silent=false;
    QList<Request> requests;
    Server() {
        connect(this,&QTcpServer::newConnection,this,[this]{
            while (auto *peer=nextPendingConnection()) {
                auto data=std::make_shared<QByteArray>();
                connect(peer,&QTcpSocket::disconnected,peer,&QObject::deleteLater);
                connect(peer,&QTcpSocket::readyRead,this,[this,peer,data]{
                    *data+=peer->readAll();
                    const auto end=data->indexOf("\r\n\r\n");
                    if (end<0) return;
                    const auto length=QRegularExpression("content-length: (\\d+)",QRegularExpression::CaseInsensitiveOption)
                        .match(QString::fromLatin1(data->left(end))).captured(1).toInt();
                    if (data->size()<end+4+length) return;
                    requests.append({data->left(end),QJsonDocument::fromJson(data->mid(end+4)).object()});
                    if (silent) return;
                    peer->write("HTTP/1.1 "+status+"\r\n"+(status.startsWith("204")?"":"Content-Length: 0\r\n")+"Connection: close\r\n"+extra+"\r\n");
                    peer->disconnectFromHost();
                });
            }
        });
        check(listen(QHostAddress::LocalHost),"no loopback server");
    }
    QUrl url() const {return QUrl(QString("http://127.0.0.1:%1/report").arg(serverPort()));}
};
QStringList names(const Request &request) {return request.body["events"].toVariant().toStringList();}
QByteArray header(const Request &request,const char *name) {
    for (const auto &line:request.head.split('\n')) {
        const auto at=line.indexOf(':');
        if (at>0 && !line.left(at).compare(name,Qt::CaseInsensitive)) return line.mid(at+1).trimmed();
    }
    return {};
}
int live(const QString &address) {
    const Stats::Service service{QUrl(address),true};
    QSettings().setValue("statistics/share",true);
    Stats stats(nullptr,service);
    const auto settled=watch(stats);
    QWidget window;window.show();window.activateWindow();
    stats.start(&window,[]{return true;},[]{return true;});
    for (QDeadlineTimer end(30000);settled->isEmpty() && !end.hasExpired();) pass(20);
    const bool counted=settled->value(0);
    std::puts(counted?"The service accepted a test report.":"The service did not accept a test report.");
    return counted?0:1;
}
}
int main(int argc,char **argv) {
    QTemporaryDir root;
    if (!root.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,root.path());
    QApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("StatsCheck");
    if (argc==3 && !qstrcmp(argv[1],"--live")) return live(QString::fromLatin1(argv[2]));
    try {
        check(QSettings().fileName().startsWith(root.path()),"not isolated");
        QWidget window;window.resize(300,200);
        const auto yes=[]{return true;};
        auto question=[&]{return window.findChild<QMessageBox *>("statisticsQuestion");};
        Server server;
        auto now=std::make_shared<QDateTime>(QDate(2026,12,22),QTime(9,0),QTimeZone::UTC);
        const Stats::Service service{server.url(),false,[now]{return *now;}};
        {
            // A build without an address has neither the question nor a report.
            Stats none(nullptr,{});
            check(!none.available(),"available without an address");
            window.show();window.activateWindow();
            none.start(&window,yes,yes);none.check();
            check(!question(),"asked without an address");
        }
        const auto built=Stats::Service::built();
        check(built.url.isEmpty() || (built.url.scheme()=="https" && built.url.path()=="/report"),"unexpected address");
        {
            Stats stats(nullptr,service);
            bool idle=false,permitted=false;
            stats.start(&window,[&]{return permitted;},[&]{return idle;});
            wait([&]{return window.isActiveWindow();},"no active window");
            stats.check();check(!question(),"asked while not permitted");
            permitted=true;stats.check();check(!question(),"asked while busy");
            idle=true;stats.check();
            auto *box=question();
            check(box && box->isVisible(),"not asked");
            check(box->defaultButton()==box->button(QMessageBox::No) && box->escapeButton()==box->button(QMessageBox::No),"consent by Enter or Escape");
            stats.check();
            check(window.findChildren<QMessageBox *>("statisticsQuestion").size()==1,"asked twice at once");
            check(!Stats::asked() && server.requests.isEmpty(),"reported before an answer");
            box->reject();
            wait([&]{return !question();},"question stayed");
            check(Stats::asked() && !Stats::on(),"closing the question agreed");
            stats.check();pass(100);
            check(!question() && server.requests.isEmpty(),"asked again or reported after No");
        }
        QSettings().remove("statistics");
        Stats stats(nullptr,service);
        const auto settled=watch(stats);
        bool permitted=true;
        stats.start(&window,[&]{return permitted;},yes);
        std::unique_ptr<QCheckBox> option(stats.option());
        check(!option->isChecked(),"on by default");
        window.activateWindow();wait([&]{return window.isActiveWindow();},"no active window");
        stats.check();check(question(),"not asked");
        question()->button(QMessageBox::Yes)->click();
        wait([&]{return settled->size()==1;},"no report");
        check(option->isChecked() && Stats::on() && settled->at(0),"answer not kept");
        // Exactly this and nothing else.
        const auto first=server.requests.at(0);
        check(names(first)==QStringList{"first_run","active_month","active_day"},"unexpected first events");
        check(first.head.startsWith("POST /report ") && header(first,"Content-Type")=="application/json" && header(first,"User-Agent")=="FluxDesk" &&
              header(first,"Cookie").isEmpty() && header(first,"App-Key").isEmpty(),"unexpected request");
        check(first.body.keys()==QStringList{"edition","events","processor","system","systemVersion","version"},"unexpected fields");
        // The forms packaging/stats-relay/worker.mjs takes. It refuses the whole report otherwise.
        const std::pair<const char *,const char *> forms[]={{"version","\\A\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\z"},{"edition","\\A(Full|Lite)\\z"},
            {"system","\\A(Windows|macOS|Linux)\\z"},{"systemVersion","\\A[A-Za-z0-9._ -]{1,60}\\z"},{"processor","\\A[a-z0-9_]{1,20}\\z"}};
        for (const auto &[name,form]:forms) check(QRegularExpression(form).match(first.body[name].toString()).hasMatch(),name);
        auto everything=(first.head+QJsonDocument(first.body).toJson()).toLower();
        for (const auto &secret:{QHostInfo::localHostName(),qEnvironmentVariable("USER"),qEnvironmentVariable("USERNAME"),QString::fromLatin1(QSysInfo::machineUniqueId())})
            check(secret.size()<4 || !everything.contains(secret.toLower().toUtf8()),"names this computer or person");
        // Once a day, also after a restart.
        stats.check();pass(100);
        check(server.requests.size()==1,"reported twice in a day");
        {
            Stats again(nullptr,service);again.start(&window,yes,yes);again.check();pass(100);
            check(server.requests.size()==1,"reported again after a restart");
        }
        // Offscreen, the focus does not return from the question by itself.
        window.activateWindow();wait([&]{return window.isActiveWindow();},"no active window");
        *now=now->addDays(1);stats.check();
        wait([&]{return settled->size()==2;},"no report on the next day");
        check(names(server.requests.at(1))==QStringList{"active_day"},"unexpected events on the next day");
        // A host in the tray counts for the month only.
        window.hide();
        *now=now->addMonths(1);stats.check();
        wait([&]{return settled->size()==3;},"no report in the next month");
        check(names(server.requests.at(2))==QStringList{"active_month"},"a waiting host counted as used");
        window.show();window.activateWindow();
        // Coming to the front reports the day by itself.
        wait([&]{return settled->size()==4;},"use not reported");
        check(names(server.requests.at(3))==QStringList{"active_day"},"unexpected events on use");
        // Neither a refusal, an error nor a redirect counts, and none is repeated at once.
        *now=now->addDays(1);
        server.status="400 Bad Request";
        stats.check();wait([&]{return settled->size()==5;},"no refused report");
        check(!settled->at(4),"a refusal counted");
        stats.check();pass(100);check(server.requests.size()==5,"repeated a refused report");
        server.status="307 Temporary Redirect";server.extra="Location: "+server.url().toString().toLatin1()+"/other\r\n";
        stats.choose(true);wait([&]{return settled->size()==6;},"no redirected report");
        check(!settled->at(5) && server.requests.size()==6,"followed a redirect");
        server.extra.clear();server.status="500 Internal Server Error";
        stats.choose(true);wait([&]{return settled->size()==7;},"no failed report");
        check(!settled->at(6),"a failure counted");
        stats.check();pass(100);check(server.requests.size()==7,"repeated a failed report");
        // Turning it off stops a report on its way.
        server.status="204 No Content";server.silent=true;
        stats.choose(true);wait([&]{return server.requests.size()==8;},"no report to stop");
        option->setChecked(false);
        check(!Stats::on(),"the option did not turn it off");
        *now=now->addDays(1);stats.check();pass(100);
        check(server.requests.size()==8 && settled->size()==7,"reported while off");
        server.silent=false;
        // Neither does it report without internet access.
        permitted=false;option->setChecked(true);pass(100);
        check(server.requests.size()==8,"reported while not permitted");
        permitted=true;stats.check();wait([&]{return settled->size()==8;},"no report once permitted");
        check(names(server.requests.at(8))==QStringList{"active_day"},"the first run counted twice");
        std::puts("Usage statistics passed.");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr,"Usage statistics: %s\n",e.what());
        return 1;
    }
}
