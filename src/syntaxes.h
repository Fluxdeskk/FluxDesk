#pragma once
#include <QtGlobal>
#include <iterator>

// The languages of syntax.cpp. To add one, add a row in syntaxes.cpp.
namespace flux::Syntax {
enum Flag : quint32 {
    NoCase=1,       // Words count in any case.
    Nested=2,       // Comments inside of comments.
    Dollar=4,       // $name is a variable, also inside of text.
    At=8,           // @name is an annotation, or a variable with Dollar.
    Directive=16,   // # at the start of a line speaks to the compiler.
    Dash=32,        // Names may contain a dash.
    Capital=64,     // A capital letter starts a type, and only capitals are a constant.
    Pattern=128,    // /.../ is a regular expression where a value can stand.
    Colon=256,      // A colon at the end indents the next line.
    Keys=512,       // name: or name = at the start of a line is a key.
    Sections=1024,  // [name] on a line of its own is a heading.
    Symbols=2048,   // :name is a constant.
    HashBrace=4096, // #{...} inside of text is code.
    NoCalls=8192,   // name( is not a function.
    Percent=16384,  // %name% and %1 are variables.
    Brace=32768,    // ${...} inside of text is code.
    Apart=65536,    // A comment begins only after a space or at the start of the line.
    First=131072,   // The first word of a line is a function (commands).
};
enum class Kind : quint8 { Code, Markup, Markdown, Style, Json, Yaml, Diff, Tex };
struct Grammar {
    const char *id,*name;
    const char *files;     // Endings, and whole names after "=".
    const char *line;      // What starts a comment to the end of the line, by spaces.
    const char *block;     // Pairs around longer comments, by spaces.
    const char *quotes;    // See `quotes` in syntax.cpp.
    const char *prefixes;  // Words that belong to the text they stand in front of.
    quint32 flags;
    Kind kind;
    const char *keywords,*types,*constants;
};
extern const Grammar grammars[];
extern const int grammarCount;
}
