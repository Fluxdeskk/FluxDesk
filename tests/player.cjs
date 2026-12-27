// No browser required. Builds recordings byte for byte the way src/movie.cpp and src/recording.cpp
// write them, checks the strict parsers against them and damaged copies, and drives playback and
// the console's archive views with fake canvas, Web Audio, fetch and document objects.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const zlib = require("node:zlib");
const {runInNewContext} = require("node:vm");
const read = name => fs.readFileSync(path.join(__dirname, "../team", name), "utf8");
const DAMAGED = "This recording is damaged or in a form the player does not support. Download it instead.";

const le = n => { const b = Buffer.alloc(4); b.writeUInt32LE(n >>> 0); return b; };
const be = n => { const b = Buffer.alloc(4); b.writeUInt32BE(n >>> 0); return b; };
const half = n => { const b = Buffer.alloc(2); b.writeUInt16LE(n); return b; };
const text = s => Buffer.from(s, "latin1");
const riff = (name, data) => Buffer.concat([text(name), le(data.length), data, Buffer.alloc(data.length % 2)]);
// A stand-in JPEG: the segments before the first scan in libjpeg's order, then the frame number as scan data.
// The player checks the markers up to the scan and leaves the rest to the browser's decoder.
const segment = (code, data) => Buffer.concat([Buffer.from([0xff, code, (data.length + 2) >> 8, (data.length + 2) & 255]), data]);
const sof = (width, height, {code = 0xc0, precision = 8, parts = 3} = {}) =>
    segment(code, Buffer.from([precision, height >> 8, height & 255, width >> 8, width & 255, parts, ...Array(3 * parts).fill(1)]));
const jpeg = (i, width = 1280, height = 720, frame = sof(width, height)) => Buffer.concat([Buffer.from([0xff, 0xd8]),
    segment(0xe0, text("JFIF\0\x01\x01\0\0\x01\0\x01\0\0")), segment(0xdb, Buffer.alloc(65)), frame, segment(0xc4, Buffer.alloc(29)),
    segment(0xda, Buffer.from([3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0])), Buffer.alloc(i % 2 ? 6 : 7, i), Buffer.from([0xff, 0xd9])]);
