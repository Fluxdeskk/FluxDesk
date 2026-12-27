#pragma once
#include <QObject>
class QVBoxLayout;
class QWidget;

namespace flux {
// The topic "Controls" of the settings: how the mouse feels on other
// computers, and which keys belong to FluxDesk during a session.
class InputPage final : public QObject {
    Q_OBJECT
public:
    explicit InputPage(QVBoxLayout *page,QWidget *window);
    QWidget *first=nullptr; // For the search.
};
void showShortcuts(QWidget *parent);
}
