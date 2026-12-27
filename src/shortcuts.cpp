#include "shortcuts.h"
#include "language.h"
#include "systemkeys.h"
#include <QKeyEvent>
#include <QSettings>
#include <array>
#include <cmath>

namespace flux {
namespace {
constexpr Qt::KeyboardModifiers held=Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier|Qt::MetaModifier;
bool digitKey(int key) {return key>=Qt::Key_1 && key<=Qt::Key_9;}
// Chosen once and asked for with every key.
std::array<std::optional<QKeySequence>,Shortcuts::count> &chosen() {static std::array<std::optional<QKeySequence>,Shortcuts::count> list;return list;}
}
Shortcuts &Shortcuts::here() {static Shortcuts one;return one;}
const char *Shortcuts::key(Action action) {
    switch (action) {
    case Menu: return "menu";
    case FullScreen: return "fullScreen";
    case Files: return "files";
    case Statistics: return "statistics";
    case HoldMouse: return "holdMouse";
    case Display: return "display";
    case Tile: return "tile";
    case NextComputer: return "nextComputer";
    case PreviousComputer: return "previousComputer";
    case NextTab: return "nextTab";
    case PreviousTab: return "previousTab";
    case Code: return "code";
    case Disconnect: break;
    }
    return "disconnect";
}
QString Shortcuts::name(Action action) {
    switch (action) {
    case Menu: return tr("Open the menu");
    case FullScreen: return tr("Full screen and back");
    case Files: return tr("Send or look at a file");
    case Statistics: return tr("How the connection is doing");
    case HoldMouse: return tr("Hold or release the mouse");
    case Display: return tr("Go to a screen");
    case Tile: return tr("Tile all screens");
    case NextComputer: return tr("Next computer");
    case PreviousComputer: return tr("Previous computer");
    case NextTab: return tr("Next tab");
    case PreviousTab: return tr("Previous tab");
    case Code: return tr("Shared code");
    case Disconnect: break;
    }
    return tr("Disconnect");
}
QKeySequence Shortcuts::usual(Action action) {
    constexpr auto both=Qt::CTRL|Qt::ALT;
    switch (action) {
    case Menu: return both|Qt::Key_M;
    case FullScreen: return Qt::Key_F11;
    case Files: return both|Qt::Key_F;
    case Statistics: return both|Qt::Key_S;
    case HoldMouse: return both|Qt::Key_G;
    case Display: return both|Qt::Key_1;
    case Tile: return both|Qt::Key_0;
    case NextComputer: return both|Qt::Key_PageDown;
    case PreviousComputer: return both|Qt::Key_PageUp;
    // Ctrl+Tab and the like belong to the programs there, and the arrows with
    // Ctrl+Alt to the system on many computers.
    case NextTab: return both|Qt::SHIFT|Qt::Key_PageDown;
    case PreviousTab: return both|Qt::SHIFT|Qt::Key_PageUp;
    case Code: return both|Qt::Key_E;
    case Disconnect: break;
    }
    return {};
}
QKeySequence Shortcuts::keys(Action action) {
    auto &known=chosen()[action];
    if (!known) {
        QSettings prefs;
        const auto where=QString("shortcuts/")+key(action);
        known=prefs.contains(where)?QKeySequence(prefs.value(where).toString(),QKeySequence::PortableText):usual(action);
        // From a file that someone changed by hand.
        if (known->count()>1 || (!known->isEmpty() && !problem(action,*known).isEmpty())) known=usual(action);
    }
    return *known;
}
QString Shortcuts::text(Action action,int digit) {
    const auto now=keys(action);
    if (now.isEmpty()) return {};
    if (action!=Display) return now.toString(QKeySequence::NativeText);
    return QKeySequence(QKeyCombination(now[0].keyboardModifiers(),Qt::Key(Qt::Key_0+qBound(1,digit,9)))).toString(QKeySequence::NativeText);
}
std::optional<Shortcuts::Action> Shortcuts::match(const QKeyEvent *e,int *digit) {
    if (SystemKeys::written(e)) return {};
    const auto modifiers=e->modifiers()&held;
    // Shortcuts are known by Latin letters and digits, in every script and with Shift.
    const int plain=SystemKeys::latin(e);
    // The digits of the keypad are other keys, which programs there use.
    if ((e->modifiers()&Qt::KeypadModifier) && plain>=Qt::Key_0 && plain<=Qt::Key_9) return {};
    for (int i=0;i<count;++i) {
        const auto wanted=keys(Action(i));
        if (wanted.isEmpty() || wanted[0].keyboardModifiers()!=modifiers) continue;
        if (i==Display) {
            if (!digitKey(plain)) continue;
            if (digit) *digit=plain-Qt::Key_0;
            return Display;
        }
        if (wanted[0].key()==e->key() || wanted[0].key()==plain) return Action(i);
    }
    return {};
}
QString Shortcuts::problem(Action action,const QKeySequence &wanted) {
    if (wanted.isEmpty()) return action==Menu?tr("The menu needs a shortcut, as its button can be hidden."):QString();
    const auto modifiers=wanted[0].keyboardModifiers();
    const int k=wanted[0].key();
    const bool function=k>=Qt::Key_F1 && k<=Qt::Key_F35;
    if (k==Qt::Key_unknown || k==Qt::Key_Control || k==Qt::Key_Alt || k==Qt::Key_Shift || k==Qt::Key_Meta || k==Qt::Key_AltGr) return tr("Press a key together with the others.");
#ifndef Q_OS_MACOS
    // It never arrives here in full screen.
    if (modifiers&Qt::MetaModifier) return tr("The Windows key goes to the other computer. Use Ctrl, Alt or Shift.");
#endif
    if (!function && !(modifiers&(Qt::ControlModifier|Qt::AltModifier|Qt::MetaModifier)))
        return tr("Alone, this key is for typing. Use it together with %1.").arg(
#ifdef Q_OS_MACOS
            tr("Command, Option or Control"));
#else
            tr("Ctrl or Alt"));
#endif
    if ((k==Qt::Key_Tab || k==Qt::Key_Backtab) && (modifiers&(Qt::AltModifier|Qt::ControlModifier))) return tr("The other computer needs these keys.");
    if (k==Qt::Key_Delete && (modifiers&Qt::ControlModifier) && (modifiers&Qt::AltModifier)) return tr("The other computer needs these keys.");
    if (action==Display && !digitKey(k)) return tr("Press a digit from 1 to 9 together with the others.");
    for (int i=0;i<count;++i) {
        if (i==action) continue;
        const auto taken=chosen()[i]?*chosen()[i]:QKeySequence();
        if (taken.isEmpty() || taken[0].keyboardModifiers()!=modifiers) continue;
        if (taken[0]==wanted[0] || (i==Display && digitKey(k)) || (action==Display && digitKey(taken[0].key())))
            return tr("These keys are already for “%1”.").arg(name(Action(i)));
    }
    return {};
}
void Shortcuts::choose(Action action,const QKeySequence &wanted) {
    QSettings prefs;
    const auto where=QString("shortcuts/")+key(action);
    if (wanted==usual(action)) prefs.remove(where);
    else prefs.setValue(where,wanted.toString(QKeySequence::PortableText));
    chosen()[action]=wanted;
    emit here().changed();
}
void Shortcuts::reset() {
    QSettings().remove("shortcuts");
    for (auto &one:chosen()) one.reset();
    emit here().changed();
}
MouseFeel MouseFeel::saved() {
    const QSettings prefs;
    return {qBound(slowest,prefs.value("mouse/speed",100).toInt(),fastest),prefs.value("mouse/reversed",false).toBool(),prefs.value("mouse/swapped",false).toBool()};
}
void MouseFeel::save() const {
    QSettings prefs;
    prefs.setValue("mouse/speed",speed);prefs.setValue("mouse/reversed",reversed);prefs.setValue("mouse/swapped",swapped);
    emit Shortcuts::here().changed();
}
int MouseFeel::turn(int delta,double &rest,bool whole) const {
    if (!delta || (speed==100 && !reversed)) return delta;
    const double wanted=double(delta)*speed/100*(reversed?-1:1);
    if (rest*wanted<0) rest=0; // The other way now.
    rest+=wanted;
    const int step=whole && speed!=100?120:1;
    const int now=int(std::trunc(rest/step))*step;
    rest-=now;
    return qBound(-32000,now,32000);
}
}