// Before 1.0.2: 00dc then 01wb per frame, an idx1 index, 48 kHz stereo slices of one frame each.
function movie(count, {width = 1280, height = 720, fps = 10, sound = true, picture = jpeg} = {}) {
    const samples = 48000 / fps, slice = 4 * samples, reserved = Buffer.alloc(16), parts = [], index = [];
    let offset = 4;
    for (let i = 0; i < count; i++) {
        const audio = Buffer.alloc(slice);
        audio.writeInt16LE(1000 + i, 0);
        audio.writeInt16LE(-1000 - i, 2);
        for (const [tag, data] of [["00dc", picture(i, width, height)], ...(sound ? [["01wb", audio]] : [])]) {
            const part = riff(tag, data);
            parts.push(part);
            index.push(text(tag), le(16), le(offset), le(data.length));
            offset += part.length;
        }
    }
    const payload = Buffer.concat(parts);
    const main = Buffer.concat([le(1000000 / fps), le(0), le(0), le(0x110), le(count), le(0), le(sound ? 2 : 1), le(width * height * 3),
                                le(width), le(height), reserved]);
    const video = Buffer.concat([text("vidsMJPG"), Buffer.alloc(12), le(1), le(fps), le(0), le(count), le(width * height * 3),
                                 le(0xffffffff), le(0), le(0), half(width), half(height)]);
    const bitmap = Buffer.concat([le(40), le(width), le(height), half(1), half(24), text("MJPG"), le(width * height * 3), reserved]);
    const voice = Buffer.concat([text("auds"), reserved, le(4), le(192000), le(0), le(count * samples), le(slice), le(0xffffffff),
                                 le(4), Buffer.alloc(8)]);
    const pcm = Buffer.concat([half(1), half(2), le(48000), le(192000), half(4), half(16)]);
    const hdrl = riff("LIST", Buffer.concat([text("hdrl"), riff("avih", main),
        riff("LIST", Buffer.concat([text("strl"), riff("strh", video), riff("strf", bitmap)])),
        ...(sound ? [riff("LIST", Buffer.concat([text("strl"), riff("strh", voice), riff("strf", pcm)]))] : [])]));
    const tail = riff("idx1", Buffer.concat(index));
    const body = Buffer.concat([text("AVI "), hdrl, text("LIST"), le(payload.length + 4), text("movi")]);
    return Buffer.concat([text("RIFF"), le(body.length + payload.length + tail.length), body, payload, tail]);
}
// Sound alone: a 44-byte header and 48 kHz stereo samples.
function wave(samples) {
    const data = Buffer.alloc(samples * 4);
    for (let i = 0; i < samples; i++) { data.writeInt16LE(i % 30000, 4 * i); data.writeInt16LE(-(i % 30000), 4 * i + 2); }
    return Buffer.concat([text("RIFF"), le(data.length + 36), text("WAVEfmt "), le(16), half(1), half(2), le(48000), le(192000),
                          half(4), half(16), text("data"), le(data.length), data]);
}
const png = (type, data) => Buffer.concat([be(data.length), text(type), data, be(zlib.crc32(Buffer.concat([text(type), data])))]);
const rows = (width, height, shade) => Buffer.concat(Array.from({length: height}, () => Buffer.concat([Buffer.from([0]), Buffer.alloc(width * 3, shade)])));
// A clip: the first PNG's signature and IHDR, acTL, then fcTL with IDAT or fdAT per frame, 1/5 s each.
function clip(count, {width = 8, height = 4} = {}) {
    const ihdr = png("IHDR", Buffer.concat([be(width), be(height), Buffer.from([8, 2, 0, 0, 0])]));
    const parts = [Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), ihdr, png("acTL", Buffer.concat([be(count), be(1)]))];
    let sequence = 0;
    for (let i = 0; i < count; i++) {
        parts.push(png("fcTL", Buffer.concat([be(sequence++), be(width), be(height), be(0), be(0), Buffer.from("000100050000", "hex")])));
        const data = zlib.deflateSync(rows(width, height, 40 * i));
        parts.push(i ? png("fdAT", Buffer.concat([be(sequence++), data])) : png("IDAT", data));
    }
    parts.push(png("IEND", Buffer.alloc(0)));
    return Buffer.concat(parts);
}

const box = {console};
runInNewContext(read("player.js"), box);
const {FluxPlayer} = box;
const bytes = buffer => new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.length);
const refuses = (kind, buffer) => assert.throws(() => FluxPlayer.parse(kind, bytes(buffer)), {message: DAMAGED});

// AVI
const avi = movie(12);
const media = FluxPlayer.parse("avi", bytes(avi));
assert.equal(media.kind, "avi");
assert.deepEqual([media.width, media.height, media.fps, media.frames.length / 2, media.duration], [1280, 720, 10, 12, 1.2]);
assert.deepEqual([media.audio.rate, media.audio.channels, media.audio.align, media.audio.samples, media.audio.chunks.length], [48000, 2, 4, 57600, 12]);
for (let i = 0; i < 12; i++) assert.deepEqual(avi.subarray(media.frames[2 * i], media.frames[2 * i] + media.frames[2 * i + 1]), jpeg(i));
assert.equal(avi.readInt16LE(media.audio.chunks[3].offset), 1003);
assert.equal(FluxPlayer.parse("avi", bytes(movie(2, {sound: false, width: 640, height: 360, fps: 5}))).audio, null);
const patch = (buffer, at, value) => { const copy = Buffer.from(buffer); copy.write(value, at, "latin1"); return copy; };
const word = (buffer, at, value) => { const copy = Buffer.from(buffer); copy.writeUInt32LE(value >>> 0, at); return copy; };
const short = (buffer, at, value) => { const copy = Buffer.from(buffer); copy.writeUInt16LE(value, at); return copy; };
const movi = avi.indexOf("movi"), avih = avi.indexOf("avih") + 8, strf = avi.indexOf("strf"), pcmAt = avi.lastIndexOf("strf") + 8;
for (const broken of [avi.subarray(0, avi.length - 1), Buffer.concat([avi, Buffer.alloc(2)]), word(avi, 4, avi.length), patch(avi, 8, "AVIX"),
    patch(avi, movi + 4, "02wb"), patch(avi, movi + 12, "\0"), word(avi, avih + 24, 3), word(avi, avih + 32, 0), word(avi, avih + 36, 5000),
    patch(avi, strf + 8 + 16, "H264"), short(avi, pcmAt, 3), short(avi, pcmAt + 14, 8),
    short(word(short(avi, pcmAt + 2, 6), pcmAt + 8, 48000 * 12), pcmAt + 12, 12), word(avi, pcmAt + 12, 0x00100002), word(avi, pcmAt + 8, 1), word(avi, movi - 4, 0xfffffff0),
    patch(avi, avi.indexOf("idx1"), "junk"), Buffer.concat([avi.subarray(0, 12), avi.subarray(avi.indexOf("LIST", movi - 8))]), movie(0),
    word(avi, avi.indexOf("strh") + 8 + 20, 0)]) refuses("avi", broken);
