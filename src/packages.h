#pragma once
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

// Signed software packages and workflows from a workspace job library.
// Everything here checks data that the library signature already covers, so a
// mistake in a signed manifest still cannot turn a package name into an option.
namespace flux::Packages {
struct Command {
    QString program;
    QStringList arguments;
    QHash<QString,QString> environment;
};
struct Step {
    QString job,type;  // type is builtin, script or package
    QJsonObject entry,args;
    int timeout=120;
};
struct Workflow {
    QList<Step> steps;
    QString kind;
    bool proceed=false;  // Continue after a failed step.
};
// windows, macos or linux for a known manager, otherwise empty.
QString platform(const QString &manager);
// msi and pkg install a file from the library instead of naming a package.
bool filed(const QString &manager);
// An empty string when the signed package entry is valid.
QString check(const QJsonObject &entry);
// The commands that install or upgrade a checked package, run in order without a shell.
// file is the verified installer for msi and pkg. Fills problem when a tool is missing.
QList<Command> commands(const QJsonObject &entry,const QString &file,bool administrator,QString *problem);
// Resolves a workflow of the verified manifest into its steps for this platform.
QString workflow(const QJsonObject &manifest,const QString &id,const QString &platform,Workflow &flow);
// Whether this process runs as root. Root-only managers use sudo -n otherwise.
bool administrator();
// Absolute path of a package tool, or empty. Tests replace the lookup with fakes.
QString locate(const QString &tool);
void setLocator(std::function<QString(const QString &)> find);
}
