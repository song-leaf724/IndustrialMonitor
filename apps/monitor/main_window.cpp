#include "main_window.h"

#include <QDateTime>
#include <QFont>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QWidget>

MainWindow::MainWindow(
    industrial::core::DeviceConfig device,
    std::vector<industrial::core::PointConfig> points,
    MotorDataSource* source,
    QWidget* parent)
    : QMainWindow(parent),
      device_(std::move(device)),
      points_(std::move(points)),
      source_(source) {
    for (const auto& pt : points_) {
        point_map_.emplace(pt.point_id, pt);
    }

    buildUi();

    if (source_ != nullptr) {
        connect(source_, &MotorDataSource::samplesReceived, this, &MainWindow::onSamplesReceived);
        connect(source_, &MotorDataSource::statusChanged, this, &MainWindow::onStatusChanged);
        connect(source_, &MotorDataSource::connectionLost, this, &MainWindow::onConnectionLost);
        connect(source_, &MotorDataSource::logMessage, this, &MainWindow::onLogMessage);
    }
}

void MainWindow::buildUi() {
    setWindowTitle(QStringLiteral("IndustrialMonitor W2 · Modbus TCP 实时监控"));
    resize(640, 560);

    auto* central = new QWidget(this);
    auto* root_layout = new QVBoxLayout(central);
    root_layout->setSpacing(10);
    root_layout->setContentsMargins(16, 16, 16, 16);

    auto* header_group = new QGroupBox(QStringLiteral("设备信息"), central);
    auto* header_form = new QFormLayout(header_group);

    const QString device_text = QStringLiteral("%1 — %2 (%3:%4, Unit %5, %6 ms)")
                                    .arg(QString::fromStdString(device_.device_id))
                                    .arg(QString::fromStdString(device_.name))
                                    .arg(QString::fromStdString(device_.host))
                                    .arg(device_.port)
                                    .arg(device_.unit_id)
                                    .arg(device_.poll_ms);
    header_form->addRow(QStringLiteral("目标设备："), new QLabel(device_text, header_group));

    status_label_ = new QLabel(QStringLiteral("初始化中..."), header_group);
    header_form->addRow(QStringLiteral("连接状态："), status_label_);
    root_layout->addWidget(header_group);

    auto* metrics_group = new QGroupBox(QStringLiteral("实时测点读数"), central);
    auto* metrics_form = new QFormLayout(metrics_group);
    QFont value_font;
    value_font.setPointSize(14);
    value_font.setBold(true);

    for (const auto& pt : points_) {
        auto* val_label = new QLabel(QStringLiteral("--"), metrics_group);
        val_label->setFont(value_font);
        const QString row_label = QStringLiteral("%1 (%2)：")
                                      .arg(QString::fromStdString(pt.name))
                                      .arg(QString::fromStdString(pt.code));
        metrics_form->addRow(row_label, val_label);
        value_labels_.emplace(pt.point_id, val_label);
    }

    quality_label_ = new QLabel(QStringLiteral("--"), metrics_group);
    update_time_label_ = new QLabel(QStringLiteral("--"), metrics_group);
    stats_label_ = new QLabel(QStringLiteral("0 批次 / 0 样本"), metrics_group);

    metrics_form->addRow(QStringLiteral("质量状态："), quality_label_);
    metrics_form->addRow(QStringLiteral("最后更新时间："), update_time_label_);
    metrics_form->addRow(QStringLiteral("累计统计："), stats_label_);
    root_layout->addWidget(metrics_group);

    auto* btn_layout = new QHBoxLayout();
    btn_layout->addStretch();
    toggle_button_ = new QPushButton(QStringLiteral("连接 / 重连"), central);
    toggle_button_->setMinimumWidth(120);
    connect(toggle_button_, &QPushButton::clicked, this, &MainWindow::onToggleRunning);
    btn_layout->addWidget(toggle_button_);
    root_layout->addLayout(btn_layout);

    auto* log_group = new QGroupBox(QStringLiteral("通信日志"), central);
    auto* log_layout = new QVBoxLayout(log_group);
    log_view_ = new QPlainTextEdit(log_group);
    log_view_->setReadOnly(true);
    log_view_->setMaximumBlockCount(200);
    log_view_->setMinimumHeight(140);
    log_layout->addWidget(log_view_);
    root_layout->addWidget(log_group, 1);

    setCentralWidget(central);
}

QString MainWindow::formatPointValue(const industrial::core::PointConfig& pt, double value) const {
    int decimals = 0;
    if (pt.scale < 0.1) {
        decimals = 2;
    } else if (pt.scale < 1.0) {
        decimals = 1;
    }
    return QStringLiteral("%1 %2")
        .arg(value, 0, 'f', decimals)
        .arg(QString::fromStdString(pt.unit));
}

void MainWindow::onSamplesReceived(const QVector<industrial::core::Sample>& samples) {
    if (samples.isEmpty()) {
        return;
    }

    has_valid_reading_ = true;
    ++batch_count_;
    sample_count_ += static_cast<std::uint64_t>(samples.size());

    std::int64_t latest_ts_ms = samples.front().ts_ms;
    auto latest_quality = samples.front().quality;

    for (const auto& s : samples) {
        latest_ts_ms = s.ts_ms;
        latest_quality = s.quality;
        const auto lbl_it = value_labels_.find(s.point_id);
        const auto pt_it = point_map_.find(s.point_id);
        if (lbl_it != value_labels_.end() && pt_it != point_map_.end()) {
            lbl_it->second->setText(formatPointValue(pt_it->second, s.value));
        }
    }

    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(latest_ts_ms);
    quality_label_->setText(QString::fromUtf8(industrial::core::toCString(latest_quality)));
    update_time_label_->setText(QStringLiteral("%1 (UTC ms: %2)")
                                    .arg(dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")))
                                    .arg(latest_ts_ms));
    stats_label_->setText(QStringLiteral("%1 批次 / %2 样本")
                              .arg(batch_count_)
                              .arg(sample_count_));
}

void MainWindow::onStatusChanged(const QString& status) {
    status_label_->setText(status);
    if (source_ != nullptr) {
        toggle_button_->setText(source_->isRunning() ? QStringLiteral("断开连接") : QStringLiteral("连接 / 重连"));
    }
}

void MainWindow::onConnectionLost(const QString& reason) {
    // Keep the last valid reading displayed; never replace with zero on timeout/disconnect.
    if (has_valid_reading_) {
        quality_label_->setText(QStringLiteral("Stale（已过期 · %1）").arg(reason));
    } else {
        quality_label_->setText(QStringLiteral("Bad（%1）").arg(reason));
    }
}

void MainWindow::onLogMessage(const QString& line) {
    if (log_view_ != nullptr) {
        log_view_->appendPlainText(line);
    }
}

void MainWindow::onToggleRunning() {
    if (source_ == nullptr) {
        return;
    }
    if (source_->isRunning()) {
        source_->stop();
    } else {
        source_->start();
    }
}
