#pragma once
#include <QRect>
#include <memory>
class QWidget;
struct AVFrame;

namespace flux {
// Shows HDR video on a Windows display that is in HDR mode. What Qt draws ends
// at ordinary white, so this has a window and a swap chain of its own inside
// the widget. Mouse and keyboard go to the widget as if it weren't there.
class HdrWindow {
public:
    explicit HdrWindow(QWidget *canvas);
    ~HdrWindow();
    // Whether the widget is on a display that shows HDR right now.
    static bool possible(const QWidget *canvas);
    // False if it cannot go on, for example on another display.
    bool show(std::shared_ptr<AVFrame> frame);
    void place(const QRect &pixels);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
