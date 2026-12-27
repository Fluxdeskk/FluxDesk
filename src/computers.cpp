#include "computers.h"
#include "language.h"
#include "parts.h"
#include <QGridLayout>
#include <QMenu>
#include <QResizeEvent>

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
        words->addWidget(new Elided(Saved::nameOf(device),"rowTitle"));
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
        go=button(tr("Connect"),"soft");ui::fix(go,0,38);
        go->setProperty("savedKey",device.key);go->setProperty("title",Saved::nameOf(device));
        go->setObjectName("soft");go->setProperty("latest",latest);
        v->addWidget(go);
        QObject::connect(go,&QPushButton::clicked,owner,[=,this]{emit owner->chosen(this->device);});
        show(device.key.isEmpty() && device.place.isEmpty()?Presence::Removed:Presence::Checking);
    }
    void show(Presence::State state) {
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
    StatusDot *dot;
    QLabel *word;
    QPushButton *go;
};
ComputerGrid::ComputerGrid(int rows,QWidget *parent):QWidget(parent),rows(rows) {
    grid=new QGridLayout(this);grid->setContentsMargins(0,0,0,0);grid->setSpacing(14);
    setAccessibleName(tr("Your computers"));
}
ComputerGrid::~ComputerGrid()=default;
void ComputerGrid::setComputers(const QList<Saved::Device> &devices) {
    // The same computers keep their cards, and whoever uses the keyboard their place.
    QStringList next;
    for (const auto &d:devices) next.append(QString::fromLatin1(d.key.toHex())+Saved::nameOf(d)+QChar(d.shell.isEmpty()?'-':'+')+d.place);
    if (next==shown) return;
    shown=next;
    for (auto *card:std::exchange(cards,{})) {card->hide();card->deleteLater();}
    bool latest=true;
    for (const auto &device:devices) {
        cards.append(new Card(this,device,latest && !device.key.isEmpty()));
        if (!device.key.isEmpty()) latest=false;
    }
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
}
