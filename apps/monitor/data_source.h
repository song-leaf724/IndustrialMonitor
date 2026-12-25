#pragma once

#include "industrial/core/types.h"

#include <QMetaType>
#include <QObject>
#include <QString>
#include <QVector>

Q_DECLARE_METATYPE(industrial::core::Sample)

class MotorDataSource : public QObject {
    Q_OBJECT
public:
    explicit MotorDataSource(QObject* parent = nullptr) : QObject(parent) {}
    ~MotorDataSource() override = default;

    virtual void start() = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;

signals:
    void samplesReceived(const QVector<industrial::core::Sample>& samples);
    void statusChanged(const QString& status);
    void connectionLost(const QString& reason);
    void pollFailed(const QString& reason);
    void logMessage(const QString& line);
};
