#pragma once
#include <QIcon>
#include <QColor>
#include <QComboBox>
#include <QCheckBox>
#include <QFont>
class QAbstractButton;

namespace flux {
void styleApp();
QIcon mark();
namespace ui {
// The window (canvas), what lies on it (surface), what is pressed into that
// (well, field) and what stands out of it (raised, with a lower edge). Window
// and cards get darker from their top down. What is chosen has a deep fill
// (tint) with light text. The side bar is dark in every theme.
struct Colors {
    QColor canvasTop, canvas, top, surface, field, raised, well, rollover, selected, border, outline, edge, grid;
    QColor ink, text, muted, faint, disabled, onAccent, onTint;
    QColor accent, tint, picked, primary, hover, pressed, primaryEdge, green, warning, red, dangerTint;
    QColor side, sideText, sideMuted, sideLine, sideHover, sideTint, sideAccent;
    QColor command, shortcutFill, shortcutEdge, scroll, scrollActive;
};
const Colors &colors();
bool darkMode();
void setDarkMode(bool dark);
// The theme of the system, now and when it changes, until someone picks one.
bool followsSystem();
void followSystem();
// Stronger lines and text. As in the system's own settings until chosen here.
bool highContrast();
void setHighContrast(bool on);
bool systemWantsContrast(); // macui.mm on a Mac.
void frameWindow(QWidget *window); // Square, with a title bar like the side bar. macui.mm on a Mac.
// Text in percent of its normal size, from 100 to 150. Applies at once.
int textSize();
void setTextSize(int percent);
// A length that grows with the text. fix() keeps a widget at such a size when
// the text changes later. A side of 0 stays free.
int dp(double pixels);
void fix(QWidget *widget,int width,int height);
// As tall as its text needs at this width, in any language and text size, within the screen.
void fitHeight(QWidget *window,int least=0);
void fixIcon(QAbstractButton *button,int size,int width=0); // Wider for room beside it.
QFont font(int pixels,QFont::Weight weight=QFont::Normal);
// For a tooltip with text from elsewhere, such as a name another computer sent.
// Qt takes some of that for HTML, and would even load the pictures in it.
QString plainTip(const QString &text);
// Every letter has the same width: keys, commands and the terminal.
QFont monoFont(int pixels=0,QFont::Weight weight=QFont::Normal);
// The same font with figures of one width, so that codes do not jump.
QFont figures(QFont font);
// The shadow below a widget. Cards and buttons in theme.qss have theirs without
// asking. Over the picture of a session it needs a widget of its own (Overlay).
enum class Depth { Control, Key, Card, Overlay };
void lift(QWidget *widget,Depth depth);
// Room a card needs around it so that nothing cuts off its shadow.
constexpr int shadowRoom=24;
// First thing in the destructor of a window with questions of its own. A dialog
// of the system that is still open reports when it goes, and that would reach a
// window without most of its parts.
void silenceDialogs(QWidget *window);
// Deletes a part of a window. A question that somebody still has to answer
// waits in a loop of its own, inside the code that asked it, and that may
// belong to this part. Then it is only hidden, and goes after the answer.
void discard(QWidget *part);
// Tells people who use a screen reader what changed.
void announce(QWidget *where,const QString &text);
#ifdef FLUX_MOBILE
// What lies on the picture of a session is dark in every theme.
const Colors &nightColors();
#endif
enum class Tone { Muted, Accent, Positive, Danger, OnAccent, OnTint, OnArtwork, Side, Disabled };
enum class Icon { Monitor, Connect, Share, Settings, Help, Shield, Link, Clipboard, Arrow, ArrowUpRight,
    Refresh, Audio, Mouse, MonitorPair, Motion, Weave, Studio, Lossless, Check, Close, Fit, Full, Stats,
    Exit, Globe, Down, Copy, Minus, Plus, Clock, Keyboard, Lock, Muted, Alert, Reset, Window, Pan, Eye, Hide, Microphone,
    Sun, Moon, History, Recordings, Search, User, Users, Chevron, Inbox, Folder, Gamepad, Terminal, File, ArrowUp,
    Home, More, Key, Wifi, Accessibility, Sliders, Trash, Pencil, Bolt, Phone, Hand, Camera, Code,
    Star, Starred, Tag };
QIcon glyph(Icon id,Tone normal=Tone::Muted,Tone active=Tone::OnTint);
QIcon trailing(Icon id,Tone tone); // Behind the text, with room before it.
QPixmap symbol(Icon id,int size,QColor color);
// The mark and the name, for something dark or light behind it.
QPixmap logo(int height,bool onDark); // All white in the dark theme, which has no color.
inline QPixmap logo(int height) {return logo(height,darkMode());}
QImage artwork();
class Combo final : public QComboBox {
public:
    explicit Combo(QWidget *parent=nullptr);
protected:
    void paintEvent(QPaintEvent *) override;
    void wheelEvent(QWheelEvent *) override;
};
class Switch final : public QCheckBox {
public:
    explicit Switch(const QString &name);
    QSize sizeHint() const override {return {text().isEmpty()?dp(44):fontMetrics().horizontalAdvance(text())+dp(58),dp(30)};}
    QSize minimumSizeHint() const override {return {dp(text().isEmpty()?44:110),dp(30)};} // Its name ends in dots.
protected:
    bool hitButton(const QPoint &p) const override {return rect().contains(p);}
    void paintEvent(QPaintEvent *) override;
};
// The artwork, cut to the widget. As a banner it is a strip that gets darker
// towards the text on its left.
class Landscape final : public QWidget {
public:
    explicit Landscape(QWidget *parent=nullptr,bool banner=false);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    const bool banner;
};
}
}
