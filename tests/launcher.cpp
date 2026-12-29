// Exercise local UI state only. No connection, clipboard access or capture.
#include "home.h"
#include "secretstore.h"
#include "language.h"
#include "workspace.h"
#include "brandinfo.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFileInfo>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QDebug>
#include <cstdio>
#include <algorithm>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
static void checkFrame(QWidget &window) {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName()!="windows") return;
    const auto handle=reinterpret_cast<HWND>(window.winId());
    DWM_WINDOW_CORNER_PREFERENCE corners{};
    BOOL dark{};
    if (SUCCEEDED(DwmGetWindowAttribute(handle,DWMWA_WINDOW_CORNER_PREFERENCE,&corners,sizeof corners))) {
        check(corners==DWMWCP_DONOTROUND,"The app frame has round corners");
        qInfo()<<"Window frame of the system verified";
    }
    // This attribute opts in to the system theme. Compare with DWM's
    // result on an independent window using the same requested mode.
    QWidget reference;
    const auto probe=reinterpret_cast<HWND>(reference.winId());
    const BOOL requested=TRUE; // Dark like the side bar, in every theme.
    BOOL expected{};
    if (SUCCEEDED(DwmSetWindowAttribute(probe,DWMWA_USE_IMMERSIVE_DARK_MODE,&requested,sizeof requested)) &&
        SUCCEEDED(DwmGetWindowAttribute(probe,DWMWA_USE_IMMERSIVE_DARK_MODE,&expected,sizeof expected))) {
        check(SUCCEEDED(DwmGetWindowAttribute(handle,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof dark)),
              "Could not read title bar theme");
        qInfo()<<"Title bar theme requested, expected, actual"<<requested<<expected<<dark;
        check(bool(dark)==bool(expected),"Title bar theme does not match app");
    }
#else
    Q_UNUSED(window);
