#include "viewingsession.h"
#include "language.h"
#include "log.h"
#ifdef FLUX_MOBILE
#include "sheet.h"
#else
#include "dialogsheet.h"
#include "tabwindow.h"
#include <QButtonGroup>
#include <QMouseEvent>
#include <QRadioButton>
#endif
#include <QApplication>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>

// The viewer's side of a Windows PC where several people are signed in: whose
// screen to see, in the session menu and once at the start. Choosing another
// one ends the session there, and it opens again by itself. The mobile app
// builds this too. See signedin.h.
namespace flux {
namespace {
using Choose=std::function<void(SignedIn)>;
#ifdef FLUX_MOBILE
void ask(QWidget *over,const QString &computer,const QVector<SignedIn> &people,const Choose &choose) {
    auto *sheet=new Sheet(over,tr("Whose screen do you want to see?"),tr("Several people are signed in to %1.").arg(computer));
    for (const auto &one:people) QObject::connect(sheet->add(one.shown?ui::Icon::Check:ui::Icon::User,Sessions::describe(one)),&QPushButton::clicked,over,[choose,one]{choose(one);});
    sheet->open();
}
#else
using namespace parts;
// One of several to choose from. The name ends in dots where the room ends, and
// the line below it wraps, which the text of a radio button does neither.
class Choice final : public QWidget {
public:
    explicit Choice(const SignedIn &one):button(new QRadioButton) {
        auto *h=horizontal(this,10);h->addWidget(button,0,Qt::AlignTop);
        auto *words=column(nullptr,0,2);h->addLayout(words,1);
        words->addWidget(new Elided(one.name.isEmpty()?tr("Sign-in screen"):one.name));
        words->addWidget(label(Sessions::place(one),"note"));
        button->setObjectName("sessionChoice");button->setAccessibleName(Sessions::describe(one));button->setChecked(one.shown);
        setCursor(Qt::PointingHandCursor);
    }
    QRadioButton *const button;
protected:
    void mousePressEvent(QMouseEvent *) override {button->setChecked(true);button->setFocus();}
};
class SessionsSheet final : public Sheet {
public:
    SessionsSheet(QWidget *parent,const QString &computer,const QVector<SignedIn> &people,Choose choose):Sheet(parent,"sessionsDialog",tr("Whose screen do you want to see?"),460) {
        page->addWidget(label(tr("Several people are signed in to %1. You find this again under Windows sessions in the session menu.").arg(computer),"note"));
        auto *list=column(nullptr,0,12);page->addLayout(list);
        auto *group=new QButtonGroup(this);
        for (const auto &one:people) {
            auto *c=new Choice(one);
            if (one.asksPassword()) c->setToolTip(tr("Opens the sign-in screen there. Whoever is at the computer now is locked out until they sign in again, and their programs keep running."));
            group->addButton(c->button);list->addWidget(c);choices.append(c->button);
        }
        for (auto *l:findChildren<QLabel *>()) if (!dynamic_cast<Elided *>(l)) l->setWordWrap(true);
        save->setText(tr("Show"));save->setDefault(true);
        connect(buttons,&QDialogButtonBox::accepted,this,[this,people,choose=std::move(choose)]{
            accept();
            for (int i=0;i<choices.size();++i) if (choices[i]->isChecked() && !people[i].shown) return choose(people[i]);
        });
        finish();
    }
private:
    QList<QRadioButton *> choices;
};
void ask(QWidget *over,const QString &computer,const QVector<SignedIn> &people,const Choose &choose) {
    auto *sheet=new SessionsSheet(over,computer,people,choose);
    sheet->open();sheet->raise();sheet->activateWindow();
}
#endif
}
void ViewingSession::watchPeople() {
    connect(transport,&Link::signedInTold,this,[this](const QVector<SignedIn> &people){
        signedIn=people;
        const bool others=std::any_of(people.begin(),people.end(),[](const SignedIn &s){return s.elsewhere();});
        // Once, and not again after a break or after a choice.
        if (std::exchange(sessionsAsked,true) || !others || stopping) return;
        askPeople();
    });
    connect(transport,&Link::sessionAnswered,this,[this](int answer){
        movingOn=answer==Sessions::Moves;
        qCInfo(lcAccess)<<"Another screen of the host:"<<(movingOn?"it goes there.":"it stays where it is, answer")<<answer;
        tell(Sessions::answerText(quint8(answer),chosenPerson));
    });
}
void ViewingSession::askPeople() {
    auto *over=voice();
    if (!over || stopping) return;
    // It may have waited, and the others may have signed out meanwhile.
    if (std::none_of(signedIn.begin(),signedIn.end(),[](const SignedIn &s){return s.elsewhere();})) {peopleWait=false;return;}
#ifndef FLUX_MOBILE
    // It holds up its whole window, which other computers share when this one is a
    // tab. So it waits until someone looks at this one.
    if ((peopleWait=TabWindow::of(over) && !over->inFront())) return;
#endif
    // The others may have signed out by now.
    if (std::none_of(signedIn.begin(),signedIn.end(),[](const SignedIn &s){return s.elsewhere();})) return;
    ask(over,name(),signedIn,[this,here=QPointer(this)](const SignedIn &one){if (here) choosePerson(one);});
}
void ViewingSession::choosePerson(const SignedIn &one) {
    if (stopping) return;
    const auto go=[this,one]{
        chosenPerson=one;
        QMetaObject::invokeMethod(transport,[l=transport,id=one.id]{l->requestSession(id);});
    };
    // The sign-in screen takes the place of whoever is at that computer, so not by a slip.
    const auto there=std::find_if(signedIn.begin(),signedIn.end(),[](const SignedIn &s){return s.screen && !s.name.isEmpty();});
    QWidget *over=active?active.data():views.value(0).data();
    if (!one.asksPassword() || there==signedIn.end() || !over) return go();
    auto *box=new QMessageBox(QMessageBox::Question,qApp->applicationName(),tr("Open the sign-in screen there?"),QMessageBox::Yes|QMessageBox::Cancel,over);
    box->setObjectName("confirmSignIn");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setDefaultButton(QMessageBox::Cancel);
    box->button(QMessageBox::Yes)->setText(tr("Open it"));
    box->setInformativeText(tr("It takes the place of %1, who has to sign in again and finds every program as it was. You then choose %2 there and type the password of %2.").arg(there->name,one.name));
    connect(box,&QDialog::finished,this,[this,go](int result){if (result==QMessageBox::Yes && !stopping) go();});
    box->open();
}
void ViewingSession::peopleMenu(QMenu *menu) {
    // One alone is no choice.
    if (!(abilities&OtherSessions) || signedIn.size()<2) return;
    auto *people=menu->addMenu(tr("Windows sessions"));
    people->setObjectName("windowsSessions");
    people->setToolTipsVisible(true);
    for (const auto &one:std::as_const(signedIn)) {
        auto *a=people->addAction(Sessions::describe(one),this,[this,one]{choosePerson(one);});
        a->setObjectName(QString("windowsSession%1").arg(one.id));
        a->setCheckable(true);a->setChecked(one.shown);a->setEnabled(!one.shown);a->setProperty("asks",true);
        a->setToolTip(one.asksPassword()?tr("Opens the sign-in screen there. Whoever is at the computer now is locked out until they sign in again, and their programs keep running."):
                                         tr("The session closes and opens again by itself with that screen."));
    }
}
}
