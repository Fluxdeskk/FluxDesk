#include "home.h"
#include "codewindow.h"
#include "language.h"
#include "parts.h"
#include "sshwindow.h"
#include "viewingsession.h"
#include "workspace.h"
#include "update.h"
#include "circle.h"
#include "marks.h"
#include <QButtonGroup>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace flux {
namespace {
using ui::Icon;
using Run=std::function<void()>;
struct Destination {
    Icon icon;
    QString title,keywords;
    Run open;
};
struct Index {
    Library::Section section;
    Icon icon;
    QStringList rows;
};

class QuickFind final : public QDialog {
public:
    explicit QuickFind(QWidget *parent):QDialog(parent) {
        setObjectName("quickFind");setWindowTitle(tr("Quick find"));setAttribute(Qt::WA_DeleteOnClose);
        resize(530,476);
        auto *v=new QVBoxLayout(this);v->setContentsMargins(18,18,18,16);v->setSpacing(10);
        query=new QLineEdit;
        query->setAccessibleName(tr("Find tools, settings and local records"));
        query->setPlaceholderText(tr("Search tools, settings and local records"));
        query->setClearButtonEnabled(true);query->setMaxLength(160);query->setFixedHeight(44);
        query->addAction(ui::glyph(Icon::Search),QLineEdit::LeadingPosition);
        query->installEventFilter(this);v->addWidget(query);
        list=new QListWidget;list->setObjectName("matches");list->setAccessibleName(tr("Results"));
        list->setIconSize({19,19});list->setSpacing(2);list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        v->addWidget(list,1);
        auto *hint=new QLabel(tr("↑ ↓   Navigate          Enter   Open          Esc   Close"));
        hint->setObjectName("subtle");v->addWidget(hint);
        connect(query,&QLineEdit::textChanged,this,[this]{updateResults();});
        connect(query,&QLineEdit::returnPressed,this,[this]{activate(list->currentItem());});
        connect(list,&QListWidget::itemClicked,this,[this](QListWidgetItem *item){activate(item);});
        connect(list,&QListWidget::itemActivated,this,[this](QListWidgetItem *item){activate(item);});
    }
    void add(Icon icon,QString title,QString keywords,Run run) {
        destinations.append({icon,title,keywords,run});
    }
    void addIndex(Library::Section section,Icon icon) {
        indexes.append({section,icon,Library::searchIndex(section)});
    }
    void present() {updateResults();open();query->setFocus();}
    std::function<void(Library::Section,QString)> filter;
    std::function<void(QString)> guide;
private:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (object==query && event->type()==QEvent::KeyPress) {
            auto key=static_cast<QKeyEvent *>(event)->key();
            if (key==Qt::Key_Up || key==Qt::Key_Down) {
                const int step=key==Qt::Key_Up?-1:1;
                list->setCurrentRow(qBound(0,list->currentRow()+step,list->count()-1));
                return true;
            }
        }
        return QDialog::eventFilter(object,event);
    }
    void activate(QListWidgetItem *item) {
        if (!item || !isVisible()) return;
        auto run=results.at(list->row(item));
        accept();run();
    }
    void updateResults() {
        list->clear();results.clear();
        auto append=[this](Icon icon,QString title,Run run){
            auto *item=new QListWidgetItem(ui::glyph(icon,ui::Tone::Accent),"  "+title,list);
            item->setData(Qt::AccessibleTextRole,title);results.append(run);
        };
        auto text=query->text().simplified();
        auto terms=text.split(' ',Qt::SkipEmptyParts);
        // A match in a visible action name precedes a match in its synonyms.
        for (bool exact:{true,false}) for (const auto &d:destinations) {
            if (Library::matches(d.title,terms)!=exact) continue;
            if (exact || Library::matches(d.title+" "+d.keywords,terms)) append(d.icon,d.title,d.open);
        }
        if (!text.isEmpty()) {
            for (const auto &index:indexes) {
                int count=int(std::count_if(index.rows.cbegin(),index.rows.cend(),[&](const QString &row){
                    return Library::matches(row,terms);
                }));
                if (!count) continue;
                auto title=Library::title(index.section)+(count==1?tr("  ·  1 match"):tr("  ·  %1 matches"));
                if (count>1) title=title.arg(count);
                append(index.icon,title,[run=filter,section=index.section,text]{run(section,text);});
            }
            append(Icon::Help,tr("Search offline guides"),[run=guide,text]{run(text);});
        }
        list->setCurrentRow(0);list->scrollToTop();
        // Keep the search field in place as short result lists shrink.
        const int rowHeight=list->sizeHintForRow(0)+2*list->spacing();
        resize(width(),qBound(210,126+rowHeight*list->count(),476));
    }
    QLineEdit *query;
    QListWidget *list;
    QList<Destination> destinations;
    QList<Index> indexes;
    QList<Run> results;
};
}

