#include "weave.h"
#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace weave;
namespace {
void run(int width,int height,bool hints) {
    const int pitch=width+11;
    std::vector<Pixel> pixels(pitch*height,0xff142439), result(pitch*height,0xff142439);
    View src{reinterpret_cast<const Byte *>(pixels.data()),width,height,pitch*4};
    Target dest{reinterpret_cast<Byte *>(result.data()),width,height,pitch*4};
    Encoder encoder;Decoder decoder;
    std::mt19937 rand(12345);
    for (int frame=0;frame<180;++frame) {
        int x=int(rand()%width),y=int(rand()%height);
        Box box{x,y,1+int(rand()%(width-x)),1+int(rand()%(height-y))};
        for (int j=y;j<y+box.height;++j) for (int i=x;i<x+box.width;++i) {
            auto &v=pixels[j*pitch+i];
            switch (frame%4) {
            case 0:v=0xff000000u|(rand()&0xffffff);break;
            case 1:v=0xff62ecc5u;break;
            case 2:v=0xff000000u|((i&255)<<16)|((j&255)<<8)|((i+j)&255);break;
            default:v=((i+3*j)&7)<4 ? 0xff123456u : 0xffabcdefu;
            }
        }
        auto bytes=encoder.encode(src,{&box,1},hints);
        if (!bytes.empty()) decoder.decode(bytes,width,height,&dest,blit);
        if (pixels!=result) throw std::runtime_error("Mismatch in reconstructed image");
        if (!hints && !encoder.encode(src).empty()) throw std::runtime_error("Unexpected static update");
    }
}
}
int main() {
    for (bool hints : {false,true}) {
        run(1,1,hints);run(32,32,hints);run(67,35,hints);run(511,245,hints);
    }
    std::cout<<"Weave passed 1,440 updates including padding, noise, repeats and partial tiles.\n";
}
