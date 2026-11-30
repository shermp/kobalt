#pragma once
#include <QMargins>
#include <QRect>
#include <QSize>

namespace kobalt {
namespace webkit {
// Experimental page placement. The body excludes reader header/footer strips;
// the content rectangle is the actual WebKit viewport inside that body.
struct Viewport
{
    QSize body;
    QRect content;

    static Viewport inset(QSize body, QMargins margins = {})
    {
        const qint64 width = qint64(body.width()) - margins.left() - margins.right();
        const qint64 height = qint64(body.height()) - margins.top() - margins.bottom();
        if (body.isEmpty() || margins.left() < 0 || margins.right() < 0 || margins.top() < 0
            || margins.bottom() < 0 || width <= 0 || height <= 0)
            return {};
        return { body, QRect(margins.left(), margins.top(), int(width), int(height)) };
    }

    bool valid() const { return !body.isEmpty() && !content.isEmpty(); }

    QPoint toContent(QPoint point) const { return point - content.topLeft(); }

    QPoint toBody(QPoint point) const { return point + content.topLeft(); }

    QRect toBody(QRect rect) const { return rect.translated(content.topLeft()); }
};
} // namespace webkit
} // namespace kobalt
