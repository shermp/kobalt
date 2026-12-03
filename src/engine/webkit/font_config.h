#pragma once

#ifdef KOBALT_WITH_WEBKIT
#  include "assets/font_catalog.h"
#  include <memory>

class QTemporaryDir;

namespace kobalt::webkit {
// Worker-prepared links to the shared catalog. Kept alive until the renderer
// exits; the font bytes remain owned by the existing asset and firmware paths.
class FontConfig
{
public:
    static std::shared_ptr<FontConfig> prepare(const EngineFontInputs &);
    ~FontConfig();

    QString path() const { return path_; }

    const QVector<ReadingFont> &catalog() const { return catalog_; }

private:
    FontConfig() = default;
    std::unique_ptr<QTemporaryDir> directory_;
    QString path_;
    QVector<ReadingFont> catalog_;
};
} // namespace kobalt::webkit
#endif
