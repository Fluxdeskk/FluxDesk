#include "syntax.h"
#include "syntaxes.h"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVarLengthArray>
#include <algorithm>
#include <memory>
#include <vector>

namespace flux::Syntax {
namespace {
// What a line leaves open: which kind of thing, 16 bits more about it, and for
// languages that contain others, which part of the text this is.
enum Open : int { Nothing=0, Block=1, Text=16, RawC=40, RawHash=41, Bracket=42, BracketComment=43, Document=44, Scalar=45 };
constexpr int state(int what,int more=0,int mode=0) {return what|(more&0xffff)<<8|mode<<24;}
constexpr int whatOf(int s) {return s&0xff;}
constexpr int moreOf(int s) {return s>>8&0xffff;}
constexpr int modeOf(int s) {return s>>24&0x7f;}

struct Quote {QStringView open,close;bool lines,slash,twice;};
const Quote &quote(char letter) {
    static const Quote all[]={
        {u"\"\"\"",u"\"\"\"",true,true,false},{u"'''",u"'''",true,true,false},{u"\"",u"\"",false,true,false},{u"'",u"'",false,true,false},
        {u"`",u"`",true,true,false},{u"`",u"`",true,false,false},{u"\"",u"\"",true,true,false},{u"'",u"'",true,false,false},
        {u"'",u"'",true,false,true},{u"\"",u"\"",false,false,true},{u"@\"",u"\"",true,false,true},{u"'",u"'",false,false,true}};
    return all[letter-'a'];
}
// What stays between two lines about the end mark of a text.
int digest(QStringView word) {
    quint32 h=2166136261u;
    for (const auto c:word) h=(h^c.unicode())*16777619u;
    return int((h^h>>16)&0xffff);
}
bool letter(QChar c) {return c.isLetter() || c=='_';}
bool sign(QChar c) {return c.isLetterOrNumber() || c=='_';}
bool number(QChar c) {return c>='0' && c<='9';}

struct Rules {
    explicit Rules(const Grammar &g):g(g) {
        const auto split=[](const char *words){return QString::fromLatin1(words).split(' ',Qt::SkipEmptyParts);};
        line=split(g.line);prefixes=split(g.prefixes);
        const auto pairs=split(g.block);
        for (int i=0;i+1<pairs.size();i+=2) block.append({pairs[i],pairs[i+1]});
        for (const auto &[list,look]:{std::pair{g.keywords,Look::Keyword},{g.types,Look::Type},{g.constants,Look::Constant}})
            for (const auto &word:split(list)) {store.append(word);words.insert(store.last(),look);}
        const auto id=QByteArrayView(g.id);
        lisp=has(Dash) && line.contains(";");
        shell=id=="bash";swift=id=="swift";rust=id=="rust";variables=id=="erlang" || id=="prolog";
        primes=id=="haskell" || id=="ocaml" || id=="fsharp" || id=="elm";
        atVariable=(g.flags&(NoCase|HashBrace)) || id=="perl";
        script=id=="javascript" || id=="typescript" || id=="java" || id=="qml" || id=="scala";
        asks=id=="ruby" || id=="crystal" || id=="elixir";
        make=id=="makefile";
    }
    bool has(quint32 flag) const {return g.flags&flag;}
    bool quotesHave(char letter) const {return QByteArrayView(g.quotes).contains(letter);}
    // The words point into the texts of the list, which keep their place.
    Look look(QStringView word) const {
        if (!has(NoCase)) return words.value(word);
        QVarLengthArray<QChar,48> low;
        for (const auto c:word) low.append(c.toLower());
        return words.value(QStringView(low.constData(),low.size()));
    }
    const Grammar &g;
    QStringList line,prefixes,store;
    QList<std::pair<QString,QString>> block;
    QHash<QStringView,Look> words;
    bool lisp,shell,swift,rust,variables,primes,atVariable,script,asks,make;
};
const Rules &rules(int index) {
    static std::vector<std::unique_ptr<Rules>> all(static_cast<size_t>(grammarCount));
    auto &r=all[size_t(index)];
    if (!r) r=std::make_unique<Rules>(grammars[index]);
    return *r;
}
int indexOf(QStringView id) {
    static const auto places=[]{QHash<QString,int> h;for (int i=0;i<grammarCount;++i) h.insert(QString::fromLatin1(grammars[i].id),i);return h;}();
    return places.value(id.toString(),0);
}

class Pen {
public:
    Pen(const Rules &rules,QStringView text,QList<Part> &parts):r(rules),s(text),out(parts) {}
    // Colors s from `i` to `end`. Returns the next state.
    int code(qsizetype i,qsizetype end,int open);
    int codeOn(qsizetype i,qsizetype end,int open);
    // A line can hold thousands of such texts, so they are not calls within calls.
    int later(qsizetype at,int open) {onAt=at;onOpen=open;return 0;}
    qsizetype onAt=-1;
    int onOpen=0;
    int markup(int open);
    int markdown(int open);
    int style(int open);
    int json(int open);
    int yaml(int open);
    int tex();
    int diff();
private:
    void put(qsizetype from,qsizetype to,Look look) {
        if (to<=from || look==Look::Plain) return;
        if (!out.isEmpty() && out.last().look==look && out.last().at+out.last().length==from) out.last().length+=int(to-from);
        else out.append({int(from),int(to-from),look});
    }
    bool here(qsizetype i,QStringView what) const {return s.mid(i,what.size())==what;}
    QChar at(qsizetype i) const {return i>=0 && i<s.size()?s[i]:QChar();}
    qsizetype blank(qsizetype i) const {while (i<s.size() && s[i].isSpace()) ++i;return i;}
    qsizetype wordEnd(qsizetype i) const {while (i<s.size() && sign(s[i])) ++i;return i;}
    qsizetype variable(qsizetype i,qsizetype end) const;
    qsizetype text(qsizetype i,qsizetype end,int what,int more,bool &closed);
    qsizetype comment(qsizetype i,qsizetype end,int pair,int &depth);
    qsizetype figures(qsizetype i,qsizetype end) const;
    void inline_(qsizetype i,qsizetype end);
    const Rules &r;
    QStringView s;
    QList<Part> &out;
};
// Behind a variable that begins with $ at i, or i if there is none.
qsizetype Pen::variable(qsizetype i,qsizetype end) const {
    const auto c=at(i+1);
    if (letter(c)) return std::min(wordEnd(i+1),end);
    if (c=='{' || (c=='(' && r.make)) {
        const auto close=s.indexOf(c=='{'?u'}':u')',i+2);
        return close>=0 && close<end?close+1:i;
    }
    return i+1<end && (number(c) || (r.has(Dollar) && QStringView(u"@?#*!$<^-").contains(c) && (r.shell || r.make)))?i+2:i;
}
// The rest of a text in quotes. `more`: 1 for {...} inside, 2 if \ is nothing special.
qsizetype Pen::text(qsizetype i,qsizetype end,int what,int more,bool &closed) {
    const char kind=char('a'+what-Text);
    const auto &q=quote(kind);
    const bool slash=q.slash && !(more&2),single=q.open.endsWith(u'\'');
    const bool dollars=r.has(Dollar) && !single,braces=r.has(Brace) && (r.script?kind=='e':!single),hashes=r.has(HashBrace) && !single;
    auto from=i;
    const auto take=[&](qsizetype to,Look look){put(from,i,Look::String);put(i,to,look);i=from=to;};
    closed=false;
    while (i<end) {
        const auto c=s[i];
        if (slash && c=='\\') {
            if (r.swift && at(i+1)=='(') {
                const auto close=s.indexOf(u')',i);
                take(close>=0 && close<end?close+1:end,Look::Variable);continue;
            }
            auto to=i+2;
            const auto next=at(i+1);
            const int digits=next=='x'?2:next=='u'?4:next=='U'?8:0;
            if (digits && at(i+2)=='{') {const auto close=s.indexOf(u'}',i);to=close>=0?close+1:to;}
            else for (int n=0;n<digits && to<end && s[to].isLetterOrNumber();++n) ++to;
            take(std::min(to,end),Look::Escape);continue;
        }
        if (here(i,q.close)) {
            if (q.twice && here(i+q.close.size(),q.close)) {take(std::min(i+2*q.close.size(),end),Look::Escape);continue;}
            i+=q.close.size();closed=true;break;
        }
        if (c=='$' && (dollars || (braces && at(i+1)=='{'))) if (const auto to=variable(i,end);to>i) {take(to,Look::Variable);continue;}
        if ((c=='#' && hashes && at(i+1)=='{') || (c=='{' && (more&1) && at(i+1)!='{' && at(i-1)!='{')) {
            const auto close=s.indexOf(u'}',i);
            if (close>=0 && close<end) {take(close+1,Look::Variable);continue;}
        }
        ++i;
    }
    put(from,std::min(i,end),Look::String);
    if (!closed && !q.lines) closed=true; // It ends with the line, finished or not.
    return std::min(i,end);
}
qsizetype Pen::comment(qsizetype i,qsizetype end,int pair,int &depth) {
    const auto from=i;
    const auto &[open,close]=r.block[pair];
    while (i<end && depth) {
        if (here(i,close)) {--depth;i+=close.size();}
        else if (r.has(Nested) && here(i,open)) {++depth;i+=open.size();}
        else ++i;
    }
    i=std::min(i,end);
    put(from,i,Look::Comment);
    return i;
}
qsizetype Pen::figures(qsizetype i,qsizetype end) const {
    const bool based=s[i]=='0' && QStringView(u"xXbBoO").contains(at(i+1));
    if (based) i+=2;
    while (i<end) {
        const auto c=s[i];
        if (c.isLetterOrNumber() || c=='_') {
            if (!based && (c=='e' || c=='E') && (at(i+1)=='+' || at(i+1)=='-') && number(at(i+2))) i+=2;
            ++i;
        } else if ((c=='.' && number(at(i+1)) && !based) || (c=='\'' && at(i+1).isLetterOrNumber() && r.has(Directive))) i+=2;
        else break;
    }
    return std::min(i,end);
}

int Pen::code(qsizetype i,qsizetype end,int open) {
    for (;;) {
        onAt=-1;
        const int left=codeOn(i,end,open);
        if (onAt<0) return left;
        i=std::exchange(onAt,-1);open=onOpen;
    }
}
int Pen::codeOn(qsizetype i,qsizetype end,int open) {
    // First what the line before left open.
    const int what=whatOf(open),more=moreOf(open);
    if (what>=Block && what<Block+r.block.size()) {
        int depth=std::max(1,more);
        i=comment(i,end,what-Block,depth);
        if (depth) return state(what,depth);
    } else if (what>=Text && what<Text+12) {
        bool closed=false;
        i=text(i,end,what,more,closed);
        if (!closed) return open;
    } else if (what==RawC || what==RawHash || what==Bracket || what==BracketComment) {
        const auto look=what==BracketComment?Look::Comment:Look::String;
        const auto from=i;
        bool closed=false;
        for (;i<end && !closed;++i) {
            if (what==RawC && s[i]==')') {
                const auto close=s.indexOf(u'"',i);
                if (close>=0 && close-i<=17 && digest(s.mid(i+1,close-i-1))==more) {i=close;closed=true;}
            } else if (what==RawHash && s[i]=='"') {
                int n=0;while (n<more && at(i+1+n)=='#') ++n;
                if (n==more) {i+=n;closed=true;}
            } else if (what>=Bracket && s[i]==']') {
                int n=0;while (n<more && at(i+1+n)=='=') ++n;
                if (n==more && at(i+1+n)==']') {i+=n+1;closed=true;}
            }
        }
        i=std::min(i,end);
        put(from,i,look);
        if (!closed) return open;
    } else if (what==Document) {
        const auto start=blank(i),stop=wordEnd(start);
        if (stop>start && digest(s.mid(start,stop-start))==more && (stop==end || QStringView(u";,)").contains(s[stop]))) {put(start,stop,Look::Meta);i=stop;}
        else {
            auto from=i;
            for (;i<end;++i) if (s[i]=='$' && (r.has(Dollar) || r.has(Brace))) if (const auto to=variable(i,end);to>i) {put(from,i,Look::String);put(i,to,Look::Variable);from=to;i=to-1;}
            put(from,end,Look::String);
            return open;
        }
    }
    // Whole lines.
    const auto first=blank(i);
    if (r.has(Sections) && at(first)=='[') {
        const auto close=s.indexOf(u']',first);
        if (close>0) {i=close+1;while (at(i)==']') ++i;put(first,i,Look::Heading);}
    } else if (r.has(Keys) && !what) {
        auto to=first;
        while (to<end && (sign(s[to]) || QStringView(u"-./ \"'").contains(s[to])) && (s[to]!=' ' || !QStringView(u":=").contains(at(blank(to))))) ++to;
        const auto mark=blank(to);
        if (to>first && mark<end && (s[mark]=='=' || s[mark]==':') && !(s[mark]==':' && r.make && s.mid(first,to-first).contains(u' '))) {
            if (const auto look=r.look(s.mid(first,wordEnd(first)-first));look!=Look::Keyword) {put(first,to,Look::Attribute);i=to;}
        }
    }
    int after=Nothing,afterMore=0;       // Opened here, and begins on the next line.
    QChar before=i>0?at(i-1):QChar();    // The last sign that counts.
    Look last=Look::Plain;               // The look of the last word,
    QStringView lastWord;                // and that word.
    bool names=false;                    // It announces a name: "class" or "def".
    while (i<end) {
        const auto c=s[i];
        if (c.isSpace()) {++i;continue;}
        // Comments.
        bool taken=false;
        for (const auto &mark:r.line) {
            const bool word=mark[0].isLetter();
            if (!(r.has(NoCase)?s.mid(i,mark.size()).compare(mark,Qt::CaseInsensitive)==0:here(i,mark))) continue;
            if (word && (sign(at(i-1)) || sign(at(i+mark.size())))) continue;
            if (r.has(Apart) && i>0 && !s[i-1].isSpace()) continue;
            if (mark=="--" && r.quotesHave('L') && at(i+2)=='[') continue; // Maybe a longer one.
            put(i,end,Look::Comment);i=end;taken=true;break;
        }
        if (taken) break;
        for (int n=0;n<r.block.size();++n) if (here(i,r.block[n].first)) {
            if (r.block[n].first.startsWith('=') && i) continue; // Ruby's begin only at the start of a line.
            const auto size=r.block[n].first.size();
            int depth=1;
            put(i,i+size,Look::Comment);
            i=comment(i+size,end,n,depth);
            if (depth) return state(Block+n,depth);
            taken=true;break;
        }
        if (taken) continue;
        if (r.shell && c=='\\') {i+=2;continue;} // The next one is only itself.
        // Text.
        if (r.quotesHave('L') && (c=='[' || here(i,u"--["))) {
            const bool note=c=='-';
            auto to=i+(note?3:1);
            int level=0;while (at(to)=='=') {++to;++level;}
            if (at(to)=='[') {
                put(i,to+1,note?Look::Comment:Look::String);
                return later(to+1,state(note?BracketComment:Bracket,level));
            }
            if (note) {put(i,end,Look::Comment);break;}
        }
        if (r.quotesHave('R') && c=='R' && at(i+1)=='"') {
            const auto paren=s.indexOf(u'(',i);
            if (paren>0 && paren-i<=18) {put(i,paren+1,Look::String);return later(paren+1,state(RawC,digest(s.mid(i+2,paren-i-2))));}
        }
        if (r.quotesHave('r') && (c=='r' || c=='b' || c=='#') && !sign(at(i-1))) {
            auto to=i;
            while (to<i+2 && (at(to)=='b' || at(to)=='r')) ++to;
            const bool raw=c=='#' || at(to-1)=='r';
            int hashes=0;while (at(to)=='#') {++to;++hashes;}
            if (raw && at(to)=='"') {put(i,to+1,Look::String);return later(to+1,state(RawHash,hashes));}
        }
        if (r.quotesHave('P') && c=='$') {
            const auto to=wordEnd(i+1);
            if (at(to)=='$') {put(i,to+1,Look::Meta);i=to+1;before='$';continue;}
        }
        if (r.quotesHave('H') && c=='<' && at(i+1)=='<') {
            auto to=i+2;
            if (at(to)=='<') {if (r.shell) {i+=3;continue;} ++to;}
            while (at(to)=='~' || at(to)=='-' || (r.shell && at(to)==' ')) ++to;
            const bool quoted=at(to)=='"' || at(to)=='\'';
            const auto start=to+quoted,stop=wordEnd(start);
            if (stop>start && letter(at(start))) {
                after=Document;afterMore=digest(s.mid(start,stop-start));
                put(i,std::min(stop+quoted,end),Look::Meta);i=std::min(stop+quoted,end);before='x';continue;
            }
        }
        if (c=='\'' && r.quotesHave('C')) {
            qsizetype to=0;
            if (at(i+1)=='\\') {const auto close=s.indexOf(u'\'',i+3);if (close>0 && close-i<14) to=close+1;}
            else if (at(i+2)=='\'') to=i+3;
            else if (at(i+1).isHighSurrogate() && at(i+3)=='\'') to=i+4;
            if (to) {put(i,to,Look::String);i=to;before='\'';continue;}
            if (r.rust && letter(at(i+1))) {const auto stop=wordEnd(i+1);put(i,stop,Look::Variable);i=stop;before='x';continue;}
            ++i;before=c;continue;
        }
        const auto textAt=[&](qsizetype from,qsizetype quoteAt,int flags)->bool {
            for (const char *k=r.g.quotes;*k;++k) if (*k>='a' && *k<='l' && *k!='r') {
                const auto &q=quote(*k);
                if (!here(quoteAt,q.open)) continue;
                put(from,quoteAt+q.open.size(),Look::String);
                bool closed=false;
                i=text(quoteAt+q.open.size(),end,Text+*k-'a',flags,closed);
                if (!closed) {after=Text+*k-'a';afterMore=flags;}
                before='"';last=Look::String;
                return true;
            }
            return false;
        };
        if ((c=='"' || c=='\'' || c=='`' || (c=='@' && at(i+1)=='"')) && textAt(i,i,0)) {if (after && i>=end) return state(after,afterMore);continue;}
        if ((c=='$' || c=='@') && !r.prefixes.isEmpty()) {
            auto to=i;while (at(to)=='$' || at(to)=='@') ++to;
            if (at(to)=='"' && to-i<=2 && textAt(i,to,(s.mid(i,to-i).contains(u'$')?1:0)|(s.mid(i,to-i).contains(u'@') && r.g.flags&Capital && !r.has(At)?2:0))) {
                if (after && i>=end) return state(after,afterMore);
                continue;
            }
        }
        // Signs that make the word behind them something else.
        if (c=='#' && r.has(Directive) && i==first) {
            const auto start=blank(i+1),stop=wordEnd(start);
            put(i,stop,Look::Meta);
            const auto word=s.mid(start,stop-start);
            i=stop;
            if (word==u"include" || word==u"import") {
                const auto open=blank(i);
                if (const auto close=s.indexOf(u'>',open);at(open)=='<' && close>0) {put(open,close+1,Look::String);i=close+1;}
            }
            before='#';continue;
        }
        if (c=='$' && r.has(Dollar)) if (const auto to=variable(i,end);to>i) {put(i,to,Look::Variable);i=to;before='x';last=Look::Variable;continue;}
        if (c=='$' && r.has(Brace) && at(i+1)=='{' && !r.script) if (const auto to=variable(i,end);to>i) {put(i,to,Look::Variable);i=to;before='x';continue;}
        if (c=='@' && r.has(At)) {
            auto to=i+1;if (at(to)=='@') ++to;
            if (letter(at(to))) {
                to=wordEnd(to);while (!r.atVariable && at(to)=='.' && letter(at(to+1))) to=wordEnd(to+1);
                put(i,to,r.atVariable?Look::Variable:Look::Meta);i=to;before='x';continue;
            }
        }
        if (c=='%' && r.has(Percent)) {
            auto to=i+1;while (at(to)=='%' || at(to)=='~') ++to;
            if (sign(at(to))) {to=number(at(to))?to+1:wordEnd(to);if (at(to)=='%') ++to;put(i,to,Look::Variable);i=to;before='x';continue;}
        }
        if (c==':' && r.has(Symbols) && letter(at(i+1)) && at(i-1)!=':' && !sign(at(i-1))) {
            auto to=wordEnd(i+1);while (r.lisp && (at(to)=='-' || at(to)=='/')) to=wordEnd(to+1);
            put(i,to,Look::Constant);i=to;before='x';continue;
        }
        if (c=='/' && r.has(Pattern) && (before.isNull() || QStringView(u"(,=:[!&|?{};+-*%^~<>").contains(before) || last==Look::Keyword)) {
            auto to=i+1;
            bool set=false,good=false;
            for (;to<end;++to) {
                if (s[to]=='\\') {++to;continue;}
                if (s[to]=='[') set=true;else if (s[to]==']') set=false;
                else if (s[to]=='/' && !set) {good=to>i+1;break;}
            }
            if (good) {to=wordEnd(to+1);put(i,to,Look::String);i=to;before='"';last=Look::String;continue;}
        }
        if (number(c) || (c=='.' && number(at(i+1)) && !sign(before) && before!=')' && before!=']')) {
            const auto to=figures(i,end);
            put(i,to,Look::Number);i=to;before='0';last=Look::Number;continue;
        }
        // Words.
        const auto lispSign=[](QChar c){return QStringView(u"*+!?<>=/-").contains(c);};
        if (letter(c) || (c=='$' && r.script) || (r.lisp && lispSign(c)) || (r.has(Dash) && c=='-' && letter(at(i+1)) && !sign(before)) || (r.make && c=='.' && i==first)) {
            const auto start=i;
            ++i;
            while (i<end && (sign(s[i]) || (s[i]=='$' && r.script) || (r.lisp && lispSign(s[i])) || (r.primes && s[i]=='\'') ||
                             (r.has(Dash) && s[i]=='-' && sign(at(i+1))))) ++i;
            if ((r.asks || r.rust) && (at(i)=='?' || at(i)=='!') && at(i+1)!='=' && !(r.asks && at(i)=='?' && at(i+1)==' ')) ++i;
            const auto word=s.mid(start,i-start);
            // r"..." and the like.
            if (i<end && (s[i]=='"' || s[i]=='\'') && r.prefixes.contains(word)) {
                const bool raw=word.contains(u'r',Qt::CaseInsensitive),fields=word.contains(u'f',Qt::CaseInsensitive);
                if (textAt(start,i,(fields?1:0)|(raw?2:0))) {if (after && i>=end) return state(after,afterMore);continue;}
            }
            const bool member=before=='.' && at(start-2)!='.';
            auto look=member?Look::Plain:r.look(word);
            if (look==Look::Plain && r.rust && word.endsWith(u'!')) look=Look::Meta;
            if (look==Look::Plain && !member && names && (last==Look::Keyword)) {
                static const QSet<QStringView> kinds{u"class",u"struct",u"interface",u"enum",u"trait",u"type",u"namespace",u"module",u"union",u"protocol",
                    u"record",u"object",u"extension",u"impl",u"package",u"actor",u"mixin",u"contract",u"message",u"service",u"defmodule",u"entity"};
                look=kinds.contains(lastWord)?Look::Type:Look::Function;
            }
            if (look==Look::Plain && !r.has(NoCalls) && at(i)=='(') look=Look::Function;
            if (look==Look::Plain && r.lisp && before=='(') look=Look::Function;
            if (look==Look::Plain && r.has(First) && start==first) look=Look::Function;
            if (look==Look::Plain && word[0].isUpper() && (r.has(Capital) || r.variables)) {
                bool lower=false;for (const auto x:word) lower|=x.isLower();
                look=r.variables?Look::Variable:lower || word.size()==1?Look::Type:Look::Constant;
            }
            put(start,i,look);
            static const QSet<QStringView> announcing{u"class",u"struct",u"interface",u"enum",u"trait",u"type",u"namespace",u"module",u"union",u"protocol",
                u"record",u"object",u"extension",u"impl",u"package",u"actor",u"mixin",u"contract",u"message",u"service",u"defmodule",u"entity",
                u"def",u"fn",u"func",u"function",u"fun",u"sub",u"proc",u"procedure",u"defp",u"defmacro",u"defn",u"defun",u"define",u"macro",u"method",u"task",u"rpc"};
            names=look==Look::Keyword && announcing.contains(word);
            last=look;lastWord=word;before='x';
            continue;
        }
        before=c;last=Look::Plain;names=false;
        ++i;
    }
    return after?state(after,afterMore):0;
}

int Pen::markup(int open) {
    enum Mode { Outside, Comment, Tag, Double, Single, Script, StyleSheet, Data };
    static const auto js=indexOf(u"javascript"),css=indexOf(u"css");
    int mode=modeOf(open),what=open&0xffffff;
    qsizetype i=0;
    const auto n=s.size();
    while (i<n || (i==0 && !n)) {
        if (!n) break;
        const auto from=i;
        switch (mode) {
        case Comment: case Data: {
            const auto mark=mode==Comment?QStringView(u"-->"):QStringView(u"]]>");
            const auto close=s.indexOf(mark,i);
            i=close<0?n:close+3;
            put(from,i,mode==Comment?Look::Comment:Look::String);
            if (close<0) return state(0,0,mode);
            mode=Outside;break;
        }
        case Double: case Single: {
            const auto close=s.indexOf(mode==Double?u'"':u'\'',i);
            i=close<0?n:close+1;
            put(from,i,Look::String);
            if (close<0) return what|mode<<24;
            mode=Tag;break;
        }
        case Script: case StyleSheet: {
            auto stop=s.indexOf(mode==Script?u"</script":u"</style",i,Qt::CaseInsensitive);
            const bool ends=stop>=0;
            if (!ends) stop=n;
            // The other language sees only its own part.
            QList<Part> inner;
            Pen pen(rules(mode==Script?js:css),s.mid(i,stop-i),inner);
            what=mode==Script?pen.code(0,stop-i,what):pen.style(what);
            for (auto p:std::as_const(inner)) put(i+p.at,i+p.at+p.length,p.look);
            i=stop;
            if (!ends) return (what&0xffffff)|mode<<24;
            mode=Outside;what=0;break;
        }
        case Tag: {
            i=blank(i);
            if (i>=n) return what|Tag<<24;
            const auto c=s[i];
            if (c=='>') {++i;mode=what==1?int(Script):what==2?int(StyleSheet):int(Outside);what=0;break;}
            if (c=='"' || c=='\'') {put(i,i+1,Look::String);++i;mode=c=='"'?Double:Single;break;}
            if (c=='/' && at(i+1)=='>') {i+=2;mode=Outside;what=0;break;}
            auto to=i;while (to<n && !s[to].isSpace() && !QStringView(u"=>\"'").contains(s[to]) && !(s[to]=='/' && at(to+1)=='>')) ++to;
            if (to>i) {put(i,to,at(from-1)=='='?Look::String:Look::Attribute);i=to;} else ++i;
            break;
        }
        default: {
            while (i<n && s[i]!='<' && s[i]!='&' && !here(i,u"{{")) ++i;
            if (i>=n) return 0;
            if (s[i]=='&') {const auto close=s.indexOf(u';',i);if (close>0 && close-i<12) {put(i,close+1,Look::Escape);i=close+1;} else ++i;break;}
            if (s[i]=='{') {const auto close=s.indexOf(u"}}",i);const auto to=close<0?n:close+2;put(i,to,Look::Variable);i=to;break;}
            if (here(i,u"<!--")) {put(i,i+4,Look::Comment);i+=4;mode=Comment;if (i>=n) return state(0,0,mode);break;}
            if (here(i,u"<![CDATA[")) {put(i,i+9,Look::Meta);i+=9;mode=Data;if (i>=n) return state(0,0,mode);break;}
            if (at(i+1)=='!' || at(i+1)=='?') {const auto close=s.indexOf(u'>',i);const auto to=close<0?n:close+1;put(i,to,Look::Meta);i=to;break;}
            const auto start=i+(at(i+1)=='/'?2:1);
            auto to=start;while (to<n && (sign(s[to]) || QStringView(u"-:.").contains(s[to]))) ++to;
            if (to==start) {++i;break;}
            put(start,to,Look::Tag);
            const auto name=s.mid(start,to-start);
            what=start==i+2?0:name.compare(u"script",Qt::CaseInsensitive)==0?1:name.compare(u"style",Qt::CaseInsensitive)==0?2:0;
            i=to;mode=Tag;
            if (i>=n) return what|Tag<<24;
        }
        }
    }
    return mode==Outside?0:(what&0xffffff)|mode<<24;
}

void Pen::inline_(qsizetype i,qsizetype end) {
    static const QRegularExpression parts(R"((`+)[^`].*?\1|(\*\*|__)(?=\S).+?\2|(?<![\w*])\*(?=[^\s*])[^*]+\*|(?<!\w)_(?=\S)[^_]+_(?!\w)|!?\[([^\]]*)\]\(([^)]*)\)|https?://[^\s<>)\]]+|<!--.*?-->|\\.)");
    for (auto it=parts.globalMatchView(s.mid(i,end-i));it.hasNext();) {
        const auto m=it.next();
        const auto from=i+m.capturedStart(),to=i+m.capturedEnd();
        const auto c=s[from];
        if (c=='`') put(from,to,Look::String);
        else if (c=='*' || c=='_') put(from,to,Look::Type);
        else if (c=='\\') put(from,to,Look::Escape);
        else if (c=='<') put(from,to,Look::Comment);
        else if (c=='h') put(from,to,Look::Link);
        else {put(from,i+m.capturedEnd(3)+1,Look::Link);put(i+m.capturedStart(4)-1,to,Look::String);}
    }
}
int Pen::markdown(int open) {
    const auto n=s.size();
    const auto first=blank(0);
    const bool fence=here(first,u"```") || here(first,u"~~~");
    if (const int inside=modeOf(open);inside && inside<=grammarCount) {
        if (fence && blank(first+3)>=n) {put(first,n,Look::Meta);return 0;}
        const auto &inner=rules(inside-1);
        Pen pen(inner,s,out);
        int next=open&0xffffff;
        if (inner.g.kind==Kind::Code) next=pen.code(0,n,next);
        else if (inner.g.kind==Kind::Json) next=pen.json(next);
        else if (inner.g.kind==Kind::Yaml) next=pen.yaml(next);
        else if (inner.g.kind==Kind::Style) next=pen.style(next);
        else if (inner.g.kind==Kind::Diff) next=pen.diff();
        else if (inner.g.kind==Kind::Markup) pen.markup(0);
        return (next&0xffffff)|inside<<24;
    }
    if (whatOf(open)==Block) {
        const auto close=s.indexOf(u"-->");
        put(0,close<0?n:close+3,Look::Comment);
        if (close<0) return open;
        inline_(close+3,n);
        return 0;
    }
    if (fence) {
        put(first,n,Look::Meta);
        auto name=s.mid(first+3).trimmed();
        while (name.startsWith(u'`')) name=name.mid(1);
        const auto stop=std::find_if(name.begin(),name.end(),[](QChar c){return c.isSpace() || c=='{' || c==',';});
        const auto word=name.left(stop-name.begin()).toString().toLower();
        int found=0;
        for (int i=1;i<grammarCount && !found && !word.isEmpty();++i)
            if (word==QLatin1String(grammars[i].id) || QString::fromLatin1(grammars[i].files).split(' ').contains(word)) found=i;
        return (found+1)<<24;
    }
    if (at(first)=='#') {
        auto to=first;while (at(to)=='#') ++to;
        if (to-first<=6 && (to>=n || s[to].isSpace())) {put(first,n,Look::Heading);return 0;}
    }
    auto i=first;
    while (at(i)=='>') {put(i,i+1,Look::Comment);i=blank(i+1);}
    auto digits=i;while (number(at(digits))) ++digits;
    if (QStringView(u"-*+").contains(at(i)) && !at(i).isNull() && (at(i+1)==' ' || i+1==n)) {put(i,i+1,Look::Keyword);i+=1;}
    else if (digits>i && (at(digits)=='.' || at(digits)==')') && at(digits+1)==' ') {put(i,digits+1,Look::Keyword);i=digits+1;}
    if (const auto start=s.indexOf(u"<!--",i);start>=0 && s.indexOf(u"-->",start)<0) {inline_(i,start);put(start,n,Look::Comment);return state(Block);}
    inline_(i,n);
    return 0;
}

int Pen::style(int open) {
    // `more` is how deep in braces it is.
    const auto n=s.size();
    int depth=moreOf(open);
    qsizetype i=0;
    if (whatOf(open)==Block) {
        const auto close=s.indexOf(u"*/");
        i=close<0?n:close+2;put(0,i,Look::Comment);
        if (close<0) return open;
    }
    const bool lines=!r.line.isEmpty();
    // A name in front of a colon is a property, unless a block begins there.
    const auto property=[&](qsizetype to) {
        const auto colon=blank(to);
        if (at(colon)!=':' || !depth) return false;
        const auto brace=s.indexOf(u'{',colon),stop=s.indexOf(u';',colon);
        return brace<0 || (stop>=0 && stop<brace);
    };
    bool value=false; // Behind the colon of a property.
    while (i<n) {
        const auto c=s[i];
        if (here(i,u"/*")) {
            const auto close=s.indexOf(u"*/",i+2);
            put(i,close<0?n:close+2,Look::Comment);
            if (close<0) return state(Block,depth);
            i=close+2;continue;
        }
        if (lines && here(i,u"//") && at(i-1)!=':') {put(i,n,Look::Comment);break;}
        if (c=='"' || c=='\'') {
            auto to=i+1;while (to<n && s[to]!=c) to+=s[to]=='\\'?2:1;
            to=std::min(to+1,n);put(i,to,Look::String);i=to;continue;
        }
        const auto wordTo=[&](qsizetype from){while (from<n && (sign(s[from]) || s[from]=='-')) ++from;return from;};
        if (c=='{') {++depth;value=false;} else if (c=='}') {depth=std::max(0,depth-1);value=false;} else if (c==';') value=false;
        if (c=='@') {const auto to=wordTo(i+1);put(i,to,r.has(At) && at(blank(to))==':'?Look::Variable:Look::Keyword);i=std::max(to,i+1);continue;}
        if (c=='$' || (c=='-' && at(i+1)=='-')) {const auto to=wordTo(i+1);put(i,to,Look::Variable);if (property(to)) {i=blank(to)+1;value=true;} else i=std::max(to,i+1);continue;}
        if (c=='!') {const auto to=wordTo(i+1);put(i,to,Look::Keyword);i=std::max(to,i+1);continue;}
        if (c=='#' && value) {const auto to=wordTo(i+1);put(i,to,Look::Constant);i=std::max(to,i+1);continue;}
        if ((c=='.' || c=='#') && !value && (letter(at(i+1)) || at(i+1)=='-')) {const auto to=wordTo(i+1);put(i,to,Look::Function);i=to;continue;}
        if (c==':' && !value && letter(at(i+1+(at(i+1)==':')))) {const auto to=wordTo(i+1+(at(i+1)==':'));put(i,to,Look::Keyword);i=to;continue;}
        if (number(c) || (c=='.' && number(at(i+1)))) {const auto to=figures(i,n);put(i,to,Look::Number);i=to;if (at(i)=='%') {put(i,i+1,Look::Number);++i;}continue;}
        if (letter(c) || (c=='-' && letter(at(i+1)))) {
            const auto to=wordTo(i);
            if (!value && property(to)) {put(i,to,Look::Attribute);i=blank(to)+1;value=true;continue;}
            put(i,to,at(to)=='('?Look::Function:value?Look::Plain:Look::Tag);
            i=to;continue;
        }
        ++i;
    }
    return state(0,depth);
}

int Pen::json(int open) {
    const auto n=s.size();
    qsizetype i=0;
    if (whatOf(open)==Block) {
        const auto close=s.indexOf(u"*/");
        i=close<0?n:close+2;put(0,i,Look::Comment);
        if (close<0) return open;
    }
    while (i<n) {
        const auto c=s[i];
        if (here(i,u"//")) {put(i,n,Look::Comment);break;}
        if (here(i,u"/*")) {
            const auto close=s.indexOf(u"*/",i+2);
            put(i,close<0?n:close+2,Look::Comment);
            if (close<0) return state(Block);
            i=close+2;continue;
        }
        if (c=='"' || c=='\'') {
            auto to=i+1;while (to<n && s[to]!=c) to+=s[to]=='\\'?2:1;
            to=std::min(to+1,n);
            put(i,to,at(blank(to))==':'?Look::Attribute:Look::String);i=to;continue;
        }
        if (number(c) || (c=='-' && number(at(i+1)))) {const auto to=figures(i+(c=='-'),n);put(i,to,Look::Number);i=to;continue;}
        if (letter(c)) {const auto to=wordEnd(i);put(i,to,at(blank(to))==':'?Look::Attribute:r.look(s.mid(i,to-i)));i=to;continue;}
        ++i;
    }
    return 0;
}

int Pen::yaml(int open) {
    const auto n=s.size();
    const auto first=blank(0);
    // A longer text goes on while lines are further in than its key.
    if (whatOf(open)==Scalar) {
        if (first>=n || first>=moreOf(open)) {put(first,n,Look::String);return open;}
    }
    if (first>=n) return 0;
    if (here(first,u"---") || here(first,u"...")) {put(first,n,Look::Meta);return 0;}
    auto i=first;
    while (at(i)=='-' && (at(i+1)==' ' || i+1==n)) {put(i,i+1,Look::Keyword);i=blank(i+1);}
    const auto indent=i;
    // The key.
    qsizetype colon=-1;
    if (at(i)=='"' || at(i)=='\'') {const auto close=s.indexOf(s[i],i+1);if (close>0 && at(blank(close+1))==':') colon=blank(close+1);}
    else for (auto k=i;k<n;++k) {
        if (s[k]=='#' && k && s[k-1].isSpace()) break;
        if (QStringView(u"{[\"'").contains(s[k]) && k==i) break;
        if (s[k]==':' && (k+1==n || s[k+1].isSpace())) {colon=k;break;}
    }
    if (colon>=0) {put(i,colon,Look::Attribute);i=colon+1;}
    // The value.
    while (i<n) {
        i=blank(i);
        if (i>=n) break;
        const auto c=s[i];
        if (c=='#' && (!i || s[i-1].isSpace())) {put(i,n,Look::Comment);break;}
        if ((c=='|' || c=='>') && blank(i+1+(at(i+1)=='-' || at(i+1)=='+'))>=n) {put(i,n,Look::Meta);return state(Scalar,int(indent)+(colon>=0?1:0));}
        if (c=='"' || c=='\'') {
            auto to=i+1;while (to<n && s[to]!=c) to+=s[to]=='\\' && c=='"'?2:1;
            to=std::min(to+1,n);put(i,to,at(blank(to))==':'?Look::Attribute:Look::String);i=to;continue;
        }
        if (here(i,u"{{")) {const auto close=s.indexOf(u"}}",i);const auto to=close<0?n:close+2;put(i,to,Look::Variable);i=to;continue;}
        if ((c=='&' || c=='*') && letter(at(i+1))) {const auto to=wordEnd(i+1);put(i,to,Look::Variable);i=to;continue;}
        if (c=='!') {auto to=i+1;while (to<n && !s[to].isSpace()) ++to;put(i,to,Look::Type);i=to;continue;}
        if (QStringView(u"{}[],:").contains(c)) {++i;continue;}
        auto to=i;while (to<n && !QStringView(u",]}").contains(s[to]) && !(s[to]==':' && (to+1==n || s[to+1].isSpace())) && !(s[to]=='#' && s[to-1].isSpace())) ++to;
        const auto word=s.mid(i,to-i).trimmed();
        if (at(to)==':') put(i,to,Look::Attribute);
        else if (!word.isEmpty() && (number(word[0]) || (word.size()>1 && word[0]=='-' && number(word[1]))) && figures(i+(word[0]=='-'),n)==i+word.size()) put(i,i+word.size(),Look::Number);
        else put(i,i+word.size(),r.look(word));
        i=std::max(to,i+1);
    }
    return 0;
}

int Pen::diff() {
    const auto n=s.size();
    const auto c=at(0);
    if (here(0,u"+++") || here(0,u"---") || here(0,u"diff ") || here(0,u"index ") || here(0,u"new file") || here(0,u"deleted ") || here(0,u"similarity ") || here(0,u"rename ")) put(0,n,Look::Meta);
    else if (here(0,u"@@")) put(0,n,Look::Heading);
    else if (c=='+' || c=='>') put(0,n,Look::Added);
    else if (c=='-' || c=='<') put(0,n,Look::Removed);
    return 0;
}

int Pen::tex() {
    const auto n=s.size();
    for (qsizetype i=0;i<n;) {
        const auto c=s[i];
        if (c=='%') {put(i,n,Look::Comment);break;}
        if (c=='\\') {
            auto to=i+1;while (to<n && s[to].isLetter()) ++to;
            const auto word=s.mid(i+1,to-i-1);
            if (to==i+1) {put(i,std::min(i+2,n),Look::Escape);i+=2;continue;}
            put(i,to,Look::Keyword);
            if ((word==u"begin" || word==u"end") && at(to)=='{') {const auto close=s.indexOf(u'}',to);if (close>0) {put(to+1,close,Look::Type);to=close;}}
            i=to;continue;
        }
        if (c=='$') {
            const auto close=s.indexOf(u'$',i+1+(at(i+1)=='$'));
            const auto to=close<0?n:close+1+(at(close+1)=='$');
            put(i,to,Look::String);i=to;continue;
        }
        if (number(c)) {const auto to=figures(i,n);put(i,to,Look::Number);i=to;continue;}
        ++i;
    }
    return 0;
}
}

const QList<Language> &all() {
    static const auto languages=[]{
        QList<Language> all;
        for (int i=0;i<grammarCount;++i) {
            const auto &g=grammars[i];
            const auto &r=rules(i);
            Language l;
            l.id=QString::fromLatin1(g.id);l.name=QString::fromLatin1(g.name);
            for (const auto &file:QString::fromLatin1(g.files).split(' ',Qt::SkipEmptyParts)) {
                if (file.startsWith('=')) l.names.append(file.mid(1));else l.endings.append(file);
            }
            l.line=r.line.value(0);
            if (!r.block.isEmpty()) {l.open=r.block[0].first;l.close=r.block[0].second;}
            l.colon=g.flags&Colon;
            all.append(l);
        }
        return all;
    }();
    return languages;
}
const Language &find(const QString &id) {return all()[indexOf(id)];}
int color(const Language &language,QStringView line,int open,QList<Part> &parts) {
    const auto &r=rules(indexOf(language.id));
    // A line this long is no code that somebody reads, and would hold up typing.
    if (line.size()>20000) return open;
    Pen pen(r,line,parts);
    switch (r.g.kind) {
    case Kind::Markup: return pen.markup(open);
    case Kind::Markdown: return pen.markdown(open);
    case Kind::Style: return pen.style(open);
    case Kind::Json: return pen.json(open);
    case Kind::Yaml: return pen.yaml(open);
    case Kind::Diff: return pen.diff();
    case Kind::Tex: return pen.tex();
    case Kind::Code: break;
    }
    return *r.g.id?pen.code(0,line.size(),open):0;
}

QString guess(const QString &title,const QString &text) {
    // The name says it, if it is one of a file.
    const auto name=title.section('/',-1).section('\\',-1).trimmed().toLower();
    const auto ending=name.contains('.')?name.section('.',-1):QString();
    for (const auto &l:all()) if (l.names.contains(name)) return l.id;
    if (!ending.isEmpty()) for (const auto &l:all()) if (l.endings.contains(ending)) {
        if (ending=="m" && text.contains(QRegularExpression("^\\s*(@interface|@implementation|#import)",QRegularExpression::MultilineOption))) return "objc";
        if (ending=="h" && text.contains(QRegularExpression("^\\s*(class|namespace|template)\\b",QRegularExpression::MultilineOption))) return "cpp";
        return l.id;
    }
    const auto start=text.left(8000);
    if (start.trimmed().size()<8) return {};
    if (start.startsWith("#!")) {
        const auto program=start.section('\n',0,0);
        for (const auto &[word,id]:{std::pair{"python","python"},{"bash","bash"},{"zsh","bash"},{"/sh","bash"},{"node","javascript"},{"deno","typescript"},{"ruby","ruby"},{"perl","perl"},
                                    {"php","php"},{"lua","lua"},{"pwsh","powershell"},{"osascript","applescript"},{"tclsh","tcl"},{"Rscript","r"},{"awk","awk"},{"make","makefile"}})
            if (program.contains(QLatin1String(word))) return QString::fromLatin1(id);
    }
    // Signs of a language, and how sure they are. Several together decide.
    struct Sign {const char *id;int weight;QRegularExpression pattern;};
    static const auto signs=[]{
        QList<Sign> all;
        for (const auto &[id,weight,pattern]:std::initializer_list<std::tuple<const char *,int,const char *>>{
            {"php",9,"<\\?php"},{"html",9,"^\\s*<!doctype html|<html[\\s>]"},{"xml",9,"^\\s*<\\?xml"},{"html",5,"</?(div|span|body|head|script|style|p|ul|table)[\\s>]"},
            {"diff",9,"^(diff --git |@@ -\\d+,?\\d* \\+\\d+|--- [ab]/)"},
            {"python",4,"^\\s*def \\w+\\(.*\\).*:\\s*$"},{"python",4,"^\\s*(from [\\w.]+ import |import \\w+(\\.\\w+)*( as \\w+)?\\s*$)"},{"python",3,"^\\s*(if|elif|for|while|class|with|try|except)\\b.*:\\s*$"},{"python",2,"\\b(self|None|True|False|print\\()"},
            {"cpp",6,"^\\s*#include\\s*<(iostream|vector|string|map|memory|algorithm|Q\\w+)>"},{"cpp",5,"\\bstd::|\\btemplate\\s*<|\\bnamespace \\w+|\\bcout\\b|^\\s*class \\w+.*\\{"},{"c",5,"^\\s*#include\\s*[<\"]"},{"c",2,"\\b(printf|malloc|int main)\\s*\\("},
            {"csharp",6,"^\\s*using System|\\bnamespace [\\w.]+\\s*[;{]|\\bConsole\\.Write"},{"csharp",2,"\\b(public|private) (static |async )?\\w+(<\\w+>)? \\w+\\s*(\\(|\\{ get)"},
            {"java",6,"^\\s*import java|\\bSystem\\.out\\.print|\\bpublic static void main"},{"java",3,"^\\s*(package [\\w.]+;|@Override)|\\bpublic class \\w+"},
            {"kotlin",5,"\\bfun \\w+\\(.*\\)|\\bfun main|\\bval \\w+\\s*[:=]"},{"swift",5,"^\\s*import (UIKit|SwiftUI|Foundation)|\\bfunc \\w+\\(.*\\)\\s*(->\\s*\\w+\\s*)?\\{|\\bguard let|\\bif let \\w+ ="},
            {"go",7,"^package \\w+\\s*$"},{"go",4,"\\bfunc (\\(\\w+ \\*?\\w+\\) )?\\w+\\(|:=|\\bfmt\\.\\w+\\("},
            {"rust",6,"\\bfn \\w+(<.*>)?\\(.*\\)\\s*(->.*)?\\{|\\blet mut |\\bimpl(<.*>)? \\w+|\\bprintln!\\(|^\\s*use (std|crate)::"},
            {"typescript",5,"\\binterface \\w+\\s*\\{|:\\s*(string|number|boolean|void|any)\\b[\\s;,)=]|\\bimport type |^\\s*(export )?type \\w+ ="},
            {"javascript",4,"\\b(const|let) \\w+\\s*=|\\bfunction\\s*\\w*\\s*\\(|=>\\s*[{(]|\\bconsole\\.log\\(|\\brequire\\(['\"]"},{"javascript",2,"^\\s*(import|export) .*from ['\"]|\\bdocument\\.|\\bawait "},
            {"ruby",4,"^\\s*def \\w+[?!]?(\\(.*\\))?\\s*$|^\\s*require ['\"]|\\bputs |\\.each do \\|"},{"ruby",1,"^\\s*end\\s*$"},{"lua",4,"\\blocal \\w+\\s*=|\\blocal function|\\bthen\\s*$"},
            {"sql",6,"^\\s*(select\\b.+\\bfrom\\b|insert into\\b|create (table|view|index|or replace)\\b|update \\w+ set\\b|alter table\\b|delete from\\b)"},{"sql",3,"^\\s*(select|from|where|join|group by|order by)\\b"},
            {"bash",4,"^\\s*(if \\[|fi$|done$|esac$|echo |export \\w+=|sudo |apt(-get)? |cd |for \\w+ in .*; do)"},{"bash",2,"\\$\\{?\\w+\\}?|\\s&&\\s"},{"powershell",6,"\\b(Get|Set|New|Remove|Write)-[A-Z]\\w+|\\$PSScriptRoot|^\\s*param\\s*\\("},
            {"css",6,"^\\s*[.#]?[\\w-]+(\\s*[,>+~ :.#][\\w.#:-]*)*\\s*\\{\\s*$[^{}]*^\\s*[\\w-]+\\s*:\\s*[^;{}]+;"},{"docker",7,"^FROM [\\w./:-]+"},{"docker",3,"^(RUN|CMD|COPY|ENTRYPOINT|WORKDIR|EXPOSE) "},
            {"yaml",3,"^[\\w-]+:\\s*$"},{"yaml",2,"^\\s*- [\\w\"'{]|^\\s*[\\w-]+: [^{;]*$"},{"toml",4,"^\\[[\\w.\"-]+\\]\\s*$[^\\[]*^\\w[\\w-]* = "},{"ini",3,"^\\[[^\\]]+\\]\\s*$"},
            {"markdown",4,"^#{1,6} \\S|^```|^\\* \\S|\\[[^\\]]+\\]\\(https?:"},{"latex",9,"\\\\(documentclass|begin\\{document|usepackage)"},{"makefile",5,"^[\\w.-]+:.*\\n\\t\\S|^\\.PHONY:"},
            {"haskell",6,"^\\w+ :: |^module \\w+.* where|^import qualified "},{"elixir",6,"^\\s*defmodule |\\bdo\\s*$[\\s\\S]*?\\|>"},{"scala",5,"\\bobject \\w+ (extends|\\{)|\\bdef \\w+.*=\\s*\\{?$|\\bcase class "},{"r",5,"<- function\\(|\\blibrary\\(\\w+\\)|\\w+ <- "},
            {"perl",5,"^\\s*use strict|\\bmy [$@%]\\w+"},{"dart",5,"^import 'package:|\\bvoid main\\(\\) (async )?\\{|\\bWidget build\\("},{"zig",7,"@import\\(\"|\\bpub fn "},{"solidity",8,"^pragma solidity|^contract \\w+"},{"nginx",6,"^\\s*(server|location [^{]*|upstream \\w+)\\s*\\{"},
            {"hcl",6,"^(resource|variable|provider|module|terraform|data)( \"[^\"]+\")*\\s*\\{"},{"protobuf",8,"^syntax = \"proto"},{"graphql",6,"^(type|query|mutation|schema|input)\\b[^=;]*\\{\\s*$"},{"cmake",7,"^\\s*(cmake_minimum_required|add_executable|project)\\s*\\("},
            {"asm",5,"^\\s*(mov|push|call|ret|section|global|jmp)\\b"},{"bat",7,"^@echo off|^\\s*(rem|setlocal|set \\w+=)"},{"vb",5,"^\\s*(Dim \\w+ As |Sub \\w+\\(|End Sub|Imports )"},{"pascal",5,"^\\s*(program|unit) \\w+;|\\bbegin\\s*$[\\s\\S]*?\\bend[.;]"},{"clojure",6,"^\\((ns|defn|def) "},{"lisp",5,"^\\((defun|defvar|setq|defmacro) "},{"scheme",5,"^\\(define |^#lang "}})
            all.append({id,weight,QRegularExpression(QString::fromLatin1(pattern),QRegularExpression::MultilineOption|(QByteArrayView(id)=="sql" || QByteArrayView(id)=="html" || QByteArrayView(id)=="bat"?QRegularExpression::CaseInsensitiveOption:QRegularExpression::NoPatternOption))});
        return all;
    }();
    const auto trimmed=start.trimmed();
    if ((trimmed.startsWith('{') || trimmed.startsWith('[')) && trimmed.contains(QRegularExpression("\"[^\"]*\"\\s*:|^\\[\\s*[\\d\"{\\[]")) && !trimmed.contains(QRegularExpression(";\\s*$",QRegularExpression::MultilineOption))) return "json";
    QHash<QString,int> points;
    for (const auto &sign:signs) {
        int times=0;
        for (auto it=sign.pattern.globalMatch(start);it.hasNext() && times<3;++times) it.next();
        // More of the same says less than the first one.
        if (times) points[QString::fromLatin1(sign.id)]+=sign.weight*(times+2)/3;
    }
    QString best;
    int most=4,second=0;
    for (auto it=points.cbegin();it!=points.cend();++it) {
        if (it.value()>most || (it.value()==most && !best.isEmpty() && it.key()<best)) {second=best.isEmpty()?second:std::max(second,most);most=it.value();best=it.key();}
        else second=std::max(second,it.value());
    }
    // C++ has all the signs of C, and TypeScript those of JavaScript.
    if (best=="c" && points.value("cpp")>=5) return "cpp";
    if (best=="javascript" && points.value("typescript")>=5) return "typescript";
    return most>second?best:QString();
}
}
