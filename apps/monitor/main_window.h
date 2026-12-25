#pragma once

#include <QElapsedTimer>
#include <QMainWindow>

class MonitorService;
struct NodeView;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class TrendChart;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(MonitorService* service, QWidget* parent = nullptr);

private:
    void buildUi();
    void refresh();
    void refreshNode(const NodeView* node);
    void refreshStats(quint64 batches, quint64 samples);

    MonitorService* service_;
    QComboBox* nodeSelector_ = nullptr;
    QComboBox* groupSelector_ = nullptr;
    QComboBox* metricSelector_ = nullptr;
    QTableWidget* readings_ = nullptr;
    QLabel* emptyReadings_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* acquisitionRate_ = nullptr;
    QLabel* refreshRate_ = nullptr;
    QLabel* totalSamples_ = nullptr;
    QLabel* queueDepth_ = nullptr;
    QLabel* storageSummary_ = nullptr;
    QPushButton* connectionButton_ = nullptr;
    QPushButton* pauseButton_ = nullptr;
    TrendChart* chart_ = nullptr;

    QString chartNode_;
    QString chartKey_;
    QElapsedTimer rateClock_;
    quint64 previousBatches_ = 0;
    quint64 previousSamples_ = 0;
    quint64 previousFrames_ = 0;
};
