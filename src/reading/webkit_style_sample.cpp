#include "style_sample.h"
#include "reader_session.h"
#include "engine/engine_worker.h"
#include "support/qt_compat.h"
#include <QCoreApplication>
#include <QPointer>
#include <utility>

namespace kobalt {
namespace {
class NativeStyleSample final : public QObject
{
public:
    NativeStyleSample(ReaderSession &source, StyleSampleRequest request, QObject *context,
                      std::function<void(StyleSample)> finished)
        : QObject(context),
          source_(&source),
          request_(std::move(request)),
          finished_(std::move(finished))
    {
        result_.differs = request_.values.size() == 1;
    }

    void start()
    {
        if (!wanted() || !source_->usesWebKit() || request_.values.isEmpty())
            return finish({});
        preview_ = std::make_unique<ReaderSession>(source_->fontInputs(),
                                                   source_->placeholderFamily());
        QPointer<NativeStyleSample> guard(this);
        preview_->updated = [guard] {
            if (guard && guard->opened_ && !guard->preview_->busy())
                guard->capture();
        };
        preview_->openPreview(
                *source_, source_->imageBodySize(),
                [guard](QString error) {
                    if (!guard)
                        return;
                    if (!error.isEmpty())
                        return guard->finish({});
                    guard->opened_ = true;
                    guard->capture();
                },
                [this](ReaderSession &preview) {
                    auto fields = request_.settings;
                    fields[request_.key] = request_.values.first();
                    preview.editAppearance(appearance::Patch(fields));
                });
    }

private:
    bool wanted() const { return source_ && (!request_.cancelled || !request_.cancelled->load()); }

    void finish(StyleSample sample)
    {
        QPointer<NativeStyleSample> guard(this);
        auto finished = std::exchange(finished_, {});
        if (finished)
            finished(std::move(sample));
        if (guard)
            guard->deleteLater();
    }

    void capture()
    {
        if (capturing_ || !finished_)
            return;
        if (!wanted() || !preview_->error().isEmpty())
            return finish({});
        capturing_ = true;
        QPointer<NativeStyleSample> guard(this);
        preview_->appearancePage(ReaderSession::PreviewPage::Layout, 0, 0,
                                 [guard](ReaderSession::AppearanceImage page) {
                                     if (!guard)
                                         return;
                                     if (!guard->wanted() || page.image.isNull())
                                         return guard->finish({});
                                     guard->prepare(std::move(page.image));
                                 });
    }

    void prepare(QImage page)
    {
        const auto first = first_;
        const auto request = request_;
        QPointer<NativeStyleSample> guard(this);
        qt::invoke(
                engineWorker(),
                [guard, page = std::move(page), first, request] {
                    if (request.cancelled && request.cancelled->load()) {
                        qt::invoke(
                                qApp,
                                [guard] {
                                    if (guard)
                                        guard->finish({});
                                },
                                Qt::QueuedConnection);
                        return;
                    }
                    // Cropping, scaling and pixel comparisons stay on the worker.
                    const auto crop = request.crop.isEmpty()
                            ? QImage()
                            : page.copy(QRect(request.cropOrigin, request.crop)
                                                .intersected(page.rect()));
                    const auto thumbnail = request.thumbnail.isEmpty()
                            ? QImage()
                            : page.scaled(request.thumbnail, Qt::KeepAspectRatio,
                                          Qt::SmoothTransformation);
                    const bool different = !first.isNull() && first != page;
                    qt::invoke(
                            qApp,
                            [guard, page, crop, thumbnail, different] {
                                if (!guard)
                                    return;
                                if (!guard->wanted())
                                    return guard->finish({});
                                if (guard->first_.isNull())
                                    guard->first_ = page;
                                guard->result_.differs |= different;
                                if (!thumbnail.isNull())
                                    guard->result_.spreads.append({ thumbnail });
                                if (!crop.isNull())
                                    guard->result_.crops.append(crop);
                                guard->capturing_ = false;
                                if (++guard->index_ == guard->request_.values.size())
                                    return guard->finish(std::move(guard->result_));
                                QJsonObject fields;
                                fields[guard->request_.key] = guard->request_.values[guard->index_];
                                guard->preview_->editAppearance(appearance::Patch(fields));
                                if (!guard->preview_->busy())
                                    guard->capture();
                            },
                            Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
    }

    QPointer<ReaderSession> source_;
    StyleSampleRequest request_;
    std::function<void(StyleSample)> finished_;
    std::unique_ptr<ReaderSession> preview_;
    StyleSample result_;
    QImage first_;
    int index_ = 0;
    bool opened_ = false, capturing_ = false;
};
} // namespace

void renderWebKitStyleSample(ReaderSession &source, StyleSampleRequest request, QObject *context,
                             std::function<void(StyleSample)> finished)
{
    auto *sample = new NativeStyleSample(source, std::move(request), context, std::move(finished));
    sample->start();
}
} // namespace kobalt
