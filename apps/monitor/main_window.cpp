#include "main_window.h"

#include "history_dialog.h"
#include "alarm_dialog.h"
#include "monitor_service.h"
#include "trend_chart.h"

#include <QBrush>
#include <QComboBox>
#include <QDateTime>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

namespace {

using Choices = QVector<QPair<QString, QString>>;

// Widgets keep these strings after the acquisition thread replaces a batch.
QString widgetText(const QString& value) {
    return QString(value.constData(), value.size());
}

void setChoices(QComboBox* selector, const Choices& choices) {
    bool changed = selector->count() != choices.size();
    for (int index = 0; !changed && index < selector->count(); ++index) {
        changed = selector->itemData(index).toString() != choices[index].first
            || selector->itemText(index) != choices[index].second;
    }
    if (changed) {
        const auto previous = selector->currentData();
        const QSignalBlocker blocker(selector);
        selector->clear();
        for (const auto& [id, label] : choices) {
            selector->addItem(widgetText(label), widgetText(id));
        }
        const int index = selector->findData(previous);
        selector->setCurrentIndex(index < 0 && !choices.isEmpty() ? 0 : index);
    }
    selector->setEnabled(!choices.isEmpty());
}

QString groupLabel(const QString& group) {
    if (group == QStringLiteral("host")) {
        return QStringLiteral("主机");
    }
    if (group.startsWith(QStringLiteral("gpu"))) {
        return QStringLiteral("GPU %1").arg(group.mid(3));
    }
    return group.isEmpty() ? QStringLiteral("设备") : group;
}

QLabel* statCard(QHBoxLayout* row, const QString& heading, const QString& name,
                 const QString& initial, const QString& toolTip) {
    auto* card = new QFrame;
    card->setProperty("card", true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 7, 12, 7);
    layout->setSpacing(3);
    auto* caption = new QLabel(heading, card);
    caption->setProperty("muted", true);
    auto* value = new QLabel(initial, card);
    value->setObjectName(name);
    value->setProperty("stat", true);
    card->setToolTip(toolTip);
    layout->addWidget(caption);
    layout->addWidget(value);
    row->addWidget(card, 1);
    return value;
}

void setCell(QTableWidget* table, int row, int col, const QString& value,
             const QString& toolTip = {}) {
    auto* item = table->item(row, col);
    if (item == nullptr) {
        item = new QTableWidgetItem;
        table->setItem(row, col, item);
    }
    if (item->text() != value) {
        item->setText(widgetText(value));
    }
    if (item->toolTip() != toolTip) {
        item->setToolTip(widgetText(toolTip));
    }
}

}  // namespace

MainWindow::MainWindow(MonitorService* service, QWidget* parent)
    : QMainWindow(parent), service_(service) {
    buildUi();
    rateClock_.start();
    refresh();

    auto* refreshTimer = new QTimer(this);
    refreshTimer->setObjectName(QStringLiteral("refreshTimer"));
    refreshTimer->setTimerType(Qt::PreciseTimer);
    connect(refreshTimer, &QTimer::timeout, this, &MainWindow::refresh);
    refreshTimer->start(50);
}

