#include "stats.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#ifdef FLUX_MOBILE
#include "sheet.h"
#include <QVBoxLayout>
#endif
#include <QAbstractButton>
#include <QCheckBox>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QWindow>
#include <chrono>
#ifndef FLUX_STATS_URL
#define FLUX_STATS_URL ""
#endif
using namespace std::chrono_literals;
namespace flux {
namespace {
constexpr char choiceKey[]="statistics/share",firstKey[]="statistics/first",monthKey[]="statistics/month",dayKey[]="statistics/day";
#ifdef FLUX_LITE
constexpr char edition[]="Lite";
#else
constexpr char edition[]="Full";
#endif
QString system() {
#if defined(Q_OS_WIN)
    return "Windows";
#elif defined(Q_OS_ANDROID)
    return "Android";
#elif defined(Q_OS_MACOS)
    return "macOS";
#else
    return "Linux";
#endif
}
QString systemVersion() {
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    auto version=QSysInfo::productType()+" "+QSysInfo::productVersion();
#else
    auto version=QSysInfo::productVersion();
#endif
    // The relay refuses a report with anything else.
    static const QRegularExpression other("[^A-Za-z0-9._ -]");
    version=version.replace(other,"-").left(60);
    return version.isEmpty()?QStringLiteral("unknown"):version;
}
}
Stats::Service Stats::Service::built() {
    Service result;
    const auto address=QStringLiteral(FLUX_STATS_URL);
    // Someone else's product does not report to this project.
    if (brand::branded || !address.startsWith("https://")) return result;
    result.url=QUrl(address);
#ifndef QT_NO_DEBUG
    result.debug=true;
#endif
    return result;
}
Stats::Stats(QObject *parent,Service from) : QObject(parent),service(std::move(from)) {
    // A computer that stays on begins new days and months without a launch.
    tick.setInterval(1h);tick.setTimerType(Qt::VeryCoarseTimer);
    connect(&tick,&QTimer::timeout,this,&Stats::check);
}
Stats::~Stats() {cancel();}
bool Stats::asked() {return QSettings().contains(choiceKey);}
bool Stats::on() {return QSettings().value(choiceKey,false).toBool();}
void Stats::choose(bool on) {
    QSettings().setValue(choiceKey,on);
    qCInfo(lcApp)<<"Anonymous usage statistics turned"<<(on?"on.":"off.");
    // Turning it off also stops a report on its way.
    cancel();
    pause=QDeadlineTimer();
    emit chosen(on);
    if (on) check();
}
QCheckBox *Stats::option() {
    auto *box=new QCheckBox(tr("Share anonymous usage statistics"));
    box->setObjectName("shareStatistics");
    box->setToolTip(tr("Sent on days you use %1 and once a month: its version and edition, your system and its version, and the processor type.").arg(QString::fromUtf8(brand::name))+"\n"+
                    tr("Never names, device IDs or anything about your sessions."));
    box->setChecked(on());
    connect(box,&QCheckBox::toggled,this,&Stats::choose);
    connect(this,&Stats::chosen,box,[box](bool on){QSignalBlocker quiet(box);box->setChecked(on);});
    return box;
}
void Stats::start(QWidget *in,std::function<bool()> allowed,std::function<bool()> unoccupied) {
    if (!available() || permitted) return;
    window=in;permitted=std::move(allowed);idle=std::move(unoccupied);
    // Starting comes first.
    QTimer::singleShot(1500,this,[this]{
        connect(qApp,&QGuiApplication::focusWindowChanged,this,[this](QWindow *focus){
            // After the change is complete, as this can open a window.
            if (focus) QMetaObject::invokeMethod(this,&Stats::check,Qt::QueuedConnection);
        });
        tick.start();
        check();
    });
}
void Stats::check() {
    if (!available() || !permitted || !permitted()) return;
    if (asked()) report();
    else if (!question && window && window->isActiveWindow() && !window->isMinimized() && idle()) ask();
}
#ifdef FLUX_MOBILE
// Only a deliberate choice turns it on. Back, a swipe and a tap beside it do not.
void Stats::ask() {
    const auto product=QString::fromUtf8(brand::name);
    auto *sheet=new Sheet(window,tr("Share anonymous usage statistics?"),
        tr("This shows the %1 developers how many people use it.").arg(product)+" "+
        tr("Sent on days you use it and once a month: the version and edition of %1, your system and its version, and the processor type.").arg(product)+"\n\n"+
        tr("Never sent: names, device IDs or anything about your sessions. Your country is added from your IP address. The address itself is not stored or passed on.")+"\n\n"+
        tr("You can change this under Settings."));
    question=sheet;sheet->setObjectName("statisticsQuestion");
    auto *row=new QWidget;auto *v=new QVBoxLayout(row);v->setContentsMargins(16,10,16,4);v->setSpacing(10);
    auto *yes=phoneButton(tr("Share statistics"),Weight::Primary,"statisticsYes"),*no=phoneButton(tr("No thanks"),Weight::Soft,"statisticsNo");
    v->addWidget(yes);v->addWidget(no);sheet->add(row);
    connect(yes,&QPushButton::clicked,this,[this]{choose(true);});
    connect(yes,&QPushButton::clicked,sheet,&Sheet::close);connect(no,&QPushButton::clicked,sheet,&Sheet::close);
    connect(sheet,&Sheet::closed,this,[this]{if (!asked()) choose(false);});
    sheet->open();
}
#else
void Stats::ask() {
    const auto product=QString::fromUtf8(brand::name);
    auto *box=new QMessageBox(QMessageBox::Question,product,tr("Share anonymous usage statistics?"),QMessageBox::Yes|QMessageBox::No,window);
    question=box;
    box->setObjectName("statisticsQuestion");box->setAttribute(Qt::WA_DeleteOnClose);
    box->setInformativeText(tr("This shows the %1 developers how many people use it.").arg(product)+"\n\n"+
        tr("Sent on days you use it and once a month: the version and edition of %1, your system and its version, and the processor type.").arg(product)+"\n\n"+
        tr("Never sent: names, device IDs or anything about your sessions. Your country is added from your IP address. The address itself is not stored or passed on.")+"\n\n"+
        tr("You can change this under Settings."));
    // Only a deliberate choice turns it on. Enter, Escape and closing do not.
    box->button(QMessageBox::Yes)->setText(tr("Share statistics"));
    box->button(QMessageBox::No)->setText(tr("No thanks"));
    box->setDefaultButton(QMessageBox::No);box->setEscapeButton(QMessageBox::No);
    connect(box,&QDialog::finished,this,[this](int result){choose(result==QMessageBox::Yes);});
    box->open();
}
#endif
void Stats::report() {
    if (!on() || reply || !pause.hasExpired()) return;
    const auto now=service.now().toUTC();
    const auto day=now.date().toString(Qt::ISODate),month=day.left(7);
    QSettings prefs;
    QList<std::pair<const char *,QVariant>> marks;
    QStringList names;
    auto due=[&](const char *event,const char *key,const QVariant &value) {
        if (prefs.value(key).toString()==value.toString()) return;
        names<<event;marks.append({key,value});
    };
    due("first_run",firstKey,true);
    due("active_month",monthKey,month);
    // A host that only waits in the tray counts for the month, not as someone using the app.
    if (const auto *focus=QGuiApplication::focusWindow();focus && focus->isVisible()) due("active_day",dayKey,day);
    if (names.isEmpty()) return;
    QJsonObject body{{"events",QJsonArray::fromStringList(names)},{"version",QStringLiteral(FLUX_VERSION)},{"edition",edition},
                     {"system",system()},{"systemVersion",systemVersion()},{"processor",QSysInfo::currentCpuArchitecture()}};
    if (service.debug) body["debug"]=true;
    QNetworkRequest request(service.url);
    request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    request.setHeader(QNetworkRequest::UserAgentHeader,"FluxDesk");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
    request.setTransferTimeout(20000);
    auto *sent=network.post(request,QJsonDocument(body).toJson(QJsonDocument::Compact));
    reply=sent;
    connect(sent,&QNetworkReply::readyRead,this,[sent]{if (sent->bytesAvailable()>65536) sent->abort();});
    connect(sent,&QNetworkReply::finished,this,[this,sent,marks,names]{
        reply=nullptr;sent->deleteLater();
        const int status=sent->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool counted=sent->error()==QNetworkReply::NoError && status==204;
        const bool refused=status>=200 && status<500 && status!=204 && status!=408 && status!=429;
        if (counted) {
            QSettings prefs;
            for (const auto &[key,value]:marks) prefs.setValue(key,value);
            qCInfo(lcApp).noquote()<<"Anonymous usage statistics sent:"<<names.join(", ");
        } else {
            // Nothing is kept for later. The next report says what is due then.
            pause.setRemainingTime(refused?24h:55min);
            qCInfo(lcApp).noquote()<<"Anonymous usage statistics not sent,"<<(refused?"refused by the service.":"the service was not reached.")
                                   <<"HTTP"<<status;
        }
        emit settled(counted);
        // Someone may have come to a window meanwhile. Ends once nothing is due.
        if (counted) check();
    });
}
void Stats::cancel() {
    if (!reply) return;
    auto *sent=reply.data();reply=nullptr;
    sent->disconnect(this);sent->abort();sent->deleteLater();
}
}
