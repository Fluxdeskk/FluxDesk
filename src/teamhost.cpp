#include "teamhost.h"
#include "log.h"

namespace flux {
TeamHost::TeamHost(const TeamUnattended::Enrolled &computer,const Unattended::Settings &stream,QObject *parent)
    : QObject(parent),station(new Team(this)),answers(new TeamUnattended(station)),settings(stream),mine(computer),mark(computer.mark()) {
    connect(answers,&TeamUnattended::requested,this,&TeamHost::answer);
    connect(answers,&TeamUnattended::enrolled,this,[this](bool on){if (!on) emit gone();});
    answers->answerAs(computer);
}
TeamHost::~TeamHost()=default;
const QByteArray &TeamHost::visitorKey() {
    static const QByteArray nobody(32,0);
    return nobody;
}
std::optional<TeamUnattended::Enrolled> TeamHost::endRecording() {
    if (!std::exchange(mine.consent.recording,false)) return {};
    answers->endRecording();mark=mine.mark();
    return mine;
}
void TeamHost::answer(const UnattendedRequest &request) {
    const auto list=answers->consent();
    const auto refuse=[&](const char *why) {
        qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2.").arg(QString::number(request.viewer),QString::fromLatin1(why));
        answers->refuse(request.id);
    };
    if (!list || !list->admits(request.viewer,request.group)) return refuse("this computer's list does not allow them");
    const int allowed=station->permissions(request.viewer);
    Saved::Device visitor;
    visitor.key=visitorKey();visitor.name=request.name;visitor.local=station->rules()["lan"].toBool();
    visitor.control=request.control && list->control && (allowed&32);
    visitor.files=visitor.control && list->files && (tools&allowed&Files);
    visitor.clipboard=visitor.control && list->clipboard && (tools&allowed&Clipboard);
    auto *link=take(visitor);
    if (!link) return refuse("someone is connected already");
    screens(link,[here=QPointer<TeamHost>(this),request,l=QPointer<Link>(link)](const QVector<Display> &displays){
        if (here && l) here->host(l,request,displays);
    });
}
void TeamHost::host(Link *link,const UnattendedRequest &request,const QVector<Display> &displays) {
    // Look again: finding a screen may have taken a moment.
    const auto list=answers->consent();
    const auto rules=station->rules();
    const int allowed=station->permissions(request.viewer);
    const bool internet=!rules["lan"].toBool();
    Config cfg;
    cfg.mode=settings.mode;cfg.fps=settings.fps;cfg.mbps=settings.mbps;cfg.resolution=settings.resolution;cfg.pictureChoice=settings.picture;
#ifdef FLUX_LITE
    if (cfg.mode<Mode::Exact) cfg.mode=Mode::Weave;
#endif
    // Without a relay, the invitation names the addresses of this computer on its own networks and nothing else.
    cfg.automaticNetwork=true;cfg.relays=internet?settings.relays:RelayAccess::Disabled;
    cfg.unattended=true;
    cfg.screens=displays.first(qBound(0,rules["displays"].toInt(),int(displays.size())));
    QString why;
    if (!list || !list->admits(request.viewer,request.group)) why="this computer's list does not allow them";
    else if (cfg.screens.isEmpty() || !cfg.supportedDisplays()) why="there is no display to show";
    else {
        cfg.control=request.control && list->control && (allowed&32);
        // Chat and the board let someone who is there talk to the visitor. The rest is what was agreed to here.
        cfg.options.tools=Team::tools(allowed)&tools&(Chat|Board|(list->recording?Recording:0)|(cfg.control && list->clipboard?Clipboard:0)|(cfg.control && list->files?Files:0));
        cfg.options.invitationSeconds=120;
        why=station->apply(cfg,request.viewer,internet,list->own && request.viewer==list->owner);
    }
    if (!why.isEmpty()) {
        qCWarning(lcTeam).noquote()<<QString("Refused an unattended support request from member #%1: %2.").arg(QString::number(request.viewer),why);
        answers->refuse(request.id);
        QMetaObject::invokeMethod(link,[link]{link->stop();});
        return;
    }
    auto *share=new TeamShare(station,link,request.viewer,cfg,this);
    answers->attach(share,link,request);
    connect(link,&Link::invitation,share,&TeamShare::publish);
    connect(link,&Link::finished,share,[share]{share->finish();});
    qCInfo(lcTeam).noquote()<<QString("Hosting unattended support for member #%1 of group \"%2\" on %3 display(s), %4, %5.")
        .arg(QString::number(request.viewer),request.group,QString::number(cfg.screens.size()),cfg.control?"with control":"view only",
             internet?"over the internet":"on the local network");
    QMetaObject::invokeMethod(link,[link,cfg]{link->hostInternet(cfg);});
}
}
