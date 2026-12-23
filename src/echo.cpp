#include "echo.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <vector>

// A multidelay block frequency-domain adaptive filter (MDF, as in Speex) in
// two copies. The main copy cleans the microphone. It is a Kalman filter in
// each bin, so it knows how unsure it still is: it learns fast where it is
// unsure and slowly where the error is talk at this end. The shadow copy
// learns at a fixed high rate and hands over when it clearly cancels more,
// as after the laptop moved. A delay search over half a second places both
// where the echo is, and a phase-locked resampler follows sound cards whose
// clocks drift apart. A spectral suppressor removes the echo the main filter
// is still unsure of and fills what it removed with noise like the room's.
namespace flux {
namespace {
constexpr int N=512;               // One block, about 10.7 ms. Radix 2 needs a power of two.
constexpr int L=2*N;               // Overlap-save and the suppressor both look at two blocks.
constexpr int K=N+1;               // Bins of a real transform of L samples.
constexpr int lags=50;             // The delay search spans 533 ms.
constexpr int firstBin=6,binStep=2,searchBins=80; // 280 Hz to 7.7 kHz for the delay search.
constexpr int farCapacity=EchoCanceller::rate+N;
constexpr int maxDebt=EchoCanceller::rate/10; // A longer far-end gap is silence, not lateness.
constexpr float farFloor=900;      // Far-end blocks below -60 dBFS teach nothing.
constexpr float shadowRate=.5f,searchRate=.3f; // Normalized steps of the fast copies.
constexpr float regular=1e6f;      // Keeps steps finite where the far end has no energy.
constexpr float gateShare=1e-4f;   // Bins 40 dB below the loudest teach the fast copies nothing.
constexpr float initialUncertainty=.3f; // As unsure as a loud echo path is strong, per partition.
constexpr float processNoise=3e-3f;   // How fast certainty fades, per block, relative to what is known.
constexpr float residualShare=3;   // Weight of the main filter's uncertainty in the suppressor.
constexpr int bandCount=16;        // Bands for checking the filter, from 47 Hz to 24 kHz.
constexpr int bandEdge[bandCount+1]={1,4,8,12,16,24,32,48,64,96,128,160,192,256,320,400,K};
constexpr int driftSpan=94,driftBins=85; // Measure the drift every second, up to 4 kHz.
constexpr double pi=std::numbers::pi;
constexpr float unknown=std::numeric_limits<float>::max();

// A real transform of L samples, computed as a complex one of N points.
class Transform {
public:
    Transform() {
        for (int i=0;i<N;++i) {
            int r=0;
            for (int b=1,v=i;b<N;b<<=1,v>>=1) r=(r<<1)|(v&1);
            reversed[i]=r;
        }
        int at=0;
        for (int size=2;size<=N;size*=2) for (int k=0;k<size/2;++k,++at) {
            tr[at]=float(std::cos(2*pi*k/size));ti[at]=float(-std::sin(2*pi*k/size));
        }
        for (int k=0;k<=N;++k) {wr[k]=float(std::cos(pi*k/N));wi[k]=float(-std::sin(pi*k/N));}
    }
    // L samples to K bins. Not normalized.
    void forward(const float *x,float *re,float *im) {
        std::memcpy(z,x,sizeof z);
        fft(z);
        re[0]=z[0]+z[1];im[0]=0;re[N]=z[0]-z[1];im[N]=0;
        for (int k=1;k<N;++k) {
            // Split the half-length transform into its even and odd samples.
            const float zr=z[2*k],zi=z[2*k+1],cr=z[2*(N-k)],ci=-z[2*(N-k)+1];
            const float er=(zr+cr)*.5f,ei=(zi+ci)*.5f,orr=(zi-ci)*.5f,oi=(cr-zr)*.5f;
            re[k]=er+orr*wr[k]-oi*wi[k];im[k]=ei+orr*wi[k]+oi*wr[k];
        }
    }
    // K bins back to L samples, exactly undoing forward().
    void inverse(const float *re,const float *im,float *x) {
        for (int k=0;k<N;++k) {
            const float ar=re[k],ai=im[k],br=re[N-k],bi=-im[N-k];
            const float er=(ar+br)*.5f,ei=(ai+bi)*.5f,dr=(ar-br)*.5f,di=(ai-bi)*.5f;
            const float orr=dr*wr[k]+di*wi[k],oi=di*wr[k]-dr*wi[k];
            // Conjugated, so that the forward transform computes the inverse.
            x[2*k]=er-oi;x[2*k+1]=-(ei+orr);
        }
        fft(x);
        constexpr float scale=1.f/N;
        for (int i=0;i<N;++i) {x[2*i]*=scale;x[2*i+1]*=-scale;}
    }
private:
    void fft(float *v) const {
        for (int i=0;i<N;++i) if (reversed[i]>i) {
            std::swap(v[2*i],v[2*reversed[i]]);std::swap(v[2*i+1],v[2*reversed[i]+1]);
        }
        const float *cs=tr,*sn=ti;
        for (int half=1;half<N;half*=2,cs+=half/2,sn+=half/2) {
            for (int start=0;start<N;start+=2*half) for (int k=0;k<half;++k) {
                float *a=v+2*(start+k),*b=a+2*half;
                const float c=cs[k],s=sn[k];
                const float br=b[0]*c-b[1]*s,bi=b[0]*s+b[1]*c;
                b[0]=a[0]-br;b[1]=a[1]-bi;a[0]+=br;a[1]+=bi;
            }
        }
    }
    int reversed[N];
    float tr[N],ti[N],wr[K],wi[K];
    alignas(64) float z[L];
};
void accumulate(float *__restrict yr,float *__restrict yi,const float *__restrict wr,const float *__restrict wi,
                const float *__restrict xr,const float *__restrict xi) {
    for (int k=0;k<K;++k) {yr[k]+=wr[k]*xr[k]-wi[k]*xi[k];yi[k]+=wr[k]*xi[k]+wi[k]*xr[k];}
}
void adapt(float *__restrict wr,float *__restrict wi,const float *__restrict xr,const float *__restrict xi,
           const float *__restrict er,const float *__restrict ei,const float *__restrict mu,float share) {
    for (int k=0;k<K;++k) {
        const float s=share*mu[k];
        wr[k]+=s*(xr[k]*er[k]+xi[k]*ei[k]);wi[k]+=s*(xr[k]*ei[k]-xi[k]*er[k]);
    }
}
// What one filter knows: its spectra per partition, how much of each step
// goes to each partition, and which partition is strongest.
struct Filter {
    std::vector<float> re,im,share;
    int strongest=0;
    explicit Filter(int partitions) : re(std::size_t(partitions)*K),im(std::size_t(partitions)*K),share(std::size_t(partitions)) {}
    void take(const Filter &o) {std::copy(o.re.begin(),o.re.end(),re.begin());std::copy(o.im.begin(),o.im.end(),im.begin());}
    void clear() {std::fill(re.begin(),re.end(),0.f);std::fill(im.begin(),im.end(),0.f);strongest=0;}
};
}
struct EchoCanceller::State {
    explicit State(int tailMs)
        : M(std::clamp((tailMs*rate/1000+N-1)/N,2,(500*rate/1000+N-1)/N)),R(lags+M+1),
          far(farCapacity),energy(std::size_t(R)),xre(std::size_t(R)*K),xim(std::size_t(R)*K),
          gre(std::size_t(searchBins)*lags),gim(std::size_t(searchBins)*lags),
          refRe(std::size_t(M)*K),refIm(std::size_t(M)*K),uncertain(std::size_t(M)*K),main(M),shadow(M),norms(std::size_t(M)) {
        for (int i=0;i<L;++i) window[i]=float(std::sqrt(.5-.5*std::cos(2*pi*i/L)));
        for (int i=0;i<N;++i) fade[i]=float(.5-.5*std::cos(pi*(i+.5)/N));
        clear();
    }
    void clear();
    void restart();
    void step();
    void search(bool active);
    void place(int start);
    double kept(int start) const;
    void respond(const Filter &f,float *y);
    void proportions(Filter &f);
    void normalize(const Filter &f,float *n) const;
    void learn(Filter &f,const float *er,const float *ei,const float *mu);
    void constrain(Filter &f,int m);
    float pull();
    void measureDrift(bool converged);
    float random() {seed=seed*1664525u+1013904223u;return float(std::int32_t(seed))*(1.f/2147483648.f);}

