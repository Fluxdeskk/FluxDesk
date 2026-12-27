#include "inputpage.h"
#include "dialogsheet.h"
#include "shortcuts.h"
#include <QKeySequenceEdit>
#include <QSignalBlocker>
#include <array>

namespace flux {
using namespace parts;
namespace {
class ShortcutsDialog final : public Sheet {
public:
    explicit ShortcutsDialog(QWidget *parent):Sheet(parent,"shortcutsDialog",tr("Shortcuts in a session"),500) {
        page->addWidget(label(tr("These keys are for this app while you use another computer. Everything else you type goes there. "
                                 "Click a field and press the keys, or empty it to give them to the other computer."),"note"));
        for (int i=0;i<Shortcuts::count;++i) {
            const auto action=Shortcuts::Action(i);
            auto *r=row(page,12);
            const auto what=action==Shortcuts::Display?tr("Go to a screen (1 to 9)"):Shortcuts::name(action);
            auto *l=label(what,"field");l->setWordWrap(true);r->addWidget(l,1);
            auto *keys=fields[size_t(i)]=new QKeySequenceEdit;
            keys->setObjectName("keys"+QString::number(i));keys->setAccessibleName(what);keys->setMaximumSequenceLength(1);keys->setClearButtonEnabled(true);
            keys->setMinimumHeight(ui::dp(36));ui::fix(keys,190,0);
            if (auto *line=keys->findChild<QLineEdit *>()) line->setPlaceholderText(tr("None"));
            r->addWidget(keys);
            connect(keys,&QKeySequenceEdit::keySequenceChanged,this,[this,action,keys](const QKeySequence &wanted){
                if (wanted==Shortcuts::keys(action)) return problem->hide();
                const auto why=Shortcuts::problem(action,wanted);
                if (why.isEmpty()) {problem->hide();return Shortcuts::choose(action,wanted);}
                complain(why);
                // As it was, once the field is done with this key.
                QMetaObject::invokeMethod(keys,[this,action]{show(action);},Qt::QueuedConnection);
            });
            show(action);
        }
        // They count at once, so there is nothing to save.
        buttons->setStandardButtons(QDialogButtonBox::Close|QDialogButtonBox::RestoreDefaults);
        auto *close=buttons->button(QDialogButtonBox::Close),*usual=buttons->button(QDialogButtonBox::RestoreDefaults);
        close->setText(tr("Done"));close->setObjectName("primary");close->setAutoDefault(false);
        usual->setText(tr("Use the usual ones"));usual->setObjectName("usualShortcuts");usual->setAutoDefault(false);
        connect(usual,&QPushButton::clicked,this,[this]{
            problem->hide();Shortcuts::reset();
            for (int i=0;i<Shortcuts::count;++i) show(Shortcuts::Action(i));
        });
        finish();
        close->setFocus();
    }
private:
    void show(Shortcuts::Action action) {
        auto *keys=fields[size_t(action)];
        const QSignalBlocker quiet(keys);
        keys->setKeySequence(Shortcuts::keys(action));
    }
    std::array<QKeySequenceEdit *,Shortcuts::count> fields{};
};
ui::Switch *toggle(const QString &name,bool on) {
    auto *s=new ui::Switch(QString());s->setAccessibleName(name);s->setChecked(on);
    s->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(s,44,30);
    return s;
}
}
void showShortcuts(QWidget *parent) {(new ShortcutsDialog(parent))->open();}
InputPage::InputPage(QVBoxLayout *page,QWidget *window):QObject(window) {
    const auto feel=MouseFeel::saved();
    const auto change=[](const std::function<void(MouseFeel &)> &how) {auto now=MouseFeel::saved();how(now);now.save();};
    auto *speed=new ui::Combo;speed->setObjectName("wheelSpeed");speed->setAccessibleName(tr("Speed of the wheel"));
    QList<int> steps{25,50,75,100,150,200,300,500};
    if (!steps.contains(feel.speed)) {steps.append(feel.speed);std::sort(steps.begin(),steps.end());}
    for (const int percent:steps) speed->addItem(QString("%1 %").arg(percent),percent);
    speed->setCurrentIndex(speed->findData(feel.speed));speed->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(speed,178,0);
    connect(speed,&QComboBox::currentIndexChanged,this,[speed,change]{change([speed](MouseFeel &m){m.speed=speed->currentData().toInt();});});
    page->addWidget(option(tr("Speed of the wheel"),tr("How far the wheel or two fingers scroll on other computers."),speed));
    first=speed;
    const struct {const char *id;QString title,hint;bool MouseFeel::*part;} rows[]{
        {"wheelReversed",tr("Turn the wheel the other way"),tr("On other computers, up scrolls down. Here nothing changes."),&MouseFeel::reversed},
        {"buttonsSwapped",tr("Swap the left and right mouse button"),tr("On other computers, the right button selects and the left one opens menus."),&MouseFeel::swapped}};
    for (const auto &r:rows) {
        auto *on=toggle(r.title,feel.*r.part);on->setObjectName(r.id);
        connect(on,&QAbstractButton::toggled,this,[change,part=r.part](bool yes){change([part,yes](MouseFeel &m){m.*part=yes;});});
        page->addWidget(option(r.title,r.hint,on));
    }
    auto *keys=button(tr("Change…"),"openShortcuts");keys->setAccessibleName(tr("Change the shortcuts in a session"));
    connect(keys,&QPushButton::clicked,window,[window]{showShortcuts(window);});
    page->addWidget(option(tr("Shortcuts in a session"),tr("Which keys open the menu, go to a screen and more. All others go to the other computer."),keys));
}
}
