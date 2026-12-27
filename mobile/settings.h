#pragma once
#include <QList>
#include <QWidget>
#include <functional>

class QLabel;
class QTextEdit;
class QStackedWidget;

namespace flux {
class Row;
class Stats;
// What a person can choose on a phone.
class Settings final : public QWidget {
    Q_OBJECT
public:
    explicit Settings(Stats *stats,QWidget *parent=nullptr);
    // The other devices that show the same list. A team has a list of its own.
    void tellDevices(const QStringList &names,bool personal);
protected:
    // A session can change some of it, so the page looks again.
    void showEvent(QShowEvent *event) override;
signals:
    void aboutRequested();
    void devicesRequested();
    void languageRequested();
    void relaysChanged();
    void picturesChanged();
private:
    QList<std::function<void()>> looks;
    Row *devices;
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
