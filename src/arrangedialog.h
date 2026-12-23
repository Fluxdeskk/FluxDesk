#pragma once
#include "arrange.h"
#include <QDialog>

class QLabel;
class QPushButton;
namespace flux {
// The displays of the other computer as rectangles that can be dragged, with
// the mouse, a finger or the arrow keys.
class ArrangeBoard final : public QWidget {
    Q_OBJECT
public:
    struct Tile {QString number,name,detail;QRect area;};
    explicit ArrangeBoard(QWidget *parent=nullptr);
    void show(const QVector<Tile> &tiles);
    // Positions with the main display at 0,0, in the order of the tiles.
    QVector<QPoint> places() const;
    bool changed() const {return places()!=before;}
    int selected() const {return current;}
    int main() const {return first;}
    void makeMain(int tile);
    // Where a tile is drawn now, for tests and for the pointer.
    QRect tileRect(int tile) const;
    QSize sizeHint() const override {return {560,300};}
    QSize minimumSizeHint() const override {return {280,180};}
signals:
    void edited();
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override {fit();}
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool focusNextPrevChild(bool next) override;
private:
    void fit();
    void select(int tile);
    void settle();
    void describe();
    QVector<Tile> tiles;
    QVector<QPoint> before;
    int current=0,first=0;
    double scale=.1;
    QPointF origin;
    bool dragging=false;
    QPointF grip;      // Where the tile is held, on the other computer's desktop.
};
class ArrangeDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ArrangeDialog(QWidget *parent);
    // What the host said last. Replaces what was not applied yet.
    void setLayout(int serial,const QVector<ArrangeBoard::Tile> &tiles);
    // A HostWire::Answer to apply().
    void answered(int answer);
signals:
    void apply(int serial,QVector<QPoint> places);
private:
    void refresh();
    ArrangeBoard *board;
    QLabel *note;
    QPushButton *main,*save;
    QTimer *patience;  // For the answer to the last apply().
    int serial=0;
    bool waiting=false,filled=false;
};
}
