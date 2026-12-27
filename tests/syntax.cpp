// Colors for code: what each language calls a word, a text or a comment, what
// a line leaves open for the next one, and which language a text is in.
#include "syntax.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QSet>
#include <stdexcept>
using namespace flux;
using Syntax::Look;
static void check(bool value,const QString &reason) {
    if (!value) throw std::runtime_error(reason.toStdString());
}
namespace {
constexpr const char *names[Syntax::looks]={"plain","keyword","type","constant","number","string","escape","comment","function","variable","tag","attribute","meta","heading","link","added","removed"};
// Every place in a text with its look, one letter for each.
QList<QList<Look>> paint(const Syntax::Language &language,const QStringList &lines) {
    QList<QList<Look>> all;
    int state=0;
    for (const auto &line:lines) {
        QList<Syntax::Part> parts;
        state=Syntax::color(language,line,state,parts);
        check(state>=0,"A state is negative");
        QList<Look> looks(line.size(),Look::Plain);
        int end=0;
        for (const auto &p:parts) {
            check(p.at>=end && p.length>0 && p.at+p.length<=line.size(),QString("%1: a part is outside of the line or over another one in \"%2\"").arg(language.name,line));
            end=p.at+p.length;
            for (int i=p.at;i<end;++i) looks[i]=p.look;
        }
        all.append(looks);
    }
    return all;
}
int wrong=0;
// `what` as it stands in the text, and how it has to look. "#2" is the second one.
void expect(const char *id,const QString &text,std::initializer_list<std::pair<const char *,Look>> wanted) {
    const auto &language=Syntax::find(id);
    check(language.id==id,QString("There is no language %1").arg(id));
    const auto lines=text.split('\n');
    const auto looks=paint(language,lines);
    for (const auto &[raw,look]:wanted) {
        auto what=QString::fromUtf8(raw);
        int nth=1;
        if (const auto mark=what.lastIndexOf('#');mark>0 && what.mid(mark+1).toInt()>0) {nth=what.mid(mark+1).toInt();what.truncate(mark);}
        bool found=false;
        for (int l=0;l<lines.size() && !found;++l) for (qsizetype at=lines[l].indexOf(what);at>=0;at=lines[l].indexOf(what,at+1)) if (!--nth) {
            for (qsizetype i=at;i<at+what.size();++i) if (looks[l][i]!=look) {
                qWarning().noquote()<<QString("%1: \"%2\" in \"%3\" is %4, not %5").arg(language.name,what,lines[l],names[int(looks[l][i])],names[int(look)]);
                ++wrong;break;
            }
            found=true;break;
        }
        check(found,QString("%1: the test has no \"%2\"").arg(language.name,what));
    }
}
void words() {
    expect("python","@cache\ndef greet(name: str) -> None:\n    \"\"\"Says\n    hello\"\"\"\n    print(f\"Hi {name}\\n\", r'\\d', 0x1F, 1.5e-3)  # note\n    return self.class_",
        {{"@cache",Look::Meta},{"def",Look::Keyword},{"greet",Look::Function},{"str",Look::Type},{"None",Look::Constant},{"\"\"\"Says",Look::String},{"hello\"\"\"",Look::String},
         {"print",Look::Type},{"f\"Hi ",Look::String},{"{name}",Look::Variable},{"\\n",Look::Escape},{"r'\\d'",Look::String},{"0x1F",Look::Number},{"1.5e-3",Look::Number},{"# note",Look::Comment},{"return",Look::Keyword}});
    expect("cpp","#include <vector>\ntemplate<class T> T *Box<T>::get() const { // one\n  /* two\n  lines */ auto s=R\"x(raw \" )\" text)x\"; char c='\\'';\n  return n>1'000u ? nullptr : new Thing(\"a\\tb\");",
        {{"#include",Look::Meta},{"<vector>",Look::String},{"template",Look::Keyword},{"get",Look::Function},{"// one",Look::Comment},{"/* two",Look::Comment},{"lines */",Look::Comment},
         {"auto",Look::Keyword},{"raw \" )\" text)x\"",Look::String},{"char",Look::Type},{"'\\''",Look::String},{"1'000u",Look::Number},{"nullptr",Look::Constant},{"\\t",Look::Escape}});
    expect("javascript","const re = /a[/]b+/gi, half = total / 2 / 3;\nconst t = `line ${a + b}\n still` + x.class; // c\nasync function load() { return await fetch('x') }",
        {{"const",Look::Keyword},{"/a[/]b+/gi",Look::String},{"2",Look::Number},{" / #2",Look::Plain},{"`line ",Look::String},{"${a + b}",Look::Variable},{" still`",Look::String},{"class",Look::Plain},
         {"// c",Look::Comment},{"load",Look::Function},{"fetch",Look::Function},{"'x'",Look::String}});
    expect("rust","fn longest<'a>(x: &'a str) -> Option<char> {\n    let r = r#\"say \"hi\" \"#; /* a /* b */ c */ println!(\"{}\", 'x');",
        {{"fn",Look::Keyword},{"longest",Look::Function},{"'a",Look::Variable},{"str",Look::Type},{"Option",Look::Type},{"r#\"say \"hi\" \"#",Look::String},{"/* a /* b */ c */",Look::Comment},{"println!",Look::Meta},{"'x'",Look::String}});
    expect("bash","#!/bin/bash\nfor f in \"$HOME\"/*.txt; do echo ${f%.txt} $# # note\ncat <<EOF | sort\nsome $text\nEOF\ndone",
        {{"#!/bin/bash",Look::Comment},{"for",Look::Keyword},{"$HOME",Look::Variable},{"${f%.txt}",Look::Variable},{"$#",Look::Variable},{"# note",Look::Comment},{"<<EOF",Look::Meta},{"sort",Look::Type},{"some ",Look::String},{"$text",Look::Variable},{"EOF#2",Look::Meta},{"done",Look::Keyword}});
    expect("sql","SELECT name, COUNT(*) FROM users -- all\nWHERE city='it''s' AND id=@id /* x */ LIMIT 10;",
        {{"SELECT",Look::Keyword},{"COUNT",Look::Type},{"FROM",Look::Keyword},{"-- all",Look::Comment},{"''",Look::Escape},{"@id",Look::Variable},{"/* x */",Look::Comment},{"10",Look::Number}});
    expect("html","<!-- a\nb --><div class=\"x\" hidden>Fish &amp; chips</div>\n<script>\nlet a = 'b'; // c\n</script><style>\np { color: red; }\n</style>",
        {{"<!-- a",Look::Comment},{"b -->",Look::Comment},{"div",Look::Tag},{"class",Look::Attribute},{"\"x\"",Look::String},{"hidden",Look::Attribute},{"&amp;",Look::Escape},{"let",Look::Keyword},{"'b'",Look::String},{"// c",Look::Comment},
         {"script#2",Look::Tag},{"color",Look::Attribute},{"style#2",Look::Tag}});
    expect("css","@media (max-width: 600px) {\n  .card:hover > a, #top { color: #ff0; margin: -1.5em auto; /* n */ background: url(\"a.png\") !important; }\n}",
        {{"@media",Look::Keyword},{"600px",Look::Number},{".card",Look::Function},{"#top",Look::Function},{"color",Look::Attribute},{"#ff0",Look::Constant},{"1.5em",Look::Number},{"/* n */",Look::Comment},{"url",Look::Function},{"\"a.png\"",Look::String},{"!important",Look::Keyword}});
    expect("json","{\"name\": \"a\\\"b\", \"n\": [-1.5, true, null]} // c",{{"\"name\"",Look::Attribute},{"\"a\\\"b\"",Look::String},{"-1.5",Look::Number},{"true",Look::Constant},{"// c",Look::Comment}});
    expect("yaml","a-key: &ref value # c\nlist:\n  - name: \"x\"\n    count: 12\n    on: true\ntext: |\n  any: thing\n  # here\nnext: 'y'",
        {{"a-key",Look::Attribute},{"&ref",Look::Variable},{"value",Look::Plain},{"# c",Look::Comment},{"name",Look::Attribute},{"\"x\"",Look::String},{"12",Look::Number},{"true",Look::Constant},{"any: thing",Look::String},{"# here",Look::String},{"next",Look::Attribute},{"'y'",Look::String}});
    expect("markdown","# Title\nSome `code`, **bold** and [a link](https://x.y).\n```python\ndef f(): pass\n```\n- item",
        {{"# Title",Look::Heading},{"`code`",Look::String},{"**bold**",Look::Type},{"[a link]",Look::Link},{"(https://x.y)",Look::String},{"```python",Look::Meta},{"def",Look::Keyword},{"f#2",Look::Function},{"-",Look::Keyword}}
        );
    expect("lua","local s = [==[ a ]] b\n ]==] .. 'c' --[[ d\n e ]] return nil -- f",{{"local",Look::Keyword},{"[==[ a ]] b",Look::String},{" ]==]",Look::String},{"'c'",Look::String},{"--[[ d",Look::Comment},{" e ]]",Look::Comment},{"return",Look::Keyword},{"nil",Look::Constant},{"-- f",Look::Comment}});
    expect("ruby","=begin\nwords\n=end\ndef ready?(x) = @name =~ /ok #{x}/i ? :yes : \"no #{x}\"",{{"=begin",Look::Comment},{"words",Look::Comment},{"def",Look::Keyword},{"ready?",Look::Function},{"@name",Look::Variable},{"/ok #{x}/i",Look::String},{":yes",Look::Constant},{"#{x}#2",Look::Variable}});
    expect("go","func (s *Server) Run(ctx context.Context) error { x := `raw\n\\n`; return nil }",{{"func",Look::Keyword},{"Run",Look::Function},{"error",Look::Type},{"`raw",Look::String},{"\\n`",Look::String},{"nil",Look::Constant}});
    expect("csharp","var s = @\"a \"\" b\nc\"; var t = $\"x {y}\"; #if DEBUG",{{"var",Look::Type},{"@\"a ",Look::String},{"\"\"",Look::Escape},{"c\"",Look::String},{"{y}",Look::Variable}});
    expect("vb","Dim x As Integer ' note\nREM also\nIf x <> 1 Then MsgBox \"a \"\"b\"\"\"",{{"Dim",Look::Keyword},{"Integer",Look::Type},{"' note",Look::Comment},{"REM also",Look::Comment},{"Then",Look::Keyword}});
    expect("clojure","(defn add! [a b] ; note\n  (let [m {:key 1}] (+ a b)))",{{"defn",Look::Keyword},{"add!",Look::Function},{"; note",Look::Comment},{"let",Look::Keyword},{":key",Look::Constant},{"1",Look::Number}});
    expect("toml","[package]\nname = \"x\" # c\nedition = 2021",{{"[package]",Look::Heading},{"name",Look::Attribute},{"\"x\"",Look::String},{"# c",Look::Comment},{"2021",Look::Number}});
    expect("makefile","CC := gcc\nall: main.o\n\t$(CC) -o $@ $^ # c",{{"CC",Look::Attribute},{"all",Look::Attribute},{"$(CC)",Look::Variable},{"$@",Look::Variable},{"# c",Look::Comment}});
    expect("docker","FROM alpine AS b\nRUN echo ${X} # not one\n# one",{{"FROM",Look::Keyword},{"AS",Look::Keyword},{"RUN",Look::Keyword},{"${X}",Look::Variable},{"# one",Look::Comment}});
    expect("diff","diff --git a/x b/x\n@@ -1 +1 @@\n-old\n+new\n same",{{"diff --git a/x b/x",Look::Meta},{"@@ -1 +1 @@",Look::Heading},{"-old",Look::Removed},{"+new",Look::Added},{" same",Look::Plain}});
    expect("latex","\\begin{itemize} $x^2$ 50\\% % c",{{"\\begin",Look::Keyword},{"itemize",Look::Type},{"$x^2$",Look::String},{"\\%",Look::Escape},{"% c",Look::Comment}});
    expect("swift","let s = \"a \\(b + c) d\"; @main struct App {}",{{"let",Look::Keyword},{"\"a ",Look::String},{"\\(b + c)",Look::Variable},{" d\"",Look::String},{"@main",Look::Meta},{"App",Look::Type}});
    expect("php","<?php\n$x = 'a $b'; echo \"c $d\"; # e\nfunction go() {}",{{"$x",Look::Variable},{"'a $b'",Look::String},{"$d",Look::Variable},{"# e",Look::Comment},{"go",Look::Function}});
    expect("scss","$c: red;\n.a { &:hover { color: $c; } // n\n}",{{"$c",Look::Variable},{".a",Look::Function},{"color",Look::Attribute},{"$c#2",Look::Variable},{"// n",Look::Comment}});
    expect("","if (x) return 1; // nothing of this",{{"if (x) return 1; // nothing of this",Look::Plain}});
}
void guesses() {
    for (const auto &[title,text,id]:{std::tuple{"main.py","","python"},{"C:\\x\\App.TSX","","typescript"},{"Dockerfile","","docker"},{"CMakeLists.txt","","cmake"},{"notes","some words about nothing in particular","" },{"a.h","class X {};","cpp"},{"a.h","int f(void);","c"},
            {"Untitled","#!/usr/bin/env python3\nx=1","python"},{"Untitled","def add(a, b):\n    return a + b\n\nprint(add(1, 2))\n","python"},{"Untitled","#include <iostream>\nint main() { std::cout << 1; }\n","cpp"},{"Untitled","#include <stdio.h>\nint main(void) { printf(\"x\"); return 0; }\n","c"},
            {"Untitled","const a = require('fs');\nconsole.log(a);\n","javascript"},{"Untitled","interface A { name: string; }\nconst a: A = { name: 'x' };\n","typescript"},{"Untitled","public class A {\n  public static void main(String[] args) { System.out.println(1); }\n}\n","java"},
            {"Untitled","SELECT * FROM users WHERE id = 1;\n","sql"},{"Untitled","{\n  \"a\": 1\n}\n","json"},{"Untitled","<!DOCTYPE html>\n<html><body></body></html>\n","html"},{"Untitled","package main\n\nfunc main() { x := 1 }\n","go"},{"Untitled","fn main() {\n    let mut x = 1;\n    println!(\"{}\", x);\n}\n","rust"},
            {"Untitled","# Title\n\nSome [link](https://a.b)\n","markdown"},{"Untitled","Dear all,\nplease find the notes of our meeting below. We talked about the import of goods and class sizes.\n",""},{"Untitled","body {\n  color: red;\n}\n","css"}})
        if (Syntax::guess(title,text)!=id) ++wrong,qWarning().noquote()<<QString("%1 with \"%2\" looks like \"%3\", not \"%4\"").arg(title,QString(text).left(40).simplified(),Syntax::guess(title,text),id);
}
void table() {
    QSet<QString> ids,titles;
    for (const auto &l:Syntax::all()) {
        check(!ids.contains(l.id) && !titles.contains(l.name) && !l.endings.isEmpty(),"A language is there twice or has no ending: "+l.name);
        ids.insert(l.id);titles.insert(l.name);
        check(l.open.isEmpty()==l.close.isEmpty(),"A comment has no end in "+l.name);
        // Its own ending leads back to it.
        const auto back=Syntax::guess("file."+l.endings[0],{});
        check(back==l.id,QString("A file with .%1 is taken for %2, not %3").arg(l.endings[0],back,l.name));
    }
    check(ids.size()>75 && Syntax::all()[0].id.isEmpty() && Syntax::find("from the future").id.isEmpty(),"The list of languages is wrong");
}
void anything() {
    // No text can lead outside of a line, whatever the line before left open.
    QRandomGenerator r(5);
    const QStringList pieces{"\"","'","`","\"\"\"","'''","/*","*/","//","#","--","[[","]]","[==[","]==]","<!--","-->","<","</",">","{","}","(",")","${","#{","{{","}}","$","@","%","\\","\\\"","R\"x(",")x\"","r#\"","\"#","<<EOF","EOF","=begin","=end","<script","<style","</script>","</style>",
        "```","```js","***","|",":","- ","key: ","= ","0x","1e","1.","'a","word"," ","\t","é","👍",QString(QChar(0xd83d)),"def ","class ","if"};
    for (const auto &l:Syntax::all()) for (int n=0;n<400;++n) {
        QStringList lines;
        for (int i=r.bounded(1,6);i--;) {QString s;for (int k=r.bounded(12);k--;) s+=pieces[r.bounded(pieces.size())];lines.append(s);}
        paint(l,lines);
        // A state that another version, language or mistake left behind.
        QList<Syntax::Part> parts;
        Syntax::color(l,lines[0],int(r.generate()&0x7fffffff),parts);
        for (const auto &p:std::as_const(parts)) check(p.at>=0 && p.length>0 && p.at+p.length<=lines[0].size(),"An unknown state leads outside of the line in "+l.name);
    }
}
void speed() {
    const QStringList some{"    for (int i = 0; i < count; ++i) total += values[i]; // and so on","  const auto name=QString(\"a \\\"b\\\" %1\").arg(value);","/* a comment */ return x ? nullptr : new Thing<int>(1.5f, 0xff);","","}"};
    const auto &cpp=Syntax::find("cpp");
    QElapsedTimer clock;clock.start();
    int state=0;
    QList<Syntax::Part> parts;
    for (int i=0;i<200000;++i) {parts.clear();state=Syntax::color(cpp,some[i%5],state,parts);}
    const auto ms=clock.elapsed();
    qInfo().noquote()<<QString("200000 lines in %1 ms, %2 languages").arg(ms).arg(Syntax::all().size());
    check(ms<4000,"Too slow for a long file");
    // One very long line, such as a packed script.
    clock.restart();
    QString packed;while (packed.size()<19000) packed+="var a=/x/g,b='c'+`d${e}`;f(1);";
    for (int i=0;i<20;++i) {parts.clear();Syntax::color(Syntax::find("javascript"),packed,0,parts);}
    check(clock.elapsed()<2000,"Too slow for a long line");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        table();words();guesses();
        check(!wrong,QString("%1 places have the wrong look").arg(wrong));
        anything();speed();
        qInfo()<<"Syntax passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        return 1;
    }
}
