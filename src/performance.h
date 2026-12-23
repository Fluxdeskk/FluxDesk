#pragma once
#include <QWidget>
#include <array>

namespace flux {
struct ViewSample {
    QString route="LAN",format,decoder;
    QSize resolution;
    double rtt=-1,encode=-1,decode=-1,mbps=0;
    int fps=0,median=-1,p95=-1,pace=0;
    bool control=false;
    QString summary() const;
    QString details() const;
};
class Performance final : public QWidget {
public:
    explicit Performance(QWidget *parent);
    void showSample(const ViewSample &value);
    void record(const ViewSample &value);
    void reset();
protected:
    void paintEvent(QPaintEvent *) override;
private:
    ViewSample sample;
    std::array<int,60> history;
};
}
