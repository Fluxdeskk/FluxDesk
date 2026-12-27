#pragma once
#include <QObject>
class QCheckBox;
class QComboBox;
class QLabel;
class QVBoxLayout;

namespace flux {
namespace parts {class Elided;}
// The topic "Recording" of the settings: whether every session is recorded,
// where the files go and what they are.
class RecordPage final : public QObject {
    Q_OBJECT
public:
    explicit RecordPage(QVBoxLayout *c);
    QWidget *first=nullptr; // For the search.
private:
    void show();
    void choose();
    parts::Elided *place=nullptr;
    QLabel *room=nullptr;
    QComboBox *format=nullptr;
};
}
