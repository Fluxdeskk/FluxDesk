"use strict";
const byId = id => document.getElementById(id);
const fragment = location.hash.slice(1);
history.replaceState(null, "", location.pathname);
const parts = /^([a-f0-9]{24})\.([\w-]{43})\.([\w-]{43})$/.exec(fragment);
const canvas = byId("display");
// What the host granted, as workspace policy bits. Without a grant the guest only views.
const FILES = 4, CONTROL = 32, SOUND = 64;
const CHUNK = 65536, MAX_FILE = 64 * 1024 * 1024;
const utf8 = new TextEncoder();
let session, key, timer, stopped = false, seq = 0, allow = 0;
function decode(text) {
    const base64 = text.replace(/-/g,"+").replace(/_/g,"/");
    if (Uint8Array.fromBase64) return Uint8Array.fromBase64(base64);
    const binary=atob(base64);
    const out=new Uint8Array(binary.length);
    for (let i=0;i<binary.length;i++) out[i]=binary.charCodeAt(i);
    return out;
}
function encode(bytes) {
    if (bytes.toBase64) return bytes.toBase64();
    let binary = "";
    for (let i=0;i<bytes.length;i+=8192) binary += String.fromCharCode.apply(null,bytes.subarray(i,i+8192));
    return btoa(binary);
}
function request(action, token, data) {
    return fetch("/v1/web-" + action,{
        method:"POST", credentials:"omit", cache:"no-store", redirect:"error",
        headers:{"Authorization":"Bearer " + token,"Content-Type":"application/json"},
        body:JSON.stringify({id:parts[1],...data}), keepalive:action==="leave",
        signal:AbortSignal.timeout(7500)
    });
}
async function api(action, token, data = {}) {
    const response = await request(action,token,data);
    if (!response.ok) throw Error("Session unavailable");
    return response.json();
}
// The first nonce byte names the sender, "H" for the host and "G" for the guest.
// The associated data names the session, the kind of message and its number.
async function seal(plain, label) {
    const iv = crypto.getRandomValues(new Uint8Array(12));
    iv[0] = 0x47;
    const body = new Uint8Array(await crypto.subtle.encrypt(
        {name:"AES-GCM",iv,additionalData:utf8.encode(parts[1]+"."+label)},key,plain));
    const out = new Uint8Array(12+body.length);
    out.set(iv);
    out.set(body,12);
    return encode(out);
}
async function open(data, label, frame) {
    const raw = decode(data);
    // Earlier hosts chose every nonce byte of a frame at random.
    if (raw.length<29 || (!frame && raw[0]!==0x48)) throw Error("Unexpected sender");
    return new Uint8Array(await crypto.subtle.decrypt(
        {name:"AES-GCM",iv:raw.subarray(0,12),additionalData:utf8.encode(parts[1]+"."+label)},key,raw.subarray(12)));
}
function closeView(reason) {
    stopped = true;
    clearTimeout(timer);
    if (session) api("leave",session).catch(()=>{});
    session = key = undefined;
    stopSound();
    incoming = outgoing = undefined;
    canvas.width = 0;
    for (const id of ["stage","join","fit","leave","sound","send"]) byId(id).hidden = true;
    // A file that arrived complete can still be saved.
    show(saved ? "Viewing ended. The received file is still ready to save." : "");
    byId("code").textContent = "";
    byId("heading").textContent = "Viewing ended";
    byId("status").textContent = reason;
    byId("pair").hidden = false;
}
function permit(next) {
    if (next===allow) return;
    const ended = allow & ~next;
    allow = next;
    if (ended & CONTROL) {
        events = [];
        outbox = held = known = waiting = undefined;
        clips = theirs = false;
        keys.clear();
        buttons.clear();
    }
    if (ended & SOUND) stopSound();
    if (ended & FILES && (incoming?.parts || outgoing)) {
        incoming = outgoing = undefined;
        show("The host turned off file sharing.");
    }
    canvas.classList.toggle("control",Boolean(allow & CONTROL));
    byId("sound").hidden = !(allow & SOUND);
    byId("send").hidden = !(allow & FILES);
    const names = [[CONTROL,"Control"],[SOUND,"Sound"],[FILES,"Files"]].filter(([bit]) => allow & bit).map(([,name]) => name);
    byId("mode").textContent = names.length ? names.join(" · ") + " allowed" : "View only";
}
async function draw(result) {
    const jpg = await open(result.frame,String(result.seq),true);
    const bitmap = await createImageBitmap(new Blob([jpg],{type:"image/jpeg"}));
    if (stopped) {bitmap.close();return;}
    seq = result.seq;
    if (canvas.width!==bitmap.width) canvas.width = bitmap.width;
    if (canvas.height!==bitmap.height) canvas.height = bitmap.height;
    canvas.getContext("2d").drawImage(bitmap,0,0);
    bitmap.close();
    byId("pair").hidden = true;
    byId("stage").hidden = byId("fit").hidden = false;
}
async function poll() {
    try {
        const listening = audio && allow & SOUND ? {heard,codec} : {};
        const result = await api("read",session,{after:seq,...listening});
        if (stopped) return;
        if (result.state==="approved") {
            permit(result.allow|0);
            if (result.frame && result.seq>seq) await draw(result);
            if (result.clip) await copy(result.clip);
            if (result.sound && audio) await play(result.sound);
            if (result.incoming) await receive(result.incoming);
            if (result.outgoing) progress(result.outgoing);
        }
        if (!stopped) timer = setTimeout(poll,seq ? 170 : 600);
    } catch {
        closeView("The host stopped sharing or the connection was interrupted. Request a fresh link.");
    }
}

