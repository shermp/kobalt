#include "font_config.h"

#ifdef KOBALT_WITH_WEBKIT
#  include "engine/engine_worker.h"
#  include "support/main_thread.h"
#  include "support/qt_compat.h"
#  include <QDir>
#  include <QFile>
#  include <QFileInfo>
#  include <QTemporaryDir>
#  include <QThread>
#  include <QXmlStreamWriter>

namespace kobalt::webkit {
FontConfig::~FontConfig()
{
    mainthread::blocking("WebKit font configuration cleanup");
}

std::shared_ptr<FontConfig> FontConfig::prepare(const EngineFontInputs &inputs)
{
    mainthread::blocking("WebKit font configuration preparation");
    const auto worker = engineWorkerState();
    auto result = std::shared_ptr<FontConfig>(new FontConfig, [worker](FontConfig *value) {
        if (worker->stopped.load() || QThread::currentThread() == worker->thread)
            delete value;
        else {
            // Also release if shutdown discards the pending worker call.
            auto release = std::make_shared<std::unique_ptr<FontConfig>>(value);
            qt::invoke(worker->object, [release] { release->reset(); }, Qt::QueuedConnection);
        }
    });
    auto sources = inputs.sources;
    sources.bundled.append(inputs.fallbackFiles);
    result->catalog_ = discoverReadingFonts(sources, {}, true);
    if (result->catalog_.isEmpty())
        return {};
    result->directory_.reset(new QTemporaryDir(QDir::tempPath() + "/kobalt-wpe-fonts-XXXXXX"));
    if (!result->directory_->isValid())
        return {};
    const auto root = result->directory_->path();
    const auto fonts = root + "/fonts";
    const auto cache = root + "/cache";
    if (!QDir().mkpath(fonts) || !QDir().mkpath(cache))
        return {};
    QStringList files;
    for (const auto &font : result->catalog_)
        files.append(font.files);
    files.append(inputs.fallbackFiles);
    files.removeDuplicates();
    for (int i = 0; i < files.size(); ++i) {
        const QFileInfo file(files[i]);
        if (!file.isFile()
            || !QFile::link(file.absoluteFilePath(),
                            fonts + '/' + QString::number(i) + '.' + file.suffix()))
            return {};
    }
    result->path_ = root + "/fonts.conf";
    QFile config(result->path_);
    if (!config.open(QIODevice::WriteOnly))
        return {};
    QXmlStreamWriter xml(&config);
    xml.writeStartDocument();
    xml.writeDTD("<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">");
    xml.writeStartElement("fontconfig");
    xml.writeTextElement("dir", fonts);
    xml.writeTextElement("cachedir", cache);
    // Keep the existing publisher-serif default while exposing the full catalog.
    xml.writeStartElement("alias");
    xml.writeTextElement("family", "serif");
    xml.writeStartElement("prefer");
    xml.writeTextElement("family", "Noto Serif");
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeEndElement();
    xml.writeEndDocument();
    config.close();
    if (xml.hasError() || config.error() != QFile::NoError)
        return {};
    return result;
}
} // namespace kobalt::webkit
#endif
