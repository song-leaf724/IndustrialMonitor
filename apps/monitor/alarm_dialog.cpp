#include "alarm_dialog.h"
#include "history_dialog.h"
#include "trend_chart.h"

#include <QDateTime>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {
QString timestamp(std::optional<std::int64_t> ms) {
    return ms ? QDateTime::fromMSecsSinceEpoch(*ms).toString("yyyy-MM-dd HH:mm:ss") : QStringLiteral("—");
}

constexpr qint64 halfWindow = TrendChart::windowMs / 2;

struct Curve {
    QVector<TrendPoint> points;
    QString unit, error;
    int samples = 0;
};

Curve readCurve(const industrial::storage::StorageConfig& storage, const std::string& point, qint64 start) {
    auto reader = industrial::storage::makeStore(storage);
    Curve result;
    auto opened = reader->open(storage.samplePath(), true);
    if (!opened.ok || !opened.value) {
        result.error = opened.error.empty() ? QStringLiteral("无法打开样本存储")
                                           : QString::fromStdString(opened.error);
        return result;
    }
    const auto rows = reader->queryRange({point, start - halfWindow, start + halfWindow});
    if (!rows.ok) {
        result.error = QString::fromStdString(rows.error);
        return result;
    }
    std::string run;
    for (const auto& row : rows.value) {
        const auto ms = row.sample.ts_ms;
        if (!result.points.empty() && (row.run_id != run || ms - result.points.back().ms > 2500))
            result.points.push_back({ms, 0, true});
        result.points.push_back({ms, row.sample.value, false});
        ++result.samples;
        run = row.run_id;
    }
    if (!rows.value.empty()) result.unit = QString::fromStdString(rows.value.front().unit);
    return result;
}
} // namespace

AlarmDialog::AlarmDialog(MonitorService& service, QWidget* parent)
    : QDialog(parent), service_(service) {
    setWindowTitle("GPU 告警与回溯");
    resize(1040, 660);
    auto* layout = new QVBoxLayout(this);
    table_ = new QTableWidget(0, 7, this);
    table_->setObjectName("alarmTable");
    table_->setHorizontalHeaderLabels({"测点", "规则", "状态", "触发时间", "峰值", "确认时间", "结束时间"});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setAlternatingRowColors(true);
    layout->addWidget(table_, 1);
    auto* actions = new QHBoxLayout;
    status_ = new QLabel(this);
    status_->setObjectName("alarmStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    actions->addWidget(status_, 1);
    ack_ = new QPushButton("确认告警", this);
    ack_->setObjectName("alarmAckButton");
    reload_ = new QPushButton("刷新曲线", this);
    history_ = new QPushButton("查看原始样本", this);
    if (!service_.databasePath().isEmpty()) {
        const auto samplePath = QString::fromStdString(service_.storageConfig().samplePath());
        reload_->setToolTip(samplePath);
        history_->setToolTip(samplePath);
    }
    for (auto* button : {ack_, reload_, history_}) actions->addWidget(button);
    layout->addLayout(actions);
    chart_ = new TrendChart(this, true);
    layout->addWidget(chart_, 1);
    connect(table_, &QTableWidget::currentCellChanged, this, &AlarmDialog::selectEvent);
    connect(ack_, &QPushButton::clicked, this, [this] {
        if (selected_) service_.acknowledgeAlarm(selected_->event_id);
    });
    connect(reload_, &QPushButton::clicked, this, &AlarmDialog::loadCurve);
    connect(history_, &QPushButton::clicked, this, [this] {
        if (!selected_) return;
        auto* dialog = new HistoryDialog(service_.storageConfig(), this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setFilters({}, QString::fromStdString(selected_->point_id),
                           QDateTime::fromMSecsSinceEpoch(selected_->start_ms - halfWindow),
                           QDateTime::fromMSecsSinceEpoch(selected_->start_ms + halfWindow));
        dialog->open();
    });
    connect(&service_, &MonitorService::alarmsChanged, this, &AlarmDialog::refresh);
    refresh();
}

void AlarmDialog::refresh() {
    const QSignalBlocker guard(table_);
    rows_ = service_.alarmSnapshot();
    table_->setRowCount(static_cast<int>(rows_.size()));
    int current = 0;
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& view = rows_[row];
        const auto& e = view.event;
        if (selected_ && e.event_id == selected_->event_id) current = row;
        const QString rule = e.rule_id == "overheat" ? "过热" : e.rule_id == "idle" ? "疑似空转" : "显存预警";
        const QString state = view.live ? "报警中" : e.end_ms ? QString::fromStdString(e.reason) : "历史未结束";
        const auto peak = QString::number(e.peak, 'f', 1) + (e.rule_id == "overheat" ? " ℃" : "% 显存");
        const QStringList cells{QString::fromStdString(e.point_id), rule, state, timestamp(e.start_ms),
                                peak, timestamp(e.ack_ms), timestamp(e.end_ms)};
        for (int col = 0; col < cells.size(); ++col) {
            auto* item = table_->item(row, col);
            if (!item) table_->setItem(row, col, new QTableWidgetItem(cells[col]));
            else if (item->text() != cells[col]) item->setText(cells[col]);
        }
    }
    if (!rows_.empty() && table_->currentRow() != current) table_->setCurrentCell(current, 0);
    selectEvent();
}

void AlarmDialog::selectEvent() {
    const int row = table_->currentRow();
    const auto old = selected_;
    if (row < 0) selected_.reset();
    else selected_ = rows_.at(row).event;
    ack_->setEnabled(selected_ && !selected_->ack_ms);
    const bool canQuery = selected_ && !service_.databasePath().isEmpty();
    reload_->setEnabled(canQuery);
    history_->setEnabled(canQuery);
    chart_->setVisible(canQuery);
    if (!canQuery) {
        ++generation_;
        status_->setText(selected_ ? "未启用持久化，无法回溯。" : "暂无告警");
    } else if (!old || old->event_id != selected_->event_id) {
        loadCurve();
    }
}

void AlarmDialog::loadCurve() {
    if (!selected_) return;
    const auto point = selected_->point_id;
    const auto start = selected_->start_ms;
    const auto generation = ++generation_;
    chart_->setSeries({}, start + halfWindow, {});
    status_->setText("正在读取触发前后各 30 秒的样本…");
    auto* watcher = new QFutureWatcher<Curve>(this);
    connect(watcher, &QFutureWatcher<Curve>::finished, this, [this, watcher, generation, start, point] {
        watcher->deleteLater();
        if (generation != generation_) return;
        auto curve = watcher->result();
        chart_->setSeries(std::move(curve.points), start + halfWindow, curve.unit);
        status_->setText(curve.error.isEmpty()
            ? QStringLiteral("%1 · 触发前后各 30 秒 · 已提交 %2 点").arg(QString::fromStdString(point)).arg(curve.samples)
            : curve.error);
    });
    watcher->setFuture(QtConcurrent::run([storage = service_.storageConfig(), point, start] {
        return readCurve(storage, point, start);
    }));
}
