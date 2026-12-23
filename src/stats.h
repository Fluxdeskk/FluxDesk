#pragma once
#include <QDateTime>
#include <QDeadlineTimer>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <functional>
class QCheckBox;
class QNetworkReply;
class QWidget;
// Anonymous usage statistics. They go to the project's relay, which passes them
// to Aptabase and alone has the key for it (packaging/stats-relay). Only a build
// with the relay's address (-DFLUX_STATS_URL) can count, and only after the
// person here agreed. At most
// three events exist: first_run once, active_month in a month in which the app
// ran, and active_day on a day someone used one of its windows. What was
// reported is remembered here, so no event carries anything that tells devices
// apart. guides/desktop.md lists what they contain. Keep it in step.
namespace flux {
class Stats final : public QObject {
    Q_OBJECT
public:
    struct Service {
        QUrl url; // Empty: this build has no statistics.
        bool debug=false; // Aptabase keeps these apart from real use.
        std::function<QDateTime()> now=[]{return QDateTime::currentDateTimeUtc();};
        static Service built(); // From FLUX_STATS_URL. Never in a branded build.
    };
    explicit Stats(QObject *parent=nullptr,Service service=Service::built());
    ~Stats() override;
    bool available() const {return !service.url.isEmpty();}
    static bool asked();
    static bool on();
    void choose(bool on); // The person's answer, from the question or Settings.
    QCheckBox *option();
    // Counts from now on while `permitted`. Asks once, in `window`, when it is in front and `idle`.
    void start(QWidget *window,std::function<bool()> permitted,std::function<bool()> idle);
    void check(); // Asks or reports when something is due. Does nothing otherwise.
signals:
    void chosen(bool on);
    void settled(bool counted); // A report ended.
private:
    void ask();
    void report();
    void cancel();
    const Service service;
    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    QPointer<QWidget> window,question;
    std::function<bool()> permitted,idle;
    QTimer tick;
    QDeadlineTimer pause; // No report before it ends, after one that failed.
};
}
