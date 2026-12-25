#include "trend_chart.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

TrendChart::TrendChart(QWidget* parent, bool alarmMode) : QWidget(parent), alarmMode_(alarmMode) {
    setObjectName(QStringLiteral("trendChart"));
    setAccessibleName(alarmMode ? QStringLiteral("告警触发前后各 30 秒") : QStringLiteral("最近 60 秒实时趋势"));
    setMinimumSize(310, 205);
}

QVector<TrendPoint> TrendChart::downsample(const QVector<TrendPoint>& points,
                                         qint64 startMs, qint64 endMs, int pixelColumns) {
    QVector<TrendPoint> result;
    if (endMs <= startMs || pixelColumns <= 0) {
        return result;
    }

    int activeColumn = -1;
    qsizetype minIndex = -1;
    qsizetype maxIndex = -1;
    const auto flush = [&] {
        if (activeColumn < 0) {
            return;
        }
        result.append(points[std::min(minIndex, maxIndex)]);
        if (minIndex != maxIndex) {
            result.append(points[std::max(minIndex, maxIndex)]);
        }
        activeColumn = -1;
    };

    const auto rangeMs = static_cast<double>(static_cast<quint64>(endMs) - static_cast<quint64>(startMs));
    for (qsizetype index = 0; index < points.size(); ++index) {
        const auto& point = points[index];
        if (point.ms < startMs || point.ms > endMs) {
            continue;
        }
        if (point.gap || !std::isfinite(point.value)) {
            flush();
            if (!result.isEmpty() && !result.back().gap) {
                result.append({point.ms, 0.0, true});
            }
            continue;
        }

        const auto elapsedMs = static_cast<double>(static_cast<quint64>(point.ms) - static_cast<quint64>(startMs));
        const auto column = std::min(pixelColumns - 1,
                                     static_cast<int>(elapsedMs / rangeMs * pixelColumns));
        if (column != activeColumn) {
            flush();
            activeColumn = column;
            minIndex = index;
            maxIndex = index;
        } else {
            if (point.value < points[minIndex].value) {
                minIndex = index;
            }
            if (point.value > points[maxIndex].value) {
                maxIndex = index;
            }
        }
    }
    flush();
    return result;
}

void TrendChart::setSeries(QVector<TrendPoint> points, qint64 endMs, const QString& unit) {
    points_ = std::move(points);
    endMs_ = endMs;
    unit_ = unit;
    framePending_ = true;
    update();
}

void TrendChart::paintEvent(QPaintEvent*) {
    if (framePending_) {
        ++renderedFrames_;
        framePending_ = false;
    }

    QPainter painter(this);
    painter.fillRect(rect(), Qt::white);
    const QRectF plot = QRectF(rect()).adjusted(68, 26, -24, -31);
    if (plot.isEmpty()) {
        return;
    }

    const auto columns = std::max(1, qRound(plot.width() * devicePixelRatioF()));
    const auto startMs = endMs_ - windowMs;
    const auto series = downsample(points_, startMs, endMs_, columns);
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -minimum;
    for (const auto& point : series) {
        if (!point.gap) {
            minimum = std::min(minimum, point.value);
            maximum = std::max(maximum, point.value);
        }
    }

    const QColor ink(QStringLiteral("#475569"));
    painter.setPen(ink);
    painter.drawText(QRectF(0, 0, plot.left() - 8, plot.top()),
                     Qt::AlignRight | Qt::AlignVCenter, unit_);

    const bool hasData = std::isfinite(minimum);
    const auto scale = hasData ? std::max({std::abs(minimum), std::abs(maximum), 1.0}) : 1.0;
    double low = hasData ? minimum / scale : 0.0;
    double high = hasData ? maximum / scale : 1.0;
    if (high - low < 1e-8) {
        low -= 0.05;
        high += 0.05;
    }

    constexpr int horizontalDivisions = 4;
    constexpr int verticalDivisions = 4;
    const QPen gridPen(QColor(QStringLiteral("#e5edf4")));
    for (int tick = 0; tick <= horizontalDivisions; ++tick) {
        const auto fraction = static_cast<double>(tick) / horizontalDivisions;
        const auto x = plot.left() + plot.width() * fraction;
        const bool trigger = alarmMode_ && tick == horizontalDivisions / 2;
        painter.setPen(trigger ? QPen(QColor("#be123c"), 1, Qt::DashLine) : gridPen);
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        painter.setPen(ink);
        const int seconds = tick * 60 / horizontalDivisions - (alarmMode_ ? 30 : 60);
        const auto label = trigger ? QStringLiteral("触发") :
            QStringLiteral("%1%2 秒").arg(seconds > 0 ? "+" : "").arg(seconds);
        painter.drawText(QRectF(x - 24, plot.bottom() + 4, 48, 22), Qt::AlignCenter, label);
    }
    for (int tick = 0; tick <= verticalDivisions; ++tick) {
        const auto fraction = static_cast<double>(tick) / verticalDivisions;
        const auto y = plot.bottom() - plot.height() * fraction;
        painter.setPen(gridPen);
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        if (hasData) {
            const auto value = std::clamp(low + (high - low) * fraction,
                                          -std::numeric_limits<double>::max() / scale,
                                          std::numeric_limits<double>::max() / scale) * scale;
            painter.setPen(ink);
            painter.drawText(QRectF(0, y - 10, plot.left() - 8, 20),
                             Qt::AlignRight | Qt::AlignVCenter, QString::number(value, 'g', 5));
        }
    }
    if (!hasData) {
        painter.setPen(ink);
        painter.drawText(plot, Qt::AlignCenter, alarmMode_ ? QStringLiteral("此时段无有效样本") :
                                                           QStringLiteral("最近 60 秒无有效样本"));
        return;
    }

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setClipRect(plot.adjusted(-2, -2, 2, 2));
    painter.setPen(QPen(QColor(QStringLiteral("#087f79")), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    bool segmentStarted = false;
    for (const auto& point : series) {
        if (point.gap) {
            segmentStarted = false;
            continue;
        }
        const QPointF position(
            plot.left() + static_cast<double>(point.ms - startMs) / windowMs * plot.width(),
            plot.bottom() - (point.value / scale - low) / (high - low) * plot.height());
        if (segmentStarted) {
            path.lineTo(position);
        } else {
            path.moveTo(position);
            painter.drawPoint(position);
            segmentStarted = true;
        }
    }
    painter.drawPath(path);
}
