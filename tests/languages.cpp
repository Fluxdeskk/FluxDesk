// Every interface language loads, fits its English text and turns the layout
// the right way. packaging/languages.py checks the words themselves.
#include "language.h"
#include <QApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <cstdio>
#include <cstdlib>
using namespace flux;
static void check(bool ok,const QString &what) {
    if (ok) return;
    fprintf(stderr,"%s\n",qPrintable(what));std::exit(1);
}
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName("Languages");
    QSettings().clear();
    const std::pair<QStringList,QString> wishes[]{{{"en-IN","hi-IN"},"en"},{{"gu-IN","hi-Deva-IN"},"hi"},{{"pt-PT"},"pt-BR"},{{"es-419","en-US"},"es"},
        {{"zh-Hans-CN"},"zh-CN"},{{"zh-Hant-HK"},"zh-TW"},{{"zh-TW"},"zh-TW"},{{"zh"},"zh-CN"},{{"ur-PK"},"ur"},{{"C"},"en"},{{},"en"}};
    for (const auto &[wanted,code]:wishes) check(Language::match(wanted)==code,wanted.join(' ')+" gives "+Language::match(wanted));
    check(Language::chosen().isEmpty(),"A language was chosen before anyone did");
    Language::choose("de");check(Language::chosen()=="de","The choice was not kept");
    QSettings().setValue("language","xx");check(Language::chosen().isEmpty(),"An unknown language was accepted");
    Language::choose({});check(!QSettings().contains("language"),"Following the system left a choice behind");

    QFile file(":/languages/en.txt");check(file.open(QIODevice::ReadOnly),"The English text is missing");
    auto lines=QString::fromUtf8(file.readAll()).split('\n');lines.removeLast();
    check(lines.size()>1000,"The English text is short");
    for (const auto &choice:Language::all()) {
        check(Language::use(choice.code) && Language::current()==choice.code,choice.code+" does not load");
        const bool right=choice.code=="ar" || choice.code=="ur";
        check(app.layoutDirection()==(right?Qt::RightToLeft:Qt::LeftToRight),choice.code+" has the wrong direction");
        int done=0;
        for (auto text:lines) {
            text.replace("\\n","\n");
            const auto words=tr(text.toUtf8().constData());
            check(!words.isEmpty() && words.count('\n')==text.count('\n'),choice.code+" breaks: "+text);
            done+=words!=text;
        }
        if (choice.code=="en") {check(!done,"English changed");continue;}
        printf("%s: %d of %d lines differ from English\n",qPrintable(choice.code),done,int(lines.size()));
        check(done*100>=lines.size()*85,choice.code+" is mostly in English");
        // Text that Qt asks for by itself comes from the same words, in any context.
        QDialogButtonBox box(QDialogButtonBox::Cancel);
        check(box.button(QDialogButtonBox::Cancel)->text().remove('&')==tr("Cancel").remove('&'),choice.code+" leaves Qt's buttons in English");
        check(QObject::tr("Settings")==tr("Settings") && translated("Settings")==tr("Settings"),choice.code+" differs by context");
    }
    check(Language::use("en") && tr("Settings")=="Settings","English did not come back");
    check(!Language::use("xx") && Language::current()=="en","A language that does not exist loaded");
}