// Control. Positions are fractions of the shown picture from 0 to 65535,
// keys are physical places named by KeyboardEvent.code.
const mac = /Mac|iPhone|iPad/.test(globalThis.navigator?.platform ?? "");
// Command on a Mac does what Ctrl does on a PC, as in the desktop viewer.
const swap = mac ? {MetaLeft:"ControlLeft",MetaRight:"ControlRight",ControlLeft:"MetaLeft",ControlRight:"MetaRight"} : {};
const BUTTONS = [1,3,2,4,5]; // Browser order to left, right, middle, back and forward.
const keys = new Set(), buttons = new Set();
let events = [], outbox, inputSeq = 0, sending = false, retry = 0, sentAt = 0;
function place(e, clamp) {
    const r = canvas.getBoundingClientRect();
    const scale = Math.min(r.width/canvas.width,r.height/canvas.height);
    const w = canvas.width*scale, h = canvas.height*scale;
    let x = (e.clientX-r.left-(r.width-w)/2)/w, y = (e.clientY-r.top-(r.height-h)/2)/h;
    if (clamp) {x = Math.min(1,Math.max(0,x));y = Math.min(1,Math.max(0,y));}
    return x>=0 && x<=1 && y>=0 && y<=1 ? [Math.round(x*65535),Math.round(y*65535)] : null;
}
function send(event) {
    if (!(allow & CONTROL) || stopped) return;
    const last = events.at(-1);
    // Only the latest position matters, and turns of the wheel add up.
    if (event[0]==="move" && last?.[0]==="move") events[events.length-1] = event;
    else if (event[0]==="wheel" && last?.[0]==="wheel") last[3] = Math.max(-1200,Math.min(1200,last[3]+event[3]));
    else events.push(event);
    // Far behind. The host lets go of everything instead of replaying it.
    if (events.length>256) {events = [["release"]];held = undefined;keys.clear();buttons.clear();}
    flush();
}
function later(ms) {
    if (!retry) retry = setTimeout(() => {retry = 0;flush();},ms);
}
async function flush() {
    if (sending || stopped || !(allow & CONTROL)) return;
    if (!outbox) {
        // Nothing overtakes a paste that waits for its text, and one with text goes alone.
        let count = 0;
        while (count<32 && count<events.length && events[count]!==held && events[count][0]!=="paste") count++;
        if (!count && (!events.length || events[0]===held)) return;
        // Keep a steady pace. The workspace accepts at most 40 batches a second.
        if (Date.now()-sentAt<30) return later(30);
        outbox = {number:++inputSeq,batch:events.splice(0,count || 1)};
    }
    sending = true;
    sentAt = Date.now();
    let status = 0;
    try {
        const data = await seal(utf8.encode(JSON.stringify(outbox.batch)),"input."+outbox.number);
        status = (await request(outbox.batch[0][0]==="paste" ? "paste" : "input",session,{seq:outbox.number,data})).status;
    } catch { /* Sent again. A copy that arrived is refused as already received. */ }
    sending = false;
    // A full queue or a lost connection keeps the same batch and number.
    if (status && status!==429) outbox = undefined;
    if (stopped || !(outbox || events.length)) return;
    if (outbox) later(200);
    else flush();
}
function letGo() {
    if (!keys.size && !buttons.size) return;
    keys.clear();
    buttons.clear();
    send(["release"]);
}
canvas.onpointermove = e => {
    const p = allow & CONTROL ? place(e,buttons.size>0) : null;
    if (p) send(["move",...p]);
};
canvas.onpointerdown = e => {
    const button = BUTTONS[e.button], p = place(e);
    if (!(allow & CONTROL) || !button || !p) return;
    e.preventDefault();
    write(true);
    canvas.focus();
    canvas.setPointerCapture?.(e.pointerId);
    buttons.add(button);
    send(["down",...p,button]);
};
canvas.onpointerup = e => {
    const button = BUTTONS[e.button], p = place(e,true);
    if (!buttons.delete(button)) return;
    write(true);
    if (p) send(["up",...p,button]);
    else letGo();
};
canvas.onpointercancel = canvas.onblur = () => letGo();
canvas.onwheel = e => {
    const p = place(e);
    if (!(allow & CONTROL) || !p) return;
    e.preventDefault();
    // About 120 for one notch, positive away from the person, as the desktop sends.
    const amount = Math.round(-e.deltaY*([1.2,40,360][e.deltaMode] ?? 1.2));
    if (amount) send(["wheel",...p,Math.max(-1200,Math.min(1200,amount))]);
};
canvas.oncontextmenu = e => {
    if (allow & CONTROL) e.preventDefault();
};
// Browsers on a Mac tell when Caps Lock turns on and off, some with keydown
// and keyup, some with keydown alone. Each change is one whole press there.
let capsLock = null;
function turnCapsLock(e) {
    const on = e.getModifierState?.("CapsLock") ?? !capsLock;
    if (on === capsLock) return;
    capsLock = on;
    send(["keydown","CapsLock"]);
    send(["keyup","CapsLock"]);
}
canvas.onkeydown = e => {
    if (!(allow & CONTROL)) return;
    // The browser hands over copied text only in the paste event that follows this key.
    const paste = clips && !held && !e.repeat && pastes(e);
    if (!paste) e.preventDefault();
    if (mac && e.code === "CapsLock") return turnCapsLock(e);
    const code = swap[e.code] ?? e.code;
    if (!/^[A-Za-z0-9]{1,32}$/.test(code)) return;
    keys.add(code);
    if (!paste) {
        write(true);
        return send(["keydown",code]);
    }
    const key = held = ["keydown",code];
    send(key);
    // Some browsers have no such event when there is nothing to paste.
    setTimeout(() => {if (held===key) {held = undefined;flush();}},250);
};
canvas.onkeyup = e => {
    if (!(allow & CONTROL)) return;
    e.preventDefault();
    if (mac && e.code === "CapsLock") return turnCapsLock(e);
    // Browsers on a Mac hide the release of keys pressed together with Command.
    if (mac && /^Meta/.test(e.code))
        for (const code of keys) if (!/^(Shift|Control|Alt|Meta)/.test(code)) {keys.delete(code);send(["keyup",code]);}
    const code = swap[e.code] ?? e.code;
    if (keys.delete(code)) send(["keyup",code]);
};

