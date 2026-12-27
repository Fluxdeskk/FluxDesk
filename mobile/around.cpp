// Computers that can be found on this network, below the saved ones. A tap asks
// the person there. The desktop does the same in src/nearbypages.cpp.
#include "circle.h"
#include "connect.h"
#include "connectpages.h"
#include "knock.h"
#include "language.h"
#include "nearby.h"
#include "phonewidgets.h"
#include "teams.h"

namespace flux {
void Connect::showAround() {
    const auto mine=computers();
    QList<Nearby::Computer> others;
    // One that is in the list has its card already. One with two network cards
    // answers from both. Its port changes with each start, so nobody else has
    // the same one under the same name.
    if (!teams->team()->signedIn()) for (const auto &c:nearby->found())
        if (std::none_of(mine.begin(),mine.end(),[&](const Saved::Device &d){return c.is(d.key) || (!d.place.isEmpty() && d.place==c.place());}) &&
            std::none_of(others.begin(),others.end(),[&](const Nearby::Computer &o){return o.name==c.name && o.port==c.port && o.system==c.system;})) others.append(c);
    QStringList next;
    for (const auto &c:std::as_const(others)) next.append(c.name+'\n'+c.place());
    if (next==aroundNow) return;
    // Nothing moves away below a finger.
    for (const auto *row:around->findChildren<Row *>()) if (row->isDown()) return QTimer::singleShot(300,this,&Connect::showAround);
    aroundNow=next;
    around->clear();
    for (const auto &c:std::as_const(others)) {
        QStringList words;
        if (c.system) words.append(QStringList{"Windows","Mac","Linux"}[c.system-1]);
        // Two can have the same name.
        if (std::count_if(others.begin(),others.end(),[&](const Nearby::Computer &o){return o.name==c.name;})>1) words.append(c.place());
        auto *row=new Row(c.name,words.join(QString::fromUtf8("  ·  ")));row->setObjectName("nearbyComputer");row->setSymbol(ui::Icon::Monitor);row->setOpens(true);
        around->add(row);row->show();
        connect(row,&QPushButton::clicked,this,[this,c]{
            // It came up below a finger that was on its way to something else.
            if (appeared.isValid() && appeared.elapsed()<400) return;
            if (const auto place=Places::typed(c.place())) joinAddress(*place,c.name);
        });
    }
    aroundPart->setVisible(!others.isEmpty());
    appeared.start();
}
// Where a computer in the list is. One that is found on this network right now
// is there, wherever it was before.
QString Connect::placeOf(const Saved::Device &device) const {
    if (!device.key.isEmpty()) for (const auto &c:nearby->found()) if (c.is(device.key)) return c.place();
    return device.place;
}
// Once the computer said that this is possible.
void Connect::askThere() {
    if (!knock) return;
    status(tr("Asking at %1").arg(knockName),tr("Someone there has to allow it."));
    knock->ask();
    settleScreen();
}
}
