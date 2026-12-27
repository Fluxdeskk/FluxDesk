#include "relaysheet.h"
#include "brandinfo.h"
#include "language.h"
#include "relays.h"
#include "sheet.h"
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

namespace flux {
namespace {
void openOwn(QWidget *over,std::function<void(bool)> done) {
    const auto now=Relays::settings();
    QStringList names;
    for (const auto &r:now.own) names.append(r.name());
    auto *sheet=new Sheet(over,tr("My own relays"),tr("On a computer that uses them, choose Settings, Connection, Relays, then Export to the clipboard. Paste that here, or type the address of one relay."));
    auto *part=new QWidget;
    auto *v=new QVBoxLayout(part);v->setContentsMargins(16,8,16,0);v->setSpacing(12);
    if (!names.isEmpty()) v->addWidget(phoneText("note",tr("Now: %1").arg(names.join(", "))));
    auto *problem=phoneText("problem");problem->hide();v->addWidget(problem);
    auto *text=new QLineEdit;text->setObjectName("relayText");text->setMinimumHeight(50);text->setAccessibleName(tr("Relays"));
    text->setPlaceholderText("relay.example.org");
    text->setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase|Qt::ImhUrlCharactersOnly);
    v->addWidget(text);
    auto *buttons=new QHBoxLayout;buttons->setSpacing(10);v->addLayout(buttons);
    auto *paste=phoneButton(tr("Paste"),Weight::Soft,"pasteRelays"),*use=phoneButton(tr("Use these relays"),Weight::Primary,"useRelays");
    use->setEnabled(false);buttons->addWidget(paste);buttons->addWidget(use,1);
    QObject::connect(paste,&QPushButton::clicked,text,[text]{text->setText(QApplication::clipboard()->text().simplified());});
    QObject::connect(text,&QLineEdit::textChanged,use,[use,problem](const QString &s){use->setEnabled(!s.trimmed().isEmpty());problem->hide();});
    QObject::connect(text,&QLineEdit::returnPressed,use,&QPushButton::click);
    QObject::connect(use,&QPushButton::clicked,sheet,[sheet,text,problem,done]{
        QString why;
        const auto found=Relays::imported(text->text().toUtf8(),&why);
        auto next=Relays::settings();
        if (found) {next.own=*found;next.source=Relays::Source::Own;}
        if (!found || found->isEmpty() || !Relays::save(next)) {
            problem->setText(!why.isEmpty()?why:found && found->isEmpty()?tr("There are no relays in it."):tr("The settings could not be saved."));
            problem->show();ui::announce(problem,problem->text());return;
        }
        sheet->close();
        if (done) done(true);
    });
    sheet->add(part);sheet->open();
    text->setFocus();
}
}
void openRelaySheet(QWidget *over,bool first,std::function<void(bool)> done) {
    const auto now=Relays::settings();
    auto *sheet=new Sheet(over,first?tr("How should computers find each other?"):tr("Relays"),
        tr("Over the internet, computers meet at a relay. It carries only encrypted data and cannot see what you do. %1 has none of its own.").arg(QString::fromUtf8(brand::name)));
    auto *own=sheet->add(ui::Icon::Shield,tr("My own relays"),"ownRelays");
    own->setNote(tr("For everyday use. You or your company runs them."));own->setMark(now.source==Relays::Source::Own);
    QObject::connect(own,&QPushButton::clicked,over,[over,done]{openOwn(over,done);});
    auto *free=sheet->add(ui::Icon::Globe,tr("Public test relays"),"publicTestRelays");
    free->setNote(tr("Free, for trying things out. The iroh project runs them, limits their speed and does not promise that they stay."));
    free->setMark(now.source==Relays::Source::Public);
    QObject::connect(free,&QPushButton::clicked,over,[done]{
        auto next=Relays::settings();next.source=Relays::Source::Public;
        if (Relays::save(next) && done) done(true);
    });
    if (first) {
        auto *near=sheet->add(ui::Icon::Wifi,tr("Only on the same network"),"onlyNearby");
        near->setNote(tr("Also with Tailscale or another VPN. It needs no relay."));
        QObject::connect(near,&QPushButton::clicked,over,[done]{if (done) done(false);});
    }
    sheet->open();
}
}
