// The group and the tags of a saved computer. See marks.h.
#include "home.h"
#include "marks.h"
#include "dialogsheet.h"
#include <QCollator>
#include <QCompleter>

namespace flux {
using namespace parts;
namespace {
class MarkSheet final : public Sheet {
public:
    MarkSheet(QWidget *parent,const Saved::Device &device,std::function<void()> done):Sheet(parent,"marksDialog",tr("Group and tags"),460) {
        const auto mark=Mark::of(device.key);
        QStringList groups,tags;
        for (const auto &m:Mark::all()) {
            if (!m.group.isEmpty() && !groups.contains(m.group,Qt::CaseInsensitive)) groups.append(m.group);
            for (const auto &t:m.tags) if (!tags.contains(t,Qt::CaseInsensitive)) tags.append(t);
        }
        QCollator order;order.setCaseSensitivity(Qt::CaseInsensitive);order.setNumericMode(true);
        for (auto *l:{&groups,&tags}) std::sort(l->begin(),l->end(),order);
        page->addWidget(label(tr("They sort your list and help to find %1 in it. Only you see them.").arg(Saved::nameOf(device)),"note"));
        group=field(tr("Group"),tr("Such as Office or Family"),mark.group,groups,"markGroup");
        tag=field(tr("Tags"),tr("Separate them with commas"),mark.tags.join(", "),{},"markTags");
        // One of those that are in use already takes one click.
        chips(groups,[this](const QString &g){return Mark::clean(group->text()).compare(g,Qt::CaseInsensitive)==0;},
              [this](const QString &g,bool on){group->setText(on?g:QString());},group);
        chips(tags,[this](const QString &t){return Mark::tagsIn(tag->text()).contains(t,Qt::CaseInsensitive);},[this](const QString &t,bool on){
            auto now=Mark::tagsIn(tag->text());
            if (on) now.append(t);
            else now.removeIf([&](const QString &n){return n.compare(t,Qt::CaseInsensitive)==0;});
            tag->setText(now.join(", "));
        },tag);
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(true);
        connect(buttons,&QDialogButtonBox::accepted,this,[=,this,done=std::move(done)]{
            auto next=Mark::of(device.key);
            next.group=Mark::clean(group->text());
            // The way it is written already, so that "office" does not become a second group.
            for (const auto &g:groups) if (g.compare(next.group,Qt::CaseInsensitive)==0) next.group=g;
            next.tags.clear();
            for (auto t:Mark::tagsIn(tag->text())) {
                for (const auto &known:tags) if (known.compare(t,Qt::CaseInsensitive)==0) t=known;
                next.tags.append(t);
            }
            Mark::set(device.key,next);
            accept();done();
        });
        finish();
        group->setFocus();group->selectAll();
    }
private:
    QLineEdit *field(const QString &name,const QString &hint,const QString &text,const QStringList &known,const char *id) {
        auto *edit=new QLineEdit(text);edit->setObjectName(id);edit->setPlaceholderText(hint);edit->setMaxLength(Mark::mostTags*(Mark::longest+2));
        edit->setAccessibleName(name);edit->setAccessibleDescription(hint);
        if (!known.isEmpty()) {
            auto *c=new QCompleter(known,edit);c->setCaseSensitivity(Qt::CaseInsensitive);edit->setCompleter(c);
        }
        blocks[edit]=setting(page,name,edit);
        return edit;
    }
    void chips(const QStringList &all,const std::function<bool(const QString &)> &chosen,const std::function<void(const QString &,bool)> &choose,QLineEdit *edit) {
        if (all.isEmpty()) return;
        auto *row=new QWidget;auto *wrap=new Wrap;row->setLayout(wrap);
        QList<QPushButton *> buttons;
        for (const auto &text:all.mid(0,24)) {
            auto *b=button(text,"segment");b->setCheckable(true);b->setChecked(chosen(text));b->setAutoDefault(false);
            b->setAccessibleName(edit->accessibleName()+": "+text);
            connect(b,&QPushButton::clicked,this,[choose,text](bool on){choose(text,on);});
            wrap->addWidget(b);buttons.append(b);
        }
        connect(edit,&QLineEdit::textChanged,this,[buttons,chosen]{for (auto *b:buttons) b->setChecked(chosen(b->text()));});
        blocks[edit]->addWidget(row);
    }
    QHash<QLineEdit *,QVBoxLayout *> blocks;
    QLineEdit *group,*tag;
};
}
void Home::noteComputer(const Saved::Device &device) {
    auto *sheet=new MarkSheet(this,device,[this]{refreshDevices();});
    sheet->open();
}
}
