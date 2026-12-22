#pragma once

#include "data_source.h"
#include "industrial/core/types.h"

#include <QLabel>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPushButton>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class MainWindow final : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(
        industrial::core::DeviceConfig device,
        std::vector<industrial::core::PointConfig> points,
        MotorDataSource* source,
        QWidget* parent = nullptr);

private slots:
    void onSamplesReceived(const QVector<industrial::core::Sample>& samples);
    void onStatusChanged(const QString& status);
    void onConnectionLost(const QString& reason);
    void onLogMessage(const QString& line);
    void onToggleRunning();

private:
    void buildUi();
    QString formatPointValue(const industrial::core::PointConfig& pt, double value) const;

    industrial::core::DeviceConfig device_;
    std::vector<industrial::core::PointConfig> points_;
    std::map<std::string, industrial::core::PointConfig> point_map_;
    std::map<std::string, QLabel*> value_labels_;
    MotorDataSource* source_ = nullptr;

    QLabel* status_label_ = nullptr;
    QLabel* quality_label_ = nullptr;
    QLabel* update_time_label_ = nullptr;
    QLabel* stats_label_ = nullptr;
    QPushButton* toggle_button_ = nullptr;
    QPlainTextEdit* log_view_ = nullptr;

    std::uint64_t batch_count_ = 0;
    std::uint64_t sample_count_ = 0;
    bool has_valid_reading_ = false;
};
