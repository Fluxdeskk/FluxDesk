#include "scale.h"
#include "log.h"
#include <stdexcept>

namespace flux {
namespace {
// Sample at pixel centers. Inverting the same monotonic lookup also handles
// fractional reductions and changes that touch no output samples.
std::vector<int> positions(int source,int output) {
    std::vector<int> values(output);
    for (int i=0;i<output;++i) values[i]=(2*i+1)*source/(2*output);
    return values;
}
int first(const std::vector<int> &axis,int pixel) {
    return int(std::lower_bound(axis.begin(),axis.end(),pixel)-axis.begin());
}
// Scaling ends when the capture no longer has the size it began with.
void same(const QImage &frame,QSize original) {
    if (frame.size()==original && frame.depth()==32) return;
    qCWarning(lcCapture).noquote()<<QString("The capture to scale gave a picture of %1x%2 with %3 bits per pixel, not %4x%5.")
        .arg(frame.width()).arg(frame.height()).arg(frame.depth()).arg(original.width()).arg(original.height());
    throw std::runtime_error("Capture dimensions changed.");
}
}
ScaledCapture::ScaledCapture(std::unique_ptr<Capture> src,QSize source,QSize output,bool useDamage)
    : input(std::move(src)),original(source),target(output),sparse(useDamage && input->nativeDamage()) {
    if (!supported(original) || !supported(target)) throw std::runtime_error("Invalid scaling dimensions.");
    if (sparse) {
        columns=positions(original.width(),target.width());
        rows=positions(original.height(),target.height());
    }
}
void ScaledCapture::sample(const QImage &frame,weave::Box area) {
    for (int y=area.y;y<area.y+area.height;++y) {
        auto src=reinterpret_cast<const QRgb *>(frame.constScanLine(rows[y]));
        auto dst=reinterpret_cast<QRgb *>(cache.scanLine(y));
        for (int x=area.x;x<area.x+area.width;++x) dst[x]=src[columns[x]];
    }
}
QImage ScaledCapture::pixels() {
    const auto frame=input->pixels();
    same(frame,original);
    if (!sparse) return frame.scaled(target,Qt::IgnoreAspectRatio,Qt::FastTransformation);
    if (cache.isNull()) {
        cache=QImage(target,QImage::Format_RGB32);
        if (cache.isNull()) throw std::runtime_error("Cannot allocate the scaled image.");
    }
    changes.clear();
    sample(frame,{0,0,target.width(),target.height()});
    return cache;
}
QImage ScaledCapture::sparsePixels() {
    if (!sparse || cache.isNull()) return pixels();
    auto frame=input->sparsePixels();
    same(frame,original);
    changes.clear();
    auto damage=input->damage();
    if (damage.empty()) {
        sample(frame,{0,0,target.width(),target.height()});
        return cache;
    }
    for (auto r:damage) {
        if (r.width<=0 || r.height<=0) continue;
        if (r.x<0 || r.y<0 || r.width>original.width()-r.x || r.height>original.height()-r.y)
            throw std::runtime_error("Invalid display update.");
        int x=first(columns,r.x),y=first(rows,r.y);
        weave::Box out{x,y,first(columns,r.x+r.width)-x,first(rows,r.y+r.height)-y};
        if (out.width && out.height) {
            // Outside the advertised source rectangle, staging memory may be
            // stale. Update the exact sample set before Weave expands to tiles.
            sample(frame,out);
            changes.push_back(out);
        }
    }
    // Weave treats an absent list as unknown damage and scans the whole image.
    if (changes.empty()) changes.push_back({0,0,0,0});
    return cache;
}
}
