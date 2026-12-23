#!/usr/bin/env python3
"""Keep the interface languages in step with the source code.

  languages.py update             collect the text inside tr() into en.txt and move
                                  the lines of every language along
  languages.py check              fail when a file is out of step or a line is broken
  languages.py missing CODE       print what CODE does not have yet, as JSON
  languages.py fill CODE FILE     add translations from JSON {"English": "translation"}

Line n of src/languages/CODE.txt translates line n of en.txt. An empty line stays
English. qt.txt lists the text that Qt itself asks for, such as "Cancel".
"""
import json
import re
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
folder = root / "src/languages"
# Written in full, so a comment or a string never looks like a call.
token = re.compile(
    r"""//[^\n]*|/\*.*?\*/|(?:u8|u|U|L)?R"(?P<d>[^(\s]*)\(.*?\)(?P=d)"|(?P<text>(?:u8)?"(?:[^"\\\n]|\\.)*")"""
    r"""|'(?:[^'\\\n]|\\.)+'|(?P<call>\b(?:tr|QT_TR_NOOP)\s*\()|\s+|\w+|.""", re.S)
escapes = {"n": "\\n", "t": "\t", '"': '"', "\\": "\\", "'": "'"}
place = re.compile(r"%L?\d+")
tag = re.compile(r"</?[a-z][^>]*>|\{[a-z]+\}")


def plain(literal):
    body = literal[literal.index('"') + 1:-1]
    return re.sub(r"\\(.)", lambda m: escapes[m.group(1)], body)


def used():
    """All text inside tr() and QT_TR_NOOP(), in the order of the files."""
    files = sorted(p for part in ("src", "mobile") for kind in ("*.h", "*.cpp", "*.mm") for p in (root / part).glob(kind))
    found = {}
    for path in files:
        source = path.read_text(encoding="utf-8")
        call, parts = False, []
        for match in token.finditer(source):
            if match.group("call"):
                call, parts = True, []
            elif match.group("text") and call:
                parts.append(match.group("text"))
            elif call and (match.group(0).isspace() or match.group(0).startswith(("//", "/*"))):
                continue
            elif call:
                if parts:
                    try:
                        found.setdefault("".join(map(plain, parts)), path.name)
                    except KeyError as error:
                        sys.exit(f"{path}: write {error} as the character itself in {parts}")
                call = False
    for line in (folder / "qt.txt").read_text(encoding="utf-8").splitlines():
        if line:
            found.setdefault(line, "Qt")
    return found


def lines(code):
    path = folder / f"{code}.txt"
    return path.read_text(encoding="utf-8").split("\n")[:-1] if path.exists() else []


def save(code, rows):
    (folder / f"{code}.txt").write_bytes("".join(row + "\n" for row in rows).encode())


def codes():
    listed = re.findall(r'(?m)^ +\{"([a-z]{2}(?:-[A-Z]{2})?)",', (root / "src/language.cpp").read_text(encoding="utf-8"))
    return [code for code in listed if code != "en"]


def table(code):
    english, other = lines("en"), lines(code)
    if other and len(english) != len(other):
        sys.exit(f"{code}.txt has {len(other)} lines and en.txt has {len(english)}. Restore both, then run update.")
    return {a: b for a, b in zip(english, other) if b}


def problem(english, other):
    if sorted(place.findall(english)) != sorted(place.findall(other)):
        return "other %1 places"
    if sorted(tag.findall(english)) != sorted(tag.findall(other)):
        return "other tags"
    if english.count("\\n") != other.count("\\n"):
        return "other line breaks"
    if "\n" in other or "\r" in other:
        return "a line break"
    if (english[:1] == " ") != (other[:1] == " ") or (english[-1:] == " ") != (other[-1:] == " "):
        return "other spaces at an end"
    return ""


def main():
    command = sys.argv[1] if len(sys.argv) > 1 else ""
    if command == "update":
        tables = {code: table(code) for code in codes()}
        now = list(used())
        for code, words in tables.items():
            save(code, [words.get(text, "") for text in now])
        save("en", now)
        print(f"{len(now)} lines in {len(tables) + 1} languages")
        for code, words in tables.items():
            count = sum(text not in words for text in now)
            if count:
                print(f"  {code}: {count} to translate")
    elif command == "check":
        faults = []
        if lines("en") != list(used()):
            faults.append("en.txt is out of step with the source. Run packaging/languages.py update.")
        for code in codes():
            if not lines(code):
                faults.append(f"{code}.txt is missing")
            for text, words in table(code).items():
                why = problem(text, words)
                if why:
                    faults.append(f"{code}: {why}: {text!r} -> {words!r}")
        listed = (folder / "languages.qrc").read_text(encoding="utf-8")
        faults += [f"languages.qrc has no {code}.txt" for code in ["en", *codes()] if f">{code}.txt<" not in listed]
        print("\n".join(faults[:60]) or f"{len(lines('en'))} lines, {len(codes()) + 1} languages")
        sys.exit(bool(faults))
    elif command == "missing" and len(sys.argv) == 3:
        words = table(sys.argv[2])
        json.dump([text for text in lines("en") if text not in words], sys.stdout, ensure_ascii=False, indent=0)
    elif command == "fill" and len(sys.argv) == 4:
        code, english = sys.argv[2], lines("en")
        words, known, bad = table(code), set(english), 0
        for text, other in json.loads(Path(sys.argv[3]).read_text(encoding="utf-8")).items():
            why = "not in en.txt" if text not in known else problem(text, other)
            if why:
                bad += 1
                print(f"{why}: {text!r} -> {other!r}")
            elif other:
                words[text] = other
        save(code, [words.get(text, "") for text in english])
        print(f"{code}: {len(words)} of {len(english)}, {bad} refused")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
