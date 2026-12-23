#pragma once
#include "model.h"

namespace flux {
// The scaler consumes the original capture and exposes only coordinates in
// the encoded image. The native texture never has the right size here.
class ScaledCapture final : public Capture {
public:
    ScaledCapture(std::unique_ptr<Capture> src,QSize source,QSize output,bool useDamage);
    bool acquire(int timeout) override { return input->acquire(timeout); }
    void release() override { input->release(); }
    bool nativeDamage() const override { return sparse; }
    std::span<const weave::Box> damage() const override { return changes; }
    // The graphics card scales these itself.
    void *deepTexture() override { return input->deepTexture(); }
    float white() const override { return input->white(); }
    quint32 vendor() const override { return input->vendor(); }
    QImage pixels() override;
    QImage sparsePixels() override;
private:
    std::unique_ptr<Capture> input;
    QSize original,target;
    bool sparse;
    std::vector<int> columns,rows;
    std::vector<weave::Box> changes;
    QImage cache;
    void sample(const QImage &frame,weave::Box area);
};
}
