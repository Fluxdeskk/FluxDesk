"use strict";
// Plays archived recordings in the console under its strict content security policy. The browser
// itself plays MP4 and WebM, from memory and only after the digest was checked. FluxDesk also
// writes AVI with Motion JPEG pictures and 16-bit PCM sound, silent APNG and WAV, which play here
// on a canvas. Another member uploaded these bytes, so every size and field is checked before
// use, and anything this player does not expect is refused instead of guessed.
var FluxPlayer = (() => {
    const LIMIT = 1024 ** 3, MAX_FRAMES = 2 ** 20, MAX_SIDE = 8192, MAX_PICTURE = 16 * 1048576;
    const TYPES = {mp4: "video/mp4", webm: "video/webm", avi: "video/x-msvideo", apng: "image/apng", wav: "audio/wav"};
    const SIGNATURE = [137, 80, 78, 71, 13, 10, 26, 10];
    // Chunks that change how a PNG frame decodes. They are copied into every frame.
    const COPIED = ["PLTE", "tRNS", "gAMA", "cHRM", "sRGB", "iCCP", "sBIT"];
    const DAMAGED = "This recording is damaged or in a form the player does not support. Download it instead.";
    const fail = message => { throw Error(message || DAMAGED); };
    const ascii = (b, at) => String.fromCharCode(b[at], b[at + 1], b[at + 2], b[at + 3]);
    const view = b => new DataView(b.buffer, b.byteOffset, b.byteLength);
    const TABLE = Array.from({length: 256}, (_, n) => {
        for (let k = 0; k < 8; k++) n = n & 1 ? 0xedb88320 ^ (n >>> 1) : n >>> 1;
        return n >>> 0;
    });
    function crc(b, from, to) {
        let c = 0xffffffff;
        for (let i = from; i < to; i++) c = TABLE[(c ^ b[i]) & 255] ^ (c >>> 8);
        return (c ^ 0xffffffff) >>> 0;
    }
    // RIFF chunks from start to end. Every size, and the pad byte after an odd one, stays inside.
    function riff(b, start, end) {
        const d = view(b), list = [];
        for (let at = start; at < end;) {
            if (end - at < 8) fail();
            const size = d.getUint32(at + 4, true), data = at + 8;
            if (size > end - data || data + size + (size & 1) > end) fail();
            list.push({id: ascii(b, at), data, size});
            at = data + size + (size & 1);
        }
        return list;
    }
    const kind = (b, c, name) => c.id === "LIST" && c.size >= 4 && ascii(b, c.data) === name;
    // 16-bit PCM only: the WAVEFORMATEX of an AVI sound stream and of a WAV file.
    function pcm(d, at) {
        const f = {channels: d.getUint16(at + 2, true), rate: d.getUint32(at + 4, true), align: d.getUint16(at + 12, true)};
        if (d.getUint16(at, true) !== 1 || f.channels < 1 || f.channels > 2 || f.rate < 8000 || f.rate > 96000 ||
            d.getUint16(at + 14, true) !== 16 || f.align !== 2 * f.channels || d.getUint32(at + 8, true) !== f.rate * f.align) fail();
        return f;
    }
    function avi(b) {
        const d = view(b);
        if (b.length < 12) fail();
        let media;
        // Long recordings have several parts. The first describes the streams, the others go on with them.
        for (const part of riff(b, 0, b.length)) {
            let movi = false;
            if (part.id !== "RIFF" || part.size < 4 || ascii(b, part.data) !== (part.data === 8 ? "AVI " : "AVIX")) fail();
            for (const c of riff(b, part.data + 4, part.data + part.size)) {
                if (kind(b, c, "hdrl") && !media) media = header(b, d, c);
                else if (kind(b, c, "movi") && media && !movi) movi = stream(b, c, media);
                else if (!(c.id === "idx1" && movi) && c.id !== "JUNK") fail();
            }
            if (!movi) fail();
        }
        if (!media || !media.frames.length || !media.frames[1]) fail();
        const sound = media.audio;
        if (sound) sound.samples = sound.chunks.reduce((n, c) => n + c.size / sound.align, 0);
        media.duration = Math.max(media.frames.length / 2 / media.fps, sound ? sound.samples / sound.rate : 0);
        return media;
    }
    function header(b, d, list) {
        const parts = riff(b, list.data + 4, list.data + list.size), streams = [];
        const main = parts[0];
        if (!main || main.id !== "avih" || main.size < 56) fail();
        const count = d.getUint32(main.data + 24, true), width = d.getUint32(main.data + 32, true), height = d.getUint32(main.data + 36, true);
        if (count < 1 || count > 2 || width < 1 || width > MAX_SIDE || height < 1 || height > MAX_SIDE) fail();
        for (const c of parts.slice(1)) {
            if (c.id === "JUNK" || kind(b, c, "odml")) continue;
            if (!kind(b, c, "strl")) fail();
            const [info, format] = riff(b, c.data + 4, c.data + c.size);
            if (!info || info.id !== "strh" || info.size < 48 || !format || format.id !== "strf") fail();
            streams.push({type: ascii(b, info.data), handler: ascii(b, info.data + 4), scale: d.getUint32(info.data + 20, true),
                          rate: d.getUint32(info.data + 24, true), format});
        }
        const [video, sound] = streams;
        if (streams.length !== count || video.type !== "vids" || video.format.size < 40 || ascii(b, video.format.data + 16) !== "MJPG" ||
            !video.scale || !(video.rate / video.scale >= 1 && video.rate / video.scale <= 60)) fail();
        if (sound && (sound.type !== "auds" || sound.format.size < 16)) fail();
        return {kind: "avi", width, height, fps: video.rate / video.scale, frames: [],
                audio: sound ? {...pcm(d, sound.format.data), chunks: []} : null};
    }
    function stream(b, list, media) {
        const sound = media.audio;
        let samples = sound?.chunks.length ? sound.chunks.at(-1).start + sound.chunks.at(-1).size / sound.align : 0;
        for (const c of riff(b, list.data + 4, list.data + list.size)) {
            if (c.id === "00dc") {
                // An empty one stands for the picture before it.
                if (c.size) picture(b, c.data, c.size, media);
                if (media.frames.push(c.data, c.size) > 2 * MAX_FRAMES) fail();
            } else if (c.id === "01wb" && sound) {
                if (c.size % sound.align || c.size > MAX_PICTURE || sound.chunks.length >= 4 * MAX_FRAMES) fail();
                sound.chunks.push({offset: c.data, size: c.size, start: samples});
                samples += c.size / sound.align;
            } else if (c.id !== "JUNK" && c.id !== "ix00" && c.id !== "ix01") fail();
        }
        return true;
    }
    // Segments that libjpeg may write before the first scan: DHT, DQT, DRI, COM and APPn. Each has a length,
    // so this walk and the decoder find the same frame header. Any other marker there is refused.
    const SEGMENTS = new Set([0xc4, 0xdb, 0xdd, 0xfe, ...Array.from({length: 16}, (_, n) => 0xe0 + n)]);
    // The decoder allocates for the size in the frame header. FluxDesk writes baseline pictures at the
    // stream's size, so a header that claims anything else never reaches the decoder. It checks the scans.
    function picture(b, at, size, media) {
        const end = at + size;
        if (size < 4 || size > MAX_PICTURE || b[at] !== 0xff || b[at + 1] !== 0xd8) fail();
        for (let next = at + 2, frame = false;;) {
            if (end - next < 4 || b[next] !== 0xff) fail();
            const code = b[next + 1], length = b[next + 2] << 8 | b[next + 3], data = next + 4;
            if (length < 2 || length > end - next - 2) fail();
            if (code === 0xda) {
                if (!frame) fail();
                return;
            }
            if (code === 0xc0) {
                // 8-bit samples, height, width and one or three components of three bytes each.
                const parts = b[data + 5];
                if (frame || (parts !== 1 && parts !== 3) || length !== 8 + 3 * parts || b[data] !== 8 ||
                    (b[data + 1] << 8 | b[data + 2]) !== media.height || (b[data + 3] << 8 | b[data + 4]) !== media.width) fail();
                frame = true;
            } else if (!SEGMENTS.has(code)) fail();
            next += 2 + length;
        }
    }
    function apng(b) {
        const d = view(b);
        if (b.length < 8 || SIGNATURE.some((v, i) => b[i] !== v)) fail();
        let png, control, current, sequence = 0, shared = [], frames = [], ended = false, pictures = false, later = false, alpha = false;
        for (let at = 8; at < b.length;) {
            if (ended || b.length - at < 12) fail();
            const size = d.getUint32(at), type = ascii(b, at + 4), data = at + 8, next = data + size + 4;
            if (size > b.length - at - 12 || !/^[A-Za-z]{4}$/.test(type) || crc(b, at + 4, data + size) !== d.getUint32(data + size)) fail();
            if (!png) {
                if (type !== "IHDR" || size !== 13) fail();
                png = {width: d.getUint32(data), height: d.getUint32(data + 4), ihdr: b.subarray(at, next)};
                if (!png.width || png.width > MAX_SIDE || !png.height || png.height > MAX_SIDE) fail();
                alpha = b[data + 9] === 4 || b[data + 9] === 6;
            } else if (type === "acTL") {
                if (size !== 8 || control || pictures) fail();
                control = d.getUint32(data);
                if (!control || control > MAX_FRAMES) fail();
            } else if (type === "fcTL") {
                if (size !== 26 || !control || d.getUint32(data) !== sequence++ || (current && !current.parts.length)) fail();
                // Only whole pictures, as FluxDesk writes them, so any frame can be shown on its own.
                const blend = b[data + 25], den = d.getUint16(data + 22) || 100;
                if (d.getUint32(data + 4) !== png.width || d.getUint32(data + 8) !== png.height || d.getUint32(data + 12) ||
                    d.getUint32(data + 16) || b[data + 24] > 2 || blend > 1) fail();
                current = {delay: Math.max(0.01, d.getUint16(data + 20) / den), blend, parts: []};
                if (frames.push(current) > control) fail();
            } else if (type === "IDAT") {
                if (!control || later || frames.length > 1) fail();
                // Data before the first frame control is a still image outside the animation.
                if (current) current.parts.push(b.subarray(data, data + size));
                pictures = true;
            } else if (type === "fdAT") {
                if (size < 5 || !current || !pictures || d.getUint32(data) !== sequence++) fail();
                current.parts.push(b.subarray(data + 4, data + size));
                later = true;
            } else if (type === "IEND") {
                if (size) fail();
                ended = true;
            } else if (COPIED.includes(type)) {
                if (pictures) fail();
                alpha ||= type === "tRNS";
                shared.push(b.subarray(at, next));
            } else if (type.charCodeAt(0) < 97) fail();  // An unknown critical chunk.
            at = next;
        }
        if (!ended || frames.length !== control || frames.some(f => !f.parts.length || (alpha && f.blend))) fail();
        let start = 0;
        for (const f of frames) { f.start = start; start += f.delay; }
        return {kind: "apng", width: png.width, height: png.height, frames, duration: start, audio: null,
                picture: i => still(png.ihdr, shared, frames[i].parts)};
    }
    function chunk(type, data) {
        const out = new Uint8Array(12 + data.length), d = view(out);
        d.setUint32(0, data.length);
        for (let i = 0; i < 4; i++) out[4 + i] = type.charCodeAt(i);
        out.set(data, 8);
        d.setUint32(8 + data.length, crc(out, 4, 8 + data.length));
        return out;
    }
    function join(parts) {
        const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
        let at = 0;
        for (const p of parts) { out.set(p, at); at += p.length; }
        return out;
    }
    // One frame as a standalone PNG for the browser's decoder.
    const still = (ihdr, shared, parts) => join([Uint8Array.from(SIGNATURE), ihdr, ...shared, chunk("IDAT", join(parts)), chunk("IEND", [])]);
    function wav(b) {
        const d = view(b);
        if (b.length < 12 || ascii(b, 0) !== "RIFF" || ascii(b, 8) !== "WAVE" || d.getUint32(4, true) + 8 !== b.length) fail();
        let format, data;
        for (const c of riff(b, 12, b.length)) {
            if (c.id === "fmt " && !format && !data && c.size >= 16) format = pcm(d, c.data);
            else if (c.id === "data" && format && !data) data = c;
            else if (c.id === "fmt " || c.id === "data") fail();
        }
        if (!data || !data.size || data.size % format.align) fail();
        const samples = data.size / format.align;
        return {kind: "wav", frames: [], duration: samples / format.rate,
                audio: {...format, samples, chunks: [{offset: data.data, size: data.size, start: 0}]}};
    }
    function parse(type, bytes) {
        const parsers = {avi, apng, wav};
        if (!parsers[type]) fail("This kind of recording plays only after download.");
        return parsers[type](bytes);
    }
    // Reads the one-use link once into memory and checks size, type and the archived SHA-256.
    async function download(href, item, progress) {
        if (!TYPES[item.kind]) fail("This kind of recording plays only after download.");
        if (!(Number.isSafeInteger(item.size) && item.size > 0 && item.size <= LIMIT)) fail("Recordings over 1 GiB play only after download.");
        const response = await fetch(href, {credentials: "omit", redirect: "error", cache: "no-store", referrerPolicy: "no-referrer"});
        if (!response.ok) fail("The player link expired or was already used. Try again.");
        if (response.headers.get("Content-Type") !== TYPES[item.kind] || Number(response.headers.get("Content-Length")) !== item.size) fail();
        const bytes = new Uint8Array(item.size), source = response.body.getReader();
        for (let at = 0;;) {
            const {done, value} = await source.read();
            if (done) {
                if (at !== item.size) fail();
                break;
            }
            if (value.length > item.size - at) {
                source.cancel();
                fail();
            }
            bytes.set(value, at);
            at += value.length;
            progress(at / item.size);
        }
        const digest = [...new Uint8Array(await crypto.subtle.digest("SHA-256", bytes))].map(x => x.toString(16).padStart(2, "0")).join("");
        if (digest !== item.sha256) fail("The recording does not match its archived SHA-256 digest.");
        return bytes;
    }
    const clock = seconds => {
        const s = Math.floor(seconds);
        return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
    };
    // Playback: pictures on a canvas, sound queued in one-second Web Audio buffers ahead of the clock.
    function controller(media, bytes, canvas, update) {
        const d = view(bytes), sound = media.audio, context = canvas.getContext("2d");
        let audio = null, playing = false, origin = 0, base = 0, started = 0, queued = 0, sources = [], shown = -1,
            wanted = -1, decoding = false, closed = false, broken = false, timer = 0;
        canvas.width = media.width || 1;
        canvas.height = media.height || 1;
        const position = () => {
            if (!playing) return origin;
            const elapsed = audio ? audio.currentTime - base : (performance.now() - started) / 1000;
            return Math.min(media.duration, origin + Math.max(0, elapsed));
        };
        function index(t) {
            if (media.kind === "avi") {
                let i = Math.min(media.frames.length / 2 - 1, Math.floor(t * media.fps));
                while (i && !media.frames[2 * i + 1]) i--;
                return i;
            }
            let low = 0, high = media.frames.length - 1;
            while (low < high) {
                const mid = (low + high + 1) >> 1;
                if (media.frames[mid].start <= t) low = mid; else high = mid - 1;
            }
            return low;
        }
        async function show(i) {
            wanted = i;
            if (!media.frames.length || i === shown || decoding) return;
            decoding = true;
            try {
                const blob = media.kind === "avi" ?
                    new Blob([bytes.subarray(media.frames[2 * i], media.frames[2 * i] + media.frames[2 * i + 1])], {type: "image/jpeg"}) :
                    new Blob([media.picture(i)], {type: "image/png"});
                const picture = await createImageBitmap(blob);
                if (!closed) {
                    context.clearRect(0, 0, canvas.width, canvas.height);
                    context.drawImage(picture, 0, 0, canvas.width, canvas.height);
                }
                picture.close();
            } catch {
                broken = true;  // Keep the last good picture.
            } finally {
                shown = i;
                decoding = false;
            }
            // A seek while paused asked for another picture during this decode.
            if (!closed && wanted !== shown) show(wanted);
        }
        function segment(from, to) {
            const first = Math.floor(from * sound.rate), count = Math.min(sound.samples, Math.floor(to * sound.rate)) - first;
            if (count <= 0) return null;
            const buffer = audio.createBuffer(sound.channels, count, sound.rate);
            const out = Array.from({length: sound.channels}, (_, c) => buffer.getChannelData(c));
            for (const c of sound.chunks) {
                const end = c.start + c.size / sound.align;
                for (let s = Math.max(first, c.start); s < Math.min(end, first + count); s++) {
                    const at = c.offset + (s - c.start) * sound.align;
                    for (let k = 0; k < sound.channels; k++) out[k][s - first] = d.getInt16(at + 2 * k, true) / 32768;
                }
            }
            return buffer;
        }
        function schedule() {
            while (audio && playing && queued < Math.min(media.duration, position() + 2)) {
                const from = queued;
                queued = Math.min(media.duration, from + 1);
                const buffer = segment(from, queued);
                if (!buffer) continue;
                const source = audio.createBufferSource();
                source.buffer = buffer;
                source.connect(audio.destination);
                source.start(base + from - origin);
                sources.push(source);
            }
        }
        function tick() {
            if (closed) return;
            const t = position();
            if (playing && t >= media.duration) {
                pause();
                origin = media.duration;
            }
            schedule();
            show(index(t));
            update({playing, position: t, duration: media.duration, text: clock(t) + " / " + clock(media.duration), broken});
            if (playing) timer = requestAnimationFrame(tick);
        }
        async function play() {
            if (playing || closed) return;
            if (origin >= media.duration) origin = 0;
            if (sound) {
                audio ||= new AudioContext();
                await audio.resume();
                base = audio.currentTime + 0.05;
            }
            started = performance.now();
            queued = origin;
            playing = true;
            tick();
        }
        function pause() {
            if (!playing) return;
            origin = position();
            playing = false;
            cancelAnimationFrame(timer);
            for (const s of sources) s.stop();
            sources = [];
            audio?.suspend();
        }
        function seek(t) {
            const resume = playing;
            pause();
            origin = Math.max(0, Math.min(media.duration, t));
            tick();
            if (resume) play();
        }
        function close() {
            pause();
            closed = true;
            audio?.close();
            audio = null;
        }
        tick();
        return {play, pause, seek, close, get playing() { return playing; }};
    }
    // The browser plays MP4 and WebM by itself, once they passed the checks of every download.
    function film(kind, bytes, video, update) {
        if (bytes.length < 12 || (kind === "mp4" ? ascii(bytes, 4) !== "ftyp" : view(bytes).getUint32(0) !== 0x1a45dfa3)) fail();
        const link = URL.createObjectURL(new Blob([bytes], {type: TYPES[kind]}));
        const length = () => Number.isFinite(video.duration) ? video.duration : video.currentTime;
        let closed = false, ready = false, broken = false;
        const tell = () => {
            if (!closed && ready) update({playing: !video.paused && !video.ended, position: video.currentTime, duration: length(),
                                          text: clock(video.currentTime) + " / " + clock(length()), broken});
        };
        const player = {
            kind, play: () => video.play().catch(() => {}), pause: () => video.pause(), seek(t) { video.currentTime = t; },
            close() {
                closed = true;
                video.pause();
                video.removeAttribute("src");
                video.load();
                video.hidden = true;
                URL.revokeObjectURL(link);
            },
            get playing() { return !video.paused && !video.ended; }, get duration() { return length(); }};
        return new Promise((resolve, reject) => {
            for (const name of ["onplay", "onpause", "onended", "ontimeupdate", "onseeked", "ondurationchange"]) video[name] = tell;
            video.onloadedmetadata = () => {
                ready = true;
                video.hidden = false;
                resolve(player);
                tell();
            };
            video.onerror = () => {
                if (closed) return;
                if (ready) { broken = true; return tell(); }
                player.close();
                reject(Error("This browser cannot play this recording. Download it instead."));
            };
            video.src = link;
        });
    }
    let active;
    function close() {
        active?.close();
        active = undefined;
        const panel = document.getElementById("player");
        if (panel) panel.hidden = true;
    }
    // Loads one recording into the player section of the console.
    async function open(item, href, notice) {
        close();
        const bytes = await download(href, item, share => { notice.textContent = "Loading the recording · " + Math.floor(share * 100) + "%"; });
        const $ = id => document.getElementById(id);
        const toggle = $("playback"), seek = $("position");
        // A closed controller stops calling back, so only the current one updates these.
        const show = state => {
            toggle.textContent = state.playing ? "Pause" : "Play";
            seek.max = String(state.duration);
            seek.value = String(state.position);
            $("clock").textContent = state.text;
            $("playnote").textContent = state.broken ? "Some pictures could not be decoded and were skipped." :
                "Plays in this browser only. Nothing is saved.";
        };
        const native = item.kind === "mp4" || item.kind === "webm", media = native ? await film(item.kind, bytes, $("film"), show) : parse(item.kind, bytes);
        notice.textContent = "";
        $("playing").textContent = item.name;
        $("screen").hidden = native || media.kind === "wav";
        const player = active = native ? media : controller(media, bytes, $("screen"), show);
        toggle.onclick = () => player.playing ? player.pause() : player.play();
        seek.oninput = () => player.seek(Number(seek.value));
        $("eject").onclick = close;
        $("player").hidden = false;
        return media;
    }
    return {parse, download, open, close, playable: type => Object.hasOwn(TYPES, type), crc};
})();