void Home::quickFind() {
    if (busy()) return;
    auto *search=new QuickFind(this);
    search->guide=[this](QString text){showHelp(text);};
    search->filter=[this](Library::Section section,QString text){openLibrary(section,text);};
    const bool personal=!team->signedIn() && !team->managed();
    if (personal) for (const auto &device:Saved::devices(false)+circle->elsewhere()+onTailscale+onNetwork) if (!device.key.isEmpty() || !device.place.isEmpty())
        search->add(Icon::Monitor,tr("Connect to %1").arg(Saved::nameOf(device)),tr("saved recent computer reconnect %1").arg(device.name)+' '+Mark::of(device.key).group+' '+Mark::of(device.key).tags.join(' '),
                    [this,device]{if (!busy()) {showPage(0);openComputer(device);}});
    if (personal && !SshHosts::denied()) for (const auto &h:SshHosts::devices()) {
        using First=SshWindow::First;
        const auto open=[this,h](First first){return [this,h,first]{SshWindow::open(h,this,first);};};
        const auto words=tr("ssh shell command console sftp tunnel port forwarding %1").arg(h.title());
        if (!h.own) {search->add(Icon::Key,tr("SSH with an account on %1").arg(h.title()),words,open(First::Terminal));continue;}
        search->add(Icon::Terminal,tr("Terminal on %1").arg(h.title()),words,open(First::Terminal));
        search->add(Icon::Folder,tr("Files on %1").arg(h.title()),words,open(First::Files));
        if (h.system<=1) search->add(Icon::Window,tr("Remote Desktop on %1").arg(h.title()),tr("rdp windows sign in"),[this,h]{openRdp(h);});
        search->add(Icon::Link,tr("Ports of %1").arg(h.title()),words,open(First::Ports));
    }
    search->add(Icon::Code,tr("Shared code"),tr("write together pair programming editor text notes live documents view only"),[]{CodeWindow::openAll();});
    search->add(Icon::Connect,tr("Connect with a code"),tr("invitation join link remote paste access device type digits"),[this]{showPage(0);});
    for (auto *session:sessions) if (!session->fileAction().isEmpty()) {
        search->add(Icon::Folder,session->fileAction()+" · "+session->label(),tr("send files transfer folder receive"),
                    [peer=QPointer<ViewingSession>(session)]{if (peer) peer->sendFile();});
    }
    if (tabs[1]->isEnabled())
    {
        if (personal) search->add(Icon::Key,tr("Show a code"),tr("share this computer host invite someone in"),[this]{quickShare();});
        search->add(Icon::Share,tr("Share this computer"),tr("host screen create invitation link options displays"),[this]{showPage(1);});
    }
    if (personal) {
        search->add(Icon::MonitorPair,tr("All computers"),tr("devices group join verified trusted host id signing wake lan rdp vnc"),
                    [this]{openLibrary(Library::Computers);});
        search->add(Icon::Plus,tr("Add computer"),tr("new save device address"),[this]{
            if (team->signedIn() || team->managed() || busy()) return;
            openLibrary(Library::Computers);library->addComputer();
        });
        search->addIndex(Library::Computers,Icon::MonitorPair);
    }
    if (personal) search->add(Icon::MonitorPair,tr("Your other devices"),tr("sync same list computers address book laptop phone"),[this]{openCircle();});
    search->add(Icon::Terminal,"SSH",tr("terminal shell server console command sftp files tunnel port forwarding socks key"),[this]{openLibrary(Library::Ssh);});
    search->addIndex(Library::Ssh,Icon::Terminal);
    search->add(Icon::History,tr("Local history"),tr("activity events sessions export notes"),[this]{openLibrary(Library::History);});
    search->add(Icon::Recordings,tr("Recordings"),tr("archive video audio files index retention cleanup"),[this]{openLibrary(Library::Recordings);});
    search->addIndex(Library::History,Icon::History);
    search->addIndex(Library::Recordings,Icon::Recordings);
    if (team->signedIn()) {
        auto page=[&](Icon icon,QString name,QString keywords) {
            search->add(icon,tr("Team · %1").arg(name),keywords,[this,name]{openWorkspace(name);});
        };
        page(Icon::Inbox,tr("Sessions"),tr("inbox invitation guest browser personal sign out"));
        page(Icon::Users,tr("Members"),tr("recipient message contact"));
        page(Icon::MonitorPair,tr("Devices"),tr("enroll wake"));
        if (!team->directory()["features"].toObject()["unattended"].toObject().isEmpty())
            page(Icon::Monitor,tr("Unattended"),tr("my own computers connect support without asking sign-in screen restart"));
        page(Icon::Help,tr("Support"),tr("ticket request"));
        page(Icon::Shield,tr("Policy"),tr("permissions rules"));
        if (team->role()=="admin" || team->role()=="owner") page(Icon::History,tr("Audit"),tr("usage report log"));
    } else search->add(Icon::Users,tr("Join a team"),tr("teams workspace login sign in sso key"),[this]{openWorkspace();});
    auto focus=[&](int id,Icon icon,QString title,QString keywords,QWidget *control){
        search->add(icon,title,keywords,[this,id,control]{showPage(id);control->setFocus(Qt::ShortcutFocusReason);});
    };
    if (tabs[1]->isEnabled()) {
        if (fileSharing->isEnabled())
            focus(1,Icon::Folder,tr("File sharing"),tr("send files transfer folders receive PDF permissions"),fileSharing);
        focus(1,Icon::Globe,tr("Choose a connection"),tr("network internet lan automatic local wifi wi-fi address"),addresses);
        focus(1,Icon::Mouse,tr("Mouse and keyboard access"),tr("control permissions input view only"),control);
        focus(1,Icon::Audio,tr("Sound and microphones"),tr("audio permissions listen talk voice"),microphoneOptions);
        search->add(Icon::Shield,tr("Session options"),tr("permissions tools files clipboard watermark chat recording whiteboard camera timeout limits time invitation lifetime"),
                    [this]{if (tabs[1]->isEnabled()) {showPage(1);optionsButton->click();}});
    }
    auto topic=[&](Icon icon,const QString &title,const QString &keywords,QWidget *control) {
        search->add(icon,title,keywords,[this,control]{showSetting(control);});
    };
    topic(Icon::Monitor,tr("Open windows on a specific screen"),tr("destination placement local display monitor"),destination);
    topic(Icon::Settings,tr("Picture quality"),tr("video mode stream settings weave lossless studio motion codec balanced smooth"),modes->checkedButton());
    topic(Icon::Fit,tr("Picture size"),tr("resolution size pixels quality settings"),resolutions);
    topic(Icon::Motion,tr("Pictures per second"),tr("frame rate fps settings"),rates);
    topic(Icon::Stats,tr("Speed limit for each screen"),tr("bitrate pacing mbps settings bandwidth target"),mbps->isHidden()?modes->checkedButton():static_cast<QWidget *>(mbps));
    topic(Icon::Globe,tr("Connect over the internet"),tr("settings public relays private n0 network remote allow"),internetAccess);
    if (relaysButton->isEnabled()) topic(Icon::Globe,tr("Relays"),tr("relay server own self-hosted public token import export internet settings"),relaysButton);
    topic(Icon::Globe,tr("Proxy"),tr("http socks5 proxy server company network firewall settings"),proxyButton);
    search->add(Icon::Wifi,tr("Check my connection"),tr("test network internet problem firewall slow offline cannot connect"),[this]{checkConnection();});
    if (shareStatistics) topic(Icon::Stats,tr("Anonymous usage statistics"),tr("telemetry analytics privacy tracking settings share aptabase"),shareStatistics);
    topic(Icon::Mouse,tr("Controls"),tr("wheel scroll speed direction reverse natural swap buttons left handed shortcuts keys settings"),inputSettings);
    topic(Icon::Camera,tr("Camera and microphone"),tr("webcam camera microphone video call virtual zoom teams meet settings"),mediaSettings);
    topic(Icon::Recordings,tr("Recording"),tr("record video session movie film mp4 webm folder automatic settings"),recordSettings);
    topic(Icon::Settings,tr("Startup and sign-in"),tr("start login boot remote desktop windows password pin"),startup);
    if (personal) topic(Icon::Shield,tr("Allowed computers"),tr("allowed devices trusted always allow remove access approval anytime"),
                        accessList->findChild<QPushButton *>("changeAccess")?static_cast<QWidget *>(accessList->findChild<QPushButton *>("changeAccess")):startup);
    if (personal && entrance->isEnabled()) topic(Icon::Shield,tr("Connect by address"),tr("permanent password tailscale vpn ip address computer name unattended without code"),entrance);
    topic(Icon::Accessibility,tr("Text size and contrast"),tr("accessibility large bigger font zoom vision readable high contrast"),textSizes->group->checkedButton());
    search->add(ui::darkMode()?Icon::Sun:Icon::Moon,ui::darkMode()?tr("Use light theme"):tr("Use dark theme"),
                tr("appearance mode colors"),[this]{setTheme(!ui::darkMode());});
    search->add(Icon::Help,tr("Help and keyboard shortcuts"),tr("guide pairing instructions"),[this]{showHelp();});
    if (updates->available()) search->add(Icon::Refresh,tr("Check for updates"),tr("update upgrade new version release download install"),[this]{openUpdates();});
    search->add(Icon::Link,tr("AI agents"),tr("mcp model context protocol claude code codex cursor copilot gemini vs code agent automation ai assistant"),
                [this]{openAgents();});
    search->present();
}
}
