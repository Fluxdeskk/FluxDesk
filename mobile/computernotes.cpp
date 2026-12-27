// What someone notes about a computer in their list, and what else the dots
// beside it offer. See src/marks.h.
#include "circle.h"
#include "computers.h"
#include "connect.h"
#include "language.h"
#include "nearby.h"
#include "phonewidgets.h"
#include "sheet.h"
#include "teams.h"
#include "wake.h"
#include <QCollator>

namespace flux {
namespace {
// The groups or tags in use, in the order of the alphabet.
QStringList inUse(const std::function<QStringList(const Mark &)> &of) {
    QStringList all;
    for (const auto &mark:Mark::all()) for (const auto &word:of(mark)) if (!word.isEmpty() && !all.contains(word,Qt::CaseInsensitive)) all.append(word);
    QCollator order;order.setCaseSensitivity(Qt::CaseInsensitive);order.setNumericMode(true);
    std::sort(all.begin(),all.end(),order);
    return all;
}
// The way it is written already, so that "office" does not become a second group.
QString asKnown(const QString &word,const QStringList &all) {
    for (const auto &known:all) if (known.compare(word,Qt::CaseInsensitive)==0) return known;
    return word;
}
}
void Connect::offer(const Saved::Device &chosen) {
    const auto device=current(chosen);
    const auto name=Saved::nameOf(device);
    const auto seen=LastSeen::of(device.key,false);
    const auto mark=Mark::of(device.key);
    QStringList known;
    for (const auto &word:{device.via.isEmpty()?QString():tr("From %1").arg(device.via),seen.system,
                           seen.used.isValid()?tr("Last used: %1").arg(LastSeen::when(seen.used).toLower()):QString()}) if (!word.isEmpty()) known.append(word);
    auto *sheet=new Sheet(this,name,known.join(QString::fromUtf8("  ·  ")));
    const auto add=[&](ui::Icon icon,const QString &text,const char *id,auto then) {
        auto *row=sheet->add(icon,text,id);
        connect(row,&QPushButton::clicked,this,then);
        return row;
    };
    if (!device.key.isEmpty() || Places::typed(device.place)) add(ui::Icon::Connect,tr("Connect"),"connectSaved",[this,device]{reach(device);});
    if (const auto cards=Wake::unpack(device.cards);cards && !cards->isEmpty() && presence->state(device)!=Presence::Online)
        add(ui::Icon::Sun,tr("Wake it up"),"wakeSaved",[this,device,name]{
            wake(device);
            toast(this,tr("Called %1 awake. It can take a minute until it answers.").arg(name));
        });
    if (device.key.size()==32) {
        add(ui::Icon::Pencil,tr("Rename"),"renameSaved",[this,device]{rename(device);});
        add(mark.favorite?ui::Icon::Starred:ui::Icon::Star,mark.favorite?tr("Remove from favorites"):tr("Add to favorites"),"favoriteSaved",[this,device]{
            auto next=Mark::of(device.key);next.favorite=!next.favorite;
            note(device,next);
        });
        add(ui::Icon::Folder,tr("Group"),"groupSaved",[this,device]{chooseGroup(device);})->setValue(mark.group);
        add(ui::Icon::Tag,tr("Tags"),"tagsSaved",[this,device]{chooseTags(device);})->setValue(mark.tags.join(", "));
    }
    // One that only another device can reach leaves the list with that one.
    if (device.via.isEmpty()) add(ui::Icon::Close,tr("Forget this computer"),"forgetSaved",[this,device]{forget(device);})->setDanger(true);
    sheet->open();
}
void Connect::note(const Saved::Device &device,const Mark &mark) {
    if (Mark::set(device.key,mark)) showComputers(); // It also tells the other devices.
}
void Connect::rename(const Saved::Device &device) {
    const auto now=Mark::of(device.key).name;
    askText(this,{tr("Rename %1").arg(Saved::nameOf(device)),now.isEmpty()?tr("Only you see this name."):tr("Only you see this name. That computer calls itself %1.").arg(device.name),
                  Saved::nameOf(device),device.name,tr("Save"),64,true},[this,device](const QString &name){
        auto next=Mark::of(device.key);next.name=name==device.name?QString():name;
        note(device,next);
    });
}
void Connect::chooseGroup(const Saved::Device &device) {
    const auto now=Mark::of(device.key).group;
    const auto groups=inUse([](const Mark &m){return QStringList{m.group};});
    const auto put=[this,device](const QString &group){auto next=Mark::of(device.key);next.group=group;note(device,next);};
    const auto fresh=[this,groups,put]{
        askText(this,{tr("New group"),tr("Each group has its own part of the list. Only you see it."),{},tr("Such as Office or Family"),tr("Save"),2*Mark::longest},
                [groups,put](const QString &name){put(asKnown(Mark::clean(name),groups));});
    };
    if (groups.isEmpty()) return fresh();
    auto *sheet=new Sheet(this,tr("Group"),Saved::nameOf(device));
    for (const auto &group:groups) {
        auto *row=sheet->add(ui::Icon::Folder,group,"groupChoice");row->setMark(group==now);
        connect(row,&QPushButton::clicked,this,[put,group]{put(group);});
    }
    if (!now.isEmpty()) connect(sheet->add(ui::Icon::Close,tr("No group"),"noGroup"),&QPushButton::clicked,this,[put]{put({});});
    connect(sheet->add(ui::Icon::Plus,tr("New group"),"newGroup"),&QPushButton::clicked,this,fresh);
    sheet->open();
}
void Connect::chooseTags(const Saved::Device &device) {
    const auto tags=inUse([](const Mark &m){return m.tags;});
    const auto fresh=[this,device,tags]{
        askText(this,{tr("New tag"),tr("Tags help to find a computer in a long list. Separate several with commas."),{},tr("Such as linux or build"),tr("Save"),200},[this,device,tags](const QString &typed){
            auto next=Mark::of(device.key);
            for (const auto &tag:Mark::tagsIn(typed)) next.tags.append(asKnown(tag,tags));
            note(device,next);
        });
    };
    if (tags.isEmpty()) return fresh();
    auto *sheet=new Sheet(this,tr("Tags"),Saved::nameOf(device));
    const auto now=Mark::of(device.key).tags;
    for (const auto &tag:tags) {
        auto *choice=new Toggle(tag);choice->setObjectName("tagChoice");choice->setChecked(now.contains(tag,Qt::CaseInsensitive));sheet->add(choice);
        connect(choice,&QCheckBox::clicked,this,[this,device,tag,choice](bool on){
            auto next=Mark::of(device.key);
            if (on && next.tags.size()>=Mark::mostTags) {
                choice->setChecked(false);
                return toast(this,tr("A computer can have %1 tags.").arg(Mark::mostTags));
            }
            if (on) next.tags.append(tag);
            else next.tags.removeIf([&](const QString &t){return t.compare(tag,Qt::CaseInsensitive)==0;});
            note(device,next);
        });
    }
    connect(sheet->add(ui::Icon::Plus,tr("New tag"),"newTag"),&QPushButton::clicked,this,fresh);
    sheet->open();
}
void Connect::forget(const Saved::Device &device) {
    askFirst(this,"forget",tr("Forget %1?").arg(Saved::nameOf(device)),device.place.isEmpty()?tr("You need a new invitation to connect to it again."):tr("To connect again, type its address."),
             tr("Forget"),tr("Keep"),[this,device](bool){
        if (Saved::remove(device,false)) LastSeen::forget(device.key);
        else toast(this,tr("Could not forget it. Check the free space of this device."));
        showComputers();
    });
}
}
