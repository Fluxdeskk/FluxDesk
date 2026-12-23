#pragma once
// Adaptive binary range coder. The writer and the reader share one interface:
// bit(model, value) returns the value that was written or read. Code written
// once against that interface cannot drift apart between the two computers.
#include "fast.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace weave {
// Zero bytes the writer may leave off the end of a packet.
constexpr int slack=8;
// Probability of a zero, tracked at two speeds. The quick half follows a new
// window within a few symbols and the slow half keeps steady odds sharp.
struct Bit {
    std::uint16_t quick=1u<<15,slow=1u<<15;
    std::uint32_t zero() const {return (std::uint32_t(quick)+slow)>>1;}
    // No branches here or in the coders. A surprising bit is exactly the one a
    // processor would guess wrong. The limits keep both outcomes possible.
    WEAVE_HOT void learn(int value) {
        const int goal=65504-(value?65472:0);
        quick=std::uint16_t(quick+((goal-quick)>>4));
        slow=std::uint16_t(slow+((goal-slow)>>7));
    }
};
class RangeWriter {
public:
    static constexpr bool writing=true;
    explicit RangeWriter(std::vector<std::uint8_t> &bytes) : out(bytes),start(bytes.size()) {}
    WEAVE_HOT int bit(Bit &model,int value) {
        const auto bound=std::uint32_t((std::uint64_t(range)*model.zero())>>16);
        const std::uint32_t one=0u-std::uint32_t(value);
        low+=bound&one;
        range=bound+((range-2*bound)&one);
        model.learn(value);
        while (range<(1u<<24)) {range<<=8;shift();}
        return value;
    }
    // One bit at odds that were worked out elsewhere: the chance of a one, in 1/4096.
    int guess(int chance,int value) {
        const auto bound=std::uint32_t(std::uint64_t(range)*std::uint32_t(4096-chance)>>12);
        if (value) {low+=bound;range-=bound;} else range=bound;
        while (range<(1u<<24)) {range<<=8;shift();}
        return value;
    }
    // Evenly distributed bits, most significant first, a dozen at a time.
    std::uint32_t raw(std::uint32_t value,int count) {
        while (count>0) {
            const int n=std::min(count,12);
            count-=n;
            range>>=n;
            low+=std::uint64_t(range)*(value>>count&((1u<<n)-1));
            while (range<(1u<<24)) {range<<=8;shift();}
        }
        return value;
    }
    // Any value inside the final interval will do. Take the one that ends in
    // the most zeros, since the reader supplies zeros past the end.
    void finish() {
        for (int k=31;k>=0;--k) {
            const std::uint64_t mask=(std::uint64_t(1)<<k)-1,v=(low+mask)&~mask;
            if (v<low+range) {low=v;break;}
        }
        for (int i=0;i<5;++i) shift();
        for (int i=0;i<slack && out.size()>start && !out.back();++i) out.pop_back();
    }
    std::size_t size() const {return out.size()-start+std::size_t(held)+4;}
    bool ok() const {return true;}
private:
    void shift() {
        if (std::uint32_t(low)<0xff000000u || low>>32) {
            const auto carry=std::uint8_t(low>>32);
            if (primed) out.push_back(std::uint8_t(cache+carry));
            for (;held;--held) out.push_back(std::uint8_t(0xff+carry));
            cache=std::uint8_t(low>>24);primed=true;
        } else ++held;
        low=std::uint32_t(low)<<8;
    }
    std::vector<std::uint8_t> &out;
    std::size_t start;
    std::uint64_t low=0,held=0;
    std::uint32_t range=0xffffffffu;
    std::uint8_t cache=0;
    bool primed=false;
};
class RangeReader {
public:
    static constexpr bool writing=false;
    explicit RangeReader(std::span<const std::uint8_t> bytes) : in(bytes) {
        for (int i=0;i<4;++i) code=code<<8|next();
    }
    WEAVE_HOT int bit(Bit &model,int=0) {
        const auto bound=std::uint32_t((std::uint64_t(range)*model.zero())>>16);
        const int value=code>=bound;
        const std::uint32_t one=0u-std::uint32_t(value);
        code-=bound&one;
        range=bound+((range-2*bound)&one);
        model.learn(value);
        while (range<(1u<<24)) {range<<=8;code=code<<8|next();}
        return value;
    }
    int guess(int chance,int=0) {
        const auto bound=std::uint32_t(std::uint64_t(range)*std::uint32_t(4096-chance)>>12);
        const int value=code>=bound;
        if (value) {code-=bound;range-=bound;} else range=bound;
        while (range<(1u<<24)) {range<<=8;code=code<<8|next();}
        return value;
    }
    std::uint32_t raw(std::uint32_t,int count) {
        std::uint32_t value=0;
        while (count>0) {
            const int n=std::min(count,12);
            count-=n;
            range>>=n;
            // Only a damaged packet can point past the last value.
            const auto part=n==1?std::uint32_t(code>=range):std::min(code/range,(1u<<n)-1);
            code-=part*range;
            value=value<<n|part;
            while (range<(1u<<24)) {range<<=8;code=code<<8|next();}
        }
        return value;
    }
    // A damaged packet can ask for far more symbols than it carries.
    bool ok() const {return overrun<=unsigned(slack);}
private:
    std::uint8_t next() {
        if (at<in.size()) return in[at++];
        ++overrun;
        return 0;
    }
    std::span<const std::uint8_t> in;
    std::size_t at=0;
    std::uint32_t range=0xffffffffu,code=0;
    unsigned overrun=0;
};
// A number below 1<<Bits coded from its top bit down, each with its own odds.
template<int Bits> struct Tree {
    Bit node[1<<Bits];
    template<class C> int code(C &c,int value=0) {
        int n=1;
        for (int i=Bits;i--;) n=n<<1|c.bit(node[n],value>>i&1);
        return n-(1<<Bits);
    }
};
// Any size of whole number: its bit length from a tree, then the bits below.
struct Number {
    Tree<5> length;
    Bit top[32];
    template<class C> std::uint32_t code(C &c,std::uint32_t value=0) {
        int bits=0;
        if constexpr (C::writing) for (auto v=value;v;v>>=1) ++bits;
        bits=length.code(c,bits);
        if (bits<2) return std::uint32_t(bits);
        std::uint32_t result=2u|std::uint32_t(c.bit(top[bits],value>>(bits-2)&1));
        if (bits>2) result=result<<(bits-2)|c.raw(value&((1u<<(bits-2))-1),bits-2);
        return result;
    }
};
}
