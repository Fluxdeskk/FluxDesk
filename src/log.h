#pragma once
// Diagnostic logs. Each process writes timestamped lines to a file of its own
// that rotates, so that a failure can be read back afterwards. Where the files
// are and how they look is in log.cpp and guides/desktop.md.
//
// Log where a failure is noticed, once, in the category of that part, with
// what was being done and what the system said:
//   qCWarning(lcCapture).noquote()<<"Could not open display"<<id<<Log::systemError(hr);
// Info is for the few events that explain the rest, such as a session that
// starts or ends or the encoder it chose. Debug stays off unless someone asks
// for it with QT_LOGGING_RULES="flux.*.debug=true".
//
// Never log invitations, keys, seeds, passwords, tokens or verification codes,
// nor what people type, copy, say, show or send. Nothing per frame, packet or
// input event: only changes of state.
#include <QLoggingCategory>
#include <QString>

namespace flux {
Q_DECLARE_LOGGING_CATEGORY(lcApp)       // Start, exit, single instance, settings, the main window.
Q_DECLARE_LOGGING_CATEGORY(lcSession)   // Invitations, approval, sessions and their viewers.
Q_DECLARE_LOGGING_CATEGORY(lcNet)       // Transport: QUIC, relays, routes and TLS.
Q_DECLARE_LOGGING_CATEGORY(lcCapture)   // Displays, capture, virtual screens, HDR and color.
Q_DECLARE_LOGGING_CATEGORY(lcVideo)     // Encoders, decoders and drawing.
Q_DECLARE_LOGGING_CATEGORY(lcAudio)     // System sound and microphones.
Q_DECLARE_LOGGING_CATEGORY(lcInput)     // Keyboard, pointer, pen, gamepads and privacy mode.
Q_DECLARE_LOGGING_CATEGORY(lcFiles)     // File transfer, shared drives and the clipboard.
Q_DECLARE_LOGGING_CATEGORY(lcPrint)     // Remote printing.
Q_DECLARE_LOGGING_CATEGORY(lcUsb)       // USB devices.
Q_DECLARE_LOGGING_CATEGORY(lcRecording) // Recordings and their archive.
Q_DECLARE_LOGGING_CATEGORY(lcTeam)      // Teams workspaces, settings profiles and background jobs.
Q_DECLARE_LOGGING_CATEGORY(lcAccess)    // Saved and unattended access, startup and administrator access.
Q_DECLARE_LOGGING_CATEGORY(lcRemote)    // The built-in VNC and RDP clients.

namespace Log {
// Which process this is. Each kind writes a file of its own, so that two of
// them never share one. The agent at the macOS login window writes to stderr,
// which launchd keeps in /Library/Logs.
enum class Role { App, Companion, Agent, LoginWindow };
// Starts the log of this process and notes what it runs on. Call once, early
// in main() and after the application's name is set. Until then messages go
// where Qt sends them by default.
void start(Role role);
// The platform, its displays and changes to them and to the network. Call
// once the application object exists.
void environment();
// This process now owns its profile. Notes an earlier owner that did not
// exit normally, for example because it crashed.
void claim();
// It ended that way within its first minute. What it does at its start may be
// the reason.
bool stumbled();
// Notes how the process ends, and returns the code.
int finish(int code);
// Where this process writes. Empty for stderr or when the file can't be opened.
QString folder();
QString file();
// "Access is denied. (error 5)" for a Windows error code or HRESULT, and
// "Permission denied (errno 13)" elsewhere.
QString systemError(qint64 code);
// "2h 03m 12s", "1.4 MiB", and the short form of a device's public key that
// the app shows next to its name.
QString duration(qint64 ms);
QString size(qint64 bytes);
QString fingerprint(const QByteArray &publicKey);
}
}
