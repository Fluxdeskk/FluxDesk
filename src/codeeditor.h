#pragma once
#include "shareddocs.h"
#include "syntax.h"
#include <QHash>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTimer>
#include <array>
#include <vector>

namespace flux {
// How code looks on this computer. Everyone in a document picks their own.
struct CodeTheme {
    QString id,name;
    bool dark=false;
    QColor paper,ink,margin,numbers,line,selection,selected,found,current,pair,guide;
    std::array<QColor,Syntax::looks> looks;
    static const QList<CodeTheme> &all();
    // An empty id follows FluxDesk itself: light, dark and strong contrast.
    static const CodeTheme &find(const QString &id);
    // Of a person in a document, to be read on this paper.
    QColor person(int color) const;
};
// What a person sets for their own window.
struct CodeLook {
    QString theme,font;
    int size=14;
    bool wrap=false,numbers=true,blanks=false,guides=true,pairs=true;
    static CodeLook load();
    void save() const;
};
// A shared document on the screen. Changes made here go into the document, and
// what others change comes from there, so both always have the same text.
class CodeEditor final : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit CodeEditor(QWidget *parent=nullptr);
    ~CodeEditor() override;
    void setDoc(SharedDoc *doc);
    SharedDoc *doc() const {return shared;}
    // Where someone is in the text: the cursor, the other end of the selection and the first line on the screen.
    struct Spot {int head=0,tail=0,top=0;};
    Spot spot() const;
    void setSpot(const Spot &spot); // As near as the text allows by now.
    const Syntax::Language &language() const {return *grammar;} // As chosen, or as it seems to be.
    void setLook(const CodeLook &look);
    const CodeLook &look() const {return style;}
    const CodeTheme &theme() const {return *colors;}
    void refreshTheme(); // FluxDesk itself turned light or dark.

    void undo();
    void redo();
    void toggleComment();
    void indent(bool more);
    void moveLines(bool down);
    void copyLines(bool down);
    void deleteLines();
    void goTo(int line,int column=0); // Both from 1.
    void goToPerson(quint64 id);
    void follow(quint64 id); // Scrolls along with them until something is done here. 0 ends it.
    quint64 followed() const {return following;}

    struct Search {
        QString text;
        bool cases=false,words=false,pattern=false;
        bool operator==(const Search &) const=default;
    };
    void search(const Search &what); // Marks all of them. An empty text ends it.
    bool step(bool back);            // To the next one.
    bool replaceOne(const QString &with);
    int replaceAll(const QString &with);
    int matchCount() const {return int(matches.size());}
    int matchIndex() const; // From 1, or 0 if the selection is none.
    bool badPattern() const {return badSearch;}
    bool hardPattern() const {return hardSearch;} // It would take too long, so not all is found.

    void paintMargin(QPaintEvent *event);
    int marginWidth() const;
    void selectLines(int from,int to);
    int lineAt(int y) const;
    // A line of more characters takes seconds to show, and that again with every change.
    static constexpr qsizetype longest=500000;
    static bool tooLong(QStringView text);
signals:
    void moved();             // The cursor or the selection.
    void languageChanged();
    void lookChanged();       // By the wheel or a key.
    void matchesChanged();
    void locked();            // Someone tries to write where they may only look.
    void followEnded();
    void filesDropped(const QStringList &files);
    void overlong(bool shown); // A line like that has come into the document, or someone pastes one.
protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool event(QEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    bool canInsertFromMimeData(const QMimeData *source) const override;
    void insertFromMimeData(const QMimeData *source) override;
    QMimeData *createMimeDataFromSelection() const override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
private:
    void typed(int at,int removed,int added);
    void follow(const QList<SharedText::Edit> &edits,qsizetype caret);
    void change(const QList<SharedText::Edit> &edits); // Several places at once, as one step.
    void setRights();
    void tellPlace();
    void applyLook();
    void findLanguage();
    QString textOf(int at,int length) const;
    QString unit() const; // One step of indentation.
    int widthOf(QStringView space) const;
    QString space(int width) const;
    bool pressEnter();
    bool pressPair(QChar c);
    bool pressBackspace();
    bool pressTab(bool back);
    bool pressHome(bool select);
    QPair<int,int> chosenLines() const;
    // Colors. States are known for the first `known` lines, and `painted` says
    // which lines have theirs.
    void colorChanged(int at,int added);
    void colorAll();
    int colorTo(int line,qint64 until);
    void colorShown();
    QList<Syntax::Part> parts(const QTextBlock &block) const;
    int partner(int at,bool forward,QChar own,QChar other) const;
    void findPair();
    void findMatches();
    QRectF caretRect(int at) const;
    void paintRange(QPainter &p,const QTextBlock &block,const QRectF &box,int from,int to,const QColor &color) const;
    void labelTimer();
    QPointer<SharedDoc> shared;
    const Syntax::Language *grammar;
    const CodeTheme *colors;
    CodeLook style;
    std::array<QTextCharFormat,Syntax::looks> formats;
    QWidget *margin;
    bool applying=false,composing=false;
    int known=0;
    std::vector<char> painted;
    QTimer coloring,searching,guessing,labels;
    QPair<int,int> pairAt{-1,-1};
    Search wanted;
    QList<QPair<int,int>> matches;
    bool badSearch=false,hardSearch=false,reloading=false;
    void reload();
    std::pair<int,int> shownOf(const QTextBlock &block,const QRectF &box,const QRectF &area) const;
    QList<QTextCursor> closers; // Behind each bracket that came by itself.
    quint64 following=0;
    struct Seen {qsizetype head=-1;qint64 moved=0;};
    QHash<quint64,Seen> seen;
    quint64 pointed=0; // The person whose cursor is under the mouse.
    int wheel=0;
};
}
