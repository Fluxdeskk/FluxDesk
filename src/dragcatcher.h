#pragma once
#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>
#include <QWidget>

namespace flux {
// Host: which files are being dragged on this desktop. Only a place where they
// could be dropped learns that, so this small window goes under the pointer and
// is one. When the files go to the other computer it also takes the drop, and
// no program here moves them anywhere.
class DragCatcher final : public QWidget {
    Q_OBJECT
public:
    DragCatcher();
    // found() follows, with nothing if no files are being dragged.
    void look();
    // The pointer is back in the picture, and the drag goes on without this.
    void leave();
    // What the last look() found.
    const QStringList &paths() const {return files;}
signals:
    void found();
    // A button that comes up now drops the files on this window.
    void ready();
    // Not any more, until it says so again.
    void unready();
    // The drag ended or went elsewhere.
    void lost();
private:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void follow();
    void tell(const QStringList &paths);
    bool takes(const QDropEvent *event) const;
    QStringList files;
    QTimer timer;
    QElapsedTimer since,away,hunt;
    QPoint last;
    int rested=0;
    bool over=false,answered=false,steady=false;
};
}
