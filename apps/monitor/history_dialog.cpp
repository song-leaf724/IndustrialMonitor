#include "history_dialog.h"

#include "industrial/storage/sample_store.h"

#include <QAbstractItemView>
#include <QDateTime>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <exception>

namespace {
struct HistoryResult {
    std::vector<industrial::storage::StoredSample> rows;
    QString error;
};

HistoryResult readHistory(const QString& path, const QString& point) {
    try {
        auto store = industrial::storage::makeSqliteStore();
        const auto opened = store->open(path.toUtf8().toStdString(), true);
        if (!opened.ok || !opened.value) {
            store->close();
            return {{}, opened.error.empty() ? QStringLiteral("无法打开历史数据库")
                                             : QString::fromStdString(opened.error)};
        }
        industrial::storage::RangeQuery range;
        range.point_id = point.toUtf8().toStdString();
        range.limit = 200;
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
}

HistoryDialog::HistoryDialog(const QString& dbPath, QWidget* parent)
    : QDialog(parent), dbPath_(dbPath) {
    setWindowTitle(QStringLiteral("历史记录 · 只读"));
    resize(1050, 580);
    setStyleSheet(QStringLiteral(R"(
        QDialog { background: #f1f5f9; color: #142b3e; }
        QLabel { color: #475569; }
        QLineEdit, QPushButton { color: #142b3e; background: white;
            border: 1px solid #b8c8d6; border-radius: 5px; padding: 5px 10px; }
        QLineEdit:focus, QPushButton:hover { border-color: #087f79; }
        QPushButton:disabled { color: #64748b; background: #eef2f6; }
        QTableWidget { color: #142b3e; background: white; alternate-background-color: #f8fafc;
            gridline-color: #e5edf4; border: 1px solid #dbe4ec; }
        QHeaderView::section { background: #f1f5f9; color: #334155; border: 0; padding: 5px; }
    )"));
    auto* layout = new QVBoxLayout(this);
    auto* filters = new QHBoxLayout;
    filters->addWidget(new QLabel(QStringLiteral("点 ID"), this));
    pointInput_ = new QLineEdit(this);
    pointInput_->setObjectName(QStringLiteral("historyPointInput"));
    pointInput_->setPlaceholderText(QStringLiteral("输入完整 point_id，留空查询所有指标"));
    filters->addWidget(pointInput_, 1);
    queryButton_ = new QPushButton(QStringLiteral("查询"), this);
    queryButton_->setObjectName(QStringLiteral("historyQueryButton"));
    filters->addWidget(queryButton_);
    layout->addLayout(filters);
    status_ = new QLabel(this);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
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
    connect(queryButton_, &QPushButton::clicked, this, &HistoryDialog::query);
    connect(pointInput_, &QLineEdit::returnPressed, this, &HistoryDialog::query);
    query();
}

void HistoryDialog::query() {
    if (querying_) {
        return;
    }
    querying_ = true;
    queryButton_->setEnabled(false);
    pointInput_->setEnabled(false);
    status_->setText(QStringLiteral("正在查询历史记录…"));
    auto* watcher = new QFutureWatcher<HistoryResult>(this);
    connect(watcher, &QFutureWatcher<HistoryResult>::finished, this, [this, watcher] {
        const auto result = watcher->result();
        watcher->deleteLater();
        querying_ = false;
        queryButton_->setEnabled(true);
        pointInput_->setEnabled(true);
        table_->setRowCount(0);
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
    const QString path = dbPath_;
    const QString point = pointInput_->text().trimmed();
    watcher->setFuture(QtConcurrent::run([path, point] { return readHistory(path, point); }));
}
