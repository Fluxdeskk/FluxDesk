#pragma once
#include <QEvent>
#include <QWidget>
#include <functional>
#include <utility>

namespace flux {
// Runs `work` when the widget comes on view: the first time, or each time with
// `again`. For what takes a moment, on pages that many people never open.
// `owner` ends it with itself.
class WhenShown final : public QObject {
public:
    WhenShown(QWidget *widget,QObject *owner,std::function<void()> work,bool again=false)
        : QObject(owner),work(std::move(work)),again(again) {
        widget->installEventFilter(this);
        if (widget->isVisible()) run();
    }
private:
    bool eventFilter(QObject *,QEvent *e) override {
        if (e->type()==QEvent::Show) run();
        return false;
    }
    void run() {
        if (!work) return;
        if (again) return work();
        // Nothing here may be needed after it, as it can delete the owner.
        deleteLater();
        std::exchange(work,{})();
    }
    std::function<void()> work;
    const bool again;
};
}