// The decoder allocates for the frame header, so every picture needs one baseline header with the stream's size
// before its scan. The second picture of each copy is changed.
const second = change => movie(3, {width: 640, height: 360, picture: (i, w, h) => i === 1 ? change(i, w, h) : jpeg(i, w, h)});
assert.equal(FluxPlayer.parse("avi", bytes(second(jpeg))).frames.length, 6);
const scan = jpeg(1).subarray(jpeg(1).indexOf(Buffer.from([0xff, 0xda])));
for (const broken of [(i, w, h) => jpeg(i, 65500, 65500), (i, w, h) => jpeg(i, w, h, sof(w + 1, h)), (i, w, h) => jpeg(i, w, h, sof(w, h - 1)),
    (i, w, h) => jpeg(i, w, h, sof(w, 0)), (i, w, h) => jpeg(i, w, h, sof(w, h, {code: 0xc2})), (i, w, h) => jpeg(i, w, h, sof(w, h, {code: 0xc3})),
    (i, w, h) => jpeg(i, w, h, sof(w, h, {precision: 12})), (i, w, h) => jpeg(i, w, h, sof(w, h, {parts: 4})),
    (i, w, h) => jpeg(i, w, h, Buffer.alloc(0)), (i, w, h) => jpeg(i, w, h, Buffer.concat([sof(w, h), sof(w, h)])),
    (i, w, h) => jpeg(i, w, h, Buffer.concat([sof(w, h), Buffer.from([0xff, 0xd0])])), (i, w, h) => jpeg(i, w, h, Buffer.concat([Buffer.from([0xff]), sof(w, h)])),
    (i, w, h) => jpeg(i, w, h, sof(w, h).subarray(0, 12)), (i, w, h) => Buffer.concat([Buffer.from([0xff, 0xd8]), sof(w, h), sof(65500, 65500), scan]),
    (i, w, h) => Buffer.concat([Buffer.from([0xff, 0xd8]), segment(0xe0, Buffer.alloc(4)), Buffer.from([0xff, 0xc0, 0x40, 0])])])
    refuses("avi", second(broken));
// Damage anywhere must end in the same refusal, never an exception from reading past the data.
let seed = 7;
const random = n => (seed = (seed * 1103515245 + 12345) % 2147483648) % n;
function fuzz(kind, original, rounds) {
    for (let round = 0; round < rounds; round++) {
        const copy = Buffer.from(original.subarray(0, round % 5 ? original.length : random(original.length)));
        for (let k = 0; k < 1 + random(3); k++) copy[random(Math.min(copy.length, 400))] = random(256);
        try { FluxPlayer.parse(kind, bytes(copy)); } catch (error) { assert.equal(error.message, DAMAGED); }
    }
}
fuzz("avi", avi, 3000);
// As FluxDesk writes them now: sixty places a second, of which most repeat the picture before them, sound
// for six of them at a time, and after a gigabyte another part. Here it comes much sooner.
function parts(...counts) {
    const old = movie(1, {fps: 60}), at = old.indexOf("movi"), whole = [];
    let i = 0;
    for (const [n, count] of counts.entries()) {
        const list = [text("movi")];
        for (let group = 0; group < count; group++) {
            const audio = Buffer.alloc(19200);
            audio.writeInt16LE(500 + i, 0);
            list.push(riff("01wb", audio));
            for (let k = 0; k < 6; k++) list.push(riff("00dc", k ? Buffer.alloc(0) : jpeg(i)));
            i++;
        }
        list.push(riff("ix00", Buffer.alloc(32)), riff("ix01", Buffer.alloc(32)));
        const film = riff("LIST", Buffer.concat(list));
        whole.push(n ? riff("RIFF", Buffer.concat([text("AVIX"), film])) :
            riff("RIFF", Buffer.concat([old.subarray(8, at - 8), film, riff("idx1", Buffer.alloc(16))])));
    }
    return Buffer.concat(whole);
}
const long = parts(3, 2, 2), lengthy = FluxPlayer.parse("avi", bytes(long));
assert.deepEqual([lengthy.fps, lengthy.frames.length / 2, lengthy.duration, lengthy.audio.samples, lengthy.audio.chunks.length], [60, 42, 0.7, 33600, 7]);
assert.deepEqual([lengthy.frames[1] > 0, lengthy.frames[3], lengthy.audio.chunks[4].start, long.readInt16LE(lengthy.audio.chunks[4].offset)], [true, 0, 19200, 504]);
for (const broken of [patch(long, long.indexOf("AVIX"), "AVI "), patch(long, long.lastIndexOf("movi"), "junk"), long.subarray(0, long.length - 20)]) refuses("avi", broken);
fuzz("avi", long, 1500);

