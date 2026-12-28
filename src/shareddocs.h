#pragma once
#include "docflow.h"
#include "sharedtext.h"
#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <memory>

// Text and code that everyone in a session writes together, each in a FluxDesk
// of their own. A document belongs to who made it, stays on every computer it
// was shared with, and goes from one connection to the next, so the host of a
// session brings all of its viewers together. There is no server, and no limit
// on documents, people or time.
namespace flux {
class DocLine;
class SharedDocs;
// Someone who has the document in their FluxDesk now.
struct DocPerson {
    quint64 id=0;
    QString name;
    int color=0; // Everyone in a document has another one. See codeeditor.h.
    bool me=false,owner=false,edits=true,looks=false; // `looks`: in a window of theirs.
    qsizetype head=-1,tail=-1; // The cursor, and where the selection began.
    int moves=0; // How often they moved it.
};
class SharedDoc final : public QObject {
    Q_OBJECT
public:
    ~SharedDoc() override;
    const QByteArray id;
    QString text() const {return copy->text();}
    QString text(qsizetype at,qsizetype length) const {return copy->text(at,length);}
    qsizetype size() const {return copy->size();}
    // A change by the person here, which the caller shows already. Undo takes
    // it back along with the one before if they belong `together`.
    void edit(qsizetype at,qsizetype removed,const QString &added,bool together=false);
    void undo() {travel(true);}
    void redo() {travel(false);}
    bool canUndo() const {return copy->canUndo();}
    bool canRedo() const {return copy->canRedo();}
    void endStep() {copy->endStep();}

    // What everyone in the document has in common besides the text.
    QString title() const {return QString::fromUtf8(traits.value(titleKey).value);}
    QString language() const {return QString::fromUtf8(traits.value(languageKey).value);} // Empty: found out from title and text.
    int indent() const {return qBound(1,traits.value(indentKey).value.mid(1).toInt(),16);}
    bool tabs() const {return traits.value(indentKey).value.startsWith('t');} // Indented with tabs rather than spaces.
    bool crlf() const {return traits.value(lineEndKey).value=="crlf";} // In files. In here lines end with \n.
    void setTitle(const QString &title) {set(titleKey,title.simplified().left(200).toUtf8());}
    void setLanguage(const QString &language) {set(languageKey,language.toUtf8());}
    void setIndent(int width,bool tabs) {set(indentKey,(tabs?"t":"s")+QByteArray::number(qBound(1,width,16)));}
    void setCrlf(bool on) {set(lineEndKey,on?"crlf":"lf");}

    // Who may write. Only the owner decides that, and always may.
    bool mine() const {return owned;}
    QString owner() const {return ownerName;}
    bool editable() const {return !loading() && permits(self);}
    bool everyoneEdits() const {return everyone;}
    void setEveryoneEdits(bool on);
    void setEdits(quint64 person,bool on);

    // With whom. `with` is null for the viewers of this computer.
    bool sharedWith(const DocLine *with) const;
    bool live() const;
    bool loading() const {return waiting;} // The text is on its way here.
    QList<DocPerson> people() const; // The person here first.
    QStringList awaited() const;     // It goes on with them when they connect again,
    void stopWaiting();              // unless the person here ends that.
    void place(qsizetype head,qsizetype tail); // The cursor of the person here.
    void look(bool on);
    bool looks() const {return looking;}

