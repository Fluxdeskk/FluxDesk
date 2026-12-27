#pragma once
#include "lastseen.h"
#include "phonewidgets.h"
#include "presence.h"
#include <QTimer>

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
    ComputerCard(const Saved::Device &device,bool large,QWidget *parent=nullptr);
    void setState(Presence::State state);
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
    const bool large;
    ScreenView *screen;
    QLabel *about,*rest;
    QTimer hold;
    bool held=false;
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
