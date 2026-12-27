#pragma once
#include "presence.h"
#include "saveddevices.h"
#include <QSet>
#include <QWidget>
#include <functional>
class QGridLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QVBoxLayout;

namespace flux {
// The computers that let this one in, as cards. One click connects.
class ComputerGrid final : public QWidget {
    Q_OBJECT
public:
    // Cards for all computers, or for as many as fill `rows` lines.
    explicit ComputerGrid(int rows=0,QWidget *parent=nullptr);
    void setRows(int rows);
    ~ComputerGrid() override;
    // `latest` is the one that was used last, wherever it is in the list.
    void setComputers(const QList<Saved::Device> &devices,const QByteArray &latest={});
    void showStates(const std::function<Presence::State(const Saved::Device &)> &state);
    int count() const {return int(cards.size());}
    int hiddenCount() const {return qMax(0,count()-shownCards);}
    // Puts the keyboard on a computer, so that Enter connects. False without its card.
    bool focusOn(const QByteArray &key);
signals:
    void arranged(); // Another number of cards fits.
    void chosen(flux::Saved::Device device);
    // Fills the menu of a card, each time it opens.
    void menuWanted(flux::Saved::Device device,QMenu *menu);
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    class Card;
    void arrange();
    QList<Card *> cards;
    QStringList shown;
    QGridLayout *grid;
    int rows,columns=0,shownCards=0;
};
// All of them: by group, the favorites first in each, with a search and the
// tags to choose from. The search and the tags only appear once they help.
class ComputerList final : public QWidget {
    Q_OBJECT
public:
    explicit ComputerList(QWidget *parent=nullptr);
    void setComputers(const QList<Saved::Device> &devices);
    void showStates(const std::function<Presence::State(const Saved::Device &)> &state);
    int count() const {return int(devices.size());}
    bool focusOn(const QByteArray &key); // Also one that the search hides at the moment.
    // The favorites before the others, otherwise as they were.
    static QList<Saved::Device> favoritesFirst(QList<Saved::Device> devices);
signals:
    void chosen(flux::Saved::Device device);
    void menuWanted(flux::Saved::Device device,QMenu *menu);
private:
    void offerTags();
    void arrange();
    bool wanted(const Saved::Device &device) const;
    QList<Saved::Device> devices;
    std::function<Presence::State(const Saved::Device &)> states;
    QLineEdit *search;
    QWidget *tagRow;
    QStringList tags;
    QSet<QString> picked; // Tags someone chose, and an empty one for the favorites.
    struct Section {QString group;QLabel *title;ComputerGrid *grid;};
    QList<Section> sections;
    QVBoxLayout *list;
    QLabel *nothing;
};
}
