#pragma once
#include "hosting.h"
#include "phonewidgets.h"

class QStackedWidget;

namespace flux {
class Digits;
// The page where this phone is shared: what the next person may do, the code
// for them, the digits to compare, and who is here.
class SharePage final : public QWidget {
    Q_OBJECT
public:
    explicit SharePage(Hosting *hosting,QWidget *parent=nullptr);
    // What stands for all of it on the first page.
    static QString summary(const Hosting &hosting);
    // So long it takes at most until Android shows this page as black to those
    // who watch. Until then it has no code on it, and no digits.
    static constexpr int coverMs=300;
signals:
    void closed();
    void started();     // Show the code. The app may have to ask something first.
protected:
    void showEvent(QShowEvent *) override {refresh();}
    void hideEvent(QHideEvent *) override {covered=false;cover.stop();}
private:
    void refresh();
    void count();
    void settleTerms();
    void offer(Link *guest);
    void explainControl();
    void devices();
    QString describe() const;
    Hosting *const hosting;
    QLabel *title,*text,*note,*left,*digitsNote;
    QWidget *choices,*codePart,*askPart,*sharePart,*allowedPart;
    Toggle *control,*sound,*clipboard,*files,*again;
    QLabel *bigCode;
    Digits *digits;
    QPushButton *show,*copy,*send,*cancel,*yes,*no,*another,*stop;
    Group *people,*allowed;
    QTimer clock,cover,settled;
    void put(Toggle *toggle,bool on); // As if nobody had tapped it.
    bool putting=false,covered=false;
};
}
