#pragma once
#include <QString>

namespace flux {
// Search only the bundled guides. No session or clipboard data is indexed.
QString searchGuides(const QString &query);
// The passages of one bundled guide section, titled like "Teams · Recording archive", or empty.
QString guideSection(const QString &title);
}
