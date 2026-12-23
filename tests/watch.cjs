// Launch the real workspace on loopback and run the browser guest page with
// Web Crypto against it. The native half seals and checks with the desktop
// host's own code in FluxBrowserCheck. No real screen, input or sound device.
const {spawn,execFileSync} = require("node:child_process");
const {mkdtempSync,readFileSync,rmSync} = require("node:fs");
const {tmpdir} = require("node:os");
const {basename,join} = require("node:path");
const {once} = require("node:events");
const assert = require("node:assert/strict");
const {webcrypto,createHash} = require("node:crypto");
const {runInNewContext} = require("node:vm");
const [python,tool] = process.argv.slice(2);
const pause = ms => new Promise(resolve => setTimeout(resolve,ms));
async function until(check,what) {
    for (let i=0;i<100;i++) {
        if (await check()) return;
        await pause(60);
    }
    throw Error("Timed out waiting for "+what);
}
async function run() {
    const dir=mkdtempSync(join(tmpdir(),"flux-watch-"));
    const args=["-B",join(__dirname,"../team/service.py"),"--db",join(dir,"fixture.sqlite")];
    const env=Object.fromEntries(Object.entries(process.env).filter(([k])=>!k.startsWith("FLUX_")));
    env.FLUX_BROWSER_GUESTS="1";
    const native=(argv,input)=>execFileSync(tool,argv,{encoding:"utf8",input,env:{...env,QT_QPA_PLATFORM:"offscreen"}}).trim();
    const owner=execFileSync(python,[...args,"--init","Browser"],{env,encoding:"utf8"}).trim();
    const child=spawn(python,[...args,"--port","0"],{env});
    try {
        const origin="http://"+String((await once(child.stdout,"data"))[0]).trim().split(" ").at(-1);
        async function post(token,method,body={},status=200) {
            const r=await fetch(origin+"/v1/"+method,{method:"POST",headers:{
                "Content-Type":"application/json",Authorization:"Bearer "+token},body:JSON.stringify(body)});
            assert.equal(r.status,status,method);
            return r.json();
        }
        const host=(await post(owner,"login")).session;
        // Control, copied text, sound and files need a policy that allows them. Changing it ends shares.
        const {policy}=await post(host,"directory");
        await post(host,"policy",{...policy,allow:policy.allow|2|4|32|64});
        const {id,token}=await post(host,"web-create");
        // Elements start as in watch.html.
        const hidden=new Set(["theme","sound","send","pick","fit","leave","stage","files","receive","decline","stop","save"]);
        const text={mode:"View only",sound:"Play sound"};
        const ids={};
        const el=name=>ids[name]??={hidden:hidden.has(name),textContent:text[name]??"",classes:new Set(),focus(){},click(){},
            setPointerCapture(){},classList:{toggle(c,on=!ids[name].classes.has(c)){
                if (on) ids[name].classes.add(c); else ids[name].classes.delete(c);
                return on;
            }}};
        let painted=false,tick,blob;
        const display=el("display");
        display.getContext=()=>({drawImage(){painted=true;}});
        display.getBoundingClientRect=()=>({left:10,top:20,width:960,height:540});
        const played=[],speakers=[];
        class AudioContext {
            constructor() {this.currentTime=0;this.destination={};speakers.push(this);}
            createBuffer(channels,length,sampleRate) {
                const data=Array.from({length:channels},()=>new Float32Array(length));
                return {sampleRate,length,duration:length/sampleRate,getChannelData:c=>data[c]};
            }
            createBufferSource() {
                const node={connect(){},start(at){played.push({at,buffer:node.buffer});}};
                return node;
            }
            close() {this.closed=true;}
        }
        // The clipboard of the guest's computer, as far as its browser lets the page write it.
        const board={text:"",allowed:true,legacy:true,tries:0};
        const heard={};
        let focused=true,area;
        const page={getElementById:el,hasFocus:()=>focused,body:{append(node){area=node;}},
            createElement:()=>({style:{},focus(){display.onblur?.();},select(){},remove(){area=undefined;}}),
            execCommand(name) {
                if (name!=="copy" || !area || !board.legacy) return false;
                board.text=area.value;
                return true;
            }};
        const navigator={clipboard:{async writeText(text) {
            board.tries++;
            if (!board.allowed) throw Error("Not allowed");
            board.text=text;
        }}};
        const location={pathname:"/watch",hash:"#"+id+"."+token+"."+Buffer.alloc(32,"z").toString("base64url")};
        const context={document:page,navigator,location,history:{replaceState(){location.hash="";}},
            window:{isSecureContext:true,crypto:webcrypto,addEventListener(type,f){heard[type]=f;}},
            crypto:webcrypto,AbortSignal,TextEncoder,TextDecoder,Blob,atob,btoa,Uint8Array,DataView,AudioContext,
            URL:{createObjectURL(b){blob=b;return "blob:received";},revokeObjectURL(){}},
            fetch:(path,options)=>fetch(origin+path,options),
            // The test runs each poll itself. Input pacing and retries use real timers.
            setTimeout:(f,ms)=>{if (f.name==="poll") {tick=f;return 0;} return setTimeout(f,ms);},clearTimeout(){},
            async createImageBitmap(blob) {
                const bytes=Buffer.from(await blob.arrayBuffer());
                assert.equal(bytes.readUInt16BE(0),0xffd8);
                assert.equal(bytes.readUInt16BE(bytes.length-2),0xffd9);
                return {close(){},width:480,height:270};
            }};
        runInNewContext(readFileSync(join(__dirname,"../team/watch.js"),"utf8"),context);
        assert.equal(location.hash,"");
        await el("join").onclick();
        for(let i=0;!tick && i<100;i++) await pause(20);
        assert.ok(tick);
        const {code}=await post(host,"web-poll",{id});
        assert.equal(code,el("code").textContent);
        assert.equal(painted,false);
        await post(host,"web-approve",{id,code});
        const frame=native(["--frame",id]);
        await post(host,"web-frame",{id,seq:1,frame});
        await tick();
        assert.ok(painted);
        assert.equal(el("mode").textContent,"View only");
        assert.equal(el("sound").hidden,true);
        assert.equal(el("send").hidden,true);

        // Who only views neither gets nor sets what is copied at the host.
        const clip=(number,kind,text="")=>native(["--clip",id,String(number),String(kind)],text);
        const paste=text=>{
            const e={stopped:false,preventDefault(){this.stopped=true;},clipboardData:{getData:type=>type==="text/plain"?text:""}};
            heard.paste(e);
            return e.stopped;
        };
        const combine=(code,keyCode,more={})=>{
            const e={code,keyCode,ctrlKey:true,...more,stopped:false,preventDefault(){this.stopped=true;}};
            display.onkeydown(e);
            return e.stopped;
        };
        await post(host,"web-clip",{id,seq:1,data:clip(1,1,"early")},403);
        assert.equal(combine("KeyV",86),false);
        assert.equal(paste("from the guest"),false);

        // Each grant is separate. The page shows what the host allowed.
        await post(host,"web-allow",{id,control:true,sound:true,files:true});
        await tick();
        assert.equal(el("mode").textContent,"Control · Sound · Files allowed");
        assert.ok(display.classes.has("control"));
        assert.equal(el("sound").hidden,false);
        assert.equal(el("send").hidden,false);

        // Control: the guest seals events, the host's own checks turn them into input.
        const pointer={pointerId:1,preventDefault(){}};
        const press=(handler,code)=>display[handler]({code,preventDefault(){}});
        display.onpointerdown({...pointer,button:0,clientX:490,clientY:290});
        display.onpointermove({...pointer,clientX:2000,clientY:2000});
        display.onpointerup({...pointer,button:0,clientX:2000,clientY:2000});
        display.onpointermove({...pointer,clientX:2000,clientY:2000});
        display.onwheel({...pointer,deltaY:-100,deltaMode:0,clientX:10,clientY:20});
        for (const code of ["KeyA","Numpad5","IntlRo","Bad Key"]) press("onkeydown",code);
        for (const code of ["KeyA","Numpad5"]) press("onkeyup",code);
        press("onkeydown","ShiftLeft");
        display.onblur();
        const batches=[];
        let events=[];
        await until(async()=>{
            const input=(await post(host,"web-poll",{id})).input??[];
            if (!input.length) return false;
            batches.push(...input);
            events=native(["--input",id],JSON.stringify(batches)).split(/\r?\n/);
            return events.at(-1)==="release";
        },"guest input");
        assert.deepEqual(events,["down 32768 32768 1","move 65535 65535","up 65535 65535 1","wheel 0 0 120",
            "keydown 65","keydown 536870965","keyup 65","keyup 536870965","keydown 16777248","release"]);
        // A batch the server replays is skipped by the host.
        assert.throws(()=>native(["--input",id],JSON.stringify([...batches,batches[0]])));

        // Copied text. A host that never said that it takes some gets the key alone.
        const V="keydown 86",X="keydown 88",up="keyup 86";
        let count=events.length;
        const arrive=async(expected,what)=>{
            await until(async()=>{
                const input=(await post(host,"web-poll",{id})).input??[];
                if (!input.length) return false;
                batches.push(...input);
                events=native(["--input",id],JSON.stringify(batches)).split(/\r?\n/).slice(count);
                return events.length>=expected.length;
            },what);
            assert.deepEqual(events,expected,what);
            count+=expected.length;
        };
        assert.equal(combine("KeyV",86),true);
        press("onkeyup","KeyV");
        assert.equal(paste("too soon"),false);
        await arrive([V,up],"the key alone");
        // Once it did, the text comes first, then its key, then what was pressed while the page waited for the text.
        const tell=async(number,kind,text)=>{
            await post(host,"web-clip",{id,seq:number,data:clip(number,kind,text)});
            await tick();
        };
        await tell(1,0);
        assert.equal(board.tries,0,"a greeting must not touch the guest's clipboard");
        assert.equal(combine("KeyV",86),false,"the browser must still see the key");
        press("onkeyup","KeyV");
        press("onkeydown","KeyX");
        await pause(80);
        assert.equal((await post(host,"web-poll",{id})).input,undefined,"nothing overtakes the paste");
        assert.equal(paste("Grüße 👋\r\nfrom the guest"),true);
        await arrive(["paste 1 Grüße 👋\\nfrom the guest",V,up,X],"the text before its key");
        // The host still has the same text, and there may be none.
        for (const text of ["Grüße 👋\nfrom the guest",""]) {
            combine("KeyV",86);
            paste(text);
            await arrive([V],"no text again");
        }
        combine("Insert",45,{ctrlKey:false,shiftKey:true});
        paste("inserted");
        await arrive(["paste 1 inserted","keydown 16777222"],"Shift and Insert");
        // A held key and a browser without a paste event press the key alone.
        assert.equal(combine("KeyV",86,{repeat:true}),true);
        combine("KeyV",86);
        await arrive([V,V],"the key without a paste event");
        assert.equal(paste("too late"),false);
        // Too long for one message: a note, and no key that would paste something else.
        combine("KeyV",86);
        paste("x".repeat(65536));
        press("onkeyup","KeyV");
        assert.match(el("transfer").textContent,/too long/);
        combine("KeyV",86);
        paste("y".repeat(65000));
        await arrive(["paste 1 "+"y".repeat(65000),V],"the longest text");

        // Copied at the host: written at once, and a paste of it needs no text on the way back.
        await tell(2,1,"Zeile 1\nZeile 2 ü");
        await until(()=>board.text==="Zeile 1\nZeile 2 ü","the copied text");
        combine("KeyV",86);
        paste("Zeile 1\r\nZeile 2 ü");
        await arrive([V],"the host's own text");
        // Refused now, kept for the next key or click. Then the older way, without letting go of keys.
        board.allowed=false;
        await tell(3,1,"later");
        await pause(20);
        assert.equal(board.text,"Zeile 1\nZeile 2 ü");
        board.allowed=true;
        press("onkeydown","KeyX");
        await until(()=>board.text==="later","the next key");
        board.allowed=false;
        await tell(4,1,"older way");
        display.onpointerdown({...pointer,button:0,clientX:490,clientY:290});
        await until(()=>board.text==="older way","the next click");
        assert.ok(display.onblur && !area);
        display.onpointerup({...pointer,button:0,clientX:490,clientY:290});
        await arrive([X,"down 32768 32768 1","up 32768 32768 1"],"keys that stay down");
        // A picture was copied there. The guest's older text must not replace it, but a copy made elsewhere since does.
        await tell(5,2);
        combine("KeyV",86);
        paste("older");
        await arrive([V],"the newer picture");
        heard.blur();
        await arrive(["release"],"the page without the focus");
        combine("KeyV",86);
        paste("newer");
        await arrive(["paste 5 newer",V],"text copied elsewhere");
        // Without the focus the guest may have copied something meanwhile.
        focused=false;
        await tell(6,1,"meanwhile");
        focused=true;
        combine("KeyV",86);
        paste("mine");
        await arrive(["paste 6 mine",V],"the guest's own text");
        el("transfer").textContent="";
        await tell(7,3);
        assert.match(el("transfer").textContent,/too long/);
        // Numbers only grow, and the text is sealed for its number and by the host.
        await post(host,"web-clip",{id,seq:7,data:clip(7,1,"replayed")},409);
        const tries=board.tries;
        await context.copy({seq:7,data:clip(7,1,"replayed")});
        await assert.rejects(context.copy({seq:9,data:clip(8,1,"swapped")}));
        assert.equal(board.tries,tries);
        // Taken back: what waits on the server and on the page is gone, and a paste sends nothing.
        const grants={id,sound:true,files:true};
        await post(host,"web-clip",{id,seq:8,data:clip(8,1,"queued")});
        for (const control of [false,true]) await post(host,"web-allow",{...grants,control});
        await tick();
        await pause(20);
        assert.equal(board.tries,tries,"the server kept what it held for control");
        await tell(9,1,"secret");
        await pause(20);
        combine("KeyV",86);
        await post(host,"web-allow",{...grants,control:false});
        await tick();
        board.allowed=true;
        assert.equal(paste("after control"),false);
        press("onkeydown","KeyX");
        display.onpointerdown({...pointer,button:0,clientX:490,clientY:290});
        await pause(300);
        assert.equal(board.text,"older way");
        assert.equal((await post(host,"web-poll",{id})).input,undefined);
        await post(host,"web-clip",{id,seq:10,data:clip(10,1,"view only")},403);
        // Allowed again, the page waits for the host to say so again.
        await post(host,"web-allow",{...grants,control:true});
        await tick();
        assert.equal(combine("KeyV",86),true);
        display.onblur();
        await arrive([V,"release"],"the key alone again");
        await pause(20);
        assert.equal(board.text,"older way","text from before control was taken back");

        // Sound starts with a click and plays the host's sealed PCM.
        await el("sound").onclick();
        assert.equal(el("sound").textContent,"Mute");
        await post(host,"web-sound",{id,seq:1,data:native(["--sound",id,"1"])});
        await tick();
        assert.equal(played.length,1);
        const samples=played[0].buffer.getChannelData(0);
        assert.equal(played[0].buffer.sampleRate,16000);
        assert.equal(samples.length,3200);
        assert.equal(Math.round(samples[0]*32768),-993);
        assert.equal((await post(host,"web-poll",{id})).listen,"pcm");

        // Host to guest: offered, accepted by the guest, checked and kept as a Blob.
        const offer=JSON.parse(native(["--offer",id,"1"]));
        await post(host,"web-offer",{id,file:1,size:offer.size,meta:offer.meta});
        await tick();
        assert.match(el("transfer").textContent,/Report ü\.txt/);
        assert.equal(el("receive").hidden,false);
        el("receive").onclick();
        await until(async()=>(await post(host,"web-poll",{id})).outgoing?.state==="accepted","the guest to accept");
        for (const [index,data] of offer.chunks.entries()) await post(host,"web-chunk",{id,file:1,index,data});
        await tick();
        assert.equal(el("save").hidden,false);
        assert.equal(el("save").download,offer.name);
        assert.equal(createHash("sha256").update(Buffer.from(await blob.arrayBuffer())).digest("hex"),offer.sha256);
        assert.equal((await post(host,"web-poll",{id})).outgoing.state,"done");

        // Guest to host: the host accepts, then checks and saves with its own code.
        const content=Buffer.from(Array.from({length:70000},(_,i)=>(i*13+5)&255));
        el("pick").files=[new File([content],"notes:1.txt")];
        await el("pick").onchange();
        assert.match(el("transfer").textContent,/notes_1\.txt/);
        const upload=(await post(host,"web-poll",{id})).incoming;
        assert.equal(upload.state,"offered");
        await post(host,"web-accept",{id,file:1,accept:true});
        await tick();
        const chunks=[];
        await until(async()=>{
            const incoming=(await post(host,"web-poll",{id})).incoming;
            chunks.push(...(incoming?.chunks??[]));
            return incoming?.state==="done";
        },"the upload");
        const saved=native(["--save",id,dir],JSON.stringify({file:1,size:upload.size,meta:upload.meta,chunks}));
        assert.equal(basename(saved),"notes_1.txt");
        assert.deepEqual(readFileSync(saved),content);
        await tick();
        assert.match(el("transfer").textContent,/The host received notes_1\.txt/);

        // Revoking everything stops input, sound and files on the page at once.
        await post(host,"web-allow",{id,control:false,sound:false,files:false});
        await tick();
        assert.equal(el("mode").textContent,"View only");
        assert.ok(!display.classes.has("control"));
        assert.equal(el("sound").hidden,true);
        assert.equal(el("send").hidden,true);
        assert.ok(speakers[0].closed);
        press("onkeydown","KeyB");
        await pause(100);
        assert.equal((await post(host,"web-poll",{id})).input,undefined);

        await post(host,"web-frame",{id,seq:2,frame});
        await tick();
        assert.equal(display.width,0,"a replayed frame must close the view");
        assert.equal(el("save").hidden,false,"a checked file stays ready to save");

        // Copied text also needs its own bit in the workspace policy.
        await post(host,"policy",{...policy,allow:(policy.allow|32)&~2});
        const next=await post(host,"web-create");
        const seat=(await post(next.token,"web-claim",{id:next.id})).session;
        await post(host,"web-approve",{id:next.id,code:(await post(host,"web-poll",{id:next.id})).code});
        await post(host,"web-allow",{id:next.id,control:true,sound:false,files:false});
        const sealed=native(["--clip",next.id,"1","0"],"");
        await post(host,"web-clip",{id:next.id,seq:1,data:sealed},403);
        await post(seat,"web-paste",{id:next.id,seq:1,data:sealed},403);
        await post(seat,"web-input",{id:next.id,seq:1,data:sealed});
        console.log("Browser pairing, frames, control, copied text both ways, sound, files both ways, revocation and replay rejection passed");
    } finally {
        if (child.exitCode===null) {const closed=once(child,"exit");child.kill();await closed;}
        rmSync(dir,{recursive:true,force:true});
    }
}
run().catch(e=>{console.error(e);process.exitCode=1;});
