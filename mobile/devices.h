#pragma once
#include "circle.h"
#include <QHash>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>

class QLabel;
class QLineEdit;
class QVBoxLayout;

namespace flux {
class CodeDesk;
class CodeSearch;
class Row;
// Your other devices: which of them show the same list of computers, how to add
// one with a code, and how to take one out. One step at a time, as in the dialog
// of the desktop (src/circledialog.cpp). See src/circle.h.
class DevicesPage final : public QWidget {
    Q_OBJECT
public:
    struct Ways {
        std::function<RelayAccess()> relays; // As chosen in Settings.
        std::function<bool(std::function<void()>)> ask; // True if it asks about relays first. It goes on with the answer.
        std::function<bool()> watched; // Someone sees this phone from elsewhere, or uses it.
    };
    explicit DevicesPage(Circle *circle,Ways ways,QWidget *parent=nullptr);
    ~DevicesPage() override;
    // With what a code led to that someone typed for a session. The code can
    // come from anyone, so nothing happens before that person says so here.
    void offer(const QString &invitation);
    bool back(); // From a step to the devices. False if they are there already.
    // No code and no search goes on while nobody looks. `why` says so once someone does.
    void leave(const QString &why={});
    void pause(); // The same as another app is in front.
    // Another device is on its way in, or this one to another.
    bool busy() const {return step!=Step::List;}
signals:
    void closed();
    void busyChanged();
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    enum class Step {List,Code,Question,Agree,Searching,Waiting};
    void turn(Step next);
    void list();
    void refresh();     // Of the devices, only what changed.
    void say(const QString &text,bool trouble=false);
    void tell();
    void describe(const Circle::Member &device);
    void remove(const Circle::Member &device);
    void startCode();
    void startSearch(const QString &typed);
    void join(const QString &invitation);
    void endCode();
    QLabel *put(const char *name,const QString &text,int below=0);
    void putCancel(int above);
    const QPointer<Circle> circle;
    const Ways ways;
    Step step=Step::List;
    QVBoxLayout *body;
    QPointer<QLineEdit> code;
    QPointer<QLabel> news,problem; // At the top, and below the code that someone typed.
    QHash<QByteArray,std::pair<QString,QPointer<Row>>> rows;
    CodeDesk *desk=nullptr;
    CodeSearch *search=nullptr;
    QByteArray guest;
    QString guestName,offered,said;
    bool trouble=false; // What was said is about something that went wrong.
    QTimer expiry,clock;
};
}
