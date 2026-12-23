#pragma once
#include <QDateTime>
#include <QDialog>
#include <functional>
class QDropEvent;
class QListWidget;
class QLabel;
class QPushButton;

namespace flux {
// A peer may request an index in a published list. All filesystem paths
// originate in the local file picker and stay on this endpoint.
class FileList final : public QDialog {
    Q_OBJECT
public:
    explicit FileList(QWidget *parent);
    void publish(const QStringList &paths);
    void receive(const QByteArray &body);
    void revoke();
    // Resolve only a current in-process drag. A foreign MIME payload alone
    // cannot request a file or refer to a local path.
    struct Selection {
        FileList *list=nullptr;
        QByteArray id;
        int row=-1;
        QString name;
        qint64 size=0;
        bool local=false;
    };
    static Selection selection(const QDropEvent *event);
    bool current(const Selection &item) const;
    bool request(const Selection &item);
    void resolve(const Selection &item,QObject *context,std::function<void(QString)> done);
signals:
    void send(QByteArray data);
    void notice(QString message);
    void offer(QString path);
private:
    struct Entry {QString path; qint64 size; QDateTime modified;};
    QList<Entry> entries;
    QByteArray ownId,peerId;
    int requested=-1;
    QListWidget *mine,*peer;
    QPushButton *sendRequested,*ask,*withdraw;
    QLabel *message;
    void tell(QString text);
    void clear();
};
}