// Copied text goes both ways along with control, once the host said that it takes part.
// `known` is the text that both clipboards hold and `waiting` one from the host that this
// browser did not let the page copy yet. While `theirs` is set, something newer was copied
// at the host, so the text here is not what a paste should bring.
const TOO_LONG = "The copied text is too long. Up to 64 KB goes between the two computers.";
let clips = false, copied = 0, known, waiting, theirs = false, held;
// The keys that paste in a browser. Shortcuts have the same key code in every layout.
function pastes(e) {
    if (e.altKey) return false;
    if (e.keyCode===86) return mac ? e.metaKey && !e.ctrlKey : e.ctrlKey && !e.metaKey;
    return !mac && e.keyCode===45 && e.shiftKey && !e.ctrlKey && !e.metaKey;
}
function remark(message) {
    // The buttons of a file that is on its way stay.
    if (!incoming?.parts && !outgoing) show(message);
}
async function copy(info) {
    if (!(info.seq>copied)) return;
    const plain = await open(info.data,"clip."+info.seq);
    if (stopped || !(allow & CONTROL)) return;
    copied = info.seq;
    clips = true;
    known = undefined;
    // Without the focus, the guest may be copying something else right now.
    theirs = plain[0]>0 && document.hasFocus();
    if (!plain[0]) return;
    waiting = plain[0]===1 ? new TextDecoder().decode(plain.subarray(1)) : undefined;
    if (plain[0]===3) remark(TOO_LONG);
    write(false);
}
// Some browsers let a page copy only in a key press or click, others while it has the focus.
async function write(gesture) {
    const text = waiting;
    if (text===undefined) return;
    try {
        await navigator.clipboard.writeText(text);
    } catch {
        if (!gesture || waiting!==text || !copyOut(text)) return;
    }
    if (waiting!==text) return;
    known = text;
    waiting = undefined;
    theirs = false;
}
function copyOut(text) {
    const area = document.createElement("textarea"), leave = canvas.onblur;
    area.value = text;
    area.readOnly = true;
    area.style.position = "fixed";
    area.style.opacity = "0";
    // The keys that are down stay down.
    canvas.onblur = null;
    document.body.append(area);
    area.focus({preventScroll:true});
    area.select();
    let done = false;
    try {done = document.execCommand("copy");} catch { /* Tried again with the next key or click. */ }
    area.remove();
    canvas.focus({preventScroll:true});
    canvas.onblur = leave;
    return done;
}
window.addEventListener("paste",e => {
    if (!held) return;
    e.preventDefault();
    const text = (e.clipboardData?.getData("text/plain") ?? "").replace(/\r\n/g,"\n");
    const key = held, at = events.indexOf(key);
    held = undefined;
    // The host has this text already, or something newer.
    if (!text || text===known || theirs || text.includes("\0")) write(true);
    else {
        const paste = ["paste",key[1],copied,text];
        if (utf8.encode(JSON.stringify([paste])).length<=CHUNK) {
            events[at] = paste;
            known = text;
            waiting = undefined;
        } else {
            events.splice(at,1);
            keys.delete(key[1]);
            remark(TOO_LONG);
        }
    }
    flush();
});
// Safari pastes outside of a text field only for a page that asks for it here.
window.addEventListener("beforepaste",e => {
    if (clips) e.preventDefault();
});