#endif
}
static QPushButton *button(QWidget &root,QString id,QString label={}) {
    for (auto *b:root.findChildren<QPushButton *>(id))
        if (b->isVisible() && (label.isEmpty() || b->text()==label || b->accessibleName()==label)) return b;
    throw std::runtime_error("Missing visible action");
}
static void settle() {
    QApplication::processEvents();QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);QApplication::processEvents();
}
double light(const QColor &c) {
    const auto part=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
    return .2126*part(c.redF())+.7152*part(c.greenF())+.0722*part(c.blueF());
}
// WCAG's measure of how well something stands out.
double contrast(const QColor &a,const QColor &b) {
    const double x=light(a),y=light(b);
    return (qMax(x,y)+.05)/(qMin(x,y)+.05);
}
QColor over(const QColor &top,const QColor &base) {
    const double a=top.alphaF();
    return QColor::fromRgbF(top.redF()*a+base.redF()*(1-a),top.greenF()*a+base.greenF()*(1-a),top.blueF()*a+base.blueF()*(1-a));
}
// Everyone has to be able to read it, in this theme too.
void checkContrast() {
    if (*brand::accent) return; // Someone else's color.
    const auto &c=ui::colors();
    const auto tint=over(c.tint,c.surface),picked=over(c.picked,c.top),danger=over(c.dangerTint,c.surface),side=over(c.sideTint,c.side);
    const auto least=[](const char *what,double wanted,std::initializer_list<std::pair<QColor,QColor>> pairs) {
        for (const auto &[a,b]:pairs) check(contrast(a,b)>=wanted,qPrintable(QString("%1: %2 on %3 has only %4").arg(what,a.name(),b.name()).arg(contrast(a,b),0,'f',2)));
    };
    least("Text",7,{{c.ink,c.surface},{c.ink,c.top},{c.ink,c.canvas},{c.ink,c.raised},{c.text,c.surface},{c.text,c.canvas},{c.muted,c.surface},{c.muted,c.top},
        {c.onTint,tint},{c.sideText,c.side},{c.sideText,side},{c.sideText,c.sideHover},{c.sideMuted,c.side}});
    least("Small text",4.5,{{c.muted,c.canvas},{c.muted,c.well},{c.muted,picked},{c.faint,c.field},{c.accent,c.surface},{c.accent,c.canvas},{c.accent,picked},{c.accent,over(c.rollover,c.surface)},
        {c.green,c.surface},{c.green,picked},{c.warning,c.surface},{c.warning,picked},{c.red,c.surface},{c.red,danger},{c.red,c.raised},
        {c.onAccent,c.primary},{c.onAccent,c.hover},{c.onAccent,c.pressed}});
    least("A line around a control",3,{{c.outline,c.surface},{c.outline,c.field},{c.outline,c.raised},{c.outline,c.canvas}});
}
// A name or message of another computer must not be read as HTML, which could open a file or call a server.
void checkForeignText() {
    const QString bad="x<img src=\"//server/share/a.png\">";
    QWidget w;w.show();
    const auto hint=[&](const QString &tip){w.setToolTip(tip);QHelpEvent e(QEvent::ToolTip,QPoint(1,1),w.mapToGlobal(QPoint(1,1)));QApplication::sendEvent(&w,&e);return w.toolTip();};
    const auto tip=hint(bad);
    check(!tip.contains("<img") && tip.contains("&lt;img") && hint(tip)==tip && hint("Plain & simple")=="Plain & simple","A hint reads the name of another computer as HTML");
    QMessageBox box(QMessageBox::Question,"Title",bad,QMessageBox::Ok);box.setInformativeText(bad);box.open();settle();
    for (auto *l:box.findChildren<QLabel *>()) if (l->text().contains("img")) check(l->textFormat()==Qt::PlainText,"A question reads the name of another computer as HTML");
    box.close();
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    QTemporaryDir scratch; if (!scratch.isValid()) return 2;
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxDesk");
    app.setApplicationVersion(FLUX_VERSION);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    qunsetenv("FLUXDESK_RELAY_URL");qunsetenv("FLUXDESK_PUBLIC_RELAYS");
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,scratch.path());
    // This has the name of the app, and the login keychain would take it for the app itself.
    Secrets::setFolder(scratch.path()+"/secrets");
    const bool preview=app.arguments().contains("--preview");
    QSettings().setValue("darkMode",false);
    const auto started=micros();
    styleApp();
    try {
        checkForeignText();
        Home window;
        auto *pages=window.findChild<QStackedWidget *>();
        auto *device=window.findChild<QLabel *>("device");device->setToolTip("Studio PC");
        window.show();settle();
        if (app.arguments().contains("--bench")) {
            qInfo()<<"Launcher creation through first event processing (us)"<<micros()-started;
            QList<qint64> samples;
            for (int i=0;i<23;++i) {
                window.showPage(2);settle();
                auto begin=micros();
                window.showPage(0);settle();
                if (i>=3) samples.append(micros()-begin);
            }
            std::sort(samples.begin(),samples.end());
            qInfo()<<"Return to Connect median / p95 (us)"<<samples[9]<<samples[18];
        }
        auto capture=[&](QWidget *w,QString name){
            settle();
            if (preview) check(w->grab().save(name+".png"),"Could not save preview");
        };
        const auto art=ui::artwork();
        check(!art.isNull() && art.constBits()==ui::artwork().constBits(),"Launcher artwork missing or duplicated");
        check(!qApp->styleSheet().isEmpty(),"Missing theme");
        capture(&window,"launcher");checkFrame(window);
        check(*brand::accent || ui::colors().canvas==QColor("#bac5d6") && ui::colors().primary==QColor("#0c3fbe") &&
              ui::colors().onAccent==QColor("#ffffff"),"Light theme colors changed");
        checkContrast();
        // One typeface on every system, and who makes the app on every page.
        check(QFontInfo(window.font()).family()=="Geist" && QFontInfo(ui::monoFont()).family()=="Geist Mono","The typeface is missing");
        const auto makers=window.findChildren<QLabel *>("maker");
        check(!makers.isEmpty() && makers.first()->isVisible() && makers.first()->accessibleName()==brand::madeBy(),"The maker is missing");
        auto *entry=pages->currentWidget()->findChild<QLineEdit *>();
        check(entry && entry->isVisible() && entry->accessibleName()=="Code from the other computer" &&
              pages->currentWidget()->findChildren<QLineEdit *>().size()==1,"Expected only the code field");
        // Without a computer yet, the page explains how it works. The code field is ready for typing.
        const auto says=[&](const char *words){
            for (auto *l:pages->currentWidget()->findChildren<QLabel *>()) if (l->isVisible() && l->text()==words) return true;
            return false;
        };
        check(says("How to connect two computers") && !says("Your computers"),"The first page does not explain itself");
        // Digits group themselves while someone types, also in the middle.
        auto type=[&](const QString &keys){for (const auto c:keys) {
            QKeyEvent key(QEvent::KeyPress,c=='\b'?Qt::Key_Backspace:Qt::Key_0,Qt::NoModifier,c=='\b'?QString():QString(c));
            QApplication::sendEvent(entry,&key);
        }};
        auto *wrong=window.findChild<QLabel *>("error");
        type("482109375514");settle();
        check(entry->text()=="4821 0937 5514" && entry->cursorPosition()==14 && !wrong->isVisible(),"A typed code is not in groups");
        type("\b\b3");settle();
        check(entry->text()=="4821 0937 553" && !wrong->isVisible(),"Correcting a code moved its digits");
        type("4");settle();
        check(entry->text()=="4821 0937 5534" && wrong->isVisible(),"A slip in a code went unnoticed");
        entry->setText("in progress");
        button(window,"theme","Dark theme")->click();settle();
        check(ui::darkMode() && QSettings().value("darkMode").toBool() &&
              qApp->palette().color(QPalette::Window).lightness()<80,"Dark palette or preference missing");
        check(entry->text()=="in progress" && pages->currentIndex()==0,"Theme switch discarded input");
        const auto &carbon=ui::colors();
        check(*brand::accent || carbon.canvas==QColor("#020202") && carbon.surface==QColor("#17171a") &&
              carbon.field==QColor("#050506") && carbon.ink==QColor("#ffffff") &&
              carbon.accent==QColor("#ffffff") && carbon.picked.alpha()==26 &&
              qApp->palette().color(QPalette::HighlightedText)==QColor("#000000"),
              "Dark surface, text or selection colors changed");
        checkContrast();
        const auto mainAction=button(window,"primary","Connect")->palette();
        check(mainAction.color(QPalette::Button)==carbon.primary &&
              mainAction.color(QPalette::ButtonText)==carbon.onAccent,"Carbon button contrast");
        check(!qApp->styleSheet().contains('@'),"Unresolved theme color");
        auto night=ui::artwork();
        check(!night.isNull() && night.constBits()!=art.constBits(),"Dark artwork missing");
        entry->clear();entry->setFocus();capture(&window,"launcher-dark");checkFrame(window);
        auto find=[&](QString text) {
            button(window,"finder")->click();settle();
            auto *find=window.findChild<QDialog *>("quickFind");
            check(find && find->isVisible(),"Quick find unavailable");
            auto *query=find->findChild<QLineEdit *>();
            query->setText(text);settle();
            if (text=="relay") capture(find,"quick-find");
            QKeyEvent key(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
            QApplication::sendEvent(query,&key);settle();
        };
        find("relay");
        auto *relays=window.findChild<QCheckBox *>("publicRelays");
        check(pages->currentIndex()==2 && relays && relays->isChecked()==!Link::directOnly() &&
              !QSettings().contains("publicRelays"),"Unexpected internet default or preference written on navigation");
        const auto *always=window.findChild<QCheckBox *>("alwaysAllow");
        check(always && !always->isChecked() && always->isHidden() &&
              !window.findChild<QPushButton *>("changeAccess"),"saved access should start empty");
        // Only a build with a key has it. It starts off, and no test launches the question.
        if (const auto *share=window.findChild<QCheckBox *>("shareStatistics"))
            check(!share->isChecked() && !QSettings().contains("statistics/share"),"usage statistics must start off");
        button(window,"section","Access")->click();settle();
        bool startupShown=false;
        QTimer::singleShot(0,&window,[&]{
            if (auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                startupShown=dialog->findChild<QCheckBox *>("startOnLogin")!=nullptr;
                dialog->reject();
            }
        });
        button(window,"startup")->click();settle();
        check(startupShown,"startup options missing");
        for (auto topic:{"Accessibility","Access","Connection","Picture","General"}) {
            button(window,"section",topic)->click();settle();capture(&window,QString("settings-")+topic);
        }
        // Larger text applies at once, everywhere, and comes back after a restart.
        const int before=window.findChild<QLabel *>("title")->fontMetrics().height();
        ui::setTextSize(150);settle();
        check(window.findChild<QLabel *>("title")->fontMetrics().height()>before*5/4 && QSettings().value("textSize").toInt()==150,"Text size");
        ui::setTextSize(100);ui::setHighContrast(true);settle();
        check(ui::colors().outline!=carbon.outline && QSettings().value("highContrast").toBool(),"Stronger contrast");
        ui::setHighContrast(false);settle();
        capture(&window,"settings-dark");
        button(window,"nav","Share")->click();capture(&window,"share-dark");
        auto *network=window.findChild<QComboBox *>("connection");
        check(network && network->currentData().toString()==(Link::directOnly()?"local":"auto") &&
              network->findData("local")>=0,"Missing automatic or local connection choice");
        network->setCurrentIndex(network->findData("local"));
        button(window,"quiet","Refresh")->click();settle();
        check(network->currentData()=="local","Refresh changed a local-only share");
        bool optionsVisible=false;
        QTimer::singleShot(0,&window,[&]{
            if (auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                optionsVisible=dialog->isVisible() && !dialog->findChildren<QSpinBox *>().isEmpty();
                if (preview) optionsVisible &= dialog->grab().save("session-options.png");
                dialog->reject();
            }
        });
        button(window,"sessionOptions")->click();settle();
        check(optionsVisible,"Missing session options");
        find("send files");
        auto *files=window.findChild<QCheckBox *>("fileSharing");
        // The next share lets someone use this computer, once a person here allows it.
        auto *mouse=window.findChild<QCheckBox *>("allowControl"),*hears=window.findChild<QCheckBox *>("allowSound");
        check(files && files->isVisible() && files->isEnabled() && files->isChecked() && mouse->isChecked() &&
              hears->isChecked()==hears->isEnabled(),"Sharing defaults or search");
        button(window,"segment","The other person can: Only watch")->click();settle();
        check(!files->isChecked() && !mouse->isChecked() && !hears->isChecked() && !QSettings().value("shareControl").toBool(),"Only watch still shares more");
        files->click();
        bool synced=false;
        QTimer::singleShot(0,&window,[&]{
            if (auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                for (auto *box:dialog->findChildren<QCheckBox *>()) if (box->text()=="Files and PDF printing") {
                    synced=box->isChecked();
                    box->setChecked(false);
                }
                dialog->accept();
            }
        });
        button(window,"sessionOptions")->click();settle();
        check(synced && !files->isChecked(),"File switch and session options disagree");
        button(window,"theme","Light theme")->click();capture(&window,"share-light");
        check(!ui::darkMode() && !QSettings().value("darkMode").toBool() &&
              qApp->palette().color(QPalette::HighlightedText)==QColor("#ffffff") &&
              ui::artwork().constBits()==art.constBits(),"Light theme preference or cache");
        button(window,"nav","Settings")->click();capture(&window,"settings-light");
        for (auto title:{"Computers","History","Recordings"}) {
            button(window,"library",title)->click();settle();
            check(pages->currentIndex()==4 && pages->currentWidget()->findChild<QTableWidget *>()->isVisible(),
                  "Library navigation failed");
            capture(&window,title);
        }
        QSettings().setValue("computers",QByteArray(R"([{"name":"Summit","group":"Studio"},{"name":"Office"}])"));
        find("summit studio");
        auto *t=pages->currentWidget()->findChild<QTableWidget *>();
        check(t && t->isVisible() && t->rowCount()==2 && !t->isRowHidden(0) && t->isRowHidden(1),
              "Multi-field library match failed");
        auto *edit=button(window,"","Edit");
        check(!edit->isEnabled(),"Edit without selection");
        t->selectRow(0);check(edit->isEnabled(),"Selection did not unlock actions");
        auto *filter=pages->currentWidget()->findChild<QLineEdit *>("filter");
        filter->setText("unmatched");settle();
        check(t->isRowHidden(0) && !edit->isEnabled(),"Filtered out selection still actionable");
        filter->clear();capture(&window,"saved");
        button(window,"teamSpace")->click();settle();
        auto *ws=window.findChild<Workspace *>();
        check(ws && ws->findChild<QLineEdit *>("teamOrigin")->isVisible(),"Team sign-in missing");
        checkFrame(*ws);
        capture(ws,"team-login");
        button(*ws,"","Done")->click();settle();
        button(window,"nav","Home")->click();settle();
        for (auto wrong:{"123456","4821 0937 5515","192.168.1.300","flux://auto/AAAA","two words"}) {
            entry->setText(wrong);button(window,"primary","Connect")->click();settle();
            check(pages->currentIndex()==0 && window.findChild<QLabel *>("error")->isVisible(),"An unusable code or link is not explained");
        }
        // An address is looked up, and one on the internet leads nowhere.
        entry->setText("192.0.2.77");settle();
        check(std::ranges::any_of(window.findChildren<QLabel *>(),[](auto *l){return l->text().contains("Connects to the computer at 192.0.2.77");}),"An address is not recognized");
        button(window,"primary","Connect")->click();
        for (int i=0;i<200 && !window.findChild<QLabel *>("noticeText")->text().contains("internet");++i) {QThread::msleep(10);settle();}
        check(window.findChild<QLabel *>("noticeText")->text().contains("is on the internet") && pages->currentIndex()==0,"An address on the internet is not explained");
        entry->setText("again");
        button(window,"paste","Clear")->click();
        check(entry->text().isEmpty() && !window.findChild<QLabel *>("error")->isVisible(),"Clear did not reset error");
        button(window,"link","More sharing options")->click();settle();
        check(pages->currentIndex()==1,"Share shortcut failed");
        auto *host=pages->currentWidget();
        auto *mic=button(window,"link","Microphone permissions");
        check(mic->text()=="Microphones off","Microphone sharing must start disabled");
        auto *menu=mic->menu();
        menu->popup(mic->mapToGlobal(mic->rect().bottomLeft()));settle();
        check(menu->findChild<QAction *>("micOff")->isChecked() &&
              !menu->findChild<QAction *>("sendMicrophone")->isChecked(),"Mic permissions not off");
        menu->close();
        for(auto *sw:host->findChildren<QCheckBox *>()) if(sw->objectName()!="display") check(!sw->isChecked(),"Unexpected sharing permission");
        auto *display=host->findChild<QCheckBox *>("display");
        if(display && display->isChecked()) {
            display->click();check(!button(window,"primary")->isEnabled(),"Empty selection still permits sharing");
            display->click();check(button(window,"primary")->isEnabled(),"Share disabled after reselection");
        }
        button(window,"link","Edit")->click();settle();
        check(pages->currentIndex()==2 && window.findChild<QComboBox *>("resolution")->isVisible(),"Picture settings did not open");
        button(window,"section","Connection")->click();settle();
        check(relays->isVisible() && relays->isEnabled()==!Link::directOnly(),"Internet controls do not match device policy");
        if (!Link::directOnly()) {
            check(relays->isChecked(),"A local share changed the default for other connections");
            relays->click();
            check(!QSettings().value("publicRelays",true).toBool() && network->currentData()=="local" &&
                  network->findData("internet")<0 && network->findData("auto")<0,"Internet opt-out did not persist");
            Home reopened;
            check(!reopened.findChild<QCheckBox *>("publicRelays")->isChecked(),"Internet opt-out lost on restart");
        }
        button(window,"section","Picture")->click();settle();
        auto *mode=button(window,"choice","Exact colors");mode->click();settle();
        auto *rate=window.findChild<QSpinBox *>();
        check(mode->isChecked() && !rate->isVisible(),"Lossless incorrectly shows a bitrate limit");
#ifdef FLUX_LITE
        check(!button(window,"choice","Smooth")->isEnabled() && !button(window,"choice","Fine detail")->isEnabled(),
              "Lite hardware modes should be disabled");
#else
        button(window,"choice","Smooth")->click();settle();
        check(rate->isVisible() && QSettings().value("mode").toInt()==0,"Mode choice did not persist");
#endif
        auto *resolution=window.findChild<QComboBox *>("resolution");resolution->setCurrentIndex(3);rate->setValue(140);
        button(window,"quiet","Reset defaults")->click();settle();
        check(relays->isChecked()==!Link::directOnly() && !QSettings().contains("publicRelays") &&
              network->currentData().toString()==(Link::directOnly()?"local":"auto"),"Reset did not restore the connection default");
        check(rate->value()==80 && resolution->currentIndex()==0 && button(window,"choice","Balanced")->isChecked(),"Reset failed");
        window.resize(770,558);settle();
        auto checkLayout=[&]{
            check(window.width()<=780 && window.height()<=565,"Launcher does not fit compact desktop");
            for (auto *b:pages->currentWidget()->findChildren<QPushButton *>()) if (b->isVisible()) {
                // What does not fit scrolls into view, but never sideways.
                QScrollArea *area=nullptr;
                for (auto *w=b->parentWidget();w && !area;w=w->parentWidget()) area=qobject_cast<QScrollArea *>(w);
                if (area) check(area->widget()->width()<=area->viewport()->width()+1 &&
                                area->widget()->rect().adjusted(-1,-1,1,1).contains(QRect(b->mapTo(area->widget(),QPoint()),b->size())),"An action is out of reach");
                else check(pages->rect().adjusted(-1,-1,1,1).contains(QRect(b->mapTo(pages,QPoint()),b->size())),"Clipped compact action");
            }
        };
        for (auto tab:{"Settings","Share","Home"}) {
            button(window,"nav",tab)->click();settle();
            if (pages->currentIndex()==1) {
                for (auto *sw:host->findChildren<QCheckBox *>()) if(sw->objectName()!="display") sw->click();
                settle();
            }
            capture(&window,QString("small-")+tab);
            checkLayout();
        }
        button(window,"theme","Dark theme")->click();
        for (auto title:{"Computers","History","Recordings"}) {
            button(window,"library",title)->click();settle();
            capture(&window,QString("small-")+title);
            checkLayout();
        }
        pages->currentWidget()->findChild<QLineEdit *>("filter")->setText("archive");
        button(window,"","Refresh")->click();settle();
        check(pages->currentWidget()->findChild<QLineEdit *>("filter")->text()=="archive","Refresh lost the filter");
        button(window,"nav","Home")->click();settle();
        button(window,"primary","Connect")->click();capture(&window,"invalid");
        button(window,"help")->click();settle();
        auto *dialog=window.findChild<QDialog *>();
        check(dialog && dialog->isVisible(),"Missing help");
        capture(dialog,"help");
        auto *query=dialog->findChild<QLineEdit *>();
        auto *results=dialog->findChild<QPlainTextEdit *>();
        check(query && results && !results->isVisible(),"Missing offline guide search");
        query->setText("How do I sync clipboard text?");
        check(results->isVisible() && results->toPlainText().contains("Sync new text both ways"),"Desktop guide");
        query->setText("FLUX_WAKE_TARGETS");
        check(results->toPlainText().contains("FLUX_WAKE_TARGETS"),"Teams guide");
        query->setText("qzxqzx");
        check(results->toPlainText().startsWith("No matches"),"Unrelated help");
        query->clear();
        check(!results->isVisible(),"Shortcuts not restored");
        button(*dialog,"primary","Done")->click();settle();
        check(!window.findChild<QDialog *>(),"Help remained open");
        find("FLUX_WAKE_TARGETS");
        dialog=window.findChild<QDialog *>();
        check(dialog && dialog->findChild<QPlainTextEdit *>()->toPlainText().contains("FLUX_WAKE_TARGETS"),
              "Quick find guide fallback failed");
        dialog->reject();settle();
        // Synthetic outgoing contact only. Exercise the reconnect layout
        // without opening a saved session or using any real device names.
        Saved::Device contact;
        contact.name="STUDIO-DESKTOP";contact.key=QByteArray(32,'A');contact.local=false;
        auto other=contact;other.name="OFFICE";other.key=QByteArray(32,'B');
        check(Saved::seed(Saved::Identity::Viewer,true).size()==32 && Saved::save(other,false) && Saved::save(contact,false),
              "Could not create test contact");
        // Without internet access there is no way to this contact, so its
        // mark is red at once and the test stays off the network.
        QSettings().setValue("publicRelays",false);
        Home recent;
        recent.findChild<QLabel *>("device")->setToolTip("Studio PC");
        recent.resize(1120,720);recent.show();settle();
        const auto card=[&](const QByteArray &key){
            for (auto *b:recent.findChildren<QPushButton *>("soft")) if (b->isVisible() && b->property("savedKey")==key) return b;
            throw std::runtime_error("Missing saved computer");
        };
        auto *connect=card(contact.key);
        check(connect->accessibleName()=="Connect to "+contact.name && connect->property("latest").toBool() && !card(other.key)->property("latest").toBool() &&
              connect->mapTo(&recent,QPoint()).x()<card(other.key)->mapTo(&recent,QPoint()).x(),"The latest computer is not first");
        for (int i=0;i<100 && connect->property("statusText")!="Offline";++i) {QThread::msleep(10);settle();}
        check(connect->property("statusText")=="Offline" && connect->accessibleDescription().startsWith("Offline"),"Unreachable computer not marked");
        for (bool dark:{true,false}) {
            button(recent,"theme",dark?"Dark theme":"Light theme")->click();settle();
            for (bool compactMode:{false,true}) {
                recent.resize(compactMode?QSize(770,558):QSize(1120,720));settle();
                const QRect first(connect->mapTo(&recent,QPoint()),connect->size()),second(card(other.key)->mapTo(&recent,QPoint()),connect->size());
                check(recent.rect().contains(first) && recent.rect().contains(second) && !first.intersects(second) &&
                      button(recent,"primary","Connect")->mapTo(&recent,QPoint()).y()>first.bottom(),"Clipped or overlapping saved computers");
                capture(&recent,QString("access-")+(dark?"dark":"light")+(compactMode?"-small":""));
            }
        }
        // A name of one's own stays with the computer here.
        Saved::setNickname(contact.key,"My studio");
        check(Saved::nameOf(contact)=="My studio" && Saved::nameOf(other)=="OFFICE","Nickname");
        Saved::setNickname(contact.key,{});
        check(Saved::nameOf(contact)==contact.name,"Removed nickname");
        // Links, --connect and shortcuts only fill in the Connect page. Nothing connects by itself.
        Invite sample;sample.internet=QByteArray(48,'\7')+'\1';sample.key=sample.internet.left(16); // Relay 1.
        const auto invitation=sample.text();
        const auto given=Launch::parse({"FluxDesk",invitation});
        check(Invite::parse(invitation).valid() && given.invitation==invitation && !given.rejected &&
              Launch::parse({"FluxDesk","--connect",invitation}).invitation==invitation &&
              Launch::parse(QStringList{"FluxDesk"}+given.arguments()).invitation==invitation,"Invitation argument refused");
        for (const QString &bad:{QString("flux://internet/AAAA"),QString("flux://10.0.0.1:1234/short"),
                                 QString("https://example.com/"),invitation+"#forged",invitation.left(40)}) {
            const auto refused=Launch::parse({"FluxDesk","--connect",bad});
            check(refused.empty() && refused.rejected && Launch::parse({"FluxDesk",bad}).empty(),"Invalid invitation accepted");
            // The app that runs already is told, so that it can say so.
            const auto told=Launch::parse(QStringList{"FluxDesk"}+refused.arguments());
            check(told.rejected && told.empty() && !refused.arguments().join(' ').contains(bad),"Rejected invitation not passed on");
        }
        check(Launch::parse({"FluxDesk","--connect","4821-0937-5514"}).invitation=="4821 0937 5514" &&
              Launch::parse({"FluxDesk","--connect","482109375515"}).rejected,"Code argument");
        check(Launch::parse({"FluxDesk","--saved","../STUDIO"}).empty(),"Malformed saved computer accepted");
        auto *recentPages=recent.findChild<QStackedWidget *>();
        auto *recentField=recentPages->widget(0)->findChild<QLineEdit *>();
        check(recent.open(given) && recentPages->currentIndex()==0 && recentField->text()==invitation &&
              recent.focusWidget()==recentField,"Invitation not filled in for review");
        for (int i=0;i<20;++i) {QThread::msleep(5);settle();}
        check(recentPages->currentIndex()==0 && recentField->text()==invitation,"An opened link connected by itself");
        check(!recent.open(Launch::parse({"FluxDesk","flux://internet/AAAA"})) && recentField->text()==invitation &&
              recent.findChild<QLabel *>("noticeText")->isVisible(),"Rejected link not reported");
        recentField->clear();
        // A shortcut names a saved computer by an id, not its key, and asks before connecting.
        const auto id=Launch::savedId(contact.key);
        check(recent.open(Launch::parse({"FluxDesk","--saved",id})),"Saved computer not found");
        auto *ask=recent.findChild<QMessageBox *>("savedShortcut");
        check(ask && ask->isVisible() && ask->text().contains(contact.name) && recentPages->currentIndex()==0,
              "Saved computer opened without asking");
        ask->reject();settle();
        check(recentPages->currentIndex()==0 && !recent.findChild<QMessageBox *>("savedShortcut"),"Declined shortcut connected");
        const auto path=Launch::shortcut(scratch.path(),contact.name,contact.key);
        QFile written(path);
        check(!path.isEmpty() && written.open(QIODevice::ReadOnly),"Shortcut not written");
#ifdef Q_OS_WIN
        check(QFileInfo(path).isShortcut(),"Shortcut format");
#else
        const auto body=written.readAll();
        check(body.contains("--saved "+id.toLatin1()) && !body.contains(contact.key.toHex()) &&
              !body.contains(contact.key.toBase64()) && QFileInfo(path).isExecutable(),"Shortcut target or key");
#endif
        {
            // Another language makes main() open the app again, with the choice kept.
            check(Language::chosen().isEmpty() && Language::current()=="en","A language was chosen by itself");
            Home speaking;
            auto *language=speaking.findChild<QComboBox *>("language");
            check(language && language->count()==Language::all().size()+1 && !language->currentIndex(),"The languages are not all there");
            QTimer::singleShot(0,language,[language]{
                language->setCurrentIndex(language->findData("de"));
                emit language->activated(language->currentIndex());
            });
            QTimer::singleShot(5000,&speaking,[]{QCoreApplication::exit(1);});
            check(QCoreApplication::exec()==Language::changed && Language::chosen()=="de","The app does not open again in the new language");
        }
        {
            check(Language::use("de"),"German does not load");
            Home german;
            bool found=false;
            for (auto *b:german.findChildren<QPushButton *>()) found=found || b->text()=="Einstellungen";
            check(found && german.findChild<QComboBox *>("language")->currentData().toString()=="de","The app does not speak German");
            Language::choose({});Language::use("en");
        }
        qInfo()<<"Launcher, compact layout, validation, consent defaults, mode switches, settings and help passed";
    } catch(const std::exception &e) {std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
    return 0;
}
