#pragma once
#include "update.h"
#include <QDialog>
class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTextBrowser;
// What the updater is doing, for someone to look at whenever they like. It only
// shows an Update that belongs to Home, so closing it changes nothing.
namespace flux {
class UpdateWindow final : public QDialog {
public:
    explicit UpdateWindow(Update *update,QWidget *parent=nullptr);
    void refresh();
    // For a badge or a menu: "Updating · 43%". Empty when there is nothing to say.
    static QString summary(const Update &update);
    // How far the whole update is, in percent.
    static int progress(const Update &update);
protected:
    void resizeEvent(QResizeEvent *) override;
private:
    void primary();
    void fit(); // Room for every line of the text, which wraps.
    Update *const update;
    QLabel *title,*about,*step,*share,*detail,*problem,*calm;
    QTextBrowser *notes;
    QProgressBar *bar;
    QWidget *course;
    QCheckBox *automatic;
    QPushButton *cancel,*web,*go;
    QString shownNotes;
};
}
