#include "model.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace hand {
namespace {
using Bytes=std::span<const std::uint8_t>;
void require(bool fine) {if (!fine) throw std::runtime_error("The hand model is damaged or has an unknown part.");}
template<class T> T at(Bytes data,size_t place) {
    require(place<=data.size() && data.size()-place>=sizeof(T));
    T v;std::memcpy(&v,data.data()+place,sizeof v);
    return v;
}
// A table of a FlatBuffer file, whose fields go by number.
class Table {
public:
    Table(Bytes file,size_t place) : file(file),start(place),fields(size_t(std::int64_t(place)-at<std::int32_t>(file,place))),
        count((at<std::uint16_t>(file,fields)-4)/2) {}
    template<class T> T number(int field) const {const auto p=place(field);return p?at<T>(file,p):T{};}
    bool has(int field) const {return place(field);}
    Table table(int field) const {const auto p=place(field);require(p);return {file,p+at<std::uint32_t>(file,p)};}
    template<class T> std::vector<T> numbers(int field) const {
        const auto [from,size]=list(field);
        require(size<=file.size()/sizeof(T));
        std::vector<T> v(size);
        for (size_t i=0;i<size;++i) v[i]=at<T>(file,from+i*sizeof(T));
        return v;
    }
    std::vector<Table> tables(int field) const {
        const auto [from,size]=list(field);
        require(size<=file.size()/4);
        std::vector<Table> v;
        for (size_t i=0;i<size;++i) {const auto p=from+i*4;v.emplace_back(file,p+at<std::uint32_t>(file,p));}
        return v;
    }
    Bytes bytes(int field) const {
        const auto [from,size]=list(field);
        require(from<=file.size() && file.size()-from>=size);
        return file.subspan(from,size);
    }
private:
    size_t place(int field) const {
        const auto offset=field<count?at<std::uint16_t>(file,fields+4+2*size_t(field)):0;
        return offset?start+offset:0;
    }
    std::pair<size_t,size_t> list(int field) const {
        const auto p=place(field);
        if (!p) return {0,0};
        const auto from=p+at<std::uint32_t>(file,p);
        return {from+4,at<std::uint32_t>(file,from)};
    }
    Bytes file;
    size_t start,fields;
    int count;
};
// TensorFlow's own numbers for the steps, and for the kinds of numbers.
enum Op { Add=0, Join=2, Conv=3, Depthwise=4, Widen=6, Full=9, Logistic=14, Pool=17, Reshape=22, Resize=23, Pad=34, Mean=40, Prelu=54 };
enum Number { Float=0, Half=1 };
// How many rows or columns TensorFlow adds before the first one.
int before(int size,int kernel,int stride) {return std::max(((size+stride-1)/stride-1)*stride+kernel-size,0)/2;}
}
float Model::Numbers::at(size_t i) const {
    if (!half) return hand::at<float>(data,i*4);
    const std::uint32_t h=hand::at<std::uint16_t>(data,i*2),sign=(h&0x8000)<<16,rest=h&0x7fff;
    // Very small numbers have no leading one of their own.
    if (rest<0x400) return std::bit_cast<float>(sign|std::bit_cast<std::uint32_t>(float(rest)*0x1p-24f));
    return std::bit_cast<float>(sign|((rest<<13)+(rest<0x7c00?112u<<23:224u<<23)));
}
std::vector<Bytes> Model::parts(Bytes archive) {
    // The list of files is at the end. Nothing in this archive is compressed,
    // so that programs can use the models where they are.
    std::vector<Bytes> found(2);
    size_t end=archive.size()<22?0:archive.size()-22;
    while (end>0 && at<std::uint32_t>(archive,end)!=0x06054b50) --end;
    require(end>0);
    size_t p=at<std::uint32_t>(archive,end+16);
    for (int count=at<std::uint16_t>(archive,end+10);count>0;--count) {
        require(at<std::uint32_t>(archive,p)==0x02014b50);
        const size_t size=at<std::uint32_t>(archive,p+24),name=at<std::uint16_t>(archive,p+28),start=at<std::uint32_t>(archive,p+42);
        require(!at<std::uint16_t>(archive,p+10) && archive.size()-p>=46+name && at<std::uint32_t>(archive,start)==0x04034b50);
        const size_t from=start+30+at<std::uint16_t>(archive,start+26)+at<std::uint16_t>(archive,start+28);
        require(from<=archive.size() && archive.size()-from>=size);
        const std::string_view called(reinterpret_cast<const char *>(archive.data()+p+46),name);
        if (called=="hand_detector.tflite") found[0]=archive.subspan(from,size);
        if (called=="hand_landmarks_detector.tflite") found[1]=archive.subspan(from,size);
        p+=46+name+at<std::uint16_t>(archive,p+30)+at<std::uint16_t>(archive,p+32);
    }
    require(!found[0].empty() && !found[1].empty());
    return found;
}
Model Model::read(Bytes file) {
    const Table root(file,at<std::uint32_t>(file,0));
    std::vector<int> ops;
    for (const auto &c:root.tables(1)) ops.push_back(std::max<int>(c.number<std::int8_t>(0),c.number<std::int32_t>(3)));
    const auto graphs=root.tables(2);
    require(!graphs.empty());
    const auto &graph=graphs.front();
    const auto tensors=graph.tables(0),list=graph.tables(3),buffers=root.tables(4);
    const auto first=graph.numbers<std::int32_t>(1),last=graph.numbers<std::int32_t>(2);
    require(first.size()==1 && !last.empty());
    const auto tensor=[&](int t) -> const Table & {require(t>=0 && t<int(tensors.size()));return tensors[size_t(t)];};
    const auto shape=[&](int t){return tensor(t).numbers<std::int32_t>(0);};
    const auto op=[&](const Table &step){const auto i=step.number<std::uint32_t>(0);require(i<ops.size());return ops[i];};
    // Weights are half floats, with a step for each that would turn them into floats.
    std::vector<int> source(tensors.size());
    for (size_t i=0;i<source.size();++i) source[i]=int(i);
    for (const auto &step:list) if (op(step)==Widen) {
        const auto in=step.numbers<std::int32_t>(1),out=step.numbers<std::int32_t>(2);
        require(in.size()==1 && out.size()==1);
        tensor(in[0]);tensor(out[0]);source[size_t(out[0])]=in[0];
    }
    const auto constant=[&](int t) {
        const auto &from=tensor(source[size_t(t)]);
        const auto kind=from.number<std::int8_t>(1);
        const auto buffer=from.number<std::uint32_t>(2);
        require((kind==Half || kind==Float) && buffer<buffers.size());
        return Numbers{buffers[buffer].bytes(0),kind==Half};
    };
    Model model;
    std::vector<int> value(tensors.size(),-1);
    std::vector<std::vector<int>> stands(tensors.size()); // What a list or another shape of values stands for.
    const auto known=[&](int t){tensor(t);require(value[size_t(t)]>=0);return value[size_t(t)];};
    const auto add=[&](Kind kind,int out,int a) -> Step & {
        const auto s=shape(out);
        require((s.size()==2 || s.size()==4) && std::all_of(s.begin(),s.end(),[](int v){return v>0 && v<5000;}));
        Step step;step.kind=kind;step.a=known(a);step.out=int(model.values.size());
        value[size_t(out)]=step.out;
        model.values.push_back(s.size()==2?Shape{1,1,s[1]}:Shape{s[1],s[2],s[3]});
        model.steps.push_back(step);
        return model.steps.back();
    };
    const auto picture=shape(first[0]);
    require(picture.size()==4 && picture[1]>0 && picture[1]==picture[2] && picture[1]<=512 && picture[3]==3);
    model.values.push_back({picture[1],picture[2],3});value[size_t(first[0])]=0;
    for (const auto &step:list) {
        const int what=op(step);
        if (what==Widen) continue;
        const auto in=step.numbers<std::int32_t>(1),outs=step.numbers<std::int32_t>(2);
        require(!in.empty() && outs.size()==1);
        const int out=outs[0];
        const auto needs=[&](size_t count){require(in.size()==count);};
        switch (what) {
        case Conv: case Depthwise: {
            needs(3);
            const auto o=step.table(4);
            const bool deep=what==Depthwise;
            const auto w=shape(in[1]),from=shape(in[0]);
            const int stride=o.number<std::int32_t>(1),fused=o.number<std::int8_t>(deep?4:3);
            require(w.size()==4 && from.size()==4 && w[1]==w[2] && stride==o.number<std::int32_t>(2) && (stride==1 || stride==2));
            require((fused==0 || fused==3) && (!deep || o.number<std::int32_t>(3)==1) && (o.number<std::int8_t>(0)==0 || w[1]==1));
            auto &s=add(deep?Kind::Depthwise:Kind::Conv,out,in[0]);
            s.act=fused?Act::Relu6:Act::None;s.kernel=w[1];s.stride=stride;
            s.top=before(from[1],w[1],stride);s.left=before(from[2],w[1],stride);
            s.weights=constant(in[1]);s.bias=constant(in[2]);
            break;
        }
        case Full: {
            needs(3);
            auto &s=add(Kind::Conv,out,in[0]);
            require(step.table(4).number<std::int8_t>(0)==0);
            s.weights=constant(in[1]);s.bias=constant(in[2]);
            break;
        }
        case Logistic:
            needs(1);
            require(!model.steps.empty() && model.steps.back().kind==Kind::Conv && model.steps.back().out==known(in[0]));
            model.steps.back().act=Act::Sigmoid;tensor(out);value[size_t(out)]=known(in[0]);
            break;
        case Add: {
            needs(2);
            require(!step.has(4) || step.table(4).number<std::int8_t>(0)==0);
            const int b=known(in[1]);
            add(Kind::Add,out,in[0]).b=b;
            break;
        }
        case Prelu: needs(2);add(Kind::Prelu,out,in[0]).weights=constant(in[1]);break;
        case Pool: {
            needs(1);
            const auto o=step.table(4);
            for (const int field:{1,2,3,4}) require(o.number<std::int32_t>(field)==2);
            auto &s=add(Kind::Pool,out,in[0]);
            s.kernel=s.stride=2;
            break;
        }
        // Net checks that only channels are added at the end, that the size
        // doubles, and that the mean is one pixel, from the shapes.
        case Pad: needs(2);add(Kind::Pad,out,in[0]);break;
        case Resize:
            needs(2);
            require(step.table(4).number<std::uint8_t>(3) && !step.table(4).number<std::uint8_t>(2));
            add(Kind::Resize,out,in[0]);
            break;
        case Mean: needs(2);add(Kind::Mean,out,in[0]);break;
        case Reshape:
            tensor(in[0]);tensor(out);
            stands[size_t(out)]=stands[size_t(in[0])].empty()?std::vector{known(in[0])}:stands[size_t(in[0])];
            break;
        case Join:
            tensor(out);
            for (const int t:in) {
                tensor(t);
                const auto &part=stands[size_t(t)];
                require(!part.empty() && stands[size_t(out)].size()<16);
                stands[size_t(out)].insert(stands[size_t(out)].end(),part.begin(),part.end());
            }
            break;
        default: require(false);
        }
    }
    for (const int t:last) {
        tensor(t);
        const auto &part=stands[size_t(t)];
        if (part.empty()) model.results.push_back(known(t));
        else model.results.insert(model.results.end(),part.begin(),part.end());
    }
    return model;
}
}
