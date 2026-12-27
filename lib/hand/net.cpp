#include "net.h"
#include "helpers.h"
#include "kernels.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>

namespace hand {
namespace {
constexpr int largestKernel=5,mostRows=256;
constexpr std::align_val_t line{64};
void require(bool fine) {if (!fine) throw std::runtime_error("The hand model has an unknown part.");}
int rounded(int count,int to) {return (count+to-1)/to*to;}
}
void Net::Free::operator()(float *p) const {::operator delete[](p,line);}
Net::Room Net::room(size_t count) {return Room(static_cast<float *>(::operator new[](std::max<size_t>(count,1)*sizeof(float),line)));}
Net::Net(const Model &model,const Kernels &with) : kernel(with) {
    require(!model.values.empty() && model.values.size()==model.steps.size()+1 && !model.results.empty());
    for (const auto &shape:model.values) {
        Value v;v.height=shape.height;v.width=shape.width;v.channels=shape.channels;
        require(v.height>0 && v.width>0 && v.channels>0 && v.size()<1u<<24);
        values.push_back(v);
    }
    require(values.front().height==values.front().width && values.front().channels==3);
    size_t packed=0,work=0;
    for (size_t i=0;i<model.steps.size();++i) {
        const auto &plan=model.steps[i];
        Step s;
        s.kind=plan.kind;s.act=plan.act;s.kernel=plan.kernel;s.stride=plan.stride;s.top=plan.top;s.left=plan.left;
        s.a=plan.a;s.b=plan.b;s.out=plan.out;
        // Each step makes the next value from earlier ones.
        require(s.out==int(i)+1 && s.a>=0 && s.b>=0 && s.a<s.out && s.b<s.out);
        const auto &from=values[s.a],&to=values[s.out];
        const int k=s.kernel,n=s.stride;
        require(k>=1 && k<=largestKernel && n>=1 && n<=2 && s.top>=0 && s.top<k && s.left>=0 && s.left<k);
        switch (s.kind) {
        case Kind::Conv: case Kind::Depthwise:
            require(to.height==(from.height+n-1)/n && to.width==(from.width+n-1)/n);
            s.weights=packed;
            if (s.kind==Kind::Conv) {
                packed+=size_t(rounded(to.channels,panelFor(to.channels)))*(k*k*from.channels+1);
                work=std::max(work,size_t(kernel.rows)*k*k*from.channels);
            } else {
                require(to.channels==from.channels && to.channels%8==0 && (k==3 || k==5));
                packed+=size_t(to.channels)*(k*k+1);
                work=std::max(work,size_t(k+1)*(from.width+2*k)*from.channels);
            }
            break;
        case Kind::Prelu: s.weights=packed;packed+=to.channels;require(to.channels%8==0);[[fallthrough]];
        case Kind::Add:
            for (const int v:{s.a,s.kind==Kind::Add?s.b:s.a}) require(values[v].height==to.height && values[v].width==to.width && values[v].channels==to.channels);
            break;
        case Kind::Pool: require(from.height==2*to.height && from.width==2*to.width && from.channels==to.channels);break;
        case Kind::Pad: require(from.height==to.height && from.width==to.width && from.channels<=to.channels);break;
        case Kind::Resize: require(2*from.height==to.height && 2*from.width==to.width && from.channels==to.channels);
            work=std::max(work,size_t(from.width)*from.channels);break;
        case Kind::Mean: require(to.height==1 && to.width==1 && from.channels==to.channels);
        }
        packed=(packed+15)/16*16;
        steps.push_back(s);
    }
    results=model.results;
    for (const int r:results) require(r>=0 && r<int(values.size()));
    weights=room(packed);piece=(work+15)/16*16;scratch=room(piece*Helpers::most);
    // Weights go where the loops want them, as full numbers.
    for (size_t i=0;i<steps.size();++i) {
        const auto &s=steps[i];
        const auto &plan=model.steps[i];
        auto *to=weights.get()+s.weights;
        const int channels=values[s.out].channels;
        if (s.kind==Kind::Prelu) {
            require(int(plan.weights.size())==channels);
            for (int c=0;c<channels;++c) to[c]=plan.weights.at(size_t(c));
        }
        if (s.kind!=Kind::Conv && s.kind!=Kind::Depthwise) continue;
        const bool deep=s.kind==Kind::Depthwise;
        const int depth=s.kernel*s.kernel*(deep?1:values[s.a].channels);
        require(int(plan.bias.size())==channels && plan.weights.size()==size_t(channels)*depth);
        for (int done=0;done<channels;) {
            const int size=deep?nextBlock(channels-done,kernel.block):panelFor(channels);
            for (int c=0;c<size;++c) {
                const int o=done+c;
                const bool real=o<channels;
                to[c]=real?plan.bias.at(size_t(o)):0;
                for (int k=0;k<depth;++k) to[size_t(k+1)*size+c]=real?plan.weights.at(deep?size_t(k)*channels+o:size_t(o)*depth+k):0;
            }
            to+=size_t(size)*(depth+1);done+=size;
        }
    }
    place();
    for (auto &s:steps) {share(s);parts.push_back((s.rows+s.each-1)/s.each);}
}
int Net::panelFor(int channels) const {return kernel.panel?kernel.panel:channels;}
void Net::place() {
    std::vector<int> last(values.size(),0);
    for (size_t i=0;i<steps.size();++i) {
        last[steps[i].a]=int(i);
        if (steps[i].kind==Kind::Add) last[steps[i].b]=int(i);
    }
    for (const int r:results) last[r]=int(steps.size());
    last.front()=int(steps.size()); // Written from outside at any time.
    std::vector<size_t> sizes;
    std::vector<int> unused;
    const auto find=[&](size_t size) {
        // The smallest that is large enough, or the largest, which then grows.
        int best=-1;
        for (int i=0;i<int(unused.size());++i) {
            const auto here=sizes[unused[i]],there=best<0?0:sizes[unused[best]];
            if (best<0 || (there<size?here>there:here>=size && here<there)) best=i;
        }
        if (best<0) {sizes.push_back(size);return int(sizes.size())-1;}
        const int store=unused[best];
        unused.erase(unused.begin()+best);sizes[store]=std::max(sizes[store],size);
        return store;
    };
    values.front().store=find(values.front().size());
    for (size_t i=0;i<steps.size();++i) {
        const auto &s=steps[i];
        auto &out=values[s.out];
        const bool alone=(s.kind==Kind::Add || s.kind==Kind::Prelu) && last[s.a]==int(i);
        out.store=alone?values[s.a].store:find(out.size());
        if (!alone && last[s.a]==int(i)) unused.push_back(values[s.a].store);
        if (s.kind==Kind::Add && s.b!=s.a && last[s.b]==int(i)) unused.push_back(values[s.b].store);
    }
    for (const auto size:sizes) stores.push_back(room(size));
    for (auto &v:values) v.data=stores[v.store].get();
}
std::span<const float> Net::output(int i) const {
    const auto &v=values[results.at(i)];
    return {v.data,v.size()};
}
// Parts are large enough that handing them out costs little.
void Net::share(Step &s) const {
    const auto &from=values[s.a],&to=values[s.out];
    const double size=double(to.size());
    double work=size*.5; // In multiplications.
    int round=1;
    s.rows=to.height;
    switch (s.kind) {
    case Kind::Conv:
        s.rows=to.height*to.width;round=kernel.rows;
        // The matrix unit of a Mac is one for all processors.
        work=size*s.kernel*s.kernel*from.channels*(kernel.panel || s.kernel>1?1:0);
        break;
    case Kind::Depthwise: work=size*s.kernel*s.kernel*2;break;
    case Kind::Mean: s.rows=1;break;
    default: break;
    }
    const int pieces=std::clamp(int(work/600e3),1,2*Helpers::most);
    s.each=std::max(1,rounded((s.rows+pieces-1)/pieces,round));
}
void Net::run(Helpers *helpers) {
    const auto work=[this](int step,int index,int thread) {
        const auto &s=steps[size_t(step)];
        part(s,index*s.each,std::min(s.rows,(index+1)*s.each),scratch.get()+size_t(thread)*piece);
    };
    if (helpers) return helpers->run(parts,work);
    for (int s=0;s<int(steps.size());++s) for (int p=0;p<parts[s];++p) work(s,p,0);
}
void Net::part(const Step &s,int first,int until,float *room) {
    const auto &from=values[s.a];
    auto &to=values[s.out];
    const size_t row=size_t(to.width)*to.channels,at=size_t(first)*row;
    const int count=(until-first)*to.width;
    switch (s.kind) {
    case Kind::Conv: return convolve(s,first,until,room);
    case Kind::Depthwise: return blur(s,first,until,room);
    case Kind::Add: return kernel.add(from.data+at,values[s.b].data+at,to.data+at,count*to.channels);
    case Kind::Prelu: return kernel.bend(from.data+at,weights.get()+s.weights,to.data+at,count,to.channels);
    case Kind::Pool: return pool(s,first,until);
    case Kind::Pad:
        for (int i=first*to.width;i<until*to.width;++i) {
            auto *out=to.data+size_t(i)*to.channels;
            std::copy_n(from.data+size_t(i)*from.channels,from.channels,out);
            std::fill(out+from.channels,out+to.channels,0.f);
        }
        return;
    case Kind::Resize: return resize(s,first,until,room);
    case Kind::Mean: return mean(s);
    }
}
void Net::convolve(const Step &s,int first,int until,float *room) {
    const auto &from=values[s.a];
    auto &to=values[s.out];
    const int k=s.kernel,channels=from.channels,depth=k*k*channels;
    constexpr float endless=std::numeric_limits<float>::infinity();
    const float low=s.act==Act::Relu6?0:-endless,high=s.act==Act::Relu6?6:endless;
    const float *in[mostRows];
    float *out[mostRows];
    for (int at=first;at<until;at+=kernel.rows) {
        const int rows=std::min(kernel.rows,until-at);
        for (int r=0;r<rows;++r) {
            out[r]=to.data+size_t(at+r)*to.channels;
            if (k==1) {in[r]=from.data+size_t(at+r)*channels;continue;}
            // The pixels around it in one piece, with nothing beyond the edges.
            auto *patch=room+size_t(r)*depth;
            in[r]=patch;
            const int x=(at+r)%to.width*s.stride-s.left,y=(at+r)/to.width*s.stride-s.top;
            const int begin=std::max(0,-x),end=std::min(k,from.width-x);
            for (int row=0;row<k;++row,patch+=k*channels) {
                if (y+row<0 || y+row>=from.height || begin>=end) {std::fill_n(patch,k*channels,0.f);continue;}
                std::fill_n(patch,begin*channels,0.f);
                std::copy_n(from.data+(size_t(y+row)*from.width+x+begin)*channels,(end-begin)*channels,patch+begin*channels);
                std::fill_n(patch+end*channels,(k-end)*channels,0.f);
            }
        }
        kernel.mix(in,rows,depth,weights.get()+s.weights,out,to.channels,low,high);
    }
    if (s.act==Act::Sigmoid) for (size_t i=0;i<to.size();++i) to.data[i]=1/(1+std::exp(-to.data[i])); // One pixel, so one part.
}
void Net::blur(const Step &s,int begin,int until,float *room) {
    const auto &from=values[s.a];
    auto &to=values[s.out];
    // The rows it needs at the moment, with empty pixels beyond both ends, and an empty row.
    const int k=s.kernel;
    const size_t wide=size_t(from.width+2*k)*from.channels;
    const auto row=[&](int i){return room+i*wide;};
    std::fill_n(room,(k+1)*wide,0.f);
    constexpr float endless=std::numeric_limits<float>::infinity();
    const float low=s.act==Act::Relu6?0:-endless,high=s.act==Act::Relu6?6:endless;
    const float *in[largestKernel];
    int ready=std::max(0,begin*s.stride-s.top);
    for (int y=begin;y<until;++y) {
        const int first=y*s.stride-s.top;
        for (;ready<std::min(first+k,from.height);++ready)
            std::copy_n(from.data+size_t(ready)*from.width*from.channels,size_t(from.width)*from.channels,row(ready%k)+size_t(k)*from.channels);
        for (int i=0;i<k;++i) in[i]=row(first+i<0 || first+i>=from.height?k:(first+i)%k)+size_t(k-s.left)*from.channels;
        kernel.blur(in,k,s.stride,to.width,to.channels,weights.get()+s.weights,to.data+size_t(y)*to.width*to.channels,low,high);
    }
}
void Net::pool(const Step &s,int first,int until) {
    const auto &from=values[s.a];
    auto &to=values[s.out];
    const int c=from.channels;
    const size_t below=size_t(from.width)*c;
    for (int y=first;y<until;++y) for (int x=0;x<to.width;++x) {
        const auto *p=from.data+size_t(2*y)*below+size_t(2*x)*c;
        auto *out=to.data+(size_t(y)*to.width+x)*c;
        for (int i=0;i<c;++i) out[i]=std::max(std::max(p[i],p[i+c]),std::max(p[i+below],p[i+below+c]));
    }
}
void Net::resize(const Step &s,int first,int until,float *mixed) {
    // Twice as large. New pixels lie a quarter pixel from an old one.
    const auto &from=values[s.a];
    auto &to=values[s.out];
    const int c=from.channels;
    const size_t wide=size_t(from.width)*c;
    for (int y=first;y<until;++y) {
        const int near=y/2,far=std::clamp(y&1?near+1:near-1,0,from.height-1);
        const auto *a=from.data+near*wide,*b=from.data+far*wide;
        for (size_t i=0;i<wide;++i) mixed[i]=.75f*a[i]+.25f*b[i];
        for (int x=0;x<to.width;++x) {
            const int here=x/2,there=std::clamp(x&1?here+1:here-1,0,from.width-1);
            const auto *p=mixed+size_t(here)*c,*q=mixed+size_t(there)*c;
            auto *out=to.data+(size_t(y)*to.width+x)*c;
            for (int i=0;i<c;++i) out[i]=.75f*p[i]+.25f*q[i];
        }
    }
}
void Net::mean(const Step &s) {
    const auto &from=values[s.a];
    auto &to=values[s.out];
    const int count=from.height*from.width;
    std::fill_n(to.data,to.channels,0.f);
    for (int i=0;i<count;++i) for (int c=0;c<to.channels;++c) to.data[c]+=from.data[size_t(i)*to.channels+c];
    for (int c=0;c<to.channels;++c) to.data[c]/=float(count);
}
}
