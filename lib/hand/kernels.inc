// Included after V, a few numbers that are worked on together, and its
// operations. Everything stays local to the file, so that code for newer
// processors cannot end up in a function that others call as well. Variables
// have names instead of numbers because not every compiler keeps an array of
// them in registers.
namespace hand {
namespace {
#define HAND_ROWS(DO) DO(0) DO(1) DO(2) DO(3) DO(4) DO(5)
#define HAND_LANES(DO) DO(0) DO(1) DO(2) DO(3)
template<int rows> void mixRows(const float *const *in,int depth,const float *w,float *const *out,V low,V high) {
    V first=load(w),second=load(w+V::size),third=first,fourth=first;
    if constexpr (lanes>2) {third=load(w+2*V::size);fourth=load(w+3*V::size);}
    w+=lanes*V::size;
#define HAND_DO(r) V a##r=first,b##r=second,c##r=third,d##r=fourth;
    HAND_ROWS(HAND_DO)
#undef HAND_DO
    for (int k=0;k<depth;++k,w+=lanes*V::size) {
        first=load(w);second=load(w+V::size);
        if constexpr (lanes>2) {third=load(w+2*V::size);fourth=load(w+3*V::size);}
#define HAND_DO(r) if constexpr (rows>r) { \
            const V x=all(in[r][k]); \
            a##r=sum(a##r,x,first);b##r=sum(b##r,x,second); \
            if constexpr (lanes>2) {c##r=sum(c##r,x,third);d##r=sum(d##r,x,fourth);} \
        }
        HAND_ROWS(HAND_DO)
#undef HAND_DO
    }
#define HAND_DO(r) if constexpr (rows>r) { \
        store(out[r],within(a##r,low,high));store(out[r]+V::size,within(b##r,low,high)); \
        if constexpr (lanes>2) {store(out[r]+2*V::size,within(c##r,low,high));store(out[r]+3*V::size,within(d##r,low,high));} \
    }
    HAND_ROWS(HAND_DO)
#undef HAND_DO
}
void mix(const float *const *in,int rows,int depth,const float *weights,float *const *out,int channels,float low,float high) {
    constexpr int panel=lanes*V::size;
    const V least=all(low),most=all(high);
    float *to[rowsAtOnce];
    alignas(64) float rest[rowsAtOnce*panel];
    for (int done=0;done<channels;done+=panel,weights+=panel*(depth+1)) {
        const bool whole=channels-done>=panel;
        for (int r=0;r<rows;++r) to[r]=whole?out[r]+done:rest+r*panel;
        switch (rows) {
        case 1: mixRows<1>(in,depth,weights,to,least,most);break;
        case 2: mixRows<2>(in,depth,weights,to,least,most);break;
        case 3: mixRows<3>(in,depth,weights,to,least,most);break;
        case 4: mixRows<4>(in,depth,weights,to,least,most);break;
        case 5: if constexpr (rowsAtOnce>4) mixRows<5>(in,depth,weights,to,least,most);break;
        default: if constexpr (rowsAtOnce>5) mixRows<6>(in,depth,weights,to,least,most);break;
        }
        if (!whole) for (int r=0;r<rows;++r) for (int c=done;c<channels;++c) out[r][c]=to[r][c-done];
    }
}
// Four pixels beside each other, so that one weight serves all of them.
template<int pixels,int kernel,int count> void blurFew(const float *const *in,int stride,int channels,const float *w,float *out,V low,V high) {
    constexpr int size=count*V::size;
#define HAND_DO(i) V a##i=low,b##i=low,c##i=low,d##i=low;if constexpr (count>i) a##i=b##i=c##i=d##i=load(w+i*V::size);
    HAND_LANES(HAND_DO)
#undef HAND_DO
    w+=size;
    const int next=stride*channels;
    for (int row=0;row<kernel;++row) {
        const float *p=in[row];
        for (int column=0;column<kernel;++column,p+=channels,w+=size) {
#define HAND_DO(i) if constexpr (count>i) { \
                const V k=load(w+i*V::size); \
                a##i=sum(a##i,k,load(p+i*V::size)); \
                if constexpr (pixels>1) { \
                    b##i=sum(b##i,k,load(p+next+i*V::size)); \
                    c##i=sum(c##i,k,load(p+2*next+i*V::size)); \
                    d##i=sum(d##i,k,load(p+3*next+i*V::size)); \
                } \
            }
            HAND_LANES(HAND_DO)
#undef HAND_DO
        }
    }
#define HAND_DO(i) if constexpr (count>i) { \
        store(out+i*V::size,within(a##i,low,high)); \
        if constexpr (pixels>1) { \
            store(out+channels+i*V::size,within(b##i,low,high)); \
            store(out+2*channels+i*V::size,within(c##i,low,high)); \
            store(out+3*channels+i*V::size,within(d##i,low,high)); \
        } \
    }
    HAND_LANES(HAND_DO)
#undef HAND_DO
}
template<int kernel,int count> void blurBlock(const float *const *in,int stride,int width,int channels,const float *weights,float *out,V low,V high) {
    const float *from[kernel];
    for (int i=0;i<kernel;++i) from[i]=in[i];
    const int next=stride*channels;
    int x=0;
    for (;x+4<=width;x+=4,out+=4*channels) {
        blurFew<4,kernel,count>(from,stride,channels,weights,out,low,high);
        for (int i=0;i<kernel;++i) from[i]+=4*next;
    }
    for (;x<width;++x,out+=channels) {
        blurFew<1,kernel,count>(from,stride,channels,weights,out,low,high);
        for (int i=0;i<kernel;++i) from[i]+=next;
    }
}
void blur(const float *const *in,int kernel,int stride,int width,int channels,const float *weights,float *out,float low,float high) {
    const V least=all(low),most=all(high);
    const float *from[maxKernel];
    for (int i=0;i<kernel;++i) from[i]=in[i];
    for (int left=channels;left>0;) {
        const int size=nextBlock(left,blurLanes*V::size);
        if (kernel==3) {
            if (size==blurLanes*V::size) blurBlock<3,blurLanes>(from,stride,width,channels,weights,out,least,most);
            else blurBlock<3,8/V::size>(from,stride,width,channels,weights,out,least,most);
        } else {
            if (size==blurLanes*V::size) blurBlock<5,blurLanes>(from,stride,width,channels,weights,out,least,most);
            else blurBlock<5,8/V::size>(from,stride,width,channels,weights,out,least,most);
        }
        for (int i=0;i<kernel;++i) from[i]+=size;
        out+=size;left-=size;weights+=size*(kernel*kernel+1);
    }
}
void addAll(const float *a,const float *b,float *out,int count) {
    int i=0;
    for (;i+V::size<=count;i+=V::size) store(out+i,plus(load(a+i),load(b+i)));
    for (;i<count;++i) out[i]=a[i]+b[i];
}
void bend(const float *in,const float *slopes,float *out,int pixels,int channels) {
    const V zero=all(0);
    for (int p=0;p<pixels;++p,in+=channels,out+=channels)
        for (int c=0;c<channels;c+=V::size) {
            const V x=load(in+c);
            store(out+c,sum(most(x,zero),least(x,zero),load(slopes+c)));
        }
}
#undef HAND_ROWS
#undef HAND_LANES
}
}
