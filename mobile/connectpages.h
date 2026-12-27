#pragma once
#include "phonewidgets.h"

class QPlainTextEdit;

namespace flux {
class ScreenView;
// Where an invitation goes in, with what to do on the other computer first.
class JoinPage final : public QWidget {
    Q_OBJECT
public:
    explicit JoinPage(QWidget *parent=nullptr);
    QString text() const;
    void setText(const QString &text);
    // Why this one does not work, below the field. `calm` for what it takes, which is no mistake.
    void explain(const QString &title,const QString &text,bool calm=false);
signals:
    void join(QString invitation);
    void closed();
protected:
    bool eventFilter(QObject *object,QEvent *event) override;
private:
    void settle();
    void shape();
    QPlainTextEdit *field;
    QPushButton *paste,*go,*clear;
    QLabel *problem,*reason;
};
// The digits that both people compare, each in a place of its own.
class Digits final : public QWidget {
public:
    explicit Digits(QWidget *parent=nullptr);
    void setText(const QString &text);
    QSize sizeHint() const override;
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QString shown;
};
// One connection on its way: to whom, how far it is, and why it failed.
class ProgressPage final : public QWidget {
    Q_OBJECT
public:
    explicit ProgressPage(QWidget *parent=nullptr);
    void aim(const QImage &screen);
    void tell(const QString &title,const QString &text,const QString &digits,const QString &stop);
    // Over. `again` is what a person can do now, if anything.
    void fail(const QString &title,const QString &text,const QString &again);
    QString title() const;
signals:
    void cancelled();
    void again();
    void closed();
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    class Track;
    QWidget *stage; // Around the screen.
    ScreenView *screen;
    Track *track;
    QLabel *state,*detail;
    Digits *digits;
    QPushButton *cancel,*retry,*close;
};
}
