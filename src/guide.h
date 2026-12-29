#pragma once
#include "model.h"
#include <QDialog>
#include <atomic>
#include <functional>
#include <memory>
class QLabel;
class QPushButton;
class QTimer;

namespace flux {
// What the system must allow once before this computer can be shared. Only
// macOS asks. Everywhere else nothing is missing.
namespace SystemAccess {
enum Part { Screen, Control };
bool allowed(Part part);
// What the person has in front of them once request() is through: the page of
// the settings, a question of macOS that has a button for that page, or nothing,
// as it is allowed already and only counts once the app is opened again.
enum class Step { Page, Question, Reopen };
// Asks the system. That takes a moment, and what comes of it goes to done.
void request(Part part,QObject *context,std::function<void(Step)> done);
// Whether Screen Recording counts for an app that opens now. This one may hear of it only then.
void counts(QObject *context,std::function<void(bool)> done);
// What such a new process does: the exit code for main(), or -1 if this is not one.
int answer(int argc,char **argv);
// macOS refuses to quit an app that waits for an answer in a window. This one must not
// be in the way, as macOS itself offers to quit and reopen the app meanwhile.
void letQuit(QWidget *dialog);
// After Screen Recording is allowed, macOS may want to reopen the app. The
// next start then knows what the person was about to do.
void remember(bool control);
bool resumes(); // Once.
bool reopening(); // Someone is on the way from the settings back to the app.
}
// Leads through what is missing and notices by itself when it is there.
class AccessGuide final : public QDialog {
    Q_OBJECT
public:
    AccessGuide(bool control,QWidget *parent);
    // What the person got to: everything, or watching only if they chose that.
    bool watchOnly() const {return less;}
    static bool needed(bool control);
    void showHints() {for (int i=0;i<rows.size();++i) tell(i,rows[i].part==SystemAccess::Screen?SystemAccess::Step::Question:SystemAccess::Step::Page);} // For tests.
    static inline bool skip=false; // Tests show made-up displays, which need nothing of the system.
protected:
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *object,QEvent *event) override;
private:
    struct Row {SystemAccess::Part part;QLabel *step,*state,*hint;QPushButton *open;QString why;};
    void refresh();
    void ask(int row);
    void tell(int row,SystemAccess::Step step);
    QList<Row> rows;
    bool control,quits=false,reopens=false,asked=false;
    QPushButton *done,*lesser=nullptr;
    QWidget *missing; // The app as a file, for a list that does not have it.
    QTimer *watch;
    bool less=false;
};
// "Is my connection ready?" in plain words, with what to do if it is not.
class ConnectionCheck final : public QDialog {
    Q_OBJECT
public:
    ConnectionCheck(RelayAccess relays,bool sharing,QWidget *parent);
    ~ConnectionCheck() override;
    struct Result {
        bool network=false,reachable=false,direct=false,captive=false,asked=true;
        int trip=0; // Milliseconds to the nearest connection service.
    };
    // The conclusion for each result.
    static QString summary(const Result &result);
signals:
    void finishedChecking();
private:
    void run();
    void conclude(const Result &result);
    RelayAccess relays;
    bool sharing;
    std::shared_ptr<std::atomic<quint8>> stop;
    QLabel *headline,*advice;
    QWidget *busy;
    QPushButton *again;
    struct Line {QLabel *mark,*text,*note;};
    QList<Line> lines;
};
}