// Sound. Opus through WebCodecs where the browser has it, otherwise 16 kHz PCM.
const OPUS = {codec:"opus",sampleRate:48000,numberOfChannels:2};
let audio, decoder, codec = "pcm", heard = 0, playAt = 0, stamp = 0;
byId("sound").onclick = async () => {
    if (audio) return stopSound();
    // Browsers start sound only after a click on the page.
    try {audio = new AudioContext();} catch {return;}
    heard = playAt = stamp = 0;
    codec = await opus() ? "opus" : "pcm";
    if (audio) byId("sound").textContent = "Mute";
};
async function opus() {
    try {
        if (!window.AudioDecoder || !(await AudioDecoder.isConfigSupported(OPUS)).supported) return false;
        decoder = new AudioDecoder({output:data => {
            if (audio) {
                const buffer = audio.createBuffer(data.numberOfChannels,data.numberOfFrames,data.sampleRate);
                for (let c=0;c<data.numberOfChannels;c++) data.copyTo(buffer.getChannelData(c),{planeIndex:c,format:"f32-planar"});
                schedule(buffer);
            }
            data.close();
        },error:() => {decoder = undefined;codec = "pcm";}});
        decoder.configure(OPUS);
        return true;
    } catch {
        decoder = undefined;
        return false;
    }
}
function stopSound() {
    try {decoder?.close();} catch { /* Closed after an error. */ }
    audio?.close();
    audio = decoder = undefined;
    byId("sound").textContent = "Play sound";
}
function schedule(buffer) {
    const now = audio.currentTime;
    // Start a little ahead, and start over after a gap rather than fall behind.
    if (playAt<now+0.02 || playAt>now+1) playAt = now+0.2;
    const source = audio.createBufferSource();
    source.buffer = buffer;
    source.connect(audio.destination);
    source.start(playAt);
    playAt += buffer.duration;
}
async function play(chunks) {
    // Someone who starts listening hears the newest sound, not the last seconds.
    for (const chunk of heard ? chunks : chunks.slice(-2)) {
        if (!audio || !(chunk.seq>heard)) continue;
        heard = chunk.seq;
        const plain = await open(chunk.data,"sound."+chunk.seq);
        if (!audio) return;
        if (plain[0]===1) pcm(plain.subarray(1));
        else if (plain[0]===2 && decoder) packets(plain.subarray(1));
    }
}
function pcm(bytes) {
    const count = bytes.length>>1;
    if (!count) return;
    const view = new DataView(bytes.buffer,bytes.byteOffset,count*2);
    const buffer = audio.createBuffer(1,count,16000);
    const out = buffer.getChannelData(0);
    for (let i=0;i<count;i++) out[i] = view.getInt16(2*i,true)/32768;
    schedule(buffer);
}
function packets(bytes) {
    for (let at=0;at+2<=bytes.length;) {
        const size = bytes[at]<<8 | bytes[at+1];
        at += 2;
        if (!size || at+size>bytes.length) return;
        decoder.decode(new EncodedAudioChunk({type:"key",timestamp:stamp,data:bytes.subarray(at,at+size)}));
        stamp += 10000;
        at += size;
    }
}

