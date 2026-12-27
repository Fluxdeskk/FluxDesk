#include "qr.h"
#include <QPainter>
#include <QVector>
#include <array>
#include <cstdlib>

namespace flux::Qr {
namespace {
// For error correction M, versions 1 to 10: all bytes, those that correct in
// each block, and how many blocks.
struct Version {int bytes,correct,blocks;QVector<int> marks;};
const Version versions[]{{26,10,1,{}},{44,16,1,{6,18}},{70,26,1,{6,22}},{100,18,2,{6,26}},{134,24,2,{6,30}},{172,16,4,{6,34}},
    {196,18,4,{6,22,38}},{242,22,4,{6,24,42}},{292,22,5,{6,26,46}},{346,26,5,{6,28,50}}};
quint8 times(quint8 a,quint8 b) { // In GF(2^8) with x^8+x^4+x^3+x^2+1.
    int z=0;
    for (int i=7;i>=0;--i) {z=(z<<1)^((z>>7)*0x11d);z^=((b>>i)&1)*a;}
    return quint8(z);
}
QByteArray correction(const QByteArray &data,int degree) {
    QVector<quint8> divisor(degree,0),rest(degree,0);
    divisor[degree-1]=1;
    quint8 root=1;
    for (int i=0;i<degree;++i) {
        for (int j=0;j<degree;++j) {
            divisor[j]=times(divisor[j],root);
            if (j+1<degree) divisor[j]^=divisor[j+1];
        }
        root=times(root,2);
    }
    for (const auto c:data) {
        const quint8 factor=quint8(c)^rest.takeFirst();
        rest.append(0);
        for (int i=0;i<degree;++i) rest[i]^=times(divisor[i],factor);
    }
    return QByteArray(reinterpret_cast<const char *>(rest.constData()),degree);
}
class Board {
public:
    Board(int version,const QByteArray &bytes):number(version),n(version*4+17),dark(n*n,false),fixed(n*n,false) {
        finder(3,3);finder(n-4,3);finder(3,n-4);
        for (int i=0;i<n;++i) {if (!fixed[i*n+6]) set(6,i,i%2==0);if (!fixed[6*n+i]) set(i,6,i%2==0);}
        const auto &marks=versions[version-1].marks;
        for (int a=0;a<marks.size();++a) for (int b=0;b<marks.size();++b) {
            const int last=int(marks.size())-1;
            if ((!a && !b) || (!a && b==last) || (a==last && !b)) continue; // The finders are there.
            for (int y=-2;y<=2;++y) for (int x=-2;x<=2;++x) set(marks[a]+x,marks[b]+y,qMax(std::abs(x),std::abs(y))!=1);
        }
        format(0);
        if (version>=7) {
            int rest=version;
            for (int i=0;i<12;++i) rest=(rest<<1)^((rest>>11)*0x1f25);
            const int bits=version<<12|rest;
            for (int i=0;i<18;++i) {
                const bool on=bits>>i&1;
                const int a=n-11+i%3,b=i/3;
                set(a,b,on);set(b,a,on);
            }
        }
        int at=0;
        for (int right=n-1;right>=1;right-=2) {
            if (right==6) right=5;
            for (int up=0;up<n;++up) for (int j=0;j<2;++j) {
                const int x=right-j,y=((right+1)&2)==0?n-1-up:up;
                if (fixed[y*n+x] || at>=bytes.size()*8) continue;
                dark[y*n+x]=quint8(bytes[at>>3])>>(7-(at&7))&1;++at;
            }
        }
        int best=0;
        long least=-1;
        for (int m=0;m<8;++m) {
            mask(m);format(m);
            if (const long p=penalty();least<0 || p<least) {least=p;best=m;}
            mask(m);
        }
        mask(best);format(best);
    }
    QImage image() const {
        QImage out(n,n,QImage::Format_Grayscale8);
        for (int y=0;y<n;++y) for (int x=0;x<n;++x) out.scanLine(y)[x]=dark[y*n+x]?0:255;
        return out;
    }
private:
    void set(int x,int y,bool on) {dark[y*n+x]=on;fixed[y*n+x]=true;}
    void finder(int cx,int cy) {
        for (int y=-4;y<=4;++y) for (int x=-4;x<=4;++x) {
            const int px=cx+x,py=cy+y,far=qMax(std::abs(x),std::abs(y));
            if (px>=0 && px<n && py>=0 && py<n) set(px,py,far!=2 && far!=4);
        }
    }
    void format(int m) {
        const int data=m; // Error correction M is 00.
        int rest=data;
        for (int i=0;i<10;++i) rest=(rest<<1)^((rest>>9)*0x537);
        const int bits=(data<<10|rest)^0x5412;
        const auto bit=[bits](int i){return bool(bits>>i&1);};
        for (int i=0;i<=5;++i) set(8,i,bit(i));
        set(8,7,bit(6));set(8,8,bit(7));set(7,8,bit(8));
        for (int i=9;i<15;++i) set(14-i,8,bit(i));
        for (int i=0;i<8;++i) set(n-1-i,8,bit(i));
        for (int i=8;i<15;++i) set(8,n-15+i,bit(i));
        set(8,n-8,true);
    }
    void mask(int m) {
        for (int y=0;y<n;++y) for (int x=0;x<n;++x) {
            bool flip=false;
            switch (m) {
            case 0: flip=(x+y)%2==0;break;
            case 1: flip=y%2==0;break;
            case 2: flip=x%3==0;break;
            case 3: flip=(x+y)%3==0;break;
            case 4: flip=(x/3+y/2)%2==0;break;
            case 5: flip=x*y%2+x*y%3==0;break;
            case 6: flip=(x*y%2+x*y%3)%2==0;break;
            case 7: flip=((x+y)%2+x*y%3)%2==0;break;
            }
            if (flip && !fixed[y*n+x]) dark[y*n+x]=!dark[y*n+x];
        }
    }
    long penalty() const {
        long sum=0;
        int black=0;
        for (const bool columns:{false,true}) for (int a=0;a<n;++a) {
            const auto at=[&](int b){return b>=0 && b<n && (columns?dark[b*n+a]:dark[a*n+b]);};
            int run=0;
            for (int b=0;b<n;++b) {
                run=b && at(b)==at(b-1)?run+1:1;
                if (run==5) sum+=3;else if (run>5) ++sum;
                // Something that looks like a finder, with light on one side.
                if (b+6<n && at(b) && !at(b+1) && at(b+2) && at(b+3) && at(b+4) && !at(b+5) && at(b+6)) {
                    bool before=true,after=true;
                    for (int k=1;k<=4;++k) {before&=!at(b-k);after&=!at(b+6+k);}
                    if (before || after) sum+=40;
                }
            }
        }
        for (int y=0;y<n;++y) for (int x=0;x<n;++x) {
            const bool c=dark[y*n+x];
            black+=c;
            if (x+1<n && y+1<n && c==dark[y*n+x+1] && c==dark[(y+1)*n+x] && c==dark[(y+1)*n+x+1]) sum+=3;
        }
        return sum+std::abs(black*20-n*n*10)/(n*n)*10;
    }
    int number,n;
    QVector<bool> dark,fixed;
};
}
QImage modules(const QByteArray &text) {
    int version=0;
    for (int v=1;v<=10 && !version;++v) {
        const auto &one=versions[v-1];
        if ((one.bytes-one.correct*one.blocks)*8>=4+(v<10?8:16)+text.size()*8) version=v;
    }
    if (!version) return {};
    const auto &v=versions[version-1];
    const int room=v.bytes-v.correct*v.blocks;
    QByteArray data;
    quint32 bits=0;
    int have=0;
    const auto put=[&](quint32 value,int count){for (int i=count-1;i>=0;--i) {bits=bits<<1|(value>>i&1);if (++have==8) {data+=char(bits);bits=0;have=0;}}};
    put(4,4);put(quint32(text.size()),version<10?8:16);
    for (const auto c:text) put(quint8(c),8);
    put(0,qMin(4,room*8-int(data.size())*8-have));
    if (have) put(0,8-have);
    for (int i=0;data.size()<room;++i) data+=char(i%2?0x11:0xec);
    // The blocks take turns, first with what they carry and then with what corrects it.
    QVector<QByteArray> parts,more;
    const int longer=v.bytes%v.blocks,each=v.bytes/v.blocks-v.correct;
    for (int i=0,at=0;i<v.blocks;++i) {
        const int size=each+(i>=v.blocks-longer);
        parts.append(data.mid(at,size));at+=size;
        more.append(correction(parts.last(),v.correct));
    }
    QByteArray all;
    for (int i=0;i<=each;++i) for (const auto &p:parts) if (i<p.size()) all+=p[i];
    for (int i=0;i<v.correct;++i) for (const auto &p:more) all+=p[i];
    return Board(version,all).image();
}
QImage picture(const QByteArray &text,int size) {
    const auto small=modules(text);
    if (small.isNull()) return {};
    const int across=small.width()+8,step=qMax(1,size/across);
    QImage out(across*step,across*step,QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(QRect(4*step,4*step,small.width()*step,small.height()*step),small);
    return out;
}
}
