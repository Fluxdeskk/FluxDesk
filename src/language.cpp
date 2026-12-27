#include "language.h"
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QLocale>
#include <QSettings>
#include <QTranslator>
#include <memory>
#include <utility>

namespace flux::Language {
namespace {
QByteArray read(const QString &code) {
    QFile file(":/languages/"+code+".txt");
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
}
// Line n of a language is line n of en.txt. A line without text stays English.
class Words final : public QTranslator {
public:
    bool load(const QString &code) {
        english=read("en");other=read(code);
        words.reserve(english.count('\n'));
        QByteArrayView from(english),to(other);
        while (!from.isEmpty() && !to.isEmpty()) {
            const auto key=line(from),value=line(to);
            if (!value.isEmpty()) words.insert(key,value);
        }
        return !words.isEmpty();
    }
    bool isEmpty() const override {return words.isEmpty();}
    QString translate(const char *,const char *text,const char *,int) const override {
        QByteArrayView key(text);
        QByteArray lines;
        if (key.contains('\n')) key=lines=key.toByteArray().replace('\n',"\\n");
        const auto found=words.constFind(key);
        if (found==words.cend()) return {};
        auto result=QString::fromUtf8(*found);
        // Only where the English has a line break: a backslash is also in DOMAIN\name.
        if (!lines.isEmpty()) result.replace("\\n","\n");
        return result;
    }
private:
    static QByteArrayView line(QByteArrayView &rest) {
        const auto end=rest.indexOf('\n');
        const auto result=end<0?rest:rest.first(end);
        rest=end<0?QByteArrayView():rest.sliced(end+1);
        return result;
    }
    QByteArray english,other;
    QHash<QByteArrayView,QByteArrayView> words;
};
QTranslator *active=nullptr;
QString inUse="en";
}

const QList<Choice> &all() {
    static const QList<Choice> list{
        {"en","English"},
        {"ar",QString::fromUtf8("العربية")},
        {"bn",QString::fromUtf8("বাংলা")},
        {"de","Deutsch"},
        {"es",QString::fromUtf8("Español")},
        {"fr",QString::fromUtf8("Français")},
        {"hi",QString::fromUtf8("हिन्दी")},
        {"id","Bahasa Indonesia"},
        {"it","Italiano"},
        {"ja",QString::fromUtf8("日本語")},
        {"ko",QString::fromUtf8("한국어")},
        {"nl","Nederlands"},
        {"pl","Polski"},
        {"pt-BR",QString::fromUtf8("Português (Brasil)")},
        {"ru",QString::fromUtf8("Русский")},
        {"th",QString::fromUtf8("ไทย")},
        {"tr",QString::fromUtf8("Türkçe")},
        {"uk",QString::fromUtf8("Українська")},
        {"ur",QString::fromUtf8("اردو")},
        {"vi",QString::fromUtf8("Tiếng Việt")},
        {"zh-CN",QString::fromUtf8("简体中文")},
        {"zh-TW",QString::fromUtf8("繁體中文")}};
    return list;
}

QString match(const QStringList &wanted) {
    for (const auto &name:wanted) {
        const QLocale locale(name);
        if (locale.language()==QLocale::C) continue;
        if (locale.language()==QLocale::Chinese)
            return locale.script()==QLocale::TraditionalHanScript?"zh-TW":"zh-CN";
        for (const auto &choice:all()) if (QLocale(choice.code).language()==locale.language()) return choice.code;
    }
    return "en";
}

QString chosen() {
    const auto code=QSettings().value("language").toString();
    for (const auto &choice:all()) if (choice.code==code) return code;
    return {};
}

void choose(const QString &code) {
    if (code.isEmpty()) QSettings().remove("language");
    else QSettings().setValue("language",code);
}

QString current() {return inUse;}
bool joined() {return QStringList{"ar","bn","hi","th","ur"}.contains(inUse);}

bool use(const QString &code) {
    delete std::exchange(active,nullptr);
    inUse="en";
    if (code!="en") {
        auto words=std::make_unique<Words>();
        if (!words->load(code) || !QCoreApplication::installTranslator(words.get())) return false;
        active=words.release();inUse=code;
    }
    // Dates and sizes follow the system unless it speaks another language.
    const QLocale system=QLocale::system(),own(inUse);
    QLocale::setDefault(own.language()==system.language()?system:own);
    QGuiApplication::setLayoutDirection(own.textDirection());
    return true;
}

void start() {
    auto code=qEnvironmentVariable("FLUXDESK_LANGUAGE");
    if (code.isEmpty()) code=chosen();
    use(code.isEmpty()?match(QLocale::system().uiLanguages()):match({code}));
}
}
