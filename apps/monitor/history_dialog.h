#pragma once

#include "industrial/storage/storage_config.h"

#include <QDialog>
#include <QString>

#include <stop_token>

class QCheckBox;
class QDateTime;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

class HistoryDialog final : public QDialog {
    Q_OBJECT

public:
    explicit HistoryDialog(const QString& dbPath, QWidget* parent = nullptr);
    explicit HistoryDialog(industrial::storage::StorageConfig storage, QWidget* parent = nullptr);
    ~HistoryDialog() override;

    void setFilters(const QString& deviceId, const QString& pointId,
                    const QDateTime& start, const QDateTime& end);

private:
    industrial::storage::RangeQuery currentRange() const;
    void invalidateQuery();
    void query();
    void exportCsv();
    void cancelExport();

    industrial::storage::StorageConfig storage_;
    QLineEdit* deviceInput_ = nullptr;
    QLineEdit* pointInput_ = nullptr;
    QCheckBox* timeFilter_ = nullptr;
    QDateTimeEdit* startInput_ = nullptr;
    QDateTimeEdit* endInput_ = nullptr;
    QPushButton* queryButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* cancelExportButton_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* exportStatus_ = nullptr;
    quint64 queryGeneration_ = 0;
    std::stop_source exportStop_{std::nostopstate};
};
