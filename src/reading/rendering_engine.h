#pragma once
#include <QJsonObject>
#include <QString>
#include <utility>

namespace kobalt::renderingEngine {
inline constexpr auto preferenceKey = "rendering_engine";
enum class Backend { Blaze, WebKit };

inline Backend fromPreferences(const QJsonObject &preferences)
{
    return preferences.value(preferenceKey).toString() == QLatin1String("webkit") ? Backend::WebKit
                                                                                  : Backend::Blaze;
}

inline QString value(Backend backend)
{
    return backend == Backend::WebKit ? QStringLiteral("webkit") : QStringLiteral("blaze");
}

struct Selection
{
    Backend backend = Backend::Blaze;
    QString renderer;
    bool unavailable = false;
};

// Resolve once for an opening. Discovery alone never selects WebKit. The explicit
// developer override wins over the preference, but cannot add compiled support.
inline Selection resolve(Backend preferred, QString available, QString override, bool supported)
{
    const bool forced = !override.isEmpty();
    if (!forced && preferred == Backend::Blaze)
        return {};
    auto renderer = forced ? std::move(override) : std::move(available);
    const bool unavailable = !supported || renderer.isEmpty();
    return { Backend::WebKit, std::move(renderer), unavailable };
}
} // namespace kobalt::renderingEngine
