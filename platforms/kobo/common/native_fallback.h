#pragma once
#include <functional>
class QString;
class QObject;
class QDialog;

namespace kobalt {
// Nickel owns the modal styling and OK button; no bundled assets are needed.
QDialog *showMissingAssetsAlert(const QString &installedVersion, bool filesystemRecovery = false);

// Consume the retained opening only after acceptance; cancellation releases it.
void bindReaderFallback(QObject *owner, QDialog *dialog, std::function<void()> continueOpening,
                        int automaticDelay = -1);
} // namespace kobalt
