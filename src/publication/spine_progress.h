#pragma once

#include "engine/query.h"
#include <QVector>
#include <array>
#include <algorithm>
#include <limits>

namespace kobalt {
// Immutable admission metadata. WebKit owns the within-spine source fraction;
// this map never reads XHTML or treats rendered page counts as source units.
class SpineProgress
{
public:
    struct Target
    {
        int spineIndex = -1;
        double fraction = -1;

        bool valid() const { return spineIndex >= 0 && fraction >= 0 && fraction <= 1; }
    };

    SpineProgress() = default;

    SpineProgress(const QVector<qint64> &bytes, const QVector<bool> &linear, quint64 generation = 0)
        : generation_(generation)
    {
        for (int filtered = 0; filtered < 2; ++filtered) {
            auto &ends = ends_[filtered];
            ends.reserve(bytes.size());
            qint64 total = 0;
            for (int i = 0; i < bytes.size(); ++i) {
                const qint64 weight =
                        filtered && !linear.value(i, true) ? 0 : qMax<qint64>(1, bytes[i]);
                if (bytes[i] < 0 || total > std::numeric_limits<qint64>::max() - weight) {
                    for (auto &flow : ends_)
                        flow.clear();
                    return;
                }
                total += weight;
                ends.append(total);
            }
        }
    }

    int spineCount() const { return int(ends_[0].size()); }

    bool valid() const { return !ends_[0].isEmpty() && ends_[0].last() > 0; }

    Query<double> progress(int spineIndex, double local, bool hideNonlinear) const
    {
        const auto &ends = ends_[hideNonlinear ? 1 : 0];
        if (!(local >= 0 && local <= 1) || spineIndex < 0 || spineIndex >= ends.size()
            || !ends.last())
            return unavailable();
        const qint64 before = spineIndex ? ends[spineIndex - 1] : 0;
        const qint64 weight = ends[spineIndex] - before;
        if (!weight)
            return unavailable();
        return Query<double>::estimated(qBound(0.0, (before + weight * local) / ends.last(), 1.0),
                                        QueryBasis::Bytes, { generation_, 0 });
    }

    // A range boundary may name a skipped item or the exclusive end of the
    // spine. Both still have a position in the filtered flow, unlike a reading
    // position inside a skipped item.
    Query<double> boundary(int spineIndex, double local, bool hideNonlinear) const
    {
        const auto &ends = ends_[hideNonlinear ? 1 : 0];
        if (!(local >= 0 && local <= 1) || spineIndex < 0 || spineIndex > ends.size()
            || ends.isEmpty() || !ends.last() || (spineIndex == ends.size() && local != 0))
            return unavailable();
        const qint64 before = spineIndex ? ends[spineIndex - 1] : 0;
        const qint64 weight = spineIndex < ends.size() ? ends[spineIndex] - before : 0;
        return Query<double>::estimated(qBound(0.0, (before + weight * local) / ends.last(), 1.0),
                                        QueryBasis::Bytes, { generation_, 0 });
    }

    Target at(double fraction, bool hideNonlinear) const
    {
        const auto &ends = ends_[hideNonlinear ? 1 : 0];
        if (!(fraction >= 0 && fraction <= 1) || ends.isEmpty() || !ends.last())
            return {};
        const double target = fraction * ends.last();
        // Repeated prefix values represent skipped items. At the end, choose
        // the last included item before any skipped tail. Include rounding to 1.
        const auto at = target >= ends.last()
                ? std::lower_bound(ends.cbegin(), ends.cend(), ends.last())
                : std::upper_bound(ends.cbegin(), ends.cend(), target);
        if (at == ends.cend())
            return {};
        const int index = int(at - ends.cbegin());
        const qint64 before = index ? ends[index - 1] : 0;
        const qint64 weight = ends[index] - before;
        return weight ? Target{ index, qBound(0.0, (target - before) / weight, 1.0) } : Target{};
    }

private:
    static Query<double> unavailable()
    {
        return Query<double>::unsupported(
                QStringLiteral("Progress is unavailable for this passage"));
    }

    std::array<QVector<qint64>, 2> ends_;
    quint64 generation_ = 0;
};
} // namespace kobalt
