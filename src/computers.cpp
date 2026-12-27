#include "computers.h"
#include "language.h"
#include "marks.h"
#include "parts.h"
#include <QCollator>
#include <QGridLayout>
#include <QLineEdit>
#include <QMenu>
#include <QResizeEvent>
#include <optional>

namespace flux {
using namespace parts;
class ComputerGrid::Card final : public QFrame {
public:
    Card(ComputerGrid *owner,const Saved::Device &device,bool latest):QFrame(owner),device(device) {
        setObjectName("card");setAccessibleName(Saved::nameOf(device));
        auto *v=column(this,14,12);
        auto *top=row(v,11);
        top->addWidget(tile(Icon::Monitor,38,20),0,Qt::AlignTop);
        auto *words=column(nullptr,0,3);top->addLayout(words,1);
        const auto mark=Mark::of(device.key);
        auto *title=row(words,6);
        title->addWidget(new Elided(Saved::nameOf(device),"rowTitle"),1);
        if (mark.favorite) {
            auto *star=icon(Icon::Starred,14,Tone::Accent);
            star->setObjectName("favorite");star->setAccessibleName(tr("Favorite"));star->setToolTip(tr("Favorite"));
            title->addWidget(star,0,Qt::AlignVCenter);
        }
        auto *state=row(words,6);
        dot=new StatusDot;state->addWidget(dot,0,Qt::AlignVCenter);
        word=label("","presence");state->addWidget(word,1);
        auto *more=action("",Icon::More,"quiet",Tone::Muted);
        more->setAccessibleName(tr("More for %1").arg(Saved::nameOf(device)));more->setToolTip(tr("More"));
        ui::fix(more,32,32);
        top->addWidget(more,0,Qt::AlignTop);
        QObject::connect(more,&QPushButton::clicked,owner,[=,this]{
            // On its own, as the list of cards can change while it is open.
            auto *menu=new QMenu(owner);menu->setAttribute(Qt::WA_DeleteOnClose);menu->setToolTipsVisible(true);
            emit owner->menuWanted(this->device,menu);
            if (menu->isEmpty()) menu->deleteLater();
            else menu->popup(more->mapToGlobal(QPoint(0,more->height()+2)));
        });
        if (!mark.tags.isEmpty()) {
            auto *tags=new Elided(mark.tags.join(QString::fromUtf8("  ·  ")),"note");
            tags->setAccessibleName(tr("Tags: %1").arg(mark.tags.join(", ")));tags->setToolTip(ui::plainTip(mark.tags.join(", ")));
            v->addWidget(tags);
        }
        v->addStretch(); // The buttons of a row are at the same height.
        go=button(tr("Connect"),"soft");ui::fix(go,0,38);
        go->setProperty("savedKey",device.key);go->setProperty("title",Saved::nameOf(device));
        go->setObjectName("soft");go->setProperty("latest",latest);
        v->addWidget(go);
        QObject::connect(go,&QPushButton::clicked,owner,[=,this]{emit owner->chosen(this->device);});
        show(device.key.isEmpty() && device.place.isEmpty()?Presence::Removed:Presence::Checking);
    }
    void show(Presence::State state) {
        if (std::exchange(now,state)==state) return;
        const auto words=Presence::labelOf(device,state);
        // With an address, it asks for its password instead of a code.
        const bool code=state==Presence::Removed && device.place.isEmpty();
        dot->show(state);
        word->setText(words.text);word->setToolTip(words.hint);
        word->setProperty("status",int(state));repolish(word);
        const auto name=Saved::nameOf(device);
        go->setText(state==Presence::Connected?tr("Show"):code?tr("Enter new code"):tr("Connect"));
        go->setProperty("status",int(state));go->setProperty("statusText",words.text);
        go->setAccessibleName(state==Presence::Connected?tr("Show %1").arg(name):code?tr("Enter a new code for %1").arg(name):tr("Connect to %1").arg(name));
        go->setAccessibleDescription(words.text+". "+words.hint);
        go->setToolTip(words.hint);
    }
    void choose() {go->setFocus(Qt::ShortcutFocusReason);setFlag(this,"active",true);}
    using QFrame::show;
    const Saved::Device device;
private:
    std::optional<Presence::State> now; // What it shows.
    StatusDot *dot;
    QLabel *word;
    QPushButton *go;
};
ComputerGrid::ComputerGrid(int rows,QWidget *parent):QWidget(parent),rows(rows) {
    grid=new QGridLayout(this);grid->setContentsMargins(0,0,0,0);grid->setSpacing(14);
    setAccessibleName(tr("Your computers"));
}
ComputerGrid::~ComputerGrid()=default;
void ComputerGrid::setComputers(const QList<Saved::Device> &devices,const QByteArray &latest) {
    // The same computers keep their cards, and whoever uses the keyboard their place.
    QStringList next{QString::fromLatin1(latest.toHex())};
    for (const auto &d:devices) {
        const auto mark=Mark::of(d.key);
        next.append(QString::fromLatin1(d.key.toHex())+Saved::nameOf(d)+QChar(d.shell.isEmpty()?'-':'+')+d.place+QChar(mark.favorite?'*':' ')+mark.tags.join(','));
    }
    if (next==shown) return;
    shown=next;
    for (auto *card:std::exchange(cards,{})) {card->hide();card->deleteLater();}
    for (const auto &device:devices) cards.append(new Card(this,device,!device.key.isEmpty() && device.key==latest));
    columns=0;
    arrange();
}
void ComputerGrid::showStates(const std::function<Presence::State(const Saved::Device &)> &state) {
    for (auto *card:cards) if (!card->device.key.isEmpty() || !card->device.place.isEmpty()) card->show(state(card->device));
}
bool ComputerGrid::focusOn(const QByteArray &key) {
    for (auto *card:cards) if (card->device.key==key && !card->isHidden()) {card->choose();return true;}
    return false;
}
void ComputerGrid::setRows(int next) {
    if (rows==next) return;
    rows=next;columns=0;
    arrange();
}
void ComputerGrid::arrange() {
    const int wanted=qBound(1,(width()+grid->spacing())/(ui::dp(230)+grid->spacing()),4);
    if (wanted==columns) return;
    while (auto *item=grid->takeAt(0)) delete item;
    for (int i=0;i<4;++i) grid->setColumnStretch(i,i<wanted?1:0);
    shownCards=rows?qMin(int(cards.size()),rows*wanted):int(cards.size());
    for (int i=0;i<cards.size();++i) {
        cards[i]->setVisible(i<shownCards);
        if (i<shownCards) grid->addWidget(cards[i],i/wanted,i%wanted);
    }
    columns=wanted;
    emit arranged();
}
void ComputerGrid::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    arrange();
}

