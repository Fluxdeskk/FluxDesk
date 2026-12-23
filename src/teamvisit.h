#pragma once
#include "team.h"

namespace flux {
// As a member of a team: asks for a computer that allows unattended support,
// waits for it to answer and claims its invitation. `context` ends the wait.
void visitTeamComputer(Team *team,int computer,bool control,const QString &code,QObject *context,
                       std::function<void(QString invitation,QString error)> done);
}
