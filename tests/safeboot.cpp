// The restart in safe mode with networking against a made-up boot store that
// answers like bcdedit, in English, in German or as UTF-16. Nothing here runs
// bcdedit or changes the registry, so it runs on every system.
#include "../packaging/servicelink.h"
#include <cstdio>
#include <cstring>
#include <map>

namespace {
int failures=0;
void expect(bool ok,const char *what) {if (!ok) {std::printf("FAILED: %s\n",what);++failures;}}
std::string narrow(const std::wstring &text) {return std::string(text.begin(),text.end());}
std::wstring wide(const std::string &text) {return std::wstring(text.begin(),text.end());}
using List=std::vector<std::string>;
constexpr char windows[]="{0b5e0001-0000-4000-8000-000000000001}";

// The boot entries by identifier, the running and the default one, the boot
// sequence and the service's registration for safe mode.
struct Machine {
    struct Entry {std::string description,safeboot;};
    std::map<std::string,Entry> entries{{windows,{"Windows 11",""}}};
    std::string current=windows,preferred=windows,failing,copied="The entry was successfully copied to %.";
    List order{windows},sequence,commands;
    bool safeMode=false,german=false,utf16=false,registered=false;
    std::wstring remembered;
    int made=0,writes=0,refusedWrite=0;

    std::string name(const std::string &id,bool verbose) const {
        return verbose || (id!=current && id!=preferred) ? id : id==current ? "{current}" : "{default}";
    }
    std::string listing(bool verbose,bool manager) const {
        const std::string heading=german?"Windows-Startladeprogramm":"Windows Boot Loader",rule(heading.size(),'-');
        const std::string id=german?"Bezeichner              ":"identifier              ";
        const std::string about=german?"Beschreibung            ":"description             ";
        std::string text;
        if (manager) {
            text+=std::string(german?"Windows-Start-Manager":"Windows Boot Manager")+"\n--------------------\n"+id+
                  "{9dea862c-5cdd-4e70-acc1-f32b344d4795}\ndefault                 "+name(preferred,verbose)+"\n";
            for (size_t i=0;i<order.size();++i) text+=(i?"                        ":"displayorder            ")+name(order[i],verbose)+"\n";
            if (!sequence.empty()) text+="bootsequence            "+name(sequence[0],verbose)+"\n";
            text+="\n";
        }
        for (const auto &[key,entry]:entries) {
            text+=heading+"\n"+rule+"\n"+id+name(key,verbose)+"\ndevice                  partition=C:\n"+about+entry.description+
                  "\nresumeobject            {0b5e0002-0000-4000-8000-000000000002}\n";
            if (!entry.safeboot.empty()) text+="safeboot                "+entry.safeboot+"\n";
            text+="\n";
        }
        return text;
    }
    bool bcdedit(const std::wstring &arguments,std::string *output) {
        const auto line=narrow(arguments);
        commands.push_back(line);
        if (!failing.empty() && line.rfind(failing,0)==0) return false;
        List w{""};
        bool quoted=false;
        for (char c:line) {
            if (c=='"') quoted=!quoted;
            else if (c==' ' && !quoted) w.emplace_back();
            else w.back()+=c;
        }
        const auto known=w.size()>1 && entries.count(w[1]);
        const auto drop=[&](List &list){list.erase(std::remove(list.begin(),list.end(),w[1]),list.end());};
        std::string text;
        if (w.size()==4 && w[0]=="/copy" && w[1]=="{current}" && w[2]=="/d") {
            char id[40];
            std::snprintf(id,sizeof(id),"{f1d0c0de-0000-4000-8000-%012d}",++made);
            entries[id]={w[3],entries[current].safeboot};
            order.push_back(id);
            text=copied;
            if (const auto at=text.find('%');at!=std::string::npos) text.replace(at,1,id);
        } else if (w.size()==4 && w[0]=="/set" && known && w[2]=="safeboot" && w[3]=="network") entries[w[1]].safeboot="Network";
        else if (w.size()==3 && w[0]=="/displayorder" && known && w[2]=="/remove") drop(order);
        else if (w.size()==2 && w[0]=="/bootsequence" && known) sequence={w[1]};
        else if (w.size()==2 && w[0]=="/delete" && known) {entries.erase(w[1]);drop(order);drop(sequence);}
        else if (line=="/enum all /v") text=listing(true,true);
        else if (line=="/enum osloader") text=listing(false,false);
        else return false;
        if (output && utf16) {
            *output=std::string("\xff\xfe",2);
            for (char c:text) {*output+=c;*output+='\0';}
        } else if (output) *output=text;
        return true;
    }
    fluxservice::BootStore store() {
        fluxservice::BootStore s;
        s.safeMode=safeMode;
        s.bcdedit=[this](const std::wstring &arguments,std::string *output){return bcdedit(arguments,output);};
        s.recall=[this](std::wstring &entry){entry=remembered;return registered;};
        s.remember=[this](const std::wstring &entry){
            if (++writes==refusedWrite) return false;
            registered=true;remembered=entry;
            return true;
        };
        s.forget=[this]{registered=false;remembered.clear();};
        return s;
    }
    // Only the copy ever changes. Reading the running entry for it is fine.
    bool untouched() const {
        const auto it=entries.find(windows);
        if (it==entries.end() || !it->second.safeboot.empty() || it->second.description!="Windows 11") return false;
        for (const auto &c:commands) {
            if (c.rfind("/copy {current} ",0)==0 || c.rfind("/enum ",0)==0) continue;
            for (const auto &other:{std::string("{current}"),std::string("{default}"),current,preferred})
                if (c.find(other)!=std::string::npos) return false;
        }
        return true;
    }
    // Nothing of FluxDesk's is left.
    bool clean() const {return entries.size()==1 && entries.count(windows) && order==List{windows} && sequence.empty() && !registered;}
};

void identifiers() {
    using fluxservice::bootId,fluxservice::copiedEntry;
    expect(bootId(std::string(windows)) && bootId(std::wstring(L"{0B5E0001-ABCD-4000-8000-00000000000F}")),"an identifier was refused");
    for (const char *bad:{"","{current}","{0b5e0001-0000-4000-8000-00000000001}","0b5e0001-0000-4000-8000-000000000001",
                          "{0b5e0001-0000-4000-8000-00000000000g}","{0b5e000100-00-4000-8000-000000000001}",
                          "{0b5e0001-0000-4000-8000-000000000001} /set {current} safeboot minimal"})
        expect(!bootId(std::string(bad)),"something else passed as an identifier");
    const std::string id="{0b5e0001-0000-4000-8000-0000000000ab}";
    expect(copiedEntry("The entry was successfully copied to "+id+".\r\n")==wide(id),"English");
    expect(copiedEntry("Der Eintrag wurde erfolgreich in "+id+" kopiert.\r\n\x84")==wide(id),"German in code page 850");
    // Shift JIS: the second byte of each katakana BO is '{'.
    expect(copiedEntry("\x83\x7b\x83\x7b"+id+"\x82\xc9\x83\x52\x83\x73\x81\x5b\x82\xb5\x82\xdc\x82\xb5\x82\xbd")==wide(id),"Shift JIS");
    std::string utf16("\xff\xfe",2);
    for (char c:"Copied to "+id+".") {utf16+=c;utf16+='\0';}
    expect(copiedEntry(utf16)==wide(id),"UTF-16");
    expect(copiedEntry("{0B5E0001-0000-4000-8000-0000000000AB}")==wide(id),"capital letters");
    expect(copiedEntry(id+" "+id)==wide(id),"the same identifier twice");
    expect(copiedEntry("The copy failed.").empty() && copiedEntry("{current}").empty(),"an identifier from nothing");
    expect(copiedEntry(id+" "+windows).empty(),"one of two identifiers");
}
void listings() {
    const auto block=[](const std::string &name,const std::string &value,const std::string &description){
        return "Windows Boot Loader\r\n-------------------\r\n"+name+"              "+value+"\r\ndescription             "+description+
               "\r\nresumeobject            {0b5e0002-0000-4000-8000-000000000002}\r\n\r\n";
    };
    const auto found=fluxservice::bootEntries(
        block("identifier","{current}","FluxDesk safe mode")+block("identifier","{default}","FluxDesk safe mode")+
        block("identifier","{f1d0c0de-0000-4000-8000-000000000001}","FluxDesk safe mode")+
        block("identifier","{f1d0c0de-0000-4000-8000-000000000002}","My FluxDesk safe mode")+
        block("identifier","{f1d0c0de-0000-4000-8000-000000000003}","FluxDesk safe mode (old)")+
        block("device","ramdisk=[C:]\\Recovery\\Winre.wim,{f1d0c0de-0000-4000-8000-000000000004}","FluxDesk safe mode")+
        block("\x83\x7b\x83\x7b","{F1D0C0DE-0000-4000-8000-000000000005}","FluxDesk safe mode")+
        "description             FluxDesk safe mode\r\n",fluxservice::safeModeEntry);
    std::vector<std::pair<std::wstring,bool>> expected{{L"{f1d0c0de-0000-4000-8000-000000000001}",true},
        {L"{f1d0c0de-0000-4000-8000-000000000002}",false},{L"{f1d0c0de-0000-4000-8000-000000000003}",false},
        {L"{f1d0c0de-0000-4000-8000-000000000005}",true}};
    expect(found==expected,"the entries of a listing were misread");
}
// One request, safe mode, then the next normal start.
void restart(bool german,bool utf16) {
    Machine m;
    m.german=german;m.utf16=utf16;
    if (german) m.copied="Der Eintrag wurde erfolgreich in % kopiert.";
    std::wstring made;
    expect(fluxservice::startSafeBoot(m.store(),made),"safe mode was not prepared");
    const auto copy=narrow(made);
    expect(fluxservice::bootId(made) && m.entries.count(copy) && m.entries[copy].safeboot=="Network","the copy has no safe mode");
    expect(m.entries[copy].description=="FluxDesk safe mode" && m.order==List{windows},"the copy is in the boot menu");
    expect(m.sequence==List{copy} && m.registered && m.remembered==made,"the copy does not start once or is not remembered");
    // In safe mode the copy is what runs. The boot sequence is used up.
    m.safeMode=true;m.current=copy;m.sequence.clear();
    std::wstring again;
    fluxservice::settleSafeBoot(m.store());
    expect(m.entries.count(copy) && m.registered && !fluxservice::startSafeBoot(m.store(),again),"safe mode changed the copy");
    m.safeMode=false;m.current=windows;
    fluxservice::settleSafeBoot(m.store());
    expect(m.clean(),"a normal start left the copy or the registration");
    expect(m.untouched(),"the entry that runs normally was changed");
}
// Windows did not restart, the restart was cancelled, or a newer request came.
void cancelled() {
    Machine m;
    std::wstring first,second;
    expect(fluxservice::startSafeBoot(m.store(),first) && fluxservice::endSafeBoot(m.store(),first) && m.clean(),
           "a cancelled request left something");
    expect(fluxservice::startSafeBoot(m.store(),first) && fluxservice::startSafeBoot(m.store(),second),"a second request failed");
    expect(first!=second && !m.entries.count(narrow(first)) && m.entries.size()==2,"the older copy stayed");
    expect(fluxservice::endSafeBoot(m.store(),first) && m.registered && m.sequence==List{narrow(second)},"an old request took a newer one back");
    expect(fluxservice::endSafeBoot(m.store(),second) && m.clean() && m.untouched(),"the newer request left something");
}
// A step that fails takes back the ones before it.
void steps() {
    for (const char *step:{"/copy","/set","/bootsequence"}) {
        Machine m;
        m.failing=step;
        std::wstring made;
        expect(!fluxservice::startSafeBoot(m.store(),made) && made.empty() && m.clean() && m.untouched(),step);
    }
    for (int write:{1,2}) {
        Machine m;
        m.refusedWrite=write;
        std::wstring made;
        expect(!fluxservice::startSafeBoot(m.store(),made) && m.clean() && m.untouched(),"a registration that failed left something");
    }
    Machine menu;
    menu.failing="/displayorder";
    std::wstring made;
    expect(fluxservice::startSafeBoot(menu.store(),made) && menu.sequence==List{narrow(made)},"a copy in the boot menu stopped it");
    // Output without exactly one identifier: the copy is found by its description.
    for (const char *text:{"Der Vorgang wurde erfolgreich beendet.","% {0b5e0001-0000-4000-8000-000000000001}"}) {
        Machine m;
        m.copied=text;
        expect(!fluxservice::startSafeBoot(m.store(),made) && m.made==1 && m.clean() && m.untouched(),"an unread copy stayed");
    }
}
// What the service finds at a normal start when something went wrong earlier.
void leftovers() {
    const std::string lost="{f1d0c0de-0000-4000-8000-0000000000aa}",theirs="{f1d0c0de-0000-4000-8000-0000000000bb}",
                      chosen="{f1d0c0de-0000-4000-8000-0000000000cc}";
    // A crash between the copy and writing down its identifier.
    Machine m;
    m.registered=true;
    m.entries[lost]={"FluxDesk safe mode","Network"};
    m.entries[theirs]={"My FluxDesk safe mode",""};
    m.entries[chosen]={"FluxDesk safe mode",""};
    m.preferred=chosen;
    fluxservice::settleSafeBoot(m.store());
    expect(!m.entries.count(lost) && !m.registered,"a copy whose identifier got lost stayed");
    expect(m.entries.count(theirs) && m.entries.count(chosen) && m.entries.count(windows),"an entry that is not FluxDesk's copy went");
    // Someone deleted the copy, or made it the default entry.
    for (bool deleted:{true,false}) {
        Machine n;
        std::wstring made;
        fluxservice::startSafeBoot(n.store(),made);
        const auto copy=narrow(made);
        if (deleted) n.bcdedit(L"/delete "+made,nullptr);
        else n.preferred=copy;
        fluxservice::settleSafeBoot(n.store());
        expect(deleted ? !n.registered : n.entries.count(copy) && n.registered,deleted ? "a registration outlived its copy" : "the default entry went");
    }
    // A store that cannot be read or changed keeps everything, and nothing new starts.
    for (const char *failing:{"/","/delete"}) {
        Machine n;
        std::wstring made,again;
        fluxservice::startSafeBoot(n.store(),made);
        n.failing=failing;
        expect(!fluxservice::endSafeBoot(n.store()) && n.registered && n.entries.count(narrow(made)),"a registration went before its copy");
        expect(!fluxservice::startSafeBoot(n.store(),again) && n.sequence==List{narrow(made)},"a new request ignored the old copy");
    }
}
}

int main() {
    identifiers();
    listings();
    restart(false,false);
    restart(true,false);
    restart(false,true);
    cancelled();
    steps();
    leftovers();
    if (failures) {std::printf("%d failures\n",failures);return 1;}
    std::printf("Safe mode restart passed\n");
    return 0;
}
