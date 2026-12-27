#pragma once
// Steps of the Windows Installer package, which starts them as the system, see
// packaging/windows.wxs. The package of a new version removes the one before
// first, and that one ends its own programs, so each knows what belongs to it.
//   --installer-close   End every program of this folder. Note who had FluxDesk open.
//   --installer-open    Open it for them again, in the background.
namespace flux {
// -1 for anything else.
int runInstallerStep(int argc,char **argv);
}
