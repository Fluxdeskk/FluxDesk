# Contributing to FluxDesk

Thank you for helping. FluxDesk is free software under the [GNU AGPL 3.0](LICENSE) with the [additional terms in NOTICE](NOTICE). By sending a change you agree that it is distributed under the same terms. The FluxDesk name and logo follow the [name and logo policy](TRADEMARKS.md).

## What goes where

| Area | Location | Language |
|---|---|---|
| Desktop app, sessions, capture and input | `src/` (platform code in `windows.cpp`, `mac.mm`, `linux.cpp`, `portal.cpp`) | C++20, Qt 6 |
| Screen codec | `lib/weave` | C++20, no dependencies |
| Internet transport | `net/` | Rust |
| Teams server | `team/` | Python 3.11+, standard library first |
| Optional server features | `team/<feature>.py`, registered in `FEATURES` in `team/service.py` | Python |
| Interface languages | `src/languages/`, one line for each line of `en.txt` | Text |
| Packaging and release checks | `packaging/` | CMake, PowerShell, shell, Python |
| Tests | `tests/` | C++, Python, Node |

Pick a bug or an idea from the [issues](https://github.com/Fluxdeskk/FluxDesk/issues), and describe what you plan before large changes.

## Text and languages

Write visible text in English inside `tr()`, as a whole sentence with `%1` for what changes. Logs, settings keys and anything sent to the other computer stay outside. Then run:

```sh
python packaging/languages.py update       # puts new text into every language
python packaging/languages.py missing es   # lists what Spanish does not have yet
```

To correct a translation, edit its line in `src/languages/CODE.txt`. An empty line shows English. The README in other languages is in `docs/readme/`. For a new language, add it to `src/language.cpp` and `src/languages/languages.qrc`.

## Build and test

Follow [Build from source](guides/desktop.md#build-from-source) and the [platform guide](guides/distribution.md). Every change needs the CTest suite to pass on the platforms it touches:

```sh
cmake -S . -B build -G Ninja -DBUILD_TESTING=ON -DFLUX_LITE=ON   # plus your Qt, OpenSSL and Rust settings
cmake --build build
ctest --test-dir build --output-on-failure
```

Build both editions when you touch codecs or rendering. The Teams server suites also run on their own:

```sh
python -B tests/team_service.py
python -B tests/<feature>_service.py
node tests/console.cjs
```

Optional server features import their third-party packages lazily. Their tests skip those parts when the package is missing, so run them once in an environment that has `cryptography`, `PyJWT`, `ldap3`, `signxml` and `dnspython` installed.

On macOS with the current SDK, use a Qt kit with Multimedia and put Homebrew OpenSSL 3 first on `PATH`. The system `openssl` is LibreSSL, which writes PKCS #12 files that OpenSSL 3 cannot read.

### Check Windows and Linux code from another computer

`packaging/crosscheck.sh` compiles the Windows or Linux code behind `#ifdef` with Zig's clang, MinGW-w64 or glibc headers and the Qt headers of that platform. It finds compile errors early, but it neither links nor runs anything, so it does not replace a native build. `packaging/crosscheck-setup.sh` fetches Zig, the Qt headers and a few X11 headers into `build-tools/` first. On macOS the Linux check also needs Homebrew's `libx11` and `xorgproto`.

```sh
packaging/crosscheck-setup.sh
packaging/crosscheck.sh windows lite        # or full, or linux; file names limit the check
```

`src/printing.cpp` needs C++/WinRT and is skipped for Windows, as is the Wayland portal for Linux. Set `OPENSSL_INCLUDE` to another OpenSSL's headers to check that version.

## Expectations for changes

- **Consent first.** Nothing may capture, control, transfer or report without an explicit choice by the person whose device it is, and every grant must be revocable during the session. Keep features off by default.
- **No services by the project.** Do not add hosted endpoints. Anything that contacts another system must be configured by the user or operator. The one exception for statistics is the [anonymous usage count](guides/desktop.md#anonymous-usage-statistics) in `src/stats.cpp` and its relay in `packaging/stats-relay`, which stays off until the person agrees. The app also asks this project's GitHub releases for [new versions](guides/desktop.md#updates) in `src/update.cpp`, which a person can turn off and which installs nothing without their click. Do not add events or fields to the usage count without updating that section, the question in the app, the relay and their tests, and never anything that identifies a person or device or describes a session.
- **Treat peers and servers as hostile.** Validate sizes and fields of everything received, keep untrusted names out of file paths, and fail closed. Add a test with malformed input for new protocols.
- **Keep the workspace lock short.** Server features never perform network I/O while holding `ws.lock`. Return a deferred callable or use `tick()`, as described in `team/extensions.py`.
- **Audit without secrets.** Record who did what, never passwords, keys, tokens or message contents.
- **Stay portable.** Desktop code must build with MSVC, Clang and GCC. Guard platform code with `#ifdef` and give every platform a working fallback or a clear message.
- **Match the style.** The code is compact. Comments explain why, not what. Follow the surrounding file.
- **Document the behavior.** Update the guides in plain, short sentences. State limits honestly, including what has not been tested on real hardware.

## Sending a change

1. Keep one topic per pull request with tests that fail before the change.
2. Explain what you tested, on which operating systems and editions, and what you could not test.
3. Never include invitations, workspace keys, certificates or real addresses in issues, logs or fixtures.
4. Report security problems privately to the maintainers instead of opening a public issue.

Bundled components keep their own licenses under [packaging/licenses](packaging/licenses). Do not add a dependency without checking that its license is compatible and adding its notice.
