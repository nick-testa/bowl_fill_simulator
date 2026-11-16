#pragma once

#include "core/plan_api.hh"

#include <QHash>
#include <QObject>
#include <QByteArray>

#include <functional>

class QTcpServer;
class QTcpSocket;

namespace bowlfill {

///
/// The Volume Fill API over HTTP, on this machine only (127.0.0.1):
///   POST /plan          a bowl, or an array of bowls, as plan_volume_fill_json() takes them
///   GET  /ingredients   the ingredients the menus know; ?brand=… for one brand
///   GET  /health        {"ok": true}
///   GET  /              the request and response format
/// `context` is asked for each request, so settings changed in the window apply at once.
///
class PlanServer : public QObject {
public:
    PlanServer(std::function<PlanContext()> context, QObject *parent = nullptr);

    bool listen(quint16 port, QString *error);
    quint16 port() const;

private:
    void on_ready(QTcpSocket *socket);
    void respond(QTcpSocket *socket, int status, const QByteArray &type, const QByteArray &body);

    std::function<PlanContext()> context_;
    QTcpServer *server_ = nullptr;
    QHash<QTcpSocket *, QByteArray> pending_;
};

}  // namespace bowlfill
