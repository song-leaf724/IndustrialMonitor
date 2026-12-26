#include "history_dialog.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <exception>
#include <utility>

namespace {
using industrial::storage::RangeQuery;
using industrial::storage::StorageConfig;
using industrial::storage::StoredSample;
using ExportResult = industrial::storage::Result<std::size_t>;

struct HistoryResult {
    std::vector<StoredSample> rows;
    QString error;
};

HistoryResult readHistory(const StorageConfig& storage, const RangeQuery& range) {
    try {
        auto store = industrial::storage::makeStore(storage);
        const auto opened = store->open(storage.samplePath(), true);
        if (!opened.ok || !opened.value) {
            store->close();
            return {{}, opened.error.empty() ? QStringLiteral("无法打开样本存储")
                                             : QString::fromStdString(opened.error)};
        }
        auto result = store->queryRange(range);
        store->close();
        if (!result.ok) {
            return {{}, result.error.empty() ? QStringLiteral("无法读取历史记录")
                                            : QString::fromStdString(result.error)};
        }
        std::reverse(result.value.begin(), result.value.end());
        return {std::move(result.value), {}};
    } catch (const std::exception& error) {
        return {{}, QString::fromUtf8(error.what())};
    } catch (...) {
        return {{}, QStringLiteral("历史查询发生未知错误")};
    }
}

ExportResult writeCsv(const StorageConfig& storage, const RangeQuery& range, const QString& csvPath,
                      std::stop_token stop) {
    try {
        return industrial::storage::exportHistoryCsv(storage, range, csvPath.toStdString(), stop);
    } catch (const std::exception& error) {
        return ExportResult::failure(error.what());
    } catch (...) {
        return ExportResult::failure("CSV 导出发生未知错误");
    }
}
}

HistoryDialog::HistoryDialog(const QString& dbPath, QWidget* parent)
    : HistoryDialog(StorageConfig{dbPath.toStdString(), industrial::storage::Backend::Sqlite, {}}, parent) {}