void MainWindow::buildUi() {
    setWindowTitle(QStringLiteral("IndustrialMonitor · 实时遥测"));
    resize(1140, 735);

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("dashboard"));
    central->setStyleSheet(QStringLiteral(R"(
        #dashboard { background: #f1f5f9; color: #142b3e; }
        QLabel, QComboBox, QPushButton, QTableWidget, QPlainTextEdit { color: #142b3e; }
        QLabel[muted="true"] { color: #475569; }
        QLabel[heading="true"] { font-size: 15px; font-weight: 600; }
        QLabel[stat="true"] { font-size: 17px; font-weight: 600; }
        QLabel#dashboardTitle { font-size: 24px; font-weight: 600; }
        QLabel#connectionStatus { padding: 5px 9px; border-radius: 5px; }
        QFrame[card="true"] { background: white; border: 1px solid #dbe4ec; border-radius: 7px; }
        QComboBox, QPushButton { background: white; border: 1px solid #b8c8d6;
                                 border-radius: 5px; padding: 5px 10px; min-height: 19px; }
        QComboBox:disabled, QPushButton:disabled { color: #64748b; background: #eef2f6; }
        QPushButton:hover, QComboBox:focus, QPushButton:focus { border-color: #087f79; }
        QPushButton:checked { background: #d1fae5; border-color: #087f79; }
        QHeaderView::section { background: #f1f5f9; color: #334155; border: 0; padding: 5px; }
        QTableWidget, QPlainTextEdit { background: white; alternate-background-color: #f8fafc;
                                       gridline-color: #e5edf4; border: 1px solid #dbe4ec; }
    )"));
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* header = new QHBoxLayout;
    auto* title = new QLabel(QStringLiteral("实时遥测"), central);
    title->setObjectName(QStringLiteral("dashboardTitle"));
    header->addWidget(title);
    header->addStretch();
    if (service_) {
        auto* alarms = new QPushButton(central);
        alarms->setObjectName("alarmButton");
        const auto updateAlarms = [this, alarms] {
            int active = 0, pending = 0;
            for (const auto& view : service_->alarmSnapshot()) {
                if (!view.live) continue;
                ++active;
                if (!view.event.ack_ms) ++pending;
            }
            alarms->setText(active ? QStringLiteral("告警 %1 · 待确认 %2").arg(active).arg(pending)
                                   : QStringLiteral("告警记录"));
            alarms->setStyleSheet(pending ? QStringLiteral("color: #be123c; font-weight: 600;") : QString{});
        };
        connect(service_, &MonitorService::alarmsChanged, this, updateAlarms);
        updateAlarms();
        connect(alarms, &QPushButton::clicked, this, [this] {
            auto* dialog = new AlarmDialog(*service_, this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->open();
        });
        header->addWidget(alarms);
    }
    auto* historyButton = new QPushButton(QStringLiteral("历史记录"), central);
    historyButton->setObjectName("historyButton");
    historyButton->setEnabled(service_ && !service_->databasePath().isEmpty());
    if (historyButton->isEnabled()) {
        historyButton->setToolTip(QString::fromStdString(service_->storageConfig().samplePath()));
    }
    connect(historyButton, &QPushButton::clicked, this, [this] {
        auto* dialog = new HistoryDialog(service_->storageConfig(), this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->open();
    });
    header->addWidget(historyButton);
    status_ = new QLabel(central);
    status_->setTextFormat(Qt::PlainText);
    status_->setObjectName(QStringLiteral("connectionStatus"));
    header->addWidget(status_);
    connectionButton_ = new QPushButton(QStringLiteral("连接 / 重连"), central);
    connectionButton_->setObjectName(QStringLiteral("connectionButton"));
    header->addWidget(connectionButton_);
    root->addLayout(header);
    connect(connectionButton_, &QPushButton::clicked, this, [this] {
        if (service_ != nullptr && nodeSelector_->currentIndex() >= 0) {
            const auto selected = nodeSelector_->currentData().toString();
            for (const auto& node : service_->snapshot()) {
                if (node.id == selected) {
                    service_->setRunning(selected, !node.running);
                    break;
                }
            }
        }
    });

    auto* selectors = new QHBoxLayout;
    const auto addSelector = [&](const QString& label, const QString& name, const QString& placeholder) {
        auto* combo = new QComboBox(central);
        combo->setObjectName(name);
        combo->setAccessibleName(label);
        combo->setPlaceholderText(placeholder);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
        auto* caption = new QLabel(label, central);
        caption->setBuddy(combo);
        selectors->addWidget(caption);
        selectors->addWidget(combo, 1);
        return combo;
    };
    nodeSelector_ = addSelector(QStringLiteral("节点"), QStringLiteral("nodeSelector"),
                                QStringLiteral("无节点"));
    groupSelector_ = addSelector(QStringLiteral("设备 / GPU"), QStringLiteral("groupSelector"),
                                 QStringLiteral("无数据"));
    metricSelector_ = addSelector(QStringLiteral("曲线指标"), QStringLiteral("metricSelector"),
                                  QStringLiteral("无指标"));
    pauseButton_ = new QPushButton(QStringLiteral("暂停绘图"), central);
    pauseButton_->setObjectName(QStringLiteral("pauseButton"));
    pauseButton_->setCheckable(true);
    pauseButton_->setToolTip(QStringLiteral("冻结当前曲线，读数与采集继续更新"));
    connect(pauseButton_, &QPushButton::toggled, this, [this](bool paused) {
        pauseButton_->setText(paused ? QStringLiteral("继续绘图") : QStringLiteral("暂停绘图"));
    });
    selectors->addWidget(pauseButton_);
    root->addLayout(selectors);

    auto* stats = new QHBoxLayout;
    acquisitionRate_ = statCard(stats, QStringLiteral("采集频率"), QStringLiteral("acquisitionRate"),
                                QStringLiteral("0.0 批/s · 0.0 点/s"),
                                QStringLiteral("所有节点最近统计周期内收到的批次与样本数，按秒折算"));
    refreshRate_ = statCard(stats, QStringLiteral("曲线刷新"), QStringLiteral("refreshRate"),
                            QStringLiteral("0.0 帧/s"), QStringLiteral("实际绘制的数据帧，目标 20 帧/s"));
    totalSamples_ = statCard(stats, QStringLiteral("采集总计"), QStringLiteral("totalSamples"),
                            QStringLiteral("0 批 · 0 点"), QStringLiteral("本次运行所有节点的累计采集量"));
    queueDepth_ = statCard(stats, QStringLiteral("写队列深度"), QStringLiteral("writeQueueDepth"),
                           QStringLiteral("未启用"), QStringLiteral("待写点数 / 容量，达到 80% 时警告"));
    root->addLayout(stats);
    storageSummary_ = new QLabel(central);
    storageSummary_->setObjectName("storageSummary");
    storageSummary_->setTextFormat(Qt::PlainText);
    storageSummary_->setWordWrap(true);
    storageSummary_->setVisible(historyButton->isEnabled());
    storageSummary_->setToolTip(historyButton->toolTip());
    root->addWidget(storageSummary_);

    auto* content = new QSplitter(Qt::Vertical, central);
    content->setChildrenCollapsible(false);
    auto* views = new QSplitter(Qt::Horizontal, content);
    views->setChildrenCollapsible(false);
    auto* tableCard = new QFrame(views);
    tableCard->setProperty("card", true);
    auto* tableLayout = new QVBoxLayout(tableCard);
    auto* readHeading = new QLabel(QStringLiteral("实时读数"), tableCard);
    readHeading->setProperty("heading", true);
    tableLayout->addWidget(readHeading);
    emptyReadings_ = new QLabel(QStringLiteral("正在等待遥测数据"), tableCard);
    emptyReadings_->setProperty("muted", true);
    tableLayout->addWidget(emptyReadings_);
    readings_ = new QTableWidget(0, 4, tableCard);
    readings_->setObjectName(QStringLiteral("readingsTable"));
    readings_->setHorizontalHeaderLabels({QStringLiteral("指标"), QStringLiteral("读数"),
                                          QStringLiteral("质量"), QStringLiteral("本地时间")});
    readings_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    readings_->setSelectionMode(QAbstractItemView::NoSelection);
    readings_->setAlternatingRowColors(true);
    readings_->setShowGrid(false);
    readings_->verticalHeader()->hide();
    readings_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    readings_->setMinimumWidth(330);
    tableLayout->addWidget(readings_, 1);
    views->addWidget(tableCard);

    auto* trendCard = new QFrame(views);
    trendCard->setProperty("card", true);
    auto* trendLayout = new QVBoxLayout(trendCard);
    auto* trendHeading = new QLabel(QStringLiteral("最近 60 秒"), trendCard);
    trendHeading->setProperty("heading", true);
    trendLayout->addWidget(trendHeading);
    chart_ = new TrendChart(trendCard);
    trendLayout->addWidget(chart_, 1);
    views->addWidget(trendCard);
    views->setSizes({446, 654});
    views->setStretchFactor(1, 1);
    content->addWidget(views);

    auto* logCard = new QFrame(content);
    logCard->setProperty("card", true);
    auto* logLayout = new QVBoxLayout(logCard);
    auto* logHeading = new QLabel(QStringLiteral("通信日志"), logCard);
    logHeading->setProperty("heading", true);
    logLayout->addWidget(logHeading);
    auto* log = new QPlainTextEdit(logCard);
    log->setObjectName(QStringLiteral("communicationLog"));
    log->setReadOnly(true);
    log->setMaximumBlockCount(200);
    log->setMinimumHeight(66);
    logLayout->addWidget(log);
    if (service_ != nullptr) {
        connect(service_, &MonitorService::logMessage, log, &QPlainTextEdit::appendPlainText);
    }
    content->addWidget(logCard);
    content->setSizes({422, 142});
    content->setStretchFactor(0, 1);
    root->addWidget(content, 1);
    setCentralWidget(central);
}

void MainWindow::refresh() {
    const auto nodes = service_ != nullptr ? service_->snapshot() : QVector<NodeView>{};
    Choices nodeChoices;
    quint64 batches = 0;
    quint64 samples = 0;
    for (const auto& node : nodes) {
        nodeChoices.append({node.id, node.id});
        batches += node.batches;
        samples += node.samples;
    }
    setChoices(nodeSelector_, nodeChoices);
    const QString selected = nodeSelector_->currentData().toString();
    const NodeView* activeNode = nullptr;
    for (const auto& node : nodes) {
        if (node.id == selected) {
            activeNode = &node;
            break;
        }
    }
    refreshNode(activeNode);
    refreshStats(batches, samples);
}

void MainWindow::refreshNode(const NodeView* node) {
    const QString status = node != nullptr ? node->status : QStringLiteral("无节点");
    if (status_->text() != status) {
        status_->setText(status);
        status_->setStyleSheet(status == QStringLiteral("在线")
            ? QStringLiteral("background: #d1fae5; color: #065f46;")
            : QStringLiteral("background: #fef3c7; color: #854d0e;"));
    }
    connectionButton_->setEnabled(node != nullptr);
    connectionButton_->setText(node != nullptr && node->running
        ? QStringLiteral("断开连接") : QStringLiteral("连接 / 重连"));

    Choices groupChoices;
    QSet<QString> groups;
    if (node != nullptr) {
        for (const auto& reading : node->readings) {
            if (!groups.contains(reading.group)) {
                groups.insert(reading.group);
                groupChoices.append({reading.group, groupLabel(reading.group)});
            }
        }
    }
    setChoices(groupSelector_, groupChoices);

    Choices metricChoices;
    QVector<const Reading*> visibleReadings;
    const QString group = groupSelector_->currentData().toString();
    if (node != nullptr) {
        for (const auto& reading : node->readings) {
            if (reading.group == group) {
                metricChoices.append({reading.key, reading.label});
                visibleReadings.append(&reading);
            }
        }
    }
    setChoices(metricSelector_, metricChoices);
    emptyReadings_->setVisible(visibleReadings.isEmpty());
    readings_->setRowCount(static_cast<int>(visibleReadings.size()));
    for (int index = 0; index < readings_->rowCount(); ++index) {
        const auto& reading = *visibleReadings[index];
        const bool hasReading = reading.tsMs != 0 && std::isfinite(reading.value);
        const QString value = hasReading
            ? QStringLiteral("%1 %2").arg(QString::number(reading.value, 'g', 7), reading.unit).trimmed()
            : QStringLiteral("—");
        const QString quality = !hasReading ? QStringLiteral("待采集")
            : reading.stale ? QStringLiteral("已过期") : QStringLiteral("有效");
        const auto timestamp = QDateTime::fromMSecsSinceEpoch(reading.tsMs);
        setCell(readings_, index, 0, reading.label, reading.key);
        setCell(readings_, index, 1, value);
        setCell(readings_, index, 2, quality);
        setCell(readings_, index, 3,
                hasReading ? timestamp.toString(QStringLiteral("HH:mm:ss.zzz")) : QStringLiteral("—"),
                hasReading ? timestamp.toUTC().toString(Qt::ISODateWithMs) : QString());
        const QBrush qualityColor(reading.stale && hasReading ? QColor(QStringLiteral("#9a3412"))
                                             : QColor(QStringLiteral("#475569")));
        if (readings_->item(index, 2)->foreground() != qualityColor) {
            readings_->item(index, 2)->setForeground(qualityColor);
        }
    }

    const QString nodeId = node != nullptr ? node->id : QString();
    const int metricIndex = metricSelector_->currentIndex();
    const QString key = metricSelector_->currentData().toString();
    const bool selectionChanged = nodeId != chartNode_ || key != chartKey_;
    const bool hasMetric = node != nullptr && metricIndex >= 0;
    pauseButton_->setEnabled(hasMetric || pauseButton_->isChecked());
    if (selectionChanged || (hasMetric && !pauseButton_->isChecked())) {
        chartNode_ = nodeId;
        chartKey_ = key;
        const auto nowMs = MonitorService::timelineMs();
        chart_->setSeries(hasMetric ? service_->history(nodeId, key) : QVector<TrendPoint>{},
                          nowMs, hasMetric ? visibleReadings[metricIndex]->unit : QString());
    }
}

void MainWindow::refreshStats(quint64 batches, quint64 samples) {
    totalSamples_->setText(QStringLiteral("%1 批 · %2 点").arg(batches).arg(samples));
    if (service_ && !service_->databasePath().isEmpty()) {
        const auto s = service_->storageStats();
        queueDepth_->setText(QStringLiteral("%1 / %2").arg(s.queued).arg(s.capacity));
        const auto alarmError = service_->alarmError();
        const bool loss = s.rejected || s.failed || !s.error.empty() || !alarmError.isEmpty();
        auto state = service_->sampleStorageLabel();
        if (loss) state += QStringLiteral(" · 写入异常");
        else if (s.warning) state += QStringLiteral(" · 队列已达 80%");
        const auto style = loss ? QStringLiteral("color: #b91c1c; font-weight: 600;") :
            s.warning ? QStringLiteral("color: #9a3412; font-weight: 600;") : QStringLiteral("color: #475569;");
        if (storageSummary_->styleSheet() != style) storageSummary_->setStyleSheet(style);
        storageSummary_->setText(QStringLiteral("%1   ·   已提交 %2   ·   在途 %3   ·   重复 %4   ·   拒收 %5   ·   失败 %6   %7")
            .arg(state).arg(s.committed).arg(s.inflight).arg(s.duplicates).arg(s.rejected)
            .arg(s.failed).arg(QString::fromStdString(s.error) + alarmError));
    }
    if (rateClock_.elapsed() < 1000) {
        return;
    }

    const auto elapsedMs = rateClock_.restart();
    const auto frames = chart_->renderedFrames();
    const auto perSecond = 1000.0 / static_cast<double>(elapsedMs);
    const auto batchRate = static_cast<double>(batches - previousBatches_) * perSecond;
    const auto sampleRate = static_cast<double>(samples - previousSamples_) * perSecond;
    const auto frameRate = static_cast<double>(frames - previousFrames_) * perSecond;
    acquisitionRate_->setText(QStringLiteral("%1 批/s · %2 点/s")
        .arg(batchRate, 0, 'f', 1).arg(sampleRate, 0, 'f', 1));
    refreshRate_->setText(QStringLiteral("%1 帧/s").arg(frameRate, 0, 'f', 1));
    previousBatches_ = batches;
    previousSamples_ = samples;
    previousFrames_ = frames;
}
