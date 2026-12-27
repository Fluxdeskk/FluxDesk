#pragma once
#include "lastseen.h"
#include "marks.h"
#include "phonewidgets.h"
#include "presence.h"
#include <QPointer>
#include <QSet>
#include <QTimer>

class QBoxLayout;

namespace flux {
// The screen of a computer as it was last seen, or the mark until then.
class ScreenView final : public QWidget {
    Q_OBJECT
public:
    explicit ScreenView(QWidget *parent=nullptr);
    void show(const QImage &picture);
    void setDim(bool on); // Out of reach right now.
protected:
    void paintEvent(QPaintEvent *) override;
private:
    bool dim=false;
    QImage picture;
    QPixmap drawn;
    bool drawnDim=false;
};
// One saved computer. A tap connects, and the dots show the rest. The one that
// was used last is large, with its screen across the page.
class ComputerCard final : public QPushButton {
    Q_OBJECT
public:
    ComputerCard(const Saved::Device &device,const Mark &mark,bool large,QWidget *parent=nullptr);
    void setState(Presence::State state);
    void tellUse(); // Its system and when it was used, which goes on without the card.
    // All the rest that it shows, to know whether a card is still right.
    static QString looks(const Saved::Device &device,const Mark &mark,bool large);
    const Saved::Device device;
    const QByteArray key;
    QSize sizeHint() const override {return {300,high(width())};}
    QSize minimumSizeHint() const override {return {200,high(width())};}
signals:
    void moreRequested();
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
private:
    int high(int width) const; // A screen as wide as the card, and the words below it.
    const Mark mark;
    const bool large;
    ScreenView *screen;
    QLabel *about,*rest;
    QTimer hold;
    bool held=false;
};
// The computers of this person: the one that was used last across the page, and
// the others below it by group, the favorites first in each. Once there are
// many, a search and the tags to choose from show above them. While someone
// uses those, everything that matches has a small card.
class ComputerList final : public QWidget {
    Q_OBJECT
public:
    explicit ComputerList(QWidget *parent=nullptr);
    void setComputers(const QList<Saved::Device> &devices);
    void showStates(const std::function<Presence::State(const Saved::Device &)> &state);
    // Beside each other where there is room. The large one is then at most this wide.
    void setBeside(bool on,int widest);
    void redraw(); // Pictures keep the colors they were drawn with.
    void clearSearch();
    static constexpr int few=6,someTags=4; // These are found at a glance.
signals:
    void chosen(flux::Saved::Device device);
    void moreRequested(flux::Saved::Device device);
private:
    void offerTags();
    void arrange();
    bool wanted(const Saved::Device &device,const Mark &mark) const;
    ComputerCard *card(const Saved::Device &device,bool large,QMultiHash<QString,ComputerCard *> &before);
    Mark markOf(const Saved::Device &device) const {return marks.value(Mark::id(device.key));}
    QList<Saved::Device> devices;
    QHash<QByteArray,Mark> marks;
    std::function<Presence::State(const Saved::Device &)> states;
    Finder *search;
    QWidget *tagPart;
    QStringList tags;
    QSet<QString> picked; // Tags someone chose, and an empty one for the favorites.
    int restTags=0;       // Those without a button of their own.
    bool everyTag=false;
    QBoxLayout *split;
    QPointer<ComputerCard> front;
    QWidget *others=nullptr;
    QLabel *nothing;
    QList<ComputerCard *> cards;
    QString shown; // What is there. It stays as it is while that is still right.
    QTimer later;
    bool beside=false;
    int widest=QWIDGETSIZE_MAX;
};
// Before the first connection: what to do on the other computer.
class Welcome final : public QWidget {
    Q_OBJECT
public:
    explicit Welcome(QWidget *parent=nullptr);
signals:
    void started();
    void downloadRequested();
};
// A phone in front of a computer, both with the mark on their screens.
class Pair final : public QWidget {
public:
    explicit Pair(QWidget *parent=nullptr);
    QSize sizeHint() const override {return {260,168};}
protected:
    void paintEvent(QPaintEvent *) override;
};
}
