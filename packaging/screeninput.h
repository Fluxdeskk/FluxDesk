#pragma once
// What FluxDesk sends the administrator input helper (packaging/screeninput.cpp)
// through its pipe. Each record is one INPUT that FluxDesk would otherwise pass
// to SendInput, or one reading of its pen for InjectSyntheticPointerInput.
// There are no Windows types here, so every platform tests it. The helper
// checks each message and ends at the first one FluxDesk would never send.
#include <cstddef>
#include <cstdint>

namespace screeninput {
// The flags FluxDesk uses, as Windows defines them. The Windows code checks
// that they match.
constexpr uint32_t extendedKey=0x1,keyUp=0x2;  // KEYEVENTF_
constexpr uint32_t move=0x1,leftDown=0x2,leftUp=0x4,rightDown=0x8,rightUp=0x10,middleDown=0x20,middleUp=0x40,
                   xDown=0x80,xUp=0x100,wheel=0x800,virtualDesk=0x4000,absolute=0x8000;  // MOUSEEVENTF_
constexpr uint32_t inRange=0x2,inContact=0x4,penDown=0x10000,penUpdate=0x20000,penUp=0x40000;  // POINTER_FLAG_
constexpr uint32_t barrel=0x1,inverted=0x2,eraser=0x4;  // PEN_FLAG_
enum class Type : uint8_t { Key=1, Text, Mouse, Pen };
struct Record {
    Type type=Type::Key;
    uint32_t flags=0;  // dwFlags without KEYEVENTF_UNICODE, or the pointer flags of a pen.
    uint16_t code=0;   // Key: the virtual key. Text: one UTF-16 unit. Pen: pressure, up to 1024.
    uint16_t scan=0;   // Key: the scan code. Pen: rotation in degrees.
    int32_t x=0,y=0;   // Mouse: dx and dy. Pen: pixels from the corner of the whole desktop.
    int32_t data=0;    // Mouse: mouseData. Pen: the pen flags.
    int8_t tiltX=0,tiltY=0;
};
// Little-endian: type, tilt x, tilt y, a zero, then flags, code, scan, x, y and data.
constexpr size_t recordBytes=24;
// One message for each call to SendInput. FluxDesk types a character with up
// to four keyboard events in one call. A pen reading goes alone.
constexpr size_t maxRecords=4,maxMessage=recordBytes*maxRecords;
// FluxDesk proves itself with the token it gave Windows for the helper, which
// answers `ready` before it takes any input.
constexpr size_t tokenChars=32;
constexpr uint8_t ready='R';
constexpr wchar_t pipePrefix[]=L"\\\\.\\pipe\\FluxDesk.Input.";
// With the account of an administrator that the viewer typed, it starts in two
// steps. The first process runs as that account and asks Windows for its
// rights, so that the person here only has to say yes. Through the pipe that
// it got as its output it tells which process serves the input, or why none
// does. It ends with that process and holds it, so that the number stays its own.
enum class Step : uint32_t { Serves=1, NoAdministrator, Cancelled, Failed };
struct Told {Step step=Step::Failed;uint32_t process=0;};
constexpr size_t toldBytes=8;
// Larger than any desktop, and far from overflowing anything.
constexpr int32_t maxPixels=1<<20;

inline bool valid(const Record &r) {
    const bool quiet=!r.x && !r.y && !r.data && !r.tiltX && !r.tiltY;
    switch (r.type) {
    case Type::Key:  // A virtual key. Scan codes and text never come this way.
        return r.code>=1 && r.code<=254 && !(r.flags&~(extendedKey|keyUp)) && quiet;
    case Type::Text:  // A printable character. A surrogate pair spells one in a single message.
        return r.code>=0x20 && !(r.code>=0x7f && r.code<=0x9f) && !(r.flags&~keyUp) && !r.scan && quiet;
    case Type::Mouse: {
        if (r.code || r.scan || r.tiltX || r.tiltY) return false;
        const bool still=!r.x && !r.y;
        switch (r.flags) {
        case move: return r.x>=-32768 && r.x<=32767 && r.y>=-32768 && r.y<=32767 && !r.data;
        case move|absolute: case move|absolute|virtualDesk: return r.x>=0 && r.x<=65535 && r.y>=0 && r.y<=65535 && !r.data;
        case wheel: return still && r.data>=-2400 && r.data<=2400;
        case xDown: case xUp: return still && (r.data==1 || r.data==2);
        case leftDown: case leftUp: case rightDown: case rightUp: case middleDown: case middleUp: return still && !r.data;
        default: return false;
        }
    }
    case Type::Pen: {
        const auto phase=r.flags&(penDown|penUpdate|penUp);
        const bool range=r.flags&inRange,contact=r.flags&inContact;
        return !(r.flags&~(inRange|inContact|phase)) && (phase==penDown || phase==penUpdate || phase==penUp) &&
               (!contact || range) && (phase!=penDown || contact) && (phase!=penUp || !contact) &&
               !(uint32_t(r.data)&~(barrel|inverted|eraser)) && r.code<=1024 && r.scan<360 &&
               r.tiltX>=-90 && r.tiltX<=90 && r.tiltY>=-90 && r.tiltY<=90 &&
               r.x>=-maxPixels && r.x<=maxPixels && r.y>=-maxPixels && r.y<=maxPixels;
    }
    }
    return false;
}
inline void write(const Record &r,uint8_t *out) {
    const auto put=[out](size_t at,uint32_t value,size_t bytes){for (size_t i=0;i<bytes;++i) out[at+i]=uint8_t(value>>(8*i));};
    out[0]=uint8_t(r.type);out[1]=uint8_t(r.tiltX);out[2]=uint8_t(r.tiltY);out[3]=0;
    put(4,r.flags,4);put(8,r.code,2);put(10,r.scan,2);
    put(12,uint32_t(r.x),4);put(16,uint32_t(r.y),4);put(20,uint32_t(r.data),4);
}
inline bool read(const uint8_t *in,Record &r) {
    const auto get=[in](size_t at,size_t bytes){uint32_t value=0;for (size_t i=0;i<bytes;++i) value|=uint32_t(in[at+i])<<(8*i);return value;};
    if (in[0]<uint8_t(Type::Key) || in[0]>uint8_t(Type::Pen) || in[3]) return false;
    r.type=Type(in[0]);r.tiltX=int8_t(in[1]);r.tiltY=int8_t(in[2]);
    r.flags=get(4,4);r.code=uint16_t(get(8,2));r.scan=uint16_t(get(10,2));
    r.x=int32_t(get(12,4));r.y=int32_t(get(16,4));r.data=int32_t(get(20,4));
    return valid(r);
}
// One to four records of keys, text and the mouse, or one pen reading.
inline bool together(const Record *records,size_t count) {
    if (!count || count>maxRecords) return false;
    for (size_t i=0;i<count;++i) if (!valid(records[i]) || (records[i].type==Type::Pen && count>1)) return false;
    return true;
}
// The size of the message in `out`, which has room for maxMessage, or 0.
inline size_t pack(const Record *records,size_t count,uint8_t *out) {
    if (!together(records,count)) return 0;
    for (size_t i=0;i<count;++i) write(records[i],out+i*recordBytes);
    return count*recordBytes;
}
// How many records the message holds, written to `out`, or 0 if it is malformed.
inline size_t unpack(const uint8_t *in,size_t size,Record *out) {
    if (!size || size%recordBytes || size>maxMessage) return 0;
    const auto count=size/recordBytes;
    for (size_t i=0;i<count;++i) if (!read(in+i*recordBytes,out[i])) return 0;
    return together(out,count)?count:0;
}
inline void pack(const Told &t,uint8_t (&out)[toldBytes]) {
    for (size_t i=0;i<4;++i) {out[i]=uint8_t(uint32_t(t.step)>>(8*i));out[4+i]=uint8_t(t.process>>(8*i));}
}
inline bool unpack(const uint8_t (&in)[toldBytes],Told &t) {
    uint32_t step=0,process=0;
    for (size_t i=0;i<4;++i) {step|=uint32_t(in[i])<<(8*i);process|=uint32_t(in[4+i])<<(8*i);}
    if (step<uint32_t(Step::Serves) || step>uint32_t(Step::Failed) || (step==uint32_t(Step::Serves))!=(process!=0)) return false;
    t={Step(step),process};
    return true;
}
// What the helper pressed and has not let go of, so that nothing stays held
// in a program that runs as administrator once it ends.
class Pressed {
public:
    void note(const Record &r) {
        if (r.type==Type::Key) {
            keys[r.code]=r.flags&keyUp?0:uint8_t(r.flags&extendedKey?3:1);
            scans[r.code]=r.scan;
        } else if (r.type==Type::Mouse) {
            const int b=button(r);
            if (b>=0) buttons=r.flags&(leftDown|rightDown|middleDown|xDown)?uint8_t(buttons|1<<b):uint8_t(buttons&~(1<<b));
        } else if (r.type==Type::Pen) pen=r;
    }
    // Calls `send` with each record that lets go: the pen, then keys, then buttons.
    template<class F> void release(F send) const {
        if (pen.flags&inRange) {
            Record r=pen;
            r.code=0;
            if (r.flags&inContact) {r.flags=inRange|penUp;send(r);}
            r.flags=penUpdate;
            send(r);
        }
        for (int k=1;k<255;++k) if (keys[k]) {
            Record r;
            r.code=uint16_t(k);r.scan=scans[k];r.flags=keyUp|(keys[k]&2?extendedKey:0);
            send(r);
        }
        constexpr uint32_t ups[]{leftUp,rightUp,middleUp,xUp,xUp};
        for (int b=0;b<5;++b) if (buttons>>b&1) {
            Record r;
            r.type=Type::Mouse;r.flags=ups[b];r.data=b>2?b-2:0;
            send(r);
        }
    }
private:
    static int button(const Record &r) {
        switch (r.flags) {
        case leftDown: case leftUp: return 0;
        case rightDown: case rightUp: return 1;
        case middleDown: case middleUp: return 2;
        case xDown: case xUp: return r.data==1?3:4;
        default: return -1;
        }
    }
    uint8_t keys[256]{};  // 1 while held, 3 for an extended key.
    uint16_t scans[256]{};
    uint8_t buttons=0;    // Left, right, middle, back and forward.
    Record pen{Type::Pen};
};
}