// Files, one at a time in each direction. Names and contents are sealed and
// every file is checked against the SHA-256 in its sealed offer.
const unsafe = /[\\/:*?"<>|\u0000-\u001f\u007f]/;
let incoming, outgoing, uploads = 0, saved;
const hex = bytes => Array.from(new Uint8Array(bytes),b => b.toString(16).padStart(2,"0")).join("");
const amount = n => n<1048576 ? Math.max(1,Math.round(n/1024))+" KB" : (n/1048576).toFixed(1)+" MB";
function show(message, ...actions) {
    byId("transfer").textContent = message;
    for (const id of ["receive","decline","stop"]) byId(id).hidden = !actions.includes(id);
    byId("files").hidden = !message && byId("save").hidden;
}
function answer(accept) {
    if (!incoming?.file || !session) return;
    if (!accept) incoming.parts = undefined;
    api("receive",session,{file:incoming.file,accept}).catch(()=>{});
}
async function receive(info) {
    if (info.state==="offered") {
        if (incoming?.file>=info.file) return;
        incoming = {file:info.file};
        let meta;
        try {meta = JSON.parse(new TextDecoder().decode(await open(info.meta,"offer."+info.file)));} catch { /* Declined below. */ }
        if (typeof meta?.name!=="string" || !meta.name.trim() || meta.name.length>240 || unsafe.test(meta.name) ||
            meta.size!==info.size || !(info.size>0 && info.size<=MAX_FILE) || !/^[0-9a-f]{64}$/.test(meta.sha256)) {
            answer(false);
            return show("The host offered a file that cannot be saved. It was declined.");
        }
        Object.assign(incoming,{name:meta.name,size:meta.size,sha256:meta.sha256,parts:[],received:0});
        return show(`The host offers ${meta.name} · ${amount(meta.size)}`,"receive","decline");
    }
    if (!incoming?.parts || info.file!==incoming.file) return;
    if (info.state==="declined" || info.state==="cancelled") {
        incoming.parts = undefined;
        return show("The host stopped sending the file.");
    }
    try {
        for (const chunk of info.chunks ?? []) {
            if (chunk.index!==incoming.parts.length) throw Error("Missing part");
            const plain = await open(chunk.data,`down.${incoming.file}.${chunk.index}`);
            incoming.parts.push(plain);
            incoming.received += plain.length;
        }
        if (incoming.received>incoming.size) throw Error("Too long");
        if (incoming.received<incoming.size) {
            if (info.chunks?.length) show(`Receiving ${incoming.name} · ${Math.floor(incoming.received*100/incoming.size)}%`,"decline");
            return;
        }
        const blob = new Blob(incoming.parts,{type:"application/octet-stream"});
        if (hex(await crypto.subtle.digest("SHA-256",await blob.arrayBuffer()))!==incoming.sha256) throw Error("Checksum");
        const link = byId("save");
        if (saved) URL.revokeObjectURL(saved);
        saved = link.href = URL.createObjectURL(blob);
        link.download = incoming.name;
        link.textContent = "Save " + incoming.name;
        link.hidden = false;
        incoming.parts = undefined;
        show(`Received ${incoming.name}. It matches its checksum.`);
    } catch {
        answer(false);
        show("The file did not arrive intact and was discarded.");
    }
}
byId("receive").onclick = () => {
    show(`Receiving ${incoming?.name}…`,"decline");
    answer(true);
};
byId("decline").onclick = () => {
    show("Declined.");
    answer(false);
};
byId("send").onclick = () => byId("pick").click();
byId("pick").onchange = async () => {
    const file = byId("pick").files?.[0];
    byId("pick").value = "";
    if (!file || outgoing || !(allow & FILES) || !session) return;
    if (!(file.size>0 && file.size<=MAX_FILE)) return show("Choose a file of up to 64 MB.");
    // The host checks the name again and never replaces a file with it.
    const name = file.name.replace(/[\\/:*?"<>|\u0000-\u001f\u007f]/g,"_").replace(/[. ]+$/,"").slice(0,120) || "file";
    const bytes = new Uint8Array(await file.arrayBuffer());
    const sha256 = hex(await crypto.subtle.digest("SHA-256",bytes));
    const number = uploads+1;
    const meta = await seal(utf8.encode(JSON.stringify({name,size:bytes.length,sha256})),"upload."+number);
    const response = await request("upload",session,{file:number,size:bytes.length,meta}).catch(() => undefined);
    if (!response?.ok) return show("The host cannot receive files right now.");
    uploads = number;
    outgoing = {file:number,name,bytes,next:0,busy:false};
    show(`Waiting for the host to accept ${name}`,"stop");
};
byId("stop").onclick = () => {
    if (!outgoing || !session) return;
    request("upload",session,{file:outgoing.file,cancel:true}).catch(()=>{});
    outgoing = undefined;
    show("Sending stopped.");
};
function progress(info) {
    if (!outgoing || info.file!==outgoing.file) return;
    if (info.state==="accepted") {
        outgoing.next = Math.max(outgoing.next,info.next);
        if (info.room>0) pump();
    } else if (["done","declined","cancelled"].includes(info.state)) {
        show(info.state==="done" ? `The host received ${outgoing.name}.` :
             info.state==="declined" ? `The host declined ${outgoing.name}.` : "Sending stopped.");
        outgoing = undefined;
    }
}
async function pump() {
    const current = outgoing;
    if (!current || current.busy) return;
    current.busy = true;
    try {
        while (outgoing===current && !stopped && current.next*CHUNK<current.bytes.length) {
            const index = current.next;
            const data = await seal(current.bytes.subarray(index*CHUNK,(index+1)*CHUNK),`up.${current.file}.${index}`);
            const response = await request("part",session,{file:current.file,index,data});
            // A full queue or a stop. The next read tells how to go on.
            if (!response.ok) break;
            current.next = Math.max(current.next,index+1);
            if (outgoing===current) show(`Sending ${current.name} · ${Math.floor(Math.min(current.next*CHUNK,current.bytes.length)*100/current.bytes.length)}%`,"stop");
            if (!((await response.json()).outgoing?.room>0)) break;
        }
    } catch { /* The next read tells how to go on. */ }
    current.busy = false;
}

byId("join").onclick = async () => {
    byId("join").disabled = true;
    try {
        key = await crypto.subtle.importKey("raw",decode(parts[3]),"AES-GCM",false,["encrypt","decrypt"]);
        const r = await api("claim",parts[2]);
        if (stopped) return;
        session=r.session;
        byId("heading").textContent = "Confirm with the host";
        byId("status").textContent = "Read this code to the host over a trusted channel. Approval expires after one minute.";
        byId("code").textContent = r.code;
        byId("join").hidden = true;
        byId("leave").hidden = false;
        poll();
    } catch {
        closeView("This link is unavailable. Ask the host for a new invitation.");
    }
};
byId("fit").onclick = () => {
    byId("fit").textContent = canvas.classList.toggle("actual") ? "Fit screen" : "Actual size";
};
byId("leave").onclick = () => closeView("You disconnected.");
window.addEventListener("pagehide",()=>closeView("Page closed."));
window.addEventListener("blur",() => {
    theirs = false;
    letGo();
});
if (!parts || !window.isSecureContext || !window.crypto?.subtle)
    closeView("Open the complete private link in a browser with HTTPS and Web Crypto.");
else byId("join").disabled = false;
