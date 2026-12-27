// Settings → Access: from which addresses others may connect.
#include "guard.h"
#include "home.h"
#include "dialogsheet.h"
#include "unattended.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#include "saveddevices.h"
#endif
#include <QButtonGroup>
#include <QPlainTextEdit>

namespace flux {
using namespace parts;
namespace {
class AddressSheet final : public Sheet {
public:
    AddressSheet(QWidget *parent,std::function<bool(const Guard::Rules &)> keep):Sheet(parent,"addressDialog",tr("Addresses that may connect"),500) {
        const auto now=Guard::kept();
        page->addWidget(label(tr("This comes on top of everything else. An address alone lets nobody in."),"note"));
        who=new Segments(tr("Who may connect"),{tr("Everyone"),tr("Only these"),tr("All but these")});
        who->setObjectName("addressRule");who->setCurrent(int(now.who));page->addWidget(who);
        list=new QPlainTextEdit(now.places.join('\n'));list->setObjectName("addressList");list->setAccessibleName(tr("Addresses and networks"));
        list->setPlaceholderText("192.168.1.0/24\n203.0.113.7");list->setTabChangesFocus(true);list->setFixedHeight(ui::dp(140));page->addWidget(list);
        mine=button(tr("Add the networks of this computer"),"soft");mine->setObjectName("ownNetworks");
        auto *acts=new Wrap(8);acts->addWidget(mine);page->addLayout(acts);
        hint=label("","note");page->addWidget(hint);
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(true);
        connect(who->group,&QButtonGroup::idToggled,this,[this](int,bool on){if (on) {problem->hide();arrange();grow();}});
        connect(list,&QPlainTextEdit::textChanged,problem,&QWidget::hide);
        connect(mine,&QPushButton::clicked,this,[this]{
            auto places=Guard::Rules::split(list->toPlainText());
            const auto found=Guard::networks();
            for (const auto &net:found) if (!places.contains(net)) places.append(net);
            list->setPlainText(places.join('\n'));
            if (found.isEmpty()) complain(tr("This computer is in no private network at the moment."));
        });
        connect(buttons,&QDialogButtonBox::accepted,this,[this,keep=std::move(keep)]{
            Guard::Rules rules;
            rules.who=Guard::Rules::Who(who->current());
            if (rules.who!=Guard::Rules::Everyone) {
                rules.places=Guard::Rules::split(list->toPlainText());
                if (rules.places.isEmpty()) return complain(tr("Add at least one address or network."));
                if (rules.places.size()>Guard::mostPlaces) return complain(tr("These are too many. Up to %1 are possible. A network counts as one.").arg(Guard::mostPlaces));
                if (const int at=Guard::wrong(rules.places);at>=0)
                    return complain(tr("“%1” is neither an address nor a network. Write them like 192.168.1.7 or 192.168.1.0/24.").arg(rules.places[at].left(60)));
            }
            if (!keep(rules)) return complain(tr("Could not save this."));
            accept();
        });
        arrange();finish();
    }
private:
    void arrange() {
        const int now=who->current();
        list->setVisible(now);mine->setVisible(now==Guard::Rules::Only);hint->setVisible(now);
        hint->setText(now==Guard::Rules::Only?tr("One address or network per line. A relay hides the address, so whoever comes through one gets in only once there is a direct connection.")+' '+tr("Your other devices share the list of computers only from there, too."):
                                              tr("One address or network per line. A relay hides the address, so these can still get in that way if they have a code or saved access. Only these is the safer choice."));
    }
    Segments *who;
    QPlainTextEdit *list;
    QPushButton *mine;
    QLabel *hint;
};
}
void Home::describeAddresses() {
    if (!addressRules) return;
    const auto now=Guard::kept();
    const int count=int(now.places.size());
    addressRules->setText(now.who==Guard::Rules::Everyone?tr("Everyone"):now.who==Guard::Rules::Only?(count?tr("Only %n","addresses and networks",count):tr("Nobody")):tr("All but %n","addresses and networks",count));
    addressRules->setAccessibleDescription(addressRules->text());
}
void Home::openAddresses() {
    auto *sheet=new AddressSheet(this,[this](const Guard::Rules &rules){
        const auto before=Guard::kept();
        if (!Guard::keep(rules)) return false;
        if (rules==before) return true;
        if (addressesChanged() && (served || servedTeam)) showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
        return true;
    });
    sheet->open();
}
bool Home::addressesChanged() {
    const auto now=Guard::kept();
    Guard::enforce({now.text()});
    describeAddresses();
    // Before anyone signs in, the list that was approved counts as well.
#ifdef FLUX_LOGIN_AGENT
    LoginWindow::publish(Saved::devices(true));
#endif
    const bool heard=(!served && !servedTeam && !dormant) || Unattended::guard(now);
    if (!heard) showNotice(tr("The service for access before sign-in did not hear of this. Until it does, it goes by the addresses from before."));
    refreshDevices();listenForSaved(); // The way to a terminal and to the other devices follows, too.
    return heard;
}
}