// ------------------------------------------------------------- all of them
namespace {
QCollator order() {
    QCollator c;c.setCaseSensitivity(Qt::CaseInsensitive);c.setNumericMode(true);
    return c;
}
}
QList<Saved::Device> ComputerList::favoritesFirst(QList<Saved::Device> devices) {
    std::stable_partition(devices.begin(),devices.end(),[](const Saved::Device &d){return Mark::of(d.key).favorite;});
    return devices;
}
ComputerList::ComputerList(QWidget *parent):QWidget(parent) {
    auto *v=column(this,0,14);
    search=new QLineEdit;search->setObjectName("computerSearch");search->setClearButtonEnabled(true);search->setMaxLength(100);
    search->setPlaceholderText(tr("Search by name, group or tag"));search->setAccessibleName(search->placeholderText());
    search->addAction(ui::glyph(Icon::Search),QLineEdit::LeadingPosition);
    v->addWidget(search);
    tagRow=new QWidget;tagRow->setLayout(new Wrap);tagRow->setAccessibleName(tr("Tags"));v->addWidget(tagRow);
    list=column(nullptr,0,14);v->addLayout(list);
    nothing=label(tr("None of your computers matches."),"note");nothing->hide();v->addWidget(nothing);
    search->hide();tagRow->hide();
    connect(search,&QLineEdit::textChanged,this,&ComputerList::arrange);
}
void ComputerList::setComputers(const QList<Saved::Device> &next) {
    devices=next;
    // Few computers are found at a glance.
    search->setVisible(devices.size()>4 || !search->text().isEmpty());
    offerTags();
    arrange();
}
void ComputerList::offerTags() {
    QStringList next;
    bool favorites=false;
    for (const auto &d:devices) {
        const auto mark=Mark::of(d.key);
        favorites|=mark.favorite;
        for (const auto &t:mark.tags) if (!next.contains(t,Qt::CaseInsensitive)) next.append(t);
    }
    const auto c=order();
    std::sort(next.begin(),next.end(),[&](const QString &a,const QString &b){return c.compare(a,b)<0;});
    if (favorites) next.prepend({});
    if (next==tags) return;
    tags=next;
    for (auto *b:tagRow->findChildren<QPushButton *>()) {tagRow->layout()->removeWidget(b);b->hide();b->deleteLater();}
    QSet<QString> still;
    for (const auto &t:tags) {
        auto *b=button(t.isEmpty()?tr("Favorites"):t,"segment");
        if (t.isEmpty()) b->setIcon(ui::glyph(Icon::Star));
        b->setCheckable(true);b->setChecked(picked.contains(t));if (b->isChecked()) still.insert(t);
        b->setAccessibleName(t.isEmpty()?tr("Show only favorites"):tr("Show only computers with the tag %1").arg(t));
        connect(b,&QPushButton::toggled,this,[this,t](bool on){if (on) picked.insert(t);else picked.remove(t);arrange();});
        tagRow->layout()->addWidget(b);
    }
    picked=still;
    tagRow->setVisible(!tags.isEmpty());
}
bool ComputerList::wanted(const Saved::Device &d) const {
    const auto mark=Mark::of(d.key);
    for (const auto &t:picked) if (t.isEmpty()?!mark.favorite:!mark.tags.contains(t,Qt::CaseInsensitive)) return false;
    const auto text=(Saved::nameOf(d)+'\n'+d.name+'\n'+mark.group+'\n'+mark.tags.join('\n')+'\n'+d.place).toLower();
    for (const auto &word:search->text().toLower().split(' ',Qt::SkipEmptyParts)) if (!text.contains(word)) return false;
    return true;
}
void ComputerList::arrange() {
    QStringList groups;
    QHash<QString,QList<Saved::Device>> members;
    for (const auto &d:devices) if (wanted(d)) {
        const auto group=Mark::of(d.key).group;
        if (!members.contains(group)) groups.append(group);
        members[group].append(d);
    }
    // Those without a group come last.
    const auto c=order();
    std::sort(groups.begin(),groups.end(),[&](const QString &a,const QString &b){return a.isEmpty()!=b.isEmpty()?b.isEmpty():c.compare(a,b)<0;});
    // The groups that stay keep their place on the page while someone types.
    auto before=std::exchange(sections,{});
    for (const auto &group:groups) {
        const auto old=std::find_if(before.begin(),before.end(),[&](const Section &s){return s.group==group;});
        if (old!=before.end()) {sections.append(*old);before.erase(old);continue;}
        Section s{group,label(group.isEmpty()?tr("Without a group"):group,"heading"),new ComputerGrid};
        if (!group.isEmpty()) s.grid->setAccessibleName(tr("Computers in %1").arg(group));
        connect(s.grid,&ComputerGrid::chosen,this,&ComputerList::chosen);
        connect(s.grid,&ComputerGrid::menuWanted,this,&ComputerList::menuWanted);
        sections.append(s);
    }
    for (const auto &s:before) for (QWidget *w:{static_cast<QWidget *>(s.title),static_cast<QWidget *>(s.grid)}) {list->removeWidget(w);w->hide();w->deleteLater();}
    for (int i=0;i<sections.size();++i) for (int part=0;part<2;++part) {
        QWidget *w=part?static_cast<QWidget *>(sections[i].grid):sections[i].title;
        if (auto *there=list->itemAt(2*i+part);there && there->widget()==w) continue;
        list->removeWidget(w);list->insertWidget(2*i+part,w);w->show();
    }
    // They are in the order of their last use.
    QByteArray latest;
    for (const auto &d:devices) if (!d.key.isEmpty()) {latest=d.key;break;}
    for (const auto &s:sections) {
        s.title->setVisible(!s.group.isEmpty() || sections.size()>1);
        s.grid->setComputers(favoritesFirst(members[s.group]),latest);
        if (states) s.grid->showStates(states);
    }
    nothing->setVisible(sections.isEmpty() && !devices.isEmpty());
}
void ComputerList::showStates(const std::function<Presence::State(const Saved::Device &)> &state) {
    states=state;
    for (const auto &s:sections) s.grid->showStates(state);
}
bool ComputerList::focusOn(const QByteArray &key) {
    if (!search->text().isEmpty() || !picked.isEmpty()) {
        search->clear();
        for (auto *b:tagRow->findChildren<QPushButton *>()) b->setChecked(false);
    }
    for (const auto &s:sections) if (s.grid->focusOn(key)) return true;
    return false;
}
}