HistoryDialog::HistoryDialog(StorageConfig storage, QWidget* parent)
    : QDialog(parent), storage_(std::move(storage)) {
    setWindowTitle(QStringLiteral("历史记录 · 只读"));
    resize(1050, 580);
    setStyleSheet(QStringLiteral(R"(
        QDialog { background: #f1f5f9; color: #142b3e; }
        QLabel, QCheckBox { color: #475569; }
        QLineEdit, QDateTimeEdit, QPushButton { color: #142b3e; background: white;
            border: 1px solid #b8c8d6; border-radius: 5px; padding: 5px 10px; }
        QLineEdit:focus, QDateTimeEdit:focus, QPushButton:hover { border-color: #087f79; }
        QDateTimeEdit:disabled, QPushButton:disabled { color: #64748b; background: #eef2f6; }
        QTableWidget { color: #142b3e; background: white; alternate-background-color: #f8fafc;
            gridline-color: #e5edf4; border: 1px solid #dbe4ec; }
        QHeaderView::section { background: #f1f5f9; color: #334155; border: 0; padding: 5px; }
    )"));
    auto* layout = new QVBoxLayout(this);
    auto* filters = new QHBoxLayout;
    filters->addWidget(new QLabel(QStringLiteral("节点 ID"), this));
    deviceInput_ = new QLineEdit(this);
    deviceInput_->setObjectName(QStringLiteral("historyDeviceInput"));
    deviceInput_->setPlaceholderText(QStringLiteral("输入完整 device_id，留空查询所有节点"));
    filters->addWidget(deviceInput_, 1);
    filters->addWidget(new QLabel(QStringLiteral("点 ID"), this));
    pointInput_ = new QLineEdit(this);
    pointInput_->setObjectName(QStringLiteral("historyPointInput"));
    pointInput_->setPlaceholderText(QStringLiteral("输入完整 point_id，留空查询所有指标"));
    filters->addWidget(pointInput_, 1);
    layout->addLayout(filters);

    auto* timeFilters = new QHBoxLayout;
    timeFilter_ = new QCheckBox(QStringLiteral("限制本地时间"), this);
    timeFilter_->setObjectName(QStringLiteral("historyTimeFilter"));
    timeFilters->addWidget(timeFilter_);
    const auto now = QDateTime::currentDateTime();
    startInput_ = new QDateTimeEdit(now.addSecs(-3600), this);
    startInput_->setObjectName(QStringLiteral("historyStartInput"));
    endInput_ = new QDateTimeEdit(now, this);
    endInput_->setObjectName(QStringLiteral("historyEndInput"));
    for (auto* input : {startInput_, endInput_}) {
        input->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
        input->setCalendarPopup(true);
        input->setEnabled(false);
    }
    timeFilters->addWidget(new QLabel(QStringLiteral("开始（含）"), this));
    timeFilters->addWidget(startInput_);
    timeFilters->addWidget(new QLabel(QStringLiteral("结束（不含）"), this));
    timeFilters->addWidget(endInput_);
    timeFilters->addStretch();
    queryButton_ = new QPushButton(QStringLiteral("查询"), this);
    queryButton_->setObjectName(QStringLiteral("historyQueryButton"));
    timeFilters->addWidget(queryButton_);
    exportButton_ = new QPushButton(QStringLiteral("导出 CSV"), this);
    exportButton_->setObjectName(QStringLiteral("historyExportButton"));
    timeFilters->addWidget(exportButton_);
    layout->addLayout(timeFilters);

    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("historyStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setToolTip(QString::fromStdString(storage_.samplePath()));
    layout->addWidget(status_);
    table_ = new QTableWidget(0, 7, this);
    table_->setObjectName(QStringLiteral("historyTable"));
    table_->setHorizontalHeaderLabels({QStringLiteral("本地时间"), QStringLiteral("设备"),
        QStringLiteral("点 ID"), QStringLiteral("指标"), QStringLiteral("数值 / 单位"),
        QStringLiteral("运行 ID"), QStringLiteral("序号")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table_, 1);

    auto* exportLayout = new QHBoxLayout;
    exportStatus_ = new QLabel(this);
    exportStatus_->setObjectName(QStringLiteral("historyExportStatus"));
    exportStatus_->setTextFormat(Qt::PlainText);
    exportStatus_->setWordWrap(true);
    exportStatus_->hide();
    exportLayout->addWidget(exportStatus_, 1);
    cancelExportButton_ = new QPushButton(QStringLiteral("取消导出"), this);
    cancelExportButton_->setObjectName(QStringLiteral("historyCancelExportButton"));
    cancelExportButton_->hide();
    exportLayout->addWidget(cancelExportButton_);
    layout->addLayout(exportLayout);

    connect(queryButton_, &QPushButton::clicked, this, &HistoryDialog::query);
    connect(deviceInput_, &QLineEdit::returnPressed, this, &HistoryDialog::query);
    connect(pointInput_, &QLineEdit::returnPressed, this, &HistoryDialog::query);
    connect(deviceInput_, &QLineEdit::textChanged, this, &HistoryDialog::invalidateQuery);
    connect(pointInput_, &QLineEdit::textChanged, this, &HistoryDialog::invalidateQuery);
    connect(startInput_, &QDateTimeEdit::dateTimeChanged, this, &HistoryDialog::invalidateQuery);
    connect(endInput_, &QDateTimeEdit::dateTimeChanged, this, &HistoryDialog::invalidateQuery);
    connect(timeFilter_, &QCheckBox::toggled, startInput_, &QWidget::setEnabled);
    connect(timeFilter_, &QCheckBox::toggled, endInput_, &QWidget::setEnabled);
    connect(timeFilter_, &QCheckBox::toggled, this, &HistoryDialog::invalidateQuery);
    connect(exportButton_, &QPushButton::clicked, this, &HistoryDialog::exportCsv);
    connect(cancelExportButton_, &QPushButton::clicked, this, &HistoryDialog::cancelExport);
    query();
}

HistoryDialog::~HistoryDialog() {
    exportStop_.request_stop();
}

void HistoryDialog::setFilters(const QString& deviceId, const QString& pointId,
                               const QDateTime& start, const QDateTime& end) {
    const QSignalBlocker blockDevice(deviceInput_);
    const QSignalBlocker blockPoint(pointInput_);
    const QSignalBlocker blockStart(startInput_);
    const QSignalBlocker blockEnd(endInput_);
    deviceInput_->setText(deviceId);
    pointInput_->setText(pointId);
    const bool useTime = start.isValid() && end.isValid();
    if (useTime) {
        startInput_->setDateTime(start.toLocalTime());
        endInput_->setDateTime(end.toLocalTime());
    }
    timeFilter_->setChecked(useTime);
    query();
}

RangeQuery HistoryDialog::currentRange() const {
    RangeQuery range;
    range.device_id = deviceInput_->text().trimmed().toStdString();
    range.point_id = pointInput_->text().trimmed().toStdString();
    if (timeFilter_->isChecked()) {
        range.start_ms = startInput_->dateTime().toMSecsSinceEpoch();
        range.end_ms = endInput_->dateTime().toMSecsSinceEpoch();
    }
    return range;
}

void HistoryDialog::invalidateQuery() {
    ++queryGeneration_;
    table_->setRowCount(0);
    queryButton_->setEnabled(true);
    status_->setText(QStringLiteral("筛选条件已更改，请查询"));
}

void HistoryDialog::query() {
    const auto generation = ++queryGeneration_;
    auto range = currentRange();
    table_->setRowCount(0);
    if (range.start_ms >= range.end_ms) {
        queryButton_->setEnabled(true);
        status_->setText(QStringLiteral("开始时间必须早于结束时间"));
        return;
    }
    range.limit = 200;
    queryButton_->setEnabled(false);
    status_->setText(QStringLiteral("正在查询历史记录…"));
    auto* watcher = new QFutureWatcher<HistoryResult>(this);
    connect(watcher, &QFutureWatcher<HistoryResult>::finished, this, [this, watcher, generation] {
        watcher->deleteLater();
        if (generation != queryGeneration_) {
            return;
        }
        const auto result = watcher->result();
        queryButton_->setEnabled(true);
        if (!result.error.isEmpty()) {
            status_->setText(QStringLiteral("查询失败：%1").arg(result.error));
            return;
        }
        table_->setRowCount(static_cast<int>(result.rows.size()));
        int row = 0;
        for (const auto& entry : result.rows) {
            const auto& sample = entry.sample;
            const QStringList cells{
                QDateTime::fromMSecsSinceEpoch(sample.ts_ms).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                QString::fromStdString(entry.device_id), QString::fromStdString(sample.point_id),
                QString::fromStdString(entry.label),
                QStringLiteral("%1 %2").arg(sample.value, 0, 'g', 12).arg(QString::fromStdString(entry.unit)).trimmed(),
                QString::fromStdString(entry.run_id), QString::number(static_cast<qulonglong>(sample.seq))};
            for (int col = 0; col < cells.size(); ++col) {
                table_->setItem(row, col, new QTableWidgetItem(cells[col]));
            }
            ++row;
        }
        status_->setText(row == 0 ? QStringLiteral("没有匹配的历史记录")
                                : QStringLiteral("最近 %1 条记录，按时间倒序显示").arg(row));
    });
    watcher->setFuture(QtConcurrent::run([storage = storage_, range] { return readHistory(storage, range); }));
}

void HistoryDialog::exportCsv() {
    if (exportStop_.stop_possible()) {
        return;
    }
    const auto range = currentRange();
    exportStatus_->show();
    if (range.start_ms >= range.end_ms) {
        exportStatus_->setText(QStringLiteral("开始时间必须早于结束时间"));
        return;
    }

    QFileDialog dialog(this, QStringLiteral("导出原始历史记录"), QStringLiteral("history.csv"),
                       QStringLiteral("CSV 文件 (*.csv)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("csv"));
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) {
        return;
    }

    exportStop_ = std::stop_source{};
    exportButton_->setEnabled(false);
    cancelExportButton_->setEnabled(true);
    cancelExportButton_->show();
    exportStatus_->setText(QStringLiteral("正在导出全部匹配记录…"));
    auto* watcher = new QFutureWatcher<ExportResult>(this);
    connect(watcher, &QFutureWatcher<ExportResult>::finished, this, [this, watcher] {
        const auto result = watcher->result();
        watcher->deleteLater();
        const bool canceled = exportStop_.stop_requested() && !result.ok;
        exportStop_ = std::stop_source{std::nostopstate};
        exportButton_->setEnabled(true);
        cancelExportButton_->hide();
        if (canceled) {
            exportStatus_->setText(QStringLiteral("已取消导出"));
        } else if (!result.ok) {
            exportStatus_->setText(QStringLiteral("导出失败：%1").arg(QString::fromStdString(result.error)));
        } else {
            exportStatus_->setText(QStringLiteral("已导出 %1 条记录").arg(static_cast<qulonglong>(result.value)));
        }
    });
    const auto csv = dialog.selectedFiles().constFirst();
    const auto stop = exportStop_.get_token();
    watcher->setFuture(QtConcurrent::run([storage = storage_, range, csv, stop] {
        return writeCsv(storage, range, csv, stop);
    }));
}

void HistoryDialog::cancelExport() {
    exportStop_.request_stop();
    cancelExportButton_->setEnabled(false);
    exportStatus_->setText(QStringLiteral("正在取消导出…"));
}
