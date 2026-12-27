#pragma once
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QString>
#include <map>
#include <utility>
#include <vector>

namespace flux {
// Text that several people change at the same time, each in a copy of their
// own. Nobody has to decide an order: every character keeps an id, new text
// names the character it follows, and what is deleted leaves its id behind.
// Copies that know the same changes are equal, in whatever order those came
// (a replicated growable array, kept in runs). Lines end with \n in here.
class SharedText {
public:
    // A character: who wrote it, and which of theirs it is, from 0. Author 0
    // stands for the place before the first character.
    struct Id {
        quint64 author=0,number=0;
        bool operator==(const Id &) const=default;
    };
    // One step towards the new text, after the steps before it.
    struct Edit {qsizetype at=0,removed=0;QString added;};
    // Early: it builds on changes that are not here yet, and waits for them.
    enum class Arrival { Known, Applied, Early, Broken };

    // Every copy that is opened writes as a new author. A number that was used
    // before a crash could otherwise come again for another character.
    SharedText();
    quint64 author() const {return ids[me];}
    qsizetype size() const {return runs[top].shown;}
    QString text() const {return text(0,size());}
    QString text(qsizetype at,qsizetype length) const;

    // A change made here. It waits for take(). `together`: undo takes it back
    // along with the one before, for changes in several places at once.
    void replace(qsizetype at,qsizetype removed,const QString &added,bool together=false);
    // All that was changed here since the last call, for the others.
    QByteArray take();
    bool changed() const {return next[me]>told || !cuts.isEmpty();}

    // A change from someone else. `edits` gets what it did to the text, also
    // when it turns out to be broken half way.
    Arrival apply(const QByteArray &change,QList<Edit> &edits);
    // How many characters written here since this copy was opened are news to someone who knows `theirs`.
    quint64 ahead(const QByteArray &theirs) const;
    // Gives up on those that still wait for others.
    void forget() {early.clear();held=0;}
    // Whose characters it adds to what is here. Empty if it cannot be read.
    QList<quint64> authors(const QByteArray &change) const;
    bool knows(const QByteArray &change) const; // Nothing in it is new here.
    // Eight bytes for what this copy knows, and eight for what it says.
    QByteArray fingerprint() const;
    // What this copy knows, and what a copy that knows `theirs` lacks.
    QByteArray known() const;
    QByteArray since(const QByteArray &theirs) const;
    QByteArray everything() const {return since({});}

    // A place that moves along with the text around it: the character before.
    Id before(qsizetype at) const;
    qsizetype place(Id id) const; // -1 for one that is not known here.

    // Takes back what was changed here, never what others did. Returns where
    // that was, or -1 if there is nothing.
    qsizetype undo(QList<Edit> &edits) {return travel(past,future,edits);}
    qsizetype redo(QList<Edit> &edits) {return travel(future,past,edits);}
    bool canUndo() const {return !past.isEmpty();}
    bool canRedo() const {return !future.isEmpty();}
    void endStep() {typing=false;} // The next change is taken back by itself.
    // Typing goes into one step while no pause is longer than this.
    static constexpr int pause=900;

    // The same text with \n for every kind of line end, and without the
    // characters that a text document keeps for itself.
    static QString plain(QString text);
    int pieces() const {return int(runs.size())-1;} // For tests.
private:
    // Characters in a row by one author, each following the one before it.
    struct Run {
        quint64 number=0,clock=0,parent=0;
        qsizetype at=0;    // In `pool`, unless it is gone.
        qsizetype shown=0; // What can be seen of this run and those below it.
        quint32 author=0,parentAuthor=0,length=0; // Authors are places in `ids`.
        quint32 left=0,right=0,up=0,rank=0;       // A treap in the order of the text.
        bool gone=false;
    };
    struct Span {quint32 author=0;quint64 number=0,length=0;};
    struct Cut {Span what;QString text;};
    struct Step {QList<Span> added;QList<Cut> removed;};
    struct Change;
    qsizetype own(quint32 r) const {return runs[r].gone?0:qsizetype(runs[r].length);}
    void sum(quint32 r) {runs[r].shown=runs[runs[r].left].shown+own(r)+runs[runs[r].right].shown;}
    void climb(quint32 r) {for (;r;r=runs[r].up) sum(r);}
    void rotate(quint32 r);
    void attach(quint32 after,quint32 r); // 0 puts it in front of all.
    quint32 first() const;
    quint32 following(quint32 r) const;
    qsizetype start(quint32 r) const;
    quint32 find(qsizetype at,quint32 &offset) const;
    quint32 holder(quint32 author,quint64 number) const;
    bool touches(quint32 author,quint64 number) const;
    quint32 split(quint32 r,quint32 offset);
    quint32 enlist(quint64 author);
    bool newer(quint32 r,quint32 offset,quint32 author,quint64 clock) const;
    void add(Run run,const QString &content,QList<Edit> *edits);
    Span write(quint32 parentAuthor,quint64 parent,const QString &text,QList<Edit> *edits);
    bool remove(Span what,QList<Edit> *edits,QList<Cut> *kept); // Of characters that are here.
    void tidy();
    Arrival merge(const QByteArray &data,QList<Edit> &edits,bool &applied,Id &lacks);
    static void trim(Run &run,quint64 known); // Without the first ones.
    static void collect(std::vector<Run> &found,const Run &run);
    static void collect(QList<Span> &gone,const Span &span);
    QByteArray pack(const std::vector<Run> &found,const QList<Span> &gone) const;
    static QHash<quint64,quint64> reading(const QByteArray &known);
    QList<Span> current(Span what) const;
    qsizetype travel(QList<Step> &from,QList<Step> &to,QList<Edit> &edits);
    std::vector<Run> runs{1};
    quint32 top=0;
    std::vector<quint64> ids;
    QHash<quint64,quint32> places;
    std::vector<std::map<quint64,quint32>> index; // For each author, their runs by first number.
    std::vector<quint64> next;                    // How many characters of each author are here.
    QString pool;
    qsizetype waste=0; // Characters in `pool` that nobody sees anymore.
    quint64 clock=0;   // Later than everything here.
    quint32 me=0;
    quint64 told=0;    // How many of the own characters take() has given out.
    QList<Span> cuts;  // And what was deleted here since.
    struct Waiting {QByteArray change;Id until;}; // The first character that it lacks.
    QList<Waiting> early;
    qsizetype held=0; // Bytes of those.
    // Text that came back through undo has new characters. The old ones lead there.
    std::map<std::pair<quint32,quint64>,std::pair<quint64,quint64>> revived;
    QList<Step> past,future;
    QElapsedTimer last;
    bool typing=false,erasing=false;
    qsizetype caret=0;
};
}
