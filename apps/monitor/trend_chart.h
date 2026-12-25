#pragma once

#include "monitor_service.h"

#include <QWidget>

class TrendChart final : public QWidget {
    Q_OBJECT

public:
    static constexpr qint64 windowMs = 60'000;

    explicit TrendChart(QWidget* parent = nullptr, bool alarmMode = false);

    // Input points are in arrival order, with gap markers between valid runs.
    // Retain the extremes in arrival order for each pixel column in each run.
    static QVector<TrendPoint> downsample(const QVector<TrendPoint>& points,
                                          qint64 startMs, qint64 endMs, int pixelColumns);

    void setSeries(QVector<TrendPoint> points, qint64 endMs, const QString& unit);
    quint64 renderedFrames() const { return renderedFrames_; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    bool alarmMode_;
    QVector<TrendPoint> points_;
    qint64 endMs_ = 0;
    QString unit_;
    quint64 renderedFrames_ = 0;
    bool framePending_ = false;
};
