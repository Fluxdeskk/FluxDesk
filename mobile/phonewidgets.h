#pragma once
#include "design.h"
#include <QCheckBox>
#include <QFrame>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <functional>

class QAbstractScrollArea;
class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace flux {
// The parts that the screens of the phone app share.

// Once, before the first style sheet. The typeface is that of the desktop, and
// letters it lacks come from the phone. What has the focus gets a
// frame only for those who use a keyboard.
void preparePhone();
QFont phoneFont(int pixels,QFont::Weight weight=QFont::Normal);
// What only the phone app shows as a picture, on the same grid as ui::Icon.
enum class PhoneIcon { Computers, Teams, Settings, More, Trackpad, Finger, Enter, Phone, Write };
QPixmap phoneSymbol(PhoneIcon id,int size,QColor color);
// The colors at a place. Everything below a widget with `night` is dark.
const ui::Colors &colorsOf(const QWidget *widget);

QLabel *phoneText(const QString &name,const QString &text={},QWidget *parent=nullptr);
// Who makes FluxDesk, at the foot of a page.
QLabel *phoneMaker();
// The same on one line, which ends in dots where there is no room for all.
QLabel *phoneLine(const QString &name,const QString &text={});
// Primary is what a page is for, and there is one of it. Quiet has no frame.
enum class Weight { Primary, Soft, Quiet, Danger };
QPushButton *phoneButton(const QString &text,Weight weight=Weight::Soft,const QString &name={});
// A square button with only a picture, drawn anew in the colors of each theme.
using Drawing=std::function<QPixmap(const ui::Colors &)>;
QPushButton *roundButton(Drawing draw,const QString &spoken,const QString &name={});
// A finger scrolls it. What the finger started on lets go without a click.
void scrollByFinger(QAbstractScrollArea *area);
// A page that scrolls with a finger. On a wide screen it stays in the middle.
QScrollArea *phonePage(QWidget *content,int widest=620);
// A title with an arrow back, for pages behind another one.
QWidget *phoneHeader(const QString &title,QPushButton *&back);
// A page that opens comes in from the side it belongs to.
void slideIn(QWidget *page,int from);

// A line to press: a picture, a title, what it means below, and a value.
class Row : public QPushButton {
    Q_OBJECT
public:
    explicit Row(const QString &title,const QString &note={},QWidget *parent=nullptr);
    void setNote(const QString &text);
    void setValue(const QString &text);
    void setPicture(const QPixmap &picture); // Drawn in its own colors.
    void setSymbol(ui::Icon icon);
    void setOpens(bool on);                  // Another page follows.
    void setMark(bool on);                   // The one that was chosen.
    void setDanger(bool on);
    bool hasHeightForWidth() const override {return true;}
    int heightForWidth(int width) const override;
    QSize sizeHint() const override {return {240,heightForWidth(320)};}
    QSize minimumSizeHint() const override {return {120,heightForWidth(320)};}
protected:
    // Another kind of row can take its words from elsewhere.
    virtual QString titleText() const {return text();}
    virtual QString noteText() const {return about;}
    virtual QString valueText() const {return value;}
    void paintEvent(QPaintEvent *) override;
private:
    void describe();
    QString about,value;
    QPixmap picture;
    int symbol=-1;
    bool opens=false,marked=false,danger=false;
};
// The same with a switch at its end.
class Toggle final : public QCheckBox {
    Q_OBJECT
public:
    explicit Toggle(const QString &title,const QString &note={},QWidget *parent=nullptr);
    void setNote(const QString &text);
    bool hasHeightForWidth() const override {return true;}
    int heightForWidth(int width) const override;
    QSize sizeHint() const override {return {240,heightForWidth(320)};}
    QSize minimumSizeHint() const override {return {120,heightForWidth(320)};}
protected:
    bool hitButton(const QPoint &at) const override {return rect().contains(at);}
    void paintEvent(QPaintEvent *) override;
private:
    QString about;
    double knob=0;
};
// What lies on a page casts a short shadow below `face`.
void dropShadow(QPainter &p,const QRect &face);
// Rows that belong together, on one surface with a thin line between them.
class Group final : public QFrame {
    Q_OBJECT
public:
    explicit Group(QWidget *parent=nullptr);
    void add(QWidget *row);
    void add(QLayout *part); // Not a row of its own, so it has a margin.
    void clear();
    int count() const;
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QVBoxLayout *column;
};
// Two or three choices side by side, of which one is on.
class Segments final : public QFrame {
    Q_OBJECT
public:
    explicit Segments(const QStringList &names,int chosen=0,QWidget *parent=nullptr);
    int current() const;
    void choose(int index);
    QRadioButton *part(int index) const {return parts[index];}
signals:
    void chosen(int index);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QList<QRadioButton *> parts;
};
// Widgets one after the other, and on the next line where there is no room left.
class WrapRow final : public QLayout {
public:
    explicit WrapRow(int gap) {setSpacing(gap);}
    ~WrapRow() override {while (auto *item=takeAt(0)) delete item;}
    void addItem(QLayoutItem *item) override {items.append(item);}
    int count() const override {return int(items.size());}
    QLayoutItem *itemAt(int i) const override {return items.value(i);}
    QLayoutItem *takeAt(int i) override {return i>=0 && i<items.size()?items.takeAt(i):nullptr;}
    Qt::Orientations expandingDirections() const override {return {};}
    bool hasHeightForWidth() const override {return true;}
    int heightForWidth(int width) const override {return arrange({0,0,width,0},false);}
    QSize sizeHint() const override {return minimumSize();}
    QSize minimumSize() const override;
    void setGeometry(const QRect &area) override {QLayout::setGeometry(area);arrange(area,true);}
private:
    int arrange(const QRect &area,bool place) const; // Returns the height.
    QList<QLayoutItem *> items;
};
// One of several words to turn on and off, such as the tags in a list.
class Chip final : public QPushButton {
    Q_OBJECT
public:
    explicit Chip(const QString &text,QWidget *parent=nullptr);
    void setSymbol(ui::Icon icon) {symbol=int(icon);updateGeometry();}
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override {return {48,40};}
protected:
    void paintEvent(QPaintEvent *) override;
private:
    int symbol=-1;
};
// A field that looks for what is typed, with a button that empties it.
class Finder final : public QLineEdit {
    Q_OBJECT
public:
    explicit Finder(const QString &hint,QWidget *parent=nullptr);
protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    QPushButton *empty;
};
// The three places of the app, at the bottom where a thumb reaches them.
class NavBar final : public QFrame {
    Q_OBJECT
public:
    explicit NavBar(QWidget *parent=nullptr);
    void add(PhoneIcon full,ui::Icon icon,const QString &text,const QString &name);
    void select(int index);
    // At the side of a phone held sideways, which has little height to spare.
    void setRail(bool on);
signals:
    void chosen(int index);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    bool rail=false;
    class Item;
    QList<Item *> items;
};
}
