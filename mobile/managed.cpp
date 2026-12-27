#include "managed.h"
#include "team.h"

// A phone signs in to a team, but the team does not manage it: no inventory,
// no settings profile and no jobs. src/managed.cpp has those for desktops.
namespace flux {
Managed::Managed(Team *team) : QObject(team),team(team) {}
void Managed::enrolled() {}
void Managed::heartbeat() {}
QString Managed::installation(const QUrl &,bool) {return {};}
QString Managed::requiredOrigin() {return {};}
bool Managed::personalAccess() {return true;}
}