// APNG
const animation = clip(3);
const frames = FluxPlayer.parse("apng", bytes(animation));
assert.deepEqual([frames.width, frames.height, frames.frames.length, frames.duration.toFixed(2)], [8, 4, 3, "0.60"]);
for (let i = 0; i < 3; i++) {
    // Every frame is a complete PNG: valid chunks, the original IHDR and the frame's pixels.
    const still = Buffer.from(frames.picture(i));
    assert.deepEqual(still.subarray(0, 33), animation.subarray(0, 33));
    const chunks = [];
    for (let at = 8; at < still.length;) {
        const size = still.readUInt32BE(at), type = still.toString("latin1", at + 4, at + 8);
        assert.equal(still.readUInt32BE(at + 8 + size), zlib.crc32(still.subarray(at + 4, at + 8 + size)));
        chunks.push([type, still.subarray(at + 8, at + 8 + size)]);
        at += size + 12;
    }
    assert.deepEqual(chunks.map(c => c[0]), ["IHDR", "IDAT", "IEND"]);
    assert.deepEqual(zlib.inflateSync(chunks[1][1]), rows(8, 4, 40 * i));
}
const at = (type, n = 0) => { let found = -1; for (let k = 0; k <= n; k++) found = animation.indexOf(type, found + 1); return found; };
const rechunk = (buffer, from, type, data) => {
    const size = buffer.readUInt32BE(from - 4);
    return Buffer.concat([buffer.subarray(0, from - 4), png(type, data), buffer.subarray(from + 8 + size)]);
};
const control = (n, change) => { const data = Buffer.from(animation.subarray(at("fcTL", n) + 4, at("fcTL", n) + 30)); change(data); return rechunk(animation, at("fcTL", n), "fcTL", data); };
for (const broken of [patch(animation, at("IDAT") + 10, "x"), control(1, d => d.writeUInt32BE(5, 0)), control(0, d => d.writeUInt32BE(1, 12)),
    control(2, d => d.writeUInt32BE(9, 4)), control(1, d => { d[24] = 3; }), control(1, d => { d[25] = 2; }),
    rechunk(animation, at("acTL"), "acTL", Buffer.concat([be(4), be(1)])), rechunk(animation, at("acTL"), "acTL", Buffer.concat([be(0), be(1)])),
    animation.subarray(0, animation.length - 12), Buffer.concat([animation, png("tEXt", text("after"))]),
    Buffer.concat([animation.subarray(0, at("IEND") - 4), png("ABCD", Buffer.alloc(1)), animation.subarray(at("IEND") - 4)]),
    Buffer.concat([animation.subarray(0, 33), animation.subarray(at("acTL") + 16)]), patch(animation, 1, "Q"),
    Buffer.concat([animation.subarray(0, at("fdAT") - 4), png("IDAT", Buffer.alloc(3)), animation.subarray(at("fdAT") - 4)]),
    Buffer.concat([animation.subarray(0, at("IEND") - 4), be(0x7ffffff0), animation.subarray(at("IEND"))])]) refuses("apng", broken);
