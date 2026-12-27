#include "helpindex.h"
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace flux {
namespace {
QStringList words(const QString &text) {
    static const QRegularExpression split("[^a-z0-9]+");
    static const QSet<QString> stop{"and","are","can","for","how","from","the","that","this","what","with",
                                    "does","where","why","you","your","use","have","there"};
    QStringList terms;
    for (auto word:text.toLower().split(split,Qt::SkipEmptyParts)) {
        if (word.size()<3 || stop.contains(word)) continue;
        if (word.size()>4 && word.endsWith('s') && !word.endsWith("ss")) word.chop(1);
        terms.push_back(word);
    }
    return terms;
}
struct Passage {
    QString source, text;
    QHash<QString,int> counts;
    int length=0;
};
class Guides {
    QList<Passage> passages;
    QHash<QString,int> frequency;
    double mean=0;
    void add(const QString &name,const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return;
        static const QRegularExpression link(R"(\[([^\]]+)\]\([^)]+\))");
        auto title=name;
        bool code=false;
        for (auto line:QString::fromUtf8(file.readAll()).split('\n')) {
            line=line.trimmed();
            if (line.startsWith("```")) {code=!code;continue;}
            if (code || line.isEmpty() || line.startsWith("# ") || line.startsWith("|---")) continue;
            if (line.startsWith("##")) {title=name+" · "+line.mid(line.indexOf(' ')+1);continue;}
            line.replace(link,"\\1").remove("**").remove('`');
            if (line.startsWith('|')) line=line.mid(1,line.size()-2).trimmed().replace(" | ","  —  ");
            if (line.startsWith("- ")) line.remove(0,2);
            const auto tokens=words(line);
            if (tokens.size()<4) continue;
            Passage p{title,line,{},int(tokens.size())};
            for (const auto &word:tokens) ++p.counts[word];
            for (const auto &word:p.counts.keys()) ++frequency[word];
            mean+=p.length;
            passages.push_back(std::move(p));
        }
    }
public:
    Guides() {
        add("Desktop",":/guides/desktop.md");
        add("Teams",":/guides/teams.md");
        add("Tailscale",":/guides/tailscale.md");
        if (!passages.isEmpty()) mean/=passages.size();
    }
    QString search(const QString &query) const {
        auto terms=words(query.left(160));
        terms.removeDuplicates();
        // BM25 gives uncommon terms more weight and normalizes for differing
        // paragraph lengths. Return the original passages in relevance order.
        QList<std::pair<double,int>> ranked;
        for (int i=0;i<passages.size();++i) {
            const auto &p=passages[i];
            double score=0;
            for (const auto &term:terms) {
                int hits=p.counts.value(term);
                if (!hits) continue;
                const double weight=std::log((passages.size()+1.)/(frequency.value(term)+.5));
                score+=weight*hits*2.2/(hits+1.2*(.25+.75*p.length/mean));
            }
            if (score>0) ranked.append({-score,i});
        }
        if (ranked.isEmpty()) return "No matches in the desktop or Teams guide. Try a term such as clipboard or relay.";
        std::sort(ranked.begin(),ranked.end());
        QStringList results;
        for (const auto &match:ranked) {
            const auto &p=passages[match.second];
            results.append(p.source+"\n"+p.text);
            if (results.size()==5) break;
        }
        return results.join("\n\n");
    }
    QString section(const QString &title) const {
        QStringList found;
        for (const auto &p:passages) if (p.source==title) found<<p.text;
        return found.join("\n\n");
    }
};
const Guides &guides() {
    static const Guides index;
    return index;
}
}
QString searchGuides(const QString &query) {return guides().search(query);}
QString guideSection(const QString &title) {return guides().section(title);}
}
