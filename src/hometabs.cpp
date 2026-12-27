#include "home.h"
#include "language.h"
#include "tabwindow.h"
#include "viewingsession.h"
#include <QTimer>

// Computers that were open as tabs and went away. The tab stays and says so
// instead of this window, and the computer comes back into it.
namespace flux {
void Home::keepTabs(ViewingSession *client,bool returning,const QString &why) {
    auto *tabs=TabWindow::here();
    if (!tabs) return;
    const auto all=client->windows();
    QList<Viewer *> own;
    for (auto *w:all) if (TabWindow::of(w)) own.append(w);
    const auto coming=client->awaited();
    if (own.isEmpty() && coming.isEmpty()) return;
    connect(tabs,&TabWindow::givenUp,this,&Home::giveUpTab,Qt::UniqueConnection);
    connect(tabs,&TabWindow::reopenWanted,this,&Home::openAgain,Qt::UniqueConnection);
    connect(tabs,&TabWindow::left,this,&Home::tabsLeft,Qt::UniqueConnection);
    // It waits here, or behind another one that is on its way already.
    Comeback *back=returning?&*comeback:nullptr;
    if (!back && !client->computer.isEmpty()) for (auto &w:waiting) if (w.device.key==client->computer) back=&w;
    if (!back) {
        for (const int kept:coming) tabs->drop(kept);
        if (!client->ending()) tabs->keepEnd(own,why);
        return;
    }
    const auto text=back->resume.secret.size()?tr("The connection was lost. The visit continues by itself if the other computer answers in time."):
        back->announced?tr("It is restarting, or someone is signing in or out there. The session opens again by itself."):
        tr("The connection was lost. The session opens again as soon as that computer answers.");
    // The places are in the order of the windows. The tab of a virtual screen waits as well: without it, the next
    // tab would come to the front in the middle of a word, and that can be another computer.
    for (int i=0;i<qMin(all.size(),back->windows.size());++i) back->windows[i].kept=tabs->keep(all[i],text);
}
bool Home::toldInTab() const {
    const auto *tabs=TabWindow::here();
    return tabs && tabs->tells() && comeback && std::any_of(comeback->windows.begin(),comeback->windows.end(),[](const WindowPlace &w){return w.kept;});
}
// Whatever ended the wait, no tab says that it goes on.
void Home::settleTabs() {
    auto *tabs=TabWindow::here();
    if (!tabs) return;
    QList<int> kept;
    const auto add=[&kept](const Comeback &c){for (const auto &w:c.windows) if (w.kept) kept.append(w.kept);};
    if (comeback) add(*comeback);
    for (const auto &c:std::as_const(waiting)) add(c);
    for (const auto &c:std::as_const(teamWaiting)) add(c);
    for (const auto *s:std::as_const(sessions)) kept+=s->awaited();
    tabs->settle(kept);
}
// The person closed a tab that waited. The others of that computer still do.
void Home::giveUpTab(int kept) {
    const auto done=[kept](Comeback &c){
        bool mine=false,others=false;
        for (int i=int(c.windows.size());i-->0;) {
            auto &w=c.windows[i];
            if (w.kept==kept) {
                mine=true;
                // A virtual screen that nobody waits for is not asked for again.
                if (w.extra) c.windows.removeAt(i);
                else {w.kept=0;w.shown=false;}
            } else if (w.kept && !w.extra) others=true;
        }
        if (!mine || others) return false;
        for (const auto &w:std::as_const(c.windows)) if (auto *tabs=TabWindow::here();tabs && w.kept) tabs->drop(w.kept);
        return true;
    };
    if (comeback && done(*comeback)) {
        // As with Stop trying. Those of the workspace go on.
        auto rest=std::exchange(teamWaiting,{});
        if (hosting || sharing) stopWaiting();else end();
        teamWaiting=std::move(rest);
    }
    for (int i=int(waiting.size());i-->0;) if (done(waiting[i])) waiting.removeAt(i);
    for (auto *s:std::as_const(sessions)) s->giveUp(kept);
    keepSessions();
    if (notice->text()==waitingText) showWaiting();
    tabsLeft();
}
void Home::openAgain(const QByteArray &computer) {
    for (const auto &device:Saved::devices(false)) if (device.key==computer) {
        // It says what goes on, also when that is something else, and hides once the session is there.
        showNormal();raise();activateWindow();
        return busy()?void():openComputer(device);
    }
}
// Without a session and without its tabs, there would be no window at all.
void Home::tabsLeft() {
    QTimer::singleShot(0,this,[this]{
        if (sessions.isEmpty() && isHidden() && !link && !going && !leaving) {show();raise();}
    });
}
}
