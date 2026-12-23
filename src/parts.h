#pragma once
#include "design.h"
#include "model.h"
#include "presence.h"
#include <QBoxLayout>
#include <QButtonGroup>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <functional>

// Small widgets that the pages of the main window share.
namespace flux::parts {
using ui::Icon;
using ui::Tone;
// The id is a name in theme.qss. Longer texts wrap.
QLabel *label(const QString &text,const QString &id={});
class Symbol final : public QLabel {
public:
    Symbol(Icon id,int size,Tone color);
    void setGlyph(Icon id,Tone color=Tone::Accent);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QIcon glyph;
    int pixels;
};
Symbol *icon(Icon id,int size,Tone color=Tone::Muted);
Symbol *tile(Icon id,int side=40,int size=21); // An icon on a tinted square.
// One line that ends in dots where the room ends. The tooltip has it all.
class Elided final : public QLabel {
public:
    explicit Elided(const QString &text,const QString &id={});
    void say(const QString &text);
    QSize minimumSizeHint() const override {return {0,QLabel::minimumSizeHint().height()};}
protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
private:
    void cut();
    QString full;
};
// Who makes the app, in one quiet line. With the name of the app where that is not nearby.
Elided *maker(bool named=false);
QPushButton *button(const QString &text,const QString &id={});
void mark(QLabel *step,Icon icon); // A sign instead of its number.
QPushButton *action(const QString &text,Icon id,const QString &style="link",Tone color=Tone::Accent);
QPushButton *primary(const QString &text); // With an arrow.
QFrame *frame(const QString &name="panel");
QFrame *line(bool vertical=false);
QVBoxLayout *column(QWidget *parent=nullptr,int margin=0,int gap=0);
QHBoxLayout *horizontal(QWidget *parent=nullptr,int gap=10);
QHBoxLayout *row(QVBoxLayout *parent,int gap=10);
void repolish(QWidget *w);
void setFlag(QWidget *w,const char *key,bool value);
// Side by side where there is room, and on the next line where not.
class Wrap final : public QLayout {
public:
    explicit Wrap(int gap=8) {setContentsMargins(0,0,0,0);setSpacing(gap);}
    ~Wrap() override {while (auto *item=takeAt(0)) delete item;}
    void addItem(QLayoutItem *item) override {items.append(item);}
    void insertWidget(int at,QWidget *widget) {addChildWidget(widget);items.insert(at,new QWidgetItem(widget));invalidate();}
    int count() const override {return int(items.size());}
    QLayoutItem *itemAt(int i) const override {return items.value(i);}
    QLayoutItem *takeAt(int i) override {return i>=0 && i<items.size()?items.takeAt(i):nullptr;}
    Qt::Orientations expandingDirections() const override {return {};}
    bool hasHeightForWidth() const override {return true;}
    int heightForWidth(int width) const override {return arrange({0,0,width,0},false);}
    QSize sizeHint() const override;
    QSize minimumSize() const override;
    void setGeometry(const QRect &area) override {QLayout::setGeometry(area);arrange(area,true);}
private:
    int arrange(const QRect &area,bool place) const; // Returns the height.
    QList<QLayoutItem *> items;
};
// Columns beside each other where they fit, or one below the other. Says which.
bool fold(QBoxLayout *columns,int room);
// A title with an option beside it, and a line below.
void leading(QVBoxLayout *root,const QString &title,const QString &hint,QWidget *option=nullptr);
// A field below its name.
QVBoxLayout *setting(QVBoxLayout *parent,const QString &title,QWidget *field);
// A name and what it does on the left, the control on the right, or below
// where the words would have too little room.
class Option final : public QWidget {
public:
    Option(const QString &title,const QString &hint,QWidget *control);
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    QBoxLayout *box;
    QWidget *control;
};
inline QWidget *option(const QString &title,const QString &hint,QWidget *control) {return new Option(title,hint,control);}
// Everything inside can be reached in a small window or with large text.
QWidget *scrolling(QWidget *content);
// Around a page, so that nothing cuts off its shadow.
QWidget *roomy(QWidget *page,QList<QLayout *> &rooms);
// What people care about, for Motion, Studio, Lossless and Weave.
QStringList modeTitles();
// Green if a saved computer is there, muted if not or while we look.
QColor statusColor(Presence::State state);
class StatusDot final : public QWidget {
public:
    StatusDot();
    void show(Presence::State state);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    Presence::State state=Presence::Checking;
};
// Two or more choices side by side, of which one is on.
class Segments final : public QFrame {
public:
    Segments(const QString &name,const QStringList &choices,const QStringList &hints={});
    int current() const {return group->checkedId();}
    void setCurrent(int index);
    QButtonGroup *const group;
};
class Indicator final : public QLabel {
public:
    Indicator(const QString &name,int size,int tick);
    void setChecked(bool checked);
protected:
    void changeEvent(QEvent *event) override;
private:
    void refreshTick();
    int pixels;
};
}