fuzz("apng", animation, 2000);

// WAV
const sound = FluxPlayer.parse("wav", bytes(wave(4800)));
assert.deepEqual([sound.duration, sound.audio.rate, sound.audio.channels, sound.audio.samples, sound.audio.chunks[0].offset], [0.1, 48000, 2, 4800, 44]);
const tone = wave(10);
for (const broken of [short(tone, 20, 3), short(tone, 34, 24), short(tone, 22, 3), word(tone, 40, 39), tone.subarray(0, 44), patch(tone, 12, "data"),
    word(tone, 24, 4000), word(tone, 28, 1), word(tone, 40, 0xfffffff0)]) refuses("wav", broken);
fuzz("wav", wave(100), 2000);
assert.throws(() => FluxPlayer.parse("mp4", new Uint8Array(8)), /only after download/);
for (const type of ["mp4", "webm", "avi", "apng", "wav"]) assert.ok(FluxPlayer.playable(type), type);
assert.ok(!FluxPlayer.playable("mkv") && !FluxPlayer.playable("toString"));

// Playback and the console's archive views.
class Element {
    constructor(tag, value = "") { this.tag = tag; this.textContent = value; this.children = []; this.value = ""; }
    append(...children) { this.children.push(...children); }
    replaceChildren(...children) { this.children = children; }
    setAttribute(key, value) { this[key] = value; }
    reset() {}
}
const page = read("console.html");
const ids = Object.fromEntries(Array.from(page.matchAll(/id="([^"]+)"/g), m => [m[1], new Element(m[1])]));
const nav = new Element("nav"), table = new Element("table"), drawn = [], started = [];
ids.screen.getContext = () => ({clearRect() {}, drawImage(picture) { drawn.push(picture.id); }});
const document = {getElementById: id => ids[id], createElement: type => new Element(type),
                  querySelector: key => ({nav, table})[key], querySelectorAll: key => key === "nav button" ? nav.children : []};
let frame, now = 0, audio, answer = null, links = 0, decoded = 0;
class AudioContext {
    constructor() { audio = this; this.currentTime = 10; this.destination = {}; this.state = "running"; }
    resume() { return Promise.resolve(); }
    suspend() { this.state = "suspended"; }
    close() { this.state = "closed"; }
    createBuffer(channels, length, rate) {
        const data = Array.from({length: channels}, () => new Float32Array(length));
        return {channels, length, rate, getChannelData: c => data[c]};
    }
    createBufferSource() {
        return {connect() {}, start(when) { started.push([when, this.buffer]); }, stop() { this.stopped = true; }};
    }
}
// The browser's own player for MP4 and WebM. It knows the length once the file is there.
const video = Object.assign(ids.film, {hidden: true, paused: true, ended: false, currentTime: 0, duration: NaN, loads: 0,
    play() { this.paused = false; this.onplay(); return Promise.resolve(); }, pause() { this.paused = true; this.onpause?.(); },
    removeAttribute(name) { delete this[name]; }, load() { this.loads++; }});
const mp4 = Buffer.concat([be(24), text("ftypisom"), Buffer.alloc(12), Buffer.alloc(80, 7)]);
const items = [{id: "a".repeat(24), owner: 2, ownerName: "Peer", name: "Call.avi", kind: "avi", size: avi.length, recorded: 1000, held: false,
                sha256: require("node:crypto").createHash("sha256").update(avi).digest("hex"), automatic: true},
               {id: "b".repeat(24), owner: 2, ownerName: "Peer", name: "Demo.mp4", kind: "mp4", size: mp4.length, recorded: 900, held: false,
                sha256: require("node:crypto").createHash("sha256").update(mp4).digest("hex")}];
let served = avi, declared, type = "video/x-msvideo", collection = [{group: "Audio", since: 1000, actor: 1}];
const requests = [];
const fetch = async (url, options) => {
    assert.equal(options.redirect, "error");
    assert.equal(options.credentials, "omit");
    if (url.startsWith("https://team.example/archive/download?token=")) {
        assert.equal(options.referrerPolicy, "no-referrer");
        let offset = 0;
        return {ok: true, status: 200, headers: {get: name => ({"Content-Type": type, "Content-Length": String(declared ?? served.length)})[name]},
                body: {getReader: () => ({read: async () => offset >= served.length ? {done: true} :
                    {done: false, value: bytes(served.subarray(offset, offset += 7000))}, cancel() {}})}};
    }
    const method = url.slice(4), body = JSON.parse(options.body);
    requests.push([method, body]);
    const replies = {login: {session: "token"}, "archive-search": {items}, "archive-link": {url: "/archive/download?token=" + ++links},
        "archive-collect": {groups: []},
        directory: {title: "Studio", me: 1, members: [{id: 1, name: "Test", role: "owner", team: "Apps"}, {id: 2, name: "Peer", role: "member", team: "Audio"}],
                    sessions: [], requests: [], closed: [], policy: {allow: 1, start: 0, end: 24, duration: 60, idle: 0, displays: 4},
                    features: {archive: {enabled: true, collect: false, collection}}}};
    return {ok: true, status: 200, json: async () => replies[method] || {}};
};
const runtime = {document, fetch, AbortSignal, URL, Blob, crypto, AudioContext, console, prompt: () => answer, confirm: () => true,
    performance: {now: () => now}, requestAnimationFrame: callback => { frame = callback; return 1; }, cancelAnimationFrame: () => { frame = undefined; },
    createImageBitmap: async blob => { decoded++; return {id: Buffer.from(await blob.arrayBuffer()).at(-3), close() {}}; },
    window: {isSecureContext: true, addEventListener() {}, location: {pathname: "/", href: "https://team.example/", origin: "https://team.example"}}};
runInNewContext(read("player.js"), runtime);
runInNewContext(read("console.js"), runtime);
const flush = async (n = 6) => { for (let i = 0; i < n; i++) await new Promise(resolve => setImmediate(resolve)); };
const cell = (row, col) => table.children[row].children[col];
(async () => {
    ids.key.value = "key";
    ids.login.onsubmit({preventDefault() {}});
    await flush();
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    assert.deepEqual(ids.parts.children.map(tab => tab.textContent), ["Recordings", "Collection"]);
    assert.equal(cell(1, 3).textContent, "avi · automatic");
    assert.deepEqual(cell(1, 6).children.map(b => b.textContent), ["Download", "Hold", "Delete recording", "Play"]);
    assert.deepEqual(cell(2, 6).children.map(b => b.textContent), ["Download", "Hold", "Delete recording", "Play"]);
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.equal(ids.notice.textContent, "");
    assert.deepEqual(requests.at(-1), ["archive-link", {id: "a".repeat(24)}]);
    assert.deepEqual([ids.player.hidden, ids.playing.textContent, ids.screen.hidden, ids.screen.width, ids.position.max],
                     [false, "Call.avi", false, 1280, "1.2"]);
    assert.deepEqual([drawn, ids.clock.textContent, ids.playback.textContent], [[0], "0:00 / 0:01", "Play"]);
    await ids.playback.onclick();
    assert.equal(ids.playback.textContent, "Pause");
    // Sound is queued in one-second buffers from 50 ms after the start, carrying the recorded samples.
    assert.deepEqual(started.map(s => [s[0], s[1].length]), [[10.05, 48000], [11.05, 9600]]);
    assert.deepEqual([started[0][1].getChannelData(0)[3 * 4800] * 32768, started[0][1].getChannelData(1)[3 * 4800] * 32768], [1003, -1003]);
    audio.currentTime = 10.38;
    frame();
    await flush();
    assert.deepEqual(drawn, [0, 3]);
    ids.position.value = "0.95";
    ids.position.oninput();
    await flush();
    assert.equal(drawn.at(-1), 9);
    assert.equal(ids.playback.textContent, "Pause");
    audio.currentTime += 5;
    frame();
    await flush();
    assert.deepEqual([ids.playback.textContent, ids.clock.textContent, drawn.at(-1)], ["Play", "0:01 / 0:01", 11]);
    assert.ok(started.every(s => s[1].length > 0));
    // A digest that does not match the archive record stops before anything plays.
    items[0].sha256 = "1".repeat(64);
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.match(ids.notice.textContent, /does not match its archived SHA-256/);
    assert.equal(ids.player.hidden, true);
    assert.equal(audio.state, "closed");
    // Collection policy for workspace administrators.
    await ids.parts.children.find(tab => tab.textContent === "Collection").onclick();
    assert.deepEqual(table.children.slice(1).map(row => row.children[0].textContent), ["Add a group", "Audio"]);
    await cell(1, 3).children[0].onclick();
    assert.notEqual(requests.at(-1)[0], "archive-collect");
    answer = "Mix";
    await cell(1, 3).children[0].onclick();
    assert.deepEqual(requests.filter(([m]) => m === "archive-collect").at(-1), ["archive-collect", {collect: true, group: "Mix"}]);
    await cell(2, 3).children[0].onclick();
    assert.deepEqual(requests.filter(([m]) => m === "archive-collect").at(-1), ["archive-collect", {group: "Audio", collect: false}]);
    collection = undefined;
    await ids.refresh.onclick();
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    assert.equal(ids.parts.hidden, true);
    // Wrong type and a short body are refused too.
    items[0].sha256 = require("node:crypto").createHash("sha256").update(avi).digest("hex");
    type = "text/html";
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.equal(ids.notice.textContent, DAMAGED);
    type = "video/x-msvideo";
    served = avi.subarray(0, 100);
    declared = avi.length;
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.equal(ids.notice.textContent, DAMAGED);
    served = Buffer.concat([avi, Buffer.alloc(9)]);
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.equal(ids.notice.textContent, DAMAGED);
    // A picture whose header claims more than the stream never reaches the decoder, even with a matching digest.
    const pictures = decoded;
    served = movie(2, {picture: (i, w, h) => jpeg(i, w, h, sof(16384, 16384))});
    declared = undefined;
    Object.assign(items[0], {size: served.length, sha256: require("node:crypto").createHash("sha256").update(served).digest("hex")});
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    await cell(1, 6).children[3].onclick();
    await flush(20);
    assert.deepEqual([ids.notice.textContent, decoded], [DAMAGED, pictures]);
    // An MP4 goes to the browser's player from memory, after the same checks.
    [served, type] = [mp4, "video/mp4"];
    const start = async () => { await cell(2, 6).children[3].onclick(); await flush(20); };
    // The digest comes from another thread, so this takes as long as it takes.
    const loaded = async () => { for (let i = 0; i < 1000 && !video.src; i++) await new Promise(resolve => setTimeout(resolve, 5)); };
    const opening = start();
    await loaded();
    assert.match(video.src, /^blob:/);
    video.duration = 75.5;
    video.onloadedmetadata();
    await opening;
    assert.deepEqual([ids.notice.textContent, ids.player.hidden, video.hidden, ids.screen.hidden, ids.clock.textContent, ids.position.max, ids.playback.textContent],
                     ["", false, false, true, "0:00 / 1:15", "75.5", "Play"]);
    await ids.playback.onclick();
    assert.equal(ids.playback.textContent, "Pause");
    ids.position.value = "61";
    ids.position.oninput();
    video.onseeked();
    assert.deepEqual([video.currentTime, ids.clock.textContent], [61, "1:01 / 1:15"]);
    ids.eject.onclick();
    assert.deepEqual([video.src, video.paused, video.hidden, ids.player.hidden], [undefined, true, true, true]);
    // Something else under that name, and a video that this browser cannot decode.
    served = Buffer.concat([Buffer.from("<html>"), mp4.subarray(6)]);
    items[1].sha256 = require("node:crypto").createHash("sha256").update(served).digest("hex");
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    await start();
    assert.deepEqual([ids.notice.textContent, ids.player.hidden, video.src], [DAMAGED, true, undefined]);
    served = mp4;
    items[1].sha256 = require("node:crypto").createHash("sha256").update(served).digest("hex");
    await nav.children.find(tab => tab.textContent === "Archive").onclick();
    const hopeless = start();
    await loaded();
    video.onerror();
    await hopeless;
    await flush(5);
    assert.match(ids.notice.textContent, /cannot play this recording/);
    assert.equal(ids.player.hidden, true);
    await ids.logout.onclick();
    assert.equal(ids.player.hidden, true);
    console.log("Player parsers, damaged recordings, playback, digests and archive collection views passed");
})().catch(error => { console.error(error); process.exitCode = 1; });
