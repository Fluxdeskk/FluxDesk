#pragma once
// Motion as VP9 made by the processor, where no graphics card makes video that
// the viewer can show. Full edition only.
#include "model.h"
#include <memory>

namespace flux {
class SoftVideo {
public:
    // Whether this FFmpeg has libvpx and this computer enough processors.
    static bool possible();
    explicit SoftVideo(QSize size);
    ~SoftVideo();
    // The display as it is now, in about as many bits as the connection
    // carries meanwhile. Empty with `problem` if it failed, and empty without
    // it if nothing changed.
    QByteArray encode(Capture &source,int kbps);
    // After a coarse picture the same one again, finer, while nothing moves.
    bool coarse() const;
    QByteArray refine(int kbps);
    // From the start of a picture until the next one may begin. The rest of
    // the time belongs to whatever else runs there.
    qint64 spacingUs() const;
    QString name() const;
    QString problem;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
