#pragma once
#include <QCursor>
#include <QImage>
#include <algorithm>
#include <vector>

// What the pointer of a computer looks like, as a picture that can be seen on
// any background. Plain functions, so that tests need no pointer.
class QWidget;
namespace flux {
#if defined(Q_OS_MACOS) && !defined(FLUX_MOBILE)
// macOS changes the pointer by itself only over the window with the keyboard. A
// person has the mouse over any of several displays.
void showCursorNow(QWidget *widget);
// Qt hides the pointer while someone types, as text fields do. Over the picture
// of another computer it would only seem lost.
void keepCursorWhileTyping();
// Puts the pointer somewhere. Qt would need the leave to control this Mac.
void movePointerHere(QPoint at);
#else
inline void showCursorNow(QWidget *) {}
inline void keepCursorWhileTyping() {}
inline void movePointerHere(QPoint at) {QCursor::setPos(at);}
#endif
// Whether anything of it can be seen. Programs hide their pointer with an empty
// picture too, and a person would then look for it in vain.
inline bool visibleShape(const QImage &image) {
    if (image.isNull()) return false;
    const auto picture=image.convertToFormat(QImage::Format_ARGB32);
    int seen=0;
    for (int y=0;y<picture.height();++y) {
        const auto *row=reinterpret_cast<const QRgb *>(picture.constScanLine(y));
        for (int x=0;x<picture.width();++x) if (qAlpha(row[x])>=48 && ++seen>=6) return true;
    }
    return false;
}
// Windows has three kinds of pointers: with an alpha channel, with a mask that
// says which pixels stay as they are, and those that turn pixels around, like
// the usual text cursor. No picture can do the latter, so these become black
// with a white edge. `keep` has the mask and `color` what goes there, both from
// top to bottom.
inline QImage pointerPicture(QSize size,const std::vector<bool> &keep,const std::vector<QRgb> &color) {
    const int w=size.width(),h=size.height();
    const auto count=std::size_t(w)*std::size_t(h);
    if (w<1 || h<1 || keep.size()!=count || color.size()!=count) return {};
    QImage image(size,QImage::Format_ARGB32);
    if (image.isNull()) return {};
    const bool alpha=std::any_of(color.begin(),color.end(),[](QRgb c){return qAlpha(c)!=0;});
    std::vector<bool> turned(count);
    bool turns=false;
    for (int y=0;y<h;++y) {
        auto *row=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x=0;x<w;++x) {
            const auto i=std::size_t(y)*std::size_t(w)+std::size_t(x);
            const auto c=color[i];
            if (alpha) row[x]=c;
            else if (!keep[i]) row[x]=0xff000000u|c;
            else if (c&0xffffffu) {row[x]=0xff000000u;turned[i]=turns=true;}
            else row[x]=0;
        }
    }
    if (turns) for (int y=0;y<h;++y) {
        auto *row=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x=0;x<w;++x) if (!qAlpha(row[x])) {
            bool beside=false;
            for (int dy=-1;dy<=1 && !beside;++dy) for (int dx=-1;dx<=1;++dx) {
                const int u=x+dx,v=y+dy;
                if (u>=0 && v>=0 && u<w && v<h && turned[std::size_t(v)*std::size_t(w)+std::size_t(u)]) {beside=true;break;}
            }
            if (beside) row[x]=0xffffffffu;
        }
    }
    return image;
}
}