    // Where Save puts it on this computer, how the text is written there, and
    // what that file looked like when it was last read or written here.
    QString file,format,mark;
    void setFile(const QString &path,const QString &as,const QString &looks);
    qint64 changedAt() const {return changed;}
    QString problem() const {return unsaved;} // Why it could not be saved, until it can.
    bool isNew() const {return fresh;}        // From someone, and not looked at yet.
    bool everShared() const {return !owned || !partners.isEmpty();} // Others may have a copy.
signals:
    // Not by edit(). `caret` is where undo took place, or -1.
    void edited(const QList<flux::SharedText::Edit> &edits,qsizetype caret);
    void traitsChanged();
    void accessChanged();
    void peopleChanged();
    void cursorsChanged();
    void sharingChanged(); // Also when the text has arrived.
    // What was written here came after it was turned to view only. `copy` is a
    // document of its own with that, if it was more than the last letters.
    void refused(const QByteArray &copy);
    void problemChanged();
private:
    friend class SharedDocs;
    friend class DocLine;
    static constexpr quint8 titleKey=1,languageKey=2,indentKey=3,lineEndKey=4;
    // The last one who set it wins, and all agree on who that was.
    struct Trait {quint64 clock=0,by=0;QByteArray value,sign;};
    struct Other {QString name;DocLine *line=nullptr;bool looks=false,placed=false;SharedText::Id head,tail;int moves=0;};
    // Who is at the other end, once they answered, and what the offer told them.
    struct Tie {
        quint64 person=0;
        bool live=false;
        QByteArray told,traits,access,route;
        QList<quint64> way;  // Over whom they reach the owner.
        bool wants=false;    // They want all of the text, signed by someone who may write,
        bool hopes=false;    // and it is wanted here, from there.
        bool soon=false;     // The next fingerprint from there counts at once.
        QByteArray doubt;    // Both fingerprints when they were not the same,
        int asked=0,resets=0; // and what was done about that.
        qint64 begged=0;
        // They have a way to the owner that does not lead through `here`.
        bool guides(quint64 here) const {return !way.isEmpty() && !way.contains(here);}
    };
    // Someone it was shared with before. The last secrets of both prove that it is them again.
    struct Partner {QList<QByteArray> secrets;bool leads=false;quint64 person=0;QString name;qint64 until=0;};
    SharedDoc(SharedDocs *docs,const QByteArray &id);
    void set(quint8 key,const QByteArray &value);
    bool take(quint8 key,const Trait &trait);
    void travel(bool back);
    bool permits(quint64 person) const {return person==chief || everyone!=exceptions.contains(person);}
    // A change that the person here made, or vouches for. A host who may only
    // look brings what its viewers wrote, and names nobody.
    QByteArray own(const QByteArray &change,bool host=false) const;
    bool wrote(quint64 who,const QByteArray &body) const; // They signed it.
    QByteArray keyOf(quint64 who) const;
    QByteArray setting(quint8 key,const Trait &trait) const; // What someone signs with it.
    static QByteArray tell(quint8 key,const Trait &trait);
    void spread(char kind,const QByteArray &body,const DocLine *but=nullptr);
    void flush();
    void soon();
    void touch(); // Has to be saved.
    void tellCursor();
    QByteArray aboutMe();         // The next one, which counts more than those before.
    void announce(); // To everyone.
    void need(quint64 who,quint64 clock);
    QByteArray allTraits() const;
    bool readAccess(const QByteArray &body);
    void announceAccess(const QSet<DocLine *> &before);
    QSet<DocLine *> writers() const;            // Those at the other end of a line who may write.
    void welcome(const QSet<DocLine *> &before); // Whoever may from now on can have something that did not count until now.
    void begin(const QString &text); // Without a way back to before.
    // False if nothing is new in it. `more`: what the person here has on top of that, if they may write.
    bool startOver(const QByteArray &state,QByteArray &more);
    void drop(DocLine *line,bool ended);
    void takeIn(const QString &file); // What another program wrote there since.
    Partner &partner(DocLine *line,quint64 person,bool &met);
    bool expects(quint64 person) const; // They had it lately.
    bool brought(quint64 person) const; // It came here from them.
    void become(const QByteArray &secret); // Someone with this key.
    void another();                        // Someone else, as a copy of this profile is here too.
    void rule();                           // The owner signs what counts from now on.
    void compare(DocLine *line,const QByteArray &theirs);
    void recolor();
    QByteArray header(const QByteArray &stamp) const;
    void readHeader(const QByteArray &data);
    SharedDocs *const docs;
    std::unique_ptr<SharedText> copy;
    QMap<quint8,Trait> traits;
    quint64 traitClock=0;
    bool owned=true;
    QString ownerName;
    // Everyone has a key for this document only, and their number comes from it.
    // So nobody can come as someone else. The number of the document comes from
    // the key of its owner, who signs the rules. Whoever changes something signs
    // that as well, so all of it can come by any way, also through someone who
    // may only look.
    QByteArray secret,key,ownerKey,salt,rules;
    quint64 self=0,chief=0; // The person here, and the owner.
    bool everyone=true;
    QSet<quint64> exceptions;
    quint32 accessCount=0; // Of the owner's decisions. The latest one counts.
    QHash<DocLine *,Tie> ties;
    DocLine *path=nullptr; // The way to the owner, while there is one,
    DocLine *lead=nullptr; // and the best one of those whose word counts here.
    bool led() const; // By someone with a way to the owner. Until the text is here, whoever brings it leads without one.
    DocLine *guide() const {return led() || !path?lead:path;}
    QList<quint64> way() const; // Over whom the owner is reached from here, with the person here first.
    QByteArray route() const;   // The same as a message.
    void follow();              // Finds the way again.
    void ask(const DocLine *before); // What a new guide knows and the one before did not.
    bool withViewers=false,waiting=false,looking=false;
    QHash<quint64,Other> others;
    // Everyone counts what they say about themselves. Nobody passes on what is
    // no news, or it would go round for ever where connections form a ring.
    // Whoever lost sight of someone who is still there asks them to say it again.
    struct Seen {quint64 clock=0,asked=0;QByteArray key;quint64 via=0;}; // `via`: whose line they came over first.
    QHash<quint64,Seen> seen;
    quint64 presence=0;
    QHash<quint64,int> colors;
    QList<Partner> partners;
    qint64 created=0,changed=0;
    QByteArray stamp; // Of the file as this process last saw it.
    QString unsaved;
    bool dirty=false,kept=false,writing=false,fresh=false;
    bool untouched=true; // A new one that nobody has done anything with is not saved.
    bool apart=false;    // Something was written here while there was no way to the owner.
    SharedText::Id head,tail;
    bool placed=false;
    QByteArray toldCursor;
    QTimer sending,cursorTimer,calm,again; // `calm`: nobody has changed anything for a while. `again`: someone lost sight of the person here.
    qint64 sentAt=0;
};

// Someone or a computer that documents can be shared with now.
struct DocCircle {
    // None for the viewers of this computer, who are all in one circle. Those
    // whose FluxDesk is older are left out of it, and named one by one.
    DocLine *line=nullptr;
    QString name;
    bool able=true; // Not if their FluxDesk is older or on a phone, or a workspace keeps it off.
    int count=1;
    bool pending=false; // They came a moment ago, so whether they can is still open.
    QString device={};  // The number of their computer, see Saved::ownId(). Empty up to 1.0.2, and for several.
    QString label() const {return device.isEmpty()?name:name+" ("+device+")";}
};
class SharedDocs final : public QObject {
    Q_OBJECT
public:
    // Those of the person at this computer.
    static SharedDocs &here();
    explicit SharedDocs(const QString &folder,QObject *parent=nullptr);
    ~SharedDocs() override;
    struct Entry {
        QByteArray id;
        QString title,language,from; // `from` is empty for one's own.
        qint64 changed=0;
        qsizetype size=0;
        bool live=false,fresh=false; // `fresh`: shared by someone and not looked at yet.
    };
    // All that are on this computer, the latest first.
    QList<Entry> entries() const;
    int freshCount() const;
    SharedDoc *create(const QString &title={},const QString &text={});
    SharedDoc *open(const QByteArray &id); // Null if it cannot be read.
    SharedDoc *duplicate(const SharedDoc *doc);
    void remove(const QByteArray &id); // Here only. Whoever has it keeps it.
    // The text of a document as saved, without opening it. Any thread.
    static QString read(const QString &path);
    QString path(const QByteArray &id) const;
    QString folder() const {return place;}
    QList<DocCircle> circles() const;
    // Goes to those who are here now, and to whoever joins them. Once all have
    // left, the next one is someone else.
    void share(SharedDoc *doc,DocLine *with,bool on);
    SharedDoc *latest(const DocLine *with); // Of those in this circle.
    bool viewersReady() const; // Someone who views this computer can write along.
    bool viewersThere() const;
    QList<QPointer<DocLine>> viewersHere() const;
    DocLine *lineTo(const QString &computer) const; // Viewed from here, by the name it has here. None if two have it.
    // A document that both have already, though not from the last day, goes on
    // together only when the person here agrees, by sharing it with them. It
    // may say things by now that are not for them.
    DocLine *asking(const SharedDoc *doc) const;
    QString asked(const SharedDoc *doc) const; // Who has to agree over there.
    void decline(SharedDoc *doc);              // The person here does not agree.
    bool news(const DocLine *with) const;
    // A workspace can keep all of this off.
    bool allowed() const {return permitted;}
    void setAllowed(bool on);
    // What the others see.
    QString myName() const;
    void setMyName(const QString &name);
    void saveAll();
    // Another program of this person had the documents until now.
    void reload();
    // How new documents begin.
    struct Defaults {QString language;int indent=4;bool tabs=false,crlf=false,everyone=true;};
    static Defaults defaults();
    static void setDefaults(const Defaults &defaults);
signals:
    void listChanged();
    void circlesChanged();
    // Someone shared it here. `line` leads to them.
    void arrived(flux::SharedDoc *doc,flux::DocLine *line);
    void allowedChanged(bool on);
private:
    friend class SharedDoc;
    friend class DocLine;
    // What the start of a file says.
    struct Record {Entry entry;QList<SharedDoc::Partner> partners;};
    void scan() const;
    void save(SharedDoc *doc);
    void settle(); // Lets go of documents that nobody needs open.
    void enlist(SharedDoc *doc);
    void soon() {listing.start();}
    const QString place;
    QString called; // Empty: the name of this computer.
    bool personal=false; // Of here().
    bool permitted=true;
    QHash<QByteArray,SharedDoc *> documents;
    mutable QHash<QByteArray,Record> known;
    mutable bool scanned=false;
    QList<DocLine *> lines;
    QTimer saving,listing,settling;
    QThreadPool writer; // One at a time, in order.
};

// One connection to another FluxDesk. Whoever makes it carries the messages.
class DocLine final : public QObject {
    Q_OBJECT
public:
    // `hosting`: the other side is a viewer of this computer.
    DocLine(SharedDocs *docs,bool hosting,const QString &name,QObject *parent=nullptr);
    ~DocLine() override;
    // `known`: people here call it that. Otherwise the name they give
    // themselves counts, once they share something.
    void setName(const QString &name,bool known);
    QString name() const {return title;}
    bool viewer() const {return hosting;}
    SharedDocs *owner() const {return docs;}
    // Whether both sides know shared documents and may use them. It is ready
    // once the other side has said hello.
    void setAble(bool on);
    void bind(const QByteArray &connection) {bound=connection;} // What stands for this connection and no other. See Link::documentsReady().
    bool ready() const {return able && confirmed;}
    // Whether someone is there at all, able or not.
    void setLive(bool on);
    bool reached() const {return live || able;}
    bool pending() const;
    inline static int grace=6000; // Milliseconds for someone who came to say what they can. Only tests change it.
    void receive(const QByteArray &message);
    // Larger ones go in pieces of this size, the way of files.
    static constexpr int piece=30000;
signals:
    void send(const QByteArray &message,bool large);
    void readyChanged(bool on);
    void renamed();
    void broken(); // The other side sends what no FluxDesk sends.
private:
    friend class SharedDoc;
    friend class SharedDocs;
    void post(const QByteArray &doc,char kind,const QByteArray &body);
    void pump();
    void present(SharedDoc *doc,bool answer);
    void begin(SharedDoc *doc,bool answer=false); // Offers it, or answers an offer.
    void withdraw(const QByteArray &doc);         // What has not gone out yet.
    void account(SharedDoc *doc,const QByteArray &known); // All that the other side lacks.
    void bring(SharedDoc *doc,const QByteArray &change,quint8 flags=0);
    void restart(SharedDoc *doc,const QByteArray &state); // From this text, which counts more than the one here.
    void beg(SharedDoc *doc);                             // For all of it, signed by someone who may write.
    bool counts(SharedDoc *doc,quint8 key,const SharedDoc::Trait &trait);
    void introduce(SharedDoc *doc); // Everyone who is not there themselves.
    void arrive(const QByteArray &doc,quint32 number,const QByteArray &message);
    void handle(const QByteArray &doc,char kind,const QByteArray &body);
    bool take(const QByteArray &message);
    void greeted(const QByteArray &body);
    void resume(const QByteArray &body);
    void shared(const QByteArray &doc,const QByteArray &body);
    void text(SharedDoc *doc,const QByteArray &body);
    void person(SharedDoc *doc,const QByteArray &body);
    void refuse(SharedDoc *doc);
    void consumed(qsizetype bytes,bool large,bool now);
    void fail(const char *why);
    void hello();
    void end();
    QByteArray fresh(const QByteArray &doc) const; // The secret of this connection.
    SharedDocs *docs; // None once those are gone.
    const bool hosting;
    QString title,device;
    bool named=false,able=false,live=false;
    qint64 since=0;
    QSet<QByteArray> offered,unanswered; // By someone here, and of those the ones they have to agree to.
    QList<QByteArray> asks;              // What they offered that is here already.
    // Random numbers of this side and of the other. Each hello names both, and
    // only the one that names the own number makes the connection ready. So
    // nothing from an earlier beginning is taken for something new. `early`
    // keeps a hello that came too soon.
    QByteArray nonce,theirNonce,early,bound;
    bool confirmed=false;
    QByteArray proof(const QByteArray &secret,const QByteArray &doc,bool mine) const;
    QByteArray claim(const QByteArray &doc,bool mine) const; // What someone signs to show who they are, for this connection only.
    // Asking for much costs little, so the other side gets an answer to each of these some times a second.
    void unhurried(const QByteArray &doc,char kind,const QByteArray &body);
    void answer(SharedDoc *doc,char kind,const QByteArray &body);
    struct Asked {qint64 last=0;bool planned=false;QByteArray body;};
    QHash<QByteArray,Asked> asked;
    int brought=0; // New documents from there.
    // What waits to go, by document, so that a large one does not hold up the
    // others. Every message of a document has a number, as the two ways to the
    // other side do not keep the order between them.
    struct Message {char kind=0;QByteArray body;};
    struct Going {QList<Message> messages;quint32 count=0;qsizetype at=0;};
    struct Coming {quint32 next=0;QMap<quint32,QByteArray> early;QByteArray part;};
    QHash<QByteArray,Going> going;
    QList<QByteArray> turns;
    QHash<QByteArray,Coming> coming;
    qsizetype kept=0; // Bytes in `coming`.
    qsizetype queued=0; // Bytes in `going` that nothing later replaces.
    // Bytes, and how many of them the other side took. Each message counts for
    // at least a few kilobytes, as the way for small ones takes only so many.
    quint64 sentSmall=0,sentLarge=0,heardSmall=0,heardLarge=0;
    quint64 tookSmall=0,tookLarge=0,toldTook=0;
    void depart(const QByteArray &piece); // Of a large one.
    DocFlow flow;                         // How many of those go out before that.
    QElapsedTimer clock;
    struct Refusal {qint64 last=0;bool planned=false;int broken=0,forged=0;};
    QHash<QByteArray,Refusal> refusals;
};
}
