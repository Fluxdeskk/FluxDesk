#pragma once
// Independent, lossless 24-bit desktop patch codec. No Qt, GPU, OS or codec dependencies.
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace weave {
using Byte = std::uint8_t;
using Pixel = std::uint32_t; // 0xffRRGGBB
using Bytes = std::vector<Byte>;
struct Box { int x, y, width, height; };
struct View { const Byte *bits; int width, height, stride; };
struct Target { Byte *bits; int width, height, stride; };
struct Stats {
    unsigned inspected = 0, unchanged = 0, solid = 0, reused = 0, predicted = 0, raw = 0;
};
constexpr int edge = 32;
constexpr int slotsCount = 256;
using Tile = std::array<Pixel,edge*edge>;
struct Dictionary;
class Encoder {
public:
    Encoder();
    ~Encoder();
    // An empty damage list means "scan all". Damage must include move destinations.
    Bytes encode(View frame,std::span<const Box> damage = {},bool nativeDamage = false);
    Stats stats() const { return last; }
private:
    std::unique_ptr<Dictionary> dict;
    std::vector<Pixel> previous;
    std::vector<std::int64_t> location;
    std::vector<Byte> touched;
    Stats last;
    std::size_t lastBytes=0;
    int width=0, height=0;
};
class Decoder {
public:
    Decoder();
    ~Decoder();
    // Sink is called synchronously for each tile. Invalid packets end the stream.
    using Sink = void(*)(void *, Box, const Pixel *);
    void decode(std::span<const Byte> bytes,int width,int height,void *context,Sink sink);
private:
    std::unique_ptr<Dictionary> dict;
    bool initial = true;
};
void blit(void *target, Box b, const Pixel *pixels);
}
