// No browser or external network required. Drive the console handlers with
// synthetic responses and a small in-memory model of their document elements.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const {runInNewContext} = require("node:vm");
const script = fs.readFileSync(path.join(__dirname,"../team/console.js"),"utf8");
const page = fs.readFileSync(path.join(__dirname,"../team/console.html"),"utf8");
const appearance = fs.readFileSync(path.join(__dirname,"../team/appearance.js"),"utf8");
function loadTheme(localStorage) {
    const root={dataset:{}}, toggle={hidden:true};
    runInNewContext(appearance,{
        window:{localStorage},
        document:{documentElement:root,getElementById:()=>toggle,addEventListener(event,handler){handler();}}
    });
    assert.equal(toggle.hidden,false);
    return {root,toggle};
}
const prefs=new Map();
const storage={getItem:key=>prefs.get(key),setItem:(key,value)=>prefs.set(key,value)};
const view=loadTheme(storage);
// Light until someone asks for dark, whatever the system has.
assert.equal(view.root.dataset.theme,"light");
assert.equal(view.toggle.textContent,"Dark theme");
view.toggle.onclick();
assert.equal(view.root.dataset.theme,"dark");
view.toggle.onclick();
assert.deepEqual([...prefs],[["fluxdesk.appearance","light"]]);
assert.equal(loadTheme(storage).root.dataset.theme,"light");
const ephemeral=loadTheme(undefined);
ephemeral.toggle.onclick();
assert.equal(ephemeral.root.dataset.theme,"dark");
class Element {
    constructor(tag, text="") {this.tag=tag;this.textContent=text;this.children=[];this.value="";}
    append(...children) { this.children.push(...children); }
    replaceChildren(...children) { this.children = children; }
    setAttribute(key,value) {this[key]=value;}
    reset() {ids.key.value=ids.otp.value="";}
}
const ids=Object.fromEntries(Array.from(page.matchAll(/id="([^"]+)"/g),m=>[m[1],new Element(m[1])]));
const nav=new Element("nav"),table=new Element("table");
const document={
    getElementById:id=>ids[id],createElement:type=>new Element(type),
    querySelector:key=>({nav,table})[key],querySelectorAll:key=>key==="nav button"?nav.children:[]
};
const requests=[];
let role="admin",extra={};
const directory=()=>({
    title:"Studio",me:1,members:[{id:1,name:"Test",role,team:"Apps"},{id:2,name:"Peer",role:"member",team:"Apps"}],
    sessions:[{id:"s",host:1,viewer:2,state:"approved",until:90000}],
    requests:[{id:7,at:1000,author:2,subject:"Audio",assigned:null},
              {id:8,at:1000,author:1,subject:"Display",assigned:null}],
    closed:[{id:9,at:900,author:1,subject:"Video",closed:1}],
    policy:{allow:1,start:0,end:24,duration:60,idle:0,displays:4,watermark:true,lan:false},
    ...extra
});
const samples={
    "vault-list":{entries:[{id:1,name:"Router",kind:"password",username:"admin",target:"10.0.0.1",secret:"hunter2",minutes:60,exclusive:true,
        approval:true,rotateDays:0,pending:false,due:true,checkouts:1,holders:[{member:2,until:5000,checkout:4}],account:{directory:"corp",dn:"cn=router"}}],requests:[],
        approvals:[{id:5,entry:1,name:"Router",member:2,reason:"Patch",ticket:7,requested:1000}]},
    "vault-history":{checkouts:[{id:4,entry:1,name:"Router",member:2,reason:"Patch",requested:900,state:"released",approver:1}],
        rotations:[{id:1,entry:1,name:"Router",version:2,actor:1,at:800,method:"generated",confirmed:850,confirmer:1}]},
    "archive-search":{items:[{id:"a".repeat(24),owner:2,ownerName:"Peer",name:"Demo call",kind:"mp4",size:3145728,recorded:1000,held:false,holdReason:null}]},
    "archive-link":{url:"/archive/download?token=one",expires:1300},
    "fleet-devices":{devices:[{id:3,owner:2,name:"Laptop",platform:"macos",arch:"arm64",version:"1.0.0",seen:1000,recent:true,reported:900,
        compliance:{ok:false,issues:["Firewall off"]},alerts:1}],requireCompliant:false},
    "fleet-alerts":{alerts:[{id:6,device:3,kind:"posture",key:"firewall",detail:"Firewall is off",opened:1000,resolved:0,deviceName:"Laptop",owner:2}]},
    "fleet-policy":{policy:{minimumVersions:{macos:"1.0.0"},requireFirewall:true,maxUpdateAgeDays:0,maxPending:-1,blockedSoftware:["Steam"],
        requiredSoftware:[],vpnNetworks:[],staleMinutes:10},requireCompliant:false,vpnNetworks:[]},
    "fleet-software":{software:[{device:3,deviceName:"Laptop",owner:2,name:"Steam",version:"2.0",publisher:"Valve"}],truncated:false},
    "rollout-profiles":{profiles:[{name:"Kiosk",settings:{locked:["history"]},version:"f".repeat(64),updated:1000,groups:["Apps"],devices:[3]}]},
    "rollout-status":{devices:[{device:3,name:"Laptop",owner:2,profile:"Kiosk",expected:"f",applied:"e",ok:true,errors:[],at:1000,current:false}]},
    "vuln-findings":{findings:[{device:3,deviceName:"Laptop",owner:2,product:"Example Viewer",version:"4.1",advisory:"GHSA-1",severity:"critical",
        fixed:"4.2.1",found:900,catalog:false,patch:"viewer",fix:"viewer-update",summary:"Remote code execution",aliases:["CVE-2026-1"],url:""},
        {device:3,deviceName:"Laptop",owner:2,product:"Office",version:"16.0.1",advisory:"catalog:office",severity:"medium",fixed:"16.0.2",found:900,
        catalog:true,patch:null,fix:null,summary:"Older than the workspace minimum 16.0.2",aliases:[],url:""}],truncated:false},
    "patch-catalog":{catalog:[{id:"viewer",software:"Example Viewer",minimum:"4.2.1",platforms:["windows"],severity:"high",fix:"viewer-update",devices:2},
        {id:"office",software:"Office",minimum:"16.0.2",platforms:["windows","macos","linux"],severity:"medium",devices:1}],jobs:true},
    "vuln-status":{sources:[{source:"https://feeds.example",kind:"url",advisories:12,skipped:1,fetched:1000,checked:1000,next:2000,
        error:"The feed server answered 500.",failures:2}],catalog:2,pending:3,threshold:"high",alerts:true,jobs:true},
    "jobs-devices":{devices:[{device:3,name:"Laptop",platform:"macos",owner:2,consent:"diagnostics",enrolled:900,seen:1000}]},
    "jobs-catalog":{jobs:[{id:"builtin:system",title:"System summary",kind:"diagnostic",platforms:["macos"],timeout:120,builtin:true},
        {id:"builtin:disks",title:"Disks and volumes",kind:"diagnostic",platforms:["macos"],timeout:120,builtin:true},
        {id:"fix",title:"Fix",kind:"maintenance",platforms:["macos"],timeout:60,builtin:false},
        {id:"firefox-win",title:"Firefox",kind:"maintenance",platforms:["windows"],timeout:600,builtin:false,type:"package",manager:"winget",
        action:"upgrade",package:"Mozilla.Firefox",approval:true}],library:{errors:[]},approval:true},
    "jobs-runs":{runs:[{id:21,device:3,deviceName:"Laptop",owner:2,job:"fix",state:"approval",creator:2,created:1000,exit:null,error:null},
        {id:22,device:3,deviceName:"Laptop",owner:2,job:"fix",state:"approval",creator:1,created:990,exit:null,error:null},
        {id:23,device:3,deviceName:"Laptop",owner:2,job:"builtin:disks",state:"queued",creator:1,created:980,exit:null,error:null},
        {id:24,device:3,deviceName:"Laptop",owner:2,job:"builtin:system",state:"done",creator:1,created:970,exit:0,error:null},
        {id:25,device:3,deviceName:"Laptop",owner:2,job:"onboard",state:"failed",creator:1,created:960,exit:1,error:null,type:"workflow",
        steps:[{job:"builtin:system",status:"done"},{job:"cleanup",status:"failed"}]}]},
    "calsync-status":{calendars:[{calendar:"1",member:1,synced:0,next:0,error:"",failures:0,events:1,pending:0,conflicts:1}]},
    "calsync-conflicts":{conflicts:[{id:7,calendar:"1",ticket:3,stamp:1000,proposed:2000,reason:"overlap",message:"Overlaps another appointment.",at:900,applicable:true}]},
    "mail-status":{configured:true,host:"smtp.example",port:587,security:"starttls",sender:"desk@example",intake:false,dmarc:false,queue:1,failing:1,
        sent:0,received:0,lastError:"OSError",templates:[],links:true},
    "itsm-status":{configured:true,kind:"jira",url:"https://jira.example",queue:0,failing:0,lastError:"",
        links:[{ticket:7,key:"HELP-7",url:"https://jira.example/browse/HELP-7",closed:0}]},
    "domain-list":{domains:[{name:"example.com",verified:true,added:1000,checked:0}]},
    "intake-requesters":{requesters:{"11":{name:"Pat Doe",email:"pat@example.com",channel:"web",comment:""}}},
    "assistant-summary":{summary:"- Audio fails\nNext steps:\n- Reinstall the driver",generated:true,model:"local",replies:1,cached:false}
};
const fetch=async (url,options)=>{
    assert.equal(options.redirect,"error");
    assert.equal(options.credentials,"omit");
    const method=url.slice(4);
    assert.equal(options.headers.Authorization, "Bearer "+(method==="login"?"key":"token"));
    requests.push([method,JSON.parse(options.body)]);
    const json=async()=>({login:{session:"token"},directory:directory(),usage:{rows:[]},audit:{events:[]},
        conversation:{replies:[{name:"Test",message:"<b>message</b>",stamp:1000}]},...samples}[method] || {});
    return {ok:true,status:200,json};
};
const runtime={document,fetch,AbortSignal,window:{isSecureContext:true,addEventListener(){}},confirm:()=>true};
runInNewContext(script,runtime);
const flush=()=>new Promise(resolve=>setImmediate(resolve));
async function login() {
    ids.key.value="key";
    ids.login.onsubmit({preventDefault(){}});
    await flush();
}
(async ()=>{
    await login();
    assert.equal(ids.dashboard.hidden,false);
    assert.equal(ids.key.value,"");
    assert.equal(table.children.length,2);
    assert.deepEqual(nav.children.map(tab=>tab.textContent),["Sessions","Members","Devices","Sign-ins","Support","Closed","Policy","Usage","Audit"]);
    assert.equal(ids.parts.hidden,true);assert.equal(ids.lookup.hidden,true);
    await ids.counts.children[0].onclick();
    assert.equal(ids.section.textContent,"Members");
    await ids.counts.children[1].onclick();
    assert.equal(ids.search.value,"waiting");
    assert.equal(table.children.length,1);
    assert.equal(ids.empty.hidden,false);
    await ids.counts.children[2].onclick();
    assert.equal(ids.search.value,"approved");
    assert.equal(table.children.length,2);
    await nav.children[0].onclick();
    assert.equal(ids.search.value,"");
    await ids.counts.children[3].onclick();
    assert.equal(ids.section.textContent,"Support");
    for (const tab of nav.children) {
        await tab.onclick();
        assert.equal(ids.section.textContent,tab.textContent);
        if (tab.textContent==="Members") {
            ids.search.value="peer apps";ids.search.oninput();
            assert.equal(table.children.length,2);
        }
        if (tab.textContent==="Support") {
            await table.children[1].children[4].children[0].onclick();
            assert.deepEqual(requests.at(-2),["take",{id:7}]);
        }
    }
    assert.ok(requests.some(([m])=>m==="audit"));
    await ids.logout.onclick();
    assert.equal(table.children.length,0);
    role="guest";await login();
    assert.equal(ids.dashboard.hidden,true);
    assert.equal(requests.at(-1)[0],"logout");
    assert.match(ids.notice.textContent,/administrator/);
    nav.replaceChildren();
    runInNewContext(script,{...runtime,window:{...runtime.window,location:{pathname:"/support"}}});
    await login();
    assert.equal(nav.children.length,3);
    assert.equal(table.children.length,2);
    assert.equal(table.children[1].children[2].textContent,"Display");
    await table.children[1].children[4].children[0].onclick();
    assert.equal(ids.messages.children.at(-1).textContent,"<b>message</b>");
    ids.message.value="Help";
    ids.post.onsubmit({preventDefault(){}});
    await flush();
    assert.deepEqual(requests.at(-2),["reply",{id:8,message:"Help"}]);
    await nav.children[1].onclick();
    await table.children[1].children[5].children[0].onclick();
    assert.equal(ids.survey.hidden,false);
    ids.rating.value="4";ids.survey.onsubmit({preventDefault(){}});
    await flush();
    assert.deepEqual(requests.at(-2),["survey",{id:9,rating:4}]);
    assert.ok(!requests.some(([m])=>m==="intake-requesters"));
    // Optional sections: shown when the directory lists the feature, gated by caller, posting exact bodies.
    const last=method=>requests.filter(([m])=>m===method).at(-1)?.[1];
    const cell=(row,col)=>table.children[row].children[col];
    const shown=()=>nav.children.map(tab=>tab.textContent);
    const open=async label=>nav.children.find(tab=>tab.textContent===label).onclick();
    const view=async label=>ids.parts.children.find(tab=>tab.textContent===label).onclick();
    const submit=async form=>{form.onsubmit({preventDefault(){}});await flush();};
    let answer=null,popup;
    role="admin";
    extra={features:{vault:{enabled:true},archive:{enabled:true},fleet:{reports:true},vulns:{enabled:true,feeds:1},rollout:{active:true},jobs:{enabled:true},
        calsync:{calendar:true,shared:false,conflicts:1},mailer:{address:""},itsm:{kind:"jira"},directory:{ldap:true},
        intake:{public:true},assistant:{model:true,guides:true}},
        requests:[{id:7,at:1000,author:2,subject:"Audio",assigned:null},{id:11,at:1000,author:0,subject:"Printer",assigned:null}]};
    nav.replaceChildren();
    runInNewContext(script,{...runtime,URL,prompt:()=>answer,window:{...runtime.window,
        location:{pathname:"/",href:"https://team.example/",origin:"https://team.example"},
        open:()=>(popup={location:{replace(url){popup.url=url;}},close(){popup.closed=true;}})}});
    await login();
    assert.deepEqual(shown().slice(9),["Vault","Archive","Fleet","Settings profiles","Jobs","Calendar","Integrations"]);
    assert.equal(ids.department.hidden,true);
    await open("Vault");
    assert.deepEqual(ids.parts.children.map(tab=>tab.textContent),["Entries","Approvals","History"]);
    assert.equal(cell(1,0).textContent,"Router");
    assert.match(cell(1,4).textContent,/^Rotation due · Checked out by Peer until /);
    assert.ok(!table.children.flatMap(row=>row.children).some(td=>String(td.textContent).includes("hunter2")));
    assert.match(cell(1,5).textContent,/Directory corp$/);
    await cell(1,6).children[0].onclick();
    assert.deepEqual(last("vault-rotate-target"),{id:1});
    await view("Approvals");
    assert.equal(cell(1,1).textContent,"Peer");
    await cell(1,5).children[0].onclick();
    assert.deepEqual(last("vault-approve"),{request:5,approve:true});
    await cell(1,5).children[1].onclick();
    assert.deepEqual(last("vault-approve"),{request:5,approve:false});
    await view("History");
    assert.deepEqual([cell(1,3).textContent,cell(2,3).textContent],["released","Rotated to version 2 · generated"]);
    await open("Archive");
    assert.equal(ids.lookup.hidden,false);assert.equal(ids.held.hidden,false);assert.equal(ids.parts.hidden,true);
    ids.query.value="demo";ids.held.value="1";
    await submit(ids.lookup);
    assert.deepEqual(last("archive-search"),{query:"demo",held:true});
    assert.equal(cell(1,4).textContent,"3.0 MiB");
    await cell(1,6).children[1].onclick();
    assert.equal(last("archive-hold"),undefined);
    answer="Case 7";
    await cell(1,6).children[1].onclick();
    assert.deepEqual(last("archive-hold"),{id:"a".repeat(24),held:true,reason:"Case 7"});
    assert.deepEqual(last("archive-search"),{query:"demo",held:true});
    await cell(1,6).children[0].onclick();
    assert.deepEqual(last("archive-link"),{id:"a".repeat(24)});
    assert.equal(popup.url,"https://team.example/archive/download?token=one");
    await cell(1,6).children[2].onclick();
    assert.deepEqual(last("archive-delete"),{id:"a".repeat(24)});
    await open("Fleet");
    assert.equal(ids.lookup.hidden,true);
    assert.equal(cell(1,4).textContent,"Issues: Firewall off");
    assert.equal(cell(1,5).textContent,1);
    await view("Alerts");
    answer="Enabled the firewall";
    await cell(1,5).children[0].onclick();
    assert.deepEqual(last("fleet-resolve"),{id:6,note:"Enabled the firewall"});
    await view("Policy");
    assert.deepEqual([cell(1,1).textContent,cell(2,1).textContent],["macos 1.0.0","Required"]);
    await view("Software");
    assert.equal(ids.query.value,"");assert.equal(ids.held.hidden,true);assert.equal(table.children.length,1);
    ids.query.value="steam";
    await submit(ids.lookup);
    assert.deepEqual(last("fleet-software"),{query:"steam"});
    assert.equal(cell(1,2).textContent,"Steam");
    await view("Vulnerabilities");
    assert.deepEqual([cell(1,4).textContent,cell(2,4).textContent],["GHSA-1 · CVE-2026-1 · Remote code execution","Older than the workspace minimum 16.0.2"]);
    assert.equal(cell(2,7).children.length,0);
    await cell(1,7).children[0].onclick();
    assert.deepEqual(last("patch-run"),{id:"viewer",devices:[3]});
    await view("Patches");
    assert.deepEqual([1,2].map(row=>cell(row,7).children.length),[1,0]);
    await cell(1,7).children[0].onclick();
    assert.deepEqual(last("patch-run"),{id:"viewer"});
    await view("Feeds");
    assert.deepEqual([cell(1,6).textContent,cell(2,6).textContent],["3 devices waiting to be matched","The feed server answered 500. · 2 failures in a row"]);
    await cell(1,7).children[0].onclick();
    assert.deepEqual(last("vuln-refresh"),{});
    await open("Settings profiles");
    assert.equal(cell(1,0).textContent,"Kiosk");
    await view("Status");
    assert.equal(cell(1,3).textContent,"Outdated");
    await open("Jobs");
    const [pick,run]=cell(1,6).children;
    assert.deepEqual(pick.children.map(option=>option.value),["builtin:system","builtin:disks"]);
    pick.value="builtin:disks";
    await run.onclick();
    assert.deepEqual(last("jobs-run"),{job:"builtin:disks",devices:[3]});
    assert.equal(ids.parts.children.find(tab=>tab["aria-pressed"]==="true").textContent,"Runs");
    assert.deepEqual([1,2,3,4].map(row=>cell(row,6).children.map(b=>b.textContent)),
        [["Approve","Cancel run"],["Cancel run"],["Cancel run"],[]]);
    assert.deepEqual([cell(4,5).textContent,cell(5,5).textContent],["Exit 0","1 of 2 steps done · failed: cleanup"]);
    await cell(1,6).children[0].onclick();
    assert.deepEqual(last("jobs-approve"),{run:21});
    await cell(3,6).children[0].onclick();
    assert.deepEqual(last("jobs-cancel"),{run:23});
    await view("Catalog");
    assert.equal(cell(1,0).textContent,"System summary");
    assert.deepEqual([3,4].map(row=>cell(row,5).textContent),["Script","Package · winget upgrade Mozilla.Firefox · needs approval"]);
    await open("Calendar");
    assert.equal(cell(1,0).textContent,"Test");
    await view("Conflicts");
    await cell(1,6).children[1].onclick();
    assert.deepEqual(last("calsync-resolve"),{id:7,keep:"calendar"});
    await open("Integrations");
    assert.deepEqual(ids.parts.children.map(tab=>tab.textContent),["Email","ITSM","Domains"]);
    assert.equal(cell(3,1).textContent,"1 waiting · 1 failing");
    await view("ITSM");
    await cell(2,4).children[0].onclick();
    assert.deepEqual(last("itsm-retry"),{ticket:7});
    await cell(1,4).children[0].onclick();
    assert.deepEqual(last("itsm-retry"),{});
    await view("Domains");
    assert.equal(cell(1,0).textContent,"example.com");
    // External requesters come from intake; the assistant summary stays local.
    await open("Support");
    assert.deepEqual(last("intake-requesters"),{tickets:[11]});
    assert.equal(cell(2,1).textContent,"Pat Doe · pat@example.com");
    assert.equal(cell(2,3).textContent,"Unassigned");
    await cell(1,4).children[1].onclick();
    assert.equal(ids.summarize.hidden,false);assert.equal(ids.summary.hidden,true);
    await ids.summarize.onclick();
    assert.deepEqual(requests.at(-1),["assistant-summary",{id:7}]);
    assert.equal(ids.digest.textContent,"- Audio fails\nNext steps:\n- Reinstall the driver");
    assert.match(ids.generated.textContent,/not posted/);
    assert.equal(ids.summary.hidden,false);
    ids.back.onclick();
    assert.equal(ids.summary.hidden,true);
    // Scoped administrators see their department and lose workspace-wide views.
    await open("Integrations");
    extra={...extra,department:"Sales",features:{...extra.features,intake:undefined}};
    await ids.refresh.onclick();
    assert.equal(ids.section.textContent,"Sessions");
    assert.equal(ids.actor.textContent,"Test · admin");
    assert.equal(ids.department.textContent,"Department: Sales");
    assert.equal(ids.department.hidden,false);
    assert.ok(!shown().includes("Integrations") && shown().includes("Calendar"));
    await open("Fleet");
    assert.ok(ids.parts.children.some(tab=>tab.textContent==="Patches") && !ids.parts.children.some(tab=>tab.textContent==="Feeds"));
    await open("Archive");
    assert.deepEqual(cell(1,6).children.map(b=>b.textContent),["Download","Delete recording"]);
    await open("Support");
    assert.equal(cell(2,1).textContent,"External requester");
    await ids.logout.onclick();
    assert.equal(nav.children.length,9);
    assert.equal(ids.department.hidden,true);
    console.log("Admin sections, role restrictions, portal conversations, filtering, assignment and surveys passed");
    console.log("Optional sections, feature gating, external requesters, approvals, legal holds, summaries and departments passed");
})().catch(err=>{console.error(err);process.exitCode=1;});
