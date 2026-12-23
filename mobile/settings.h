#pragma once
#include <QList>
#include <QWidget>
#include <functional>

class QLabel;
class QTextEdit;
class QStackedWidget;

namespace flux {
class Stats;
// What a person can choose on a phone. The desktop's settings about sharing do
// not apply, as a phone never shares its screen.
class Settings final : public QWidget {
    Q_OBJECT
public:
    explicit Settings(Stats *stats,QWidget *parent=nullptr);
protected:
    // A session can change some of it, so the page looks again.
    void showEvent(QShowEvent *event) override;
signals:
    void aboutRequested();
    void languageRequested();
    void relaysChanged();
    void picturesChanged();
private:
    QList<std::function<void()>> looks;
};
// The version, the terms and the notices of what is in the app.
class About final : public QWidget {
    Q_OBJECT
public:
    explicit About(QWidget *parent=nullptr);
    bool back(); // From a notice to the list. False if it is there already.
signals:
    void closed();
private:
    void read(const QString &title,const QString &file);
    QStackedWidget *pages;
    QLabel *title;
    QTextEdit *text;
};
}