    const int M,R;                   // Filter partitions and far-end spectra kept.
    Transform fft;
    std::vector<float> far,energy,xre,xim,gre,gim,refRe,refIm,uncertain;
    Filter main,shadow;
    std::vector<float> norms;
    int farHead=0,farSize=0,debt=0,filled=0,outHead=0,outSize=0;
    float input[N],farHigh=0,farLast=0,nearHigh=0,nearLast=0;
    std::int16_t out[2*N];
    float lastFar[N],lastNear[N],lastOut[N],lastSent[N],lastEcho[N],ola[N],window[L],fade[N],tmp[L];
    float dre[K],dim[K],yre[K],yim[K],ere[K],eim[K],fre[K],fim[K],qre[K],qim[K],hre[K],him[K],pre[K],pim[K];
    float errorPower[K],echoPower[K],sentPower[K],mu[K],norm[K],missing[K];
    float smooth[K],low[K],lows[8][K],noise[K],residual[K],prior[K],searchPower[searchBins];
    bool suppress=true,gap=false,bypass=false;
    long long count=0;               // Blocks processed.
    int userDelay=0,found=-1,delay=0,candidate=-1,streak=0,lowCount=0,lowAt=0,screwed=0;
    std::uint32_t seed=1;
    double ratio=1,phase=0;          // Far-end samples per microphone sample, and where between two.
    float recent[4];                 // Far-end samples around the read position.
    double history[3]={0,0,0};       // The last measured slides, in samples per sample.
    int refAge=-1,measured=0;        // Blocks since refRe and refIm copied the main filter, or -1.
    float farPeak=0,gate=regular;    // The loudest far-end bin lately, and the least power that teaches.
    double mainError=0,shadowError=0,micEnergy=0;
    double bandCross[bandCount],bandError[bandCount],bandEcho[bandCount];
    double erleIn=0,erleOut=0,linearIn=0,linearOut=0,searchIn=0,searchOut=0,proven=0;
};

void EchoCanceller::State::restart() {
    main.clear();shadow.clear();
    std::fill(uncertain.begin(),uncertain.end(),initialUncertainty);
    std::fill_n(residual,K,0.f);
    for (auto *v:{bandCross,bandError,bandEcho}) std::fill_n(v,bandCount,0.);
    mainError=shadowError=micEnergy=proven=linearIn=linearOut=0;screwed=0;refAge=-1;
}
void EchoCanceller::State::clear() {
    restart();
    std::fill(xre.begin(),xre.end(),0.f);std::fill(xim.begin(),xim.end(),0.f);
    std::fill(gre.begin(),gre.end(),0.f);std::fill(gim.begin(),gim.end(),0.f);
    std::fill(energy.begin(),energy.end(),0.f);
    farHead=farSize=debt=filled=0;gap=bypass=false;
    // The pipeline starts one block of silence ahead, so that every call
    // can return as many samples as it brings.
    std::fill_n(out,2*N,std::int16_t(0));outHead=0;outSize=N;
    farHigh=farLast=nearHigh=nearLast=0;
    for (auto *v:{lastFar,lastNear,lastOut,lastSent,lastEcho,ola,input}) std::fill_n(v,N,0.f);
    for (auto *v:{smooth,noise,prior}) std::fill_n(v,K,0.f);
    std::fill_n(low,K,unknown);
    for (auto &row:lows) std::fill_n(row,K,unknown);
    std::fill_n(searchPower,searchBins,0.f);
    lowCount=lowAt=0;
    count=0;found=candidate=-1;streak=0;seed=1;
    delay=std::clamp(userDelay-1,0,lags-1);
    erleIn=erleOut=searchIn=searchOut=0;farPeak=0;gate=regular;
    // Read 64 samples behind what arrived, so that reading a little faster
    // never asks for a sample that is not there yet.
    ratio=1;phase=-64;std::fill_n(recent,4,0.f);
    std::fill_n(history,3,0.);measured=0;refAge=-1;
}
// How much of what the main filter learned stays inside its window when it
// starts at another block.
double EchoCanceller::State::kept(int start) const {
    const int shift=std::clamp(start,0,lags-1)-delay;
    double total=0,inside=0;
    for (int m=0;m<M;++m) {
        const double e=double(norms[std::size_t(m)])*norms[std::size_t(m)];
        total+=e;
        if (m-shift>=0 && m-shift<M) inside+=e;
    }
    return total>0?inside/total:1;
}
// Moves the window of both filters, keeping what they learned at each delay.
void EchoCanceller::State::place(int start) {
    start=std::clamp(start,0,lags-1);
    const int shift=start-delay;
    if (!shift) return;
    for (auto *v:{&main.re,&main.im,&shadow.re,&shadow.im,&uncertain}) {
        float *w=v->data();
        const float fresh=v==&uncertain?initialUncertainty:0.f;
        if (shift>0) for (int m=0;m<M;++m) {
            if (m+shift<M) std::memcpy(w+std::size_t(m)*K,w+std::size_t(m+shift)*K,K*sizeof(float));
            else std::fill_n(w+std::size_t(m)*K,K,fresh);
        } else for (int m=M-1;m>=0;--m) {
            if (m+shift>=0) std::memcpy(w+std::size_t(m)*K,w+std::size_t(m+shift)*K,K*sizeof(float));
            else std::fill_n(w+std::size_t(m)*K,K,fresh);
        }
    }
    delay=start;refAge=-1;
}
// Learns at every delay up to half a second at once how the far end sounds
// in the microphone, in a few bins and without the constraint of the main
// filters, which keeps it cheap. Where most echo energy arrives, the echo is.
void EchoCanceller::State::search(bool active) {
    const int depth=int(std::min<long long>(lags,count+1));
    double mic=0,miss=0;
    for (int j=0;j<searchBins;++j) {
        const int k=firstBin+j*binStep;
        float *gr=gre.data()+std::size_t(j)*lags,*gi=gim.data()+std::size_t(j)*lags;
        float yr=0,yi=0,p=0;
        for (int l=0;l<depth;++l) {
            const auto at=std::size_t((count-l)%R)*K+std::size_t(k);
            const float a=xre[at],b=xim[at];
            yr+=gr[l]*a-gi[l]*b;yi+=gr[l]*b+gi[l]*a;
            p+=a*a+b*b;
        }
        const float er=dre[k]-yr,ei=dim[k]-yi;
        mic+=double(dre[k])*dre[k]+double(dim[k])*dim[k];miss+=double(er)*er+double(ei)*ei;
        if (!active || p<gate*float(depth)) continue;
        searchPower[j]+=.05f*(p/float(depth)-searchPower[j]);
        const float g=searchRate/(p+regular);
        for (int l=0;l<depth;++l) {
            const auto at=std::size_t((count-l)%R)*K+std::size_t(k);
            const float a=xre[at],b=xim[at];
            gr[l]+=g*(a*er+b*ei);gi[l]+=g*(a*ei-b*er);
        }
    }
    if (!active) {streak=0;return;}
    searchIn+=.05*(mic-searchIn);searchOut+=.05*(miss-searchOut);
    float profile[lags];
    int best=0;
    float total=0;
    for (int l=0;l<lags;++l) {
        float e=0;
        for (int j=0;j<searchBins;++j) {
            const auto at=std::size_t(j)*lags+std::size_t(l);
            e+=(gre[at]*gre[at]+gim[at]*gim[at])*searchPower[j];
        }
        profile[l]=e;total+=e;
        if (e>profile[best]) best=l;
    }
    streak=std::abs(best-candidate)<=1?streak+1:0;
    candidate=best;
    // Only a clear and lasting peak, in a model that explains some of the microphone.
    if (streak<8 || profile[best]<.15f*total || searchIn<1.4*searchOut) return;
    int onset=best;
    while (onset>0 && best-onset<4 && profile[onset-1]>=.1f*profile[best]) --onset;
    const int start=std::max(0,onset-1);
    // A filter that cancelled well lately knows best where the echo is.
    // Talk at this end hides that, so only a search that explains the
    // microphone well, and clearly better than the filter, moves it.
    if (proven>10 && ((best>=delay && best<delay+M-2) || searchIn<4*searchOut || searchIn*linearOut<4*searchOut*linearIn))
        return;
    found=onset;
    place(start);
}
void EchoCanceller::State::respond(const Filter &f,float *y) {
    std::fill_n(yre,K,0.f);std::fill_n(yim,K,0.f);
    for (int m=0;m<M;++m) {
        const long long block=count-delay-m;
        if (block<0) break;
        const auto at=std::size_t(block%R)*K,w=std::size_t(m)*K;
        accumulate(yre,yim,f.re.data()+w,f.im.data()+w,xre.data()+at,xim.data()+at);
    }
    fft.inverse(yre,yim,tmp);
    std::memcpy(y,tmp+N,N*sizeof(float));
}
// Partitions that carry more of the echo learn faster (Speex's proportional step).
void EchoCanceller::State::proportions(Filter &f) {
    float top=1;
    for (int m=0;m<M;++m) {
        double n=0;
        const float *wr=f.re.data()+std::size_t(m)*K,*wi=f.im.data()+std::size_t(m)*K;
        for (int k=0;k<K;++k) n+=double(wr[k])*wr[k]+double(wi[k])*wi[k];
        norms[std::size_t(m)]=float(std::sqrt(n));
        if (norms[std::size_t(m)]>top) {top=norms[std::size_t(m)];f.strongest=m;}
    }
    float total=0;
    for (int m=0;m<M;++m) {f.share[std::size_t(m)]=norms[std::size_t(m)]+.1f*top;total+=f.share[std::size_t(m)];}
    for (auto &p:f.share) p*=.99f/total;
}
// The far-end power each bin of a filter sees, weighted as it learns.
void EchoCanceller::State::normalize(const Filter &f,float *n) const {
    std::fill_n(n,K,regular);
    for (int m=0;m<M;++m) {
        const long long block=count-delay-m;
        if (block<0) break;
        const auto at=std::size_t(block%R)*K;
        const float share=f.share[std::size_t(m)],*xr=xre.data()+at,*xi=xim.data()+at;
        for (int k=0;k<K;++k) n[k]+=share*(xr[k]*xr[k]+xi[k]*xi[k]);
    }
}
void EchoCanceller::State::learn(Filter &f,const float *er,const float *ei,const float *step) {
    for (int m=0;m<M;++m) {
        const long long block=count-delay-m;
        if (block<0) break;
        const auto at=std::size_t(block%R)*K,w=std::size_t(m)*K;
        adapt(f.re.data()+w,f.im.data()+w,xre.data()+at,xim.data()+at,er,ei,step,f.share[std::size_t(m)]);
    }
}
// Each partition stands for N taps. Learning in the frequency domain spreads
// into the other half of the transform. Clearing it keeps convolution linear.
void EchoCanceller::State::constrain(Filter &f,int m) {
    float *wr=f.re.data()+std::size_t(m)*K,*wi=f.im.data()+std::size_t(m)*K;
    fft.inverse(wr,wi,tmp);
    std::fill(tmp+N,tmp+L,0.f);
    fft.forward(tmp,wr,wi);
}
// The next far-end sample as it arrived.
float EchoCanceller::State::pull() {
    if (farSize) {
        const float v=far[std::size_t(farHead)];
        farHead=(farHead+1)%farCapacity;--farSize;gap=false;
        return v;
    }
    // A short underrun is lateness: drop as many samples when they come.
    // A long one is a pause in playback, which leaves the timing alone.
    if (!gap && ++debt>maxDebt) {debt=0;gap=true;}
    return 0;
}
// Sound cards whose clocks differ by 40 ppm slide the echo by two samples a
// second, faster than the filters follow in bins that speech leaves quiet
// for a while. A slide turns the main filter's phase in proportion to
// frequency while its magnitude stays. Compared with a copy from a second
// ago, in the bins that kept their magnitude, the phase gives the slide.
// Reading the far end slower or faster stops it.
void EchoCanceller::State::measureDrift(bool converged) {
    if (!converged) {refAge=-1;return;}
    if (refAge>=0 && ++refAge<driftSpan) return;
    if (refAge>0) {
        float top=0;
        for (int m=0;m<M;++m) top=std::max(top,norms[std::size_t(m)]);
        double fit=0,spread=0,used=0,all=0;
        for (int m=0;m<M;++m) {
            if (norms[std::size_t(m)]<.3f*top) continue;
            const auto at=std::size_t(m)*K;
            const float *wr=main.re.data()+at,*wi=main.im.data()+at,*rr=refRe.data()+at,*ri=refIm.data()+at;
            for (int k=2;k<=driftBins;++k) {
                const double now=double(wr[k])*wr[k]+double(wi[k])*wi[k],then=double(rr[k])*rr[k]+double(ri[k])*ri[k];
                all+=now;
                if (now<.8*then || now>1.25*then) continue;
                const double cr=double(wr[k])*rr[k]+double(wi[k])*ri[k],ci=double(wi[k])*rr[k]-double(wr[k])*ri[k];
                const double w=std::sqrt(now),omega=2*pi*k/L;
                fit+=w*omega*std::atan2(ci,cr);spread+=w*omega*omega;used+=now;
            }
        }
        // Most of the filter must have kept its shape, as it does in a steady room.
        if (used>.5*all && spread>0) {
            const double moved=-fit/spread;
            history[0]=history[1];history[1]=history[2];history[2]=moved/(double(refAge)*N);
            // The median of the last three, once there are three. Half of it
            // at a time, as the filter still catches up with earlier slides.
            const double slide=++measured<3?history[2]:
                std::max(std::min(history[0],history[1]),std::min(std::max(history[0],history[1]),history[2]));
            ratio=std::clamp(ratio-.5*slide,1-1e-3,1+1e-3);
        }
    }
    std::copy(main.re.begin(),main.re.end(),refRe.begin());std::copy(main.im.begin(),main.im.end(),refIm.begin());
    refAge=0;
}
void EchoCanceller::State::step() {
    float x[N],ym[N],ys[N],em[N],es[N],eo[N],yo[N],sent[N];
    // The far end that played while this block was captured, read at the
    // rate of the microphone's clock: a cubic through four samples.
    for (int i=0;i<N;++i) {
        const float f=float(phase);
        const float v=-f*(f-1)*(f-2)/6*recent[0]+(f+1)*(f-1)*(f-2)/2*recent[1]
                      -(f+1)*f*(f-2)/2*recent[2]+(f+1)*f*(f-1)/6*recent[3];
        phase+=ratio;
        while (phase>=1) {phase-=1;recent[0]=recent[1];recent[1]=recent[2];recent[2]=recent[3];recent[3]=pull();}
        farHigh=v-farLast+.995f*farHigh;farLast=v;
        x[i]=farHigh;
    }
    const auto slot=std::size_t(count%R);
    float *xr=xre.data()+slot*K,*xi=xim.data()+slot*K;
    std::memcpy(tmp,lastFar,sizeof lastFar);std::memcpy(tmp+N,x,sizeof x);std::memcpy(lastFar,x,sizeof x);
    fft.forward(tmp,xr,xi);
    const float *d=input;
    double sxx=0,sdd=0;
    for (int i=0;i<N;++i) {sxx+=double(x[i])*x[i];sdd+=double(d[i])*d[i];}
    energy[slot]=float(sxx);
    // Bins far below the loudest far end of the last seconds teach only noise,
    // and a filter that learns from them blows up when they get loud.
    float top=0;
    for (int k=0;k<K;++k) top=std::max(top,xr[k]*xr[k]+xi[k]*xi[k]);
    farPeak=std::max(.99f*farPeak,top);
    gate=std::max(regular,gateShare*farPeak);
    // Whether anything played in the last half second, and where the filters look.
    float lately=0,heard=0;
    for (long long l=0;l<lags && l<=count;++l) lately=std::max(lately,energy[std::size_t((count-l)%R)]);
    for (long long m=0;m<M && delay+m<=count;++m) heard=std::max(heard,energy[std::size_t((count-delay-m)%R)]);
    const bool active=lately>N*farFloor,echoing=heard>N*farFloor;
    std::memcpy(tmp,lastNear,sizeof lastNear);std::memcpy(tmp+N,d,sizeof lastNear);
    fft.forward(tmp,dre,dim);
    std::memcpy(lastNear,d,sizeof lastNear);
    search(active);

    respond(main,ym);respond(shadow,ys);
    double smm=0,sss=0;
    for (int i=0;i<N;++i) {
        em[i]=d[i]-ym[i];es[i]=d[i]-ys[i];
        smm+=double(em[i])*em[i];sss+=double(es[i])*es[i];
    }
    // Overflow, or a filter that keeps making things much worse, starts over.
    screwed=smm>4*sdd+N*1e4?screwed+1:0;
    if (!std::isfinite(smm) || !std::isfinite(sss) || screwed>=50) {
        restart();
        std::memcpy(em,d,sizeof em);std::memcpy(es,d,sizeof es);
        std::fill_n(ym,N,0.f);std::fill_n(ys,N,0.f);
        smm=sss=sdd;
    }
    // The shadow takes over only where it leaves clearly less, 3 dB less
    // than the main filter and than the microphone itself, over a few
    // blocks. It cannot learn talk at this end, so in double talk it gains
    // little by chasing it, while in a new room it gains much.
    mainError=.7*mainError+.3*smm;shadowError=.7*shadowError+.3*sss;micEnergy=.7*micEnergy+.3*sdd;
    if (shadowError<.5*mainError && shadowError<.5*micEnergy) {
        // What the shadow knows better is uncertain for the main filter.
        for (std::size_t i=0;i<uncertain.size();++i) {
            const float dr=shadow.re[i]-main.re[i],di=shadow.im[i]-main.im[i];
            uncertain[i]=std::max(uncertain[i],dr*dr+di*di);
        }
        main.take(shadow);
        mainError=shadowError;
        // Fade between the two outputs to avoid a step.
        for (int i=0;i<N;++i) {eo[i]=(1-fade[i])*em[i]+fade[i]*es[i];yo[i]=d[i]-eo[i];}
        std::memcpy(em,es,sizeof em);std::memcpy(ym,ys,sizeof ym);smm=sss;
    } else {
        if (shadowError>2*mainError) {
            shadow.take(main);
            shadowError=mainError;
            std::memcpy(es,em,sizeof es);sss=smm;
        }
        std::memcpy(eo,em,sizeof eo);std::memcpy(yo,ym,sizeof yo);
    }
    // Cancelling must never make the microphone much louder, as a filter for
    // a room that changed would. Only what is sent changes.
    double so=0;
    for (int i=0;i<N;++i) so+=double(eo[i])*eo[i];
    const bool louder=so>2*sdd+N*100.;
    for (int i=0;i<N;++i) {
        const float w=louder==bypass?(bypass?1.f:0.f):(louder?fade[i]:1-fade[i]);
        sent[i]=w*d[i]+(1-w)*eo[i];
    }
    bypass=louder;
    // Two-block frames of the output, of the echo it removed and of what is sent.
    for (int i=0;i<N;++i) {tmp[i]=lastOut[i]*window[i];tmp[N+i]=eo[i]*window[N+i];}
    fft.forward(tmp,qre,qim);
    for (int i=0;i<N;++i) {tmp[i]=lastEcho[i]*window[i];tmp[N+i]=yo[i]*window[N+i];}
    fft.forward(tmp,hre,him);
    for (int i=0;i<N;++i) {tmp[i]=lastSent[i]*window[i];tmp[N+i]=sent[i]*window[N+i];}
    fft.forward(tmp,pre,pim);
    std::memcpy(lastOut,eo,sizeof eo);std::memcpy(lastSent,sent,sizeof sent);std::memcpy(lastEcho,yo,sizeof yo);
    for (int k=0;k<K;++k) {
        errorPower[k]=qre[k]*qre[k]+qim[k]*qim[k];echoPower[k]=hre[k]*hre[k]+him[k]*him[k];
        sentPower[k]=pre[k]*pre[k]+pim[k]*pim[k];
    }

    // The error of each filter in the second half of a frame, for learning.
    std::fill_n(tmp,N,0.f);std::memcpy(tmp+N,em,sizeof em);
    fft.forward(tmp,ere,eim);
    std::fill_n(tmp,N,0.f);std::memcpy(tmp+N,es,sizeof es);
    fft.forward(tmp,fre,fim);
    // The main filter is a Kalman filter in each bin (Enzner and Vary 2006,
    // Kuech et al. 2014): each partition knows how uncertain it still is. It
    // learns as fast as that uncertainty explains the error, and slowly where
    // the rest of the error is talk or noise at this end, so that double talk
    // barely moves it. A bin that speech has not reached yet stays uncertain
    // and learns at full speed once it does. The error fills half of each
    // frame, so a gain of 1 here is half a full step.
    proportions(main);
    std::fill_n(missing,K,0.f);
    for (int m=0;m<M;++m) {
        const long long block=count-delay-m;
        if (block<0) break;
        const auto at=std::size_t(block%R)*K;
        const float *p=uncertain.data()+std::size_t(m)*K,*xr2=xre.data()+at,*xi2=xim.data()+at;
        for (int k=0;k<K;++k) missing[k]+=p[k]*(xr2[k]*xr2[k]+xi2[k]*xi2[k]);
    }
    for (int k=0;k<K;++k) {
        const float rest=std::max(ere[k]*ere[k]+eim[k]*eim[k]-.5f*missing[k],0.f);
        norm[k]=missing[k]+2*rest+regular;
        missing[k]*=.5f;
    }
    for (int m=0;m<M;++m) {
        const long long block=count-delay-m;
        if (block<0) break;
        const auto at=std::size_t(block%R)*K,w=std::size_t(m)*K;
        float *wr=main.re.data()+w,*wi=main.im.data()+w,*p=uncertain.data()+w;
        const float *xr2=xre.data()+at,*xi2=xim.data()+at;
        for (int k=0;k<K;++k) {
            const float g=p[k]/norm[k];
            wr[k]+=g*(xr2[k]*ere[k]+xi2[k]*eim[k]);wi[k]+=g*(xr2[k]*eim[k]-xi2[k]*ere[k]);
            p[k]*=std::max(0.f,1-.5f*g*(xr2[k]*xr2[k]+xi2[k]*xi2[k]));
        }
    }
    // An error that follows the echo estimate means the filter is wrong, as
    // after the room changed. Talk at this end follows it only by chance, so
    // the check spans a few blocks. Then the main filter is as unsure as the
    // share of the error that follows, learns fast and lets the suppressor
    // treat the error as echo. Bands are checked apart: in a new room the
    // filter is right where speech has been loud and wrong where it has not.
    for (int b=0;b<bandCount && echoing;++b) {
        double cross=0,e2=0,y2=0;
        for (int k=bandEdge[b];k<bandEdge[b+1];++k) {
            cross+=double(qre[k])*hre[k]+double(qim[k])*him[k];e2+=errorPower[k];y2+=echoPower[k];
        }
        bandCross[b]+=.25*(cross-bandCross[b]);bandError[b]+=.25*(e2-bandError[b]);bandEcho[b]+=.25*(y2-bandEcho[b]);
        const double follows=bandCross[b]*bandCross[b]/(bandError[b]*bandEcho[b]+1);
        if (follows<.25) continue;
        const float doubt=float(std::min(1.,follows));
        for (int m=0;m<M;++m) for (int k=bandEdge[b];k<bandEdge[b+1];++k) {
            const auto i=std::size_t(m)*K+std::size_t(k);
            uncertain[i]=std::max(uncertain[i],doubt*(main.re[i]*main.re[i]+main.im[i]*main.im[i]));
        }
    }
    // Rooms change and clocks drift: certainty fades with time, in
    // proportion to what is known. A bin that speech leaves quiet for a
    // while is unsure again when it next hears the far end.
    for (int m=0;m<M;++m) {
        const auto w=std::size_t(m)*K;
        const float *wr=main.re.data()+w,*wi=main.im.data()+w;
        float *p=uncertain.data()+w;
        for (int k=0;k<K;++k) p[k]+=processNoise*(wr[k]*wr[k]+wi[k]*wi[k])+1e-9f;
    }
    const int turn=int(count%M);
    constrain(main,turn);
    if (main.strongest!=turn) constrain(main,main.strongest);
    if (echoing) {
        proportions(shadow);
        normalize(shadow,norm);
        for (int k=0;k<K;++k) mu[k]=norm[k]>gate?2*shadowRate/norm[k]:0.f;
        learn(shadow,fre,fim,mu);
        constrain(shadow,turn);
        if (shadow.strongest!=turn) constrain(shadow,shadow.strongest);
    }
    if (echoing) {
        linearIn+=.05*(sdd-linearIn);linearOut+=.05*(smm-linearOut);
        // The best ratio lately, forgotten at 2 dB a second.
        proven=std::max(.995*proven,linearIn/(linearOut+1));
    }
    measureDrift(linearIn>10*linearOut);
    // Keep the strongest partition of a working filter one block into the
    // window, so that the rest of the room's echo fits behind it and slow
    // clock drift is followed.
    if (count%47==0 && linearIn>4*linearOut) {
        proportions(main);
        if (std::abs(main.strongest-1)>=2 && kept(delay+main.strongest-1)>=.9) {
            found=delay+main.strongest;
            place(found-1);
        } else if (found<0) found=delay+main.strongest;
    }

    // Echo the main filter may have missed: what it is unsure of, with a
    // margin, and its reverberation, decaying 2.2 dB a block.
    for (int k=0;k<K;++k) residual[k]=std::max(.6f*residual[k],residualShare*missing[k]);
    // Steady noise: twice the lowest smoothed level within about 1.4 seconds,
    // of what is left without the echo, or noise would follow the echo up.
    for (int k=0;k<K;++k) {
        smooth[k]+=.15f*(std::max(sentPower[k]-residual[k],.01f*sentPower[k])-smooth[k]);
        low[k]=std::min(low[k],smooth[k]);
    }
    if (++lowCount==16) {
        lowCount=0;
        std::memcpy(lows[lowAt],low,sizeof low);lowAt=(lowAt+1)%8;
        std::memcpy(low,smooth,sizeof low);
    }
    constexpr float floorGain=.003f;
    for (int k=0;k<K;++k) {
        float least=low[k];
        for (const auto &row:lows) least=std::min(least,row[k]);
        noise[k]=2*least;
        const float interference=residual[k]+1;
        const float posterior=sentPower[k]/interference;
        // Decision-directed a priori ratio, which keeps musical noise down.
        const float priori=.9f*prior[k]/interference+.1f*std::max(posterior-1,0.f);
        const float g=std::clamp(priori/(1+priori),floorGain,1.f);
        prior[k]=g*g*sentPower[k];
        if (!suppress) continue;
        // Overlapping frames of real noise add up coherently, independent
        // frames of comfort noise do not: twice the power keeps the level.
        // It never replaces more than was removed.
        const float fill=std::sqrt(1.5f*2*std::max(0.f,1-g*g)*std::min(noise[k],sentPower[k]));
        pre[k]=g*pre[k]+fill*random();pim[k]=g*pim[k]+fill*random();
    }
    pim[0]=pim[N]=0;
    fft.inverse(pre,pim,tmp);
    double sum=0;
    for (int i=0;i<N;++i) {
        const float o=ola[i]+tmp[i]*window[i];
        ola[i]=tmp[N+i]*window[N+i];
        sum+=double(o)*o;
        const auto v=std::lround(std::clamp(o,-32768.f,32767.f));
        out[(outHead+outSize+i)%(2*N)]=std::int16_t(v);
    }
    outSize+=N;
    if (echoing) {erleIn+=.02*(sdd-erleIn);erleOut+=.02*(sum-erleOut);}
    ++count;
}

EchoCanceller::EchoCanceller(int tailMs) : s(std::make_unique<State>(std::clamp(tailMs,20,500))) {}
EchoCanceller::~EchoCanceller()=default;
void EchoCanceller::farEnd(std::span<const std::int16_t> pcm) {
    auto &st=*s;
    for (auto v:pcm) {
        // Late samples of a short underrun were already replaced by silence.
        if (st.debt) {--st.debt;continue;}
        if (st.farSize==farCapacity) {st.farHead=(st.farHead+1)%farCapacity;--st.farSize;}
        st.far[std::size_t((st.farHead+st.farSize)%farCapacity)]=float(v);
        ++st.farSize;
    }
}
void EchoCanceller::nearEnd(std::span<std::int16_t> pcm) {
    auto &st=*s;
    for (auto &sample:pcm) {
        const float v=sample;
        st.nearHigh=v-st.nearLast+.995f*st.nearHigh;st.nearLast=v;
        st.input[st.filled]=st.nearHigh;
        if (++st.filled==N) {st.filled=0;st.step();}
        sample=st.out[st.outHead];
        st.outHead=(st.outHead+1)%(2*N);--st.outSize;
    }
}
void EchoCanceller::setDelay(int ms) {
    s->userDelay=std::clamp(ms,0,500)*rate/1000/N;
    if (s->found<0) s->place(s->userDelay-1);
}
void EchoCanceller::setSuppression(bool on) {s->suppress=on;}
void EchoCanceller::reset() {s->clear();}
double EchoCanceller::erleDb() const {return 10*std::log10((s->erleIn+1)/(s->erleOut+1));}
int EchoCanceller::delayMs() const {
    const int blocks=s->found>=0?s->found:s->userDelay;
    return blocks*N*1000/rate;
}
}
