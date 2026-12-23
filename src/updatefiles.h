#pragma once
#include <QString>
// Puts a new version in the place of the installed one, and back. Everything
// moves by renaming on one volume, which also works for programs and libraries
// that run right now, on Windows too. Files the new version does not bring stay
// as they are, so whatever else is in the folder is never touched. The one
// exception are libraries that the last update brought itself and that the new
// version no longer has. <root>/.fluxdesk-files names them.
//
//   <stage>/new      the unpacked new version, without the archive's top folder
//   <stage>/old      what it replaced, kept until the new version has started
//   <stage>/added    files that had no earlier version, for the way back
//   <stage>/moving   exists while files move, in either direction. As long as it
//                    does, <stage>/old may hold the only copy of a file.
namespace flux::UpdateFiles {
// A folder of files. `program` is moved last and is relative to `root`.
bool replace(const QString &stage,const QString &root,const QString &program,QString *why);
bool restore(const QString &stage,const QString &root,QString *why);
bool interrupted(const QString &stage);
// One folder as a whole, such as a Mac app. It changes places in one step.
// Without an earlier one at `target` it is only moved there.
bool replaceWhole(const QString &stage,const QString &target,QString *why);
bool restoreWhole(const QString &stage,const QString &target,QString *why);
// Copies an unpacked version with its links and permissions.
bool copyTree(const QString &from,const QString &to,QString *why);
bool moveTo(const QString &from,const QString &to,QString *why);
bool removeTree(const QString &path);
// Empties a stage for another version. What still runs from it on Windows can't
// be deleted, so it moves to a folder beside the stage. Refuses while files move.
bool clear(const QString &stage);
// Deletes a stage and such folders, as far as possible. Leaves it alone while files move.
void tidy(const QString &stage);
}
