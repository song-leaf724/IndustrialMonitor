#pragma once

#include "monitor_service.h"

#include <QDialog>

class QLabel;
class QPushButton;
class QTableWidget;
class TrendChart;

class AlarmDialog final : public QDialog {
    Q_OBJECT
public:
    explicit AlarmDialog(MonitorService& service, QWidget* parent = nullptr);

private:
    void refresh();
    void selectEvent();
    void loadCurve();
    MonitorService& service_;
    QTableWidget* table_;
    QLabel* status_;
    TrendChart* chart_;
    QPushButton* ack_;
    QPushButton* reload_;
    QPushButton* history_;
    std::vector<AlarmView> rows_;
    std::optional<industrial::alarms::AlarmEvent> selected_;
    quint64 generation_ = 0;
};
