#pragma once

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QString>
#include <QTcpSocket>
#include <QTimer>

namespace industrial::acquisition {

class TelemetryClient final : public QObject {
    Q_OBJECT
public:
    TelemetryClient(QString host, quint16 port, int pollMs, QObject* parent = nullptr);
    void start();
    void stop();

signals:
    void connected();
    void received(const QMap<QString, double>& fields);
    void pollFailed(const QString& reason);
    void disconnected(const QString& reason);

private:
    void poll();
    void readResponse();
    void failPoll(const QString& reason);
    void finishConnection(const QString& reason);

    QString host_;
    quint16 port_;
    int pollMs_;
    QTcpSocket socket_;
    QTimer pollTimer_;
    QTimer deadline_;
    QByteArray buffer_;
    bool active_ = false;
    bool pending_ = false;
};

} // namespace industrial::acquisition
