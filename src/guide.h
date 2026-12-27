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
void request(Part part); // The system's own question, and the page of its settings.
// After Screen Recording is allowed, macOS may want to reopen the app. The
// next start then knows what the person was about to do.
void remember(bool control);
bool resumes(); // Once.
}
// Leads through what is missing and notices by itself when it is there.
class AccessGuide final : public QDialog {
    Q_OBJECT
public:
    AccessGuide(bool control,QWidget *parent);
    // What the person got to: everything, or watching only if they chose that.
    bool watchOnly() const {return less;}
    static bool needed(bool control);
    static inline bool skip=false; // Tests show made-up displays, which need nothing of the system.
private:
    struct Row {SystemAccess::Part part;QLabel *step,*state;QPushButton *open;};
    void refresh();
    QList<Row> rows;
    QPushButton *done,*lesser=nullptr;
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
