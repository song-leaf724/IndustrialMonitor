#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

class HistoryDialog final : public QDialog {
    Q_OBJECT

public:
    explicit HistoryDialog(const QString& dbPath, QWidget* parent = nullptr);

private:
    void query();

    QString dbPath_;
    QLineEdit* pointInput_ = nullptr;
    QPushButton* queryButton_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* status_ = nullptr;
    bool querying_ = false;
};
