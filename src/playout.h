#pragma once
// Received sound that waits to be played: 16-bit samples at 48 kHz.
//
// What arrives late after a break in the connection waits behind each other, and
// from then on everything would be heard that much later. Whatever was never
// needed for ten seconds is caught up with by playing one percent faster, which
// nobody hears. A shorter look would take away what the next late packet needs.
// If far too much waits, the oldest goes at once.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace flux {
class Playout {
public:
    explicit Playout(int channels=2):channels(channels) {}
    int waiting() const {return int((queue.size()-gone)/size_t(channels));} // Frames.
    void add(const char *pcm,size_t bytes) {
        const auto old=queue.size(),count=bytes/2/size_t(channels)*size_t(channels);
        queue.resize(old+count);
        if (count) memcpy(queue.data()+old,pcm,count*2);
        if (waiting()<=most) return;
        gone=queue.size()-size_t(kept*channels);
        restart();
    }
    // Fills this many frames, with silence where nothing has come yet.
    void take(char *out,int frames) {
        const int here=waiting(),extra=std::max(std::min({hurry,(frames+99)/100,here-frames}),0);
        auto *to=reinterpret_cast<int16_t *>(out);
        if (extra) squeeze(to,frames,frames+extra);
        else {
            const auto count=size_t(std::min(frames,here)*channels);
            if (count) memcpy(to,queue.data()+gone,count*2);
            std::fill(to+count,to+size_t(frames)*size_t(channels),int16_t(0));
        }
        gone+=size_t(std::min(here,frames+extra)*channels);
        if (gone>=queue.size()) {queue.clear();gone=0;}
        else if (gone>size_t(most*channels)) {queue.erase(queue.begin(),queue.begin()+std::ptrdiff_t(gone));gone=0;}
        hurry-=extra;
        least=std::min(least,waiting());
        if ((played+=frames)<window) return;
        hurry=std::max(least-margin,0);
        restart();
    }
private:
    static constexpr int second=48000,window=10*second,most=second/20,kept=second/50,margin=second/200;
    void restart() {played=0;least=most;}
    // `from` frames in the time of `frames`, each between the two it falls on.
    void squeeze(int16_t *to,int frames,int from) const {
        const auto *in=queue.data()+gone;
        for (int i=0;i<frames;++i) {
            const auto at=int64_t(i)*from*256/frames;
            const int left=int(at/256),part=int(at%256),right=std::min(left+1,from-1);
            for (int c=0;c<channels;++c)
                to[i*channels+c]=int16_t((in[left*channels+c]*(256-part)+in[right*channels+c]*part)/256);
        }
    }
    int channels,played=0,least=most,hurry=0;
    std::vector<int16_t> queue;
    size_t gone=0; // Samples at its front that were played.
};
}
