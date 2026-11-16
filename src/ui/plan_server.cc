#include "plan_server.hh"

#include "qt_text.hh"

#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QUrlQuery>

namespace bowlfill {

namespace {

/// Larger requests are refused: a bowl is a few hundred bytes, a day's orders well under this.
constexpr qsizetype kMaxRequestBytes = 8 * 1024 * 1024;

QByteArray reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    }
    return "Error";
}

}  // namespace

PlanServer::PlanServer(std::function<PlanContext()> context, QObject *parent)
    : QObject(parent), context_(std::move(context)), server_(new QTcpServer(this))
{
    connect(server_, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *s = server_->nextPendingConnection()) {
            connect(s, &QTcpSocket::readyRead, this, [this, s] { on_ready(s); });
            connect(s, &QTcpSocket::disconnected, this, [this, s] {
                pending_.remove(s);
                s->deleteLater();
            });
        }
    });
}

bool PlanServer::listen(quint16 port, QString *error)
{
    // Loopback only: the API has no authentication.
    if (server_->listen(QHostAddress::LocalHost, port)) return true;
    if (error) *error = server_->errorString();
    return false;
}

quint16 PlanServer::port() const
{
    return server_->serverPort();
}

void PlanServer::on_ready(QTcpSocket *socket)
{
    QByteArray &buf = pending_[socket];
    buf += socket->readAll();
    if (buf.size() > kMaxRequestBytes) {
        respond(socket, 413, "application/json", R"({"error": "request too large"})");
        return;
    }
    const qsizetype header_end = buf.indexOf("\r\n\r\n");
    if (header_end < 0) return;   // wait for the rest of the headers

    const QList<QByteArray> lines = buf.left(header_end).split('\n');
    const QList<QByteArray> request_line = lines.value(0).trimmed().split(' ');
    const QByteArray method = request_line.value(0);
    const QUrl url(QString::fromLatin1(request_line.value(1)));
    qsizetype length = 0;
    for (qsizetype i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        if (line.toLower().startsWith("content-length:"))
            length = line.mid(15).trimmed().toLongLong();
    }
    if (length < 0 || length > kMaxRequestBytes) {
        respond(socket, 413, "application/json", R"({"error": "request too large"})");
        return;
    }
    if (buf.size() < header_end + 4 + length) return;   // wait for the body
    const QByteArray body = buf.mid(header_end + 4, length);
    buf.clear();

    const QString path = url.path();
    if (path == "/plan") {
        if (method != "POST") {
            respond(socket, 405, "application/json", R"({"error": "POST a bowl to /plan"})");
            return;
        }
        const PlanReply reply = plan_volume_fill_json(body.toStdString(), context_());
        respond(socket, reply.ok ? 200 : 400, "application/json", QByteArray::fromStdString(reply.body));
    } else if (method != "GET") {
        respond(socket, 405, "application/json", R"({"error": "only /plan takes a POST"})");
    } else if (path == "/ingredients") {
        const QString brand = QUrlQuery(url).queryItemValue("brand", QUrl::FullyDecoded);
        respond(socket, 200, "application/json",
                QByteArray::fromStdString(list_ingredients_json(context_(), ss(brand))));
    } else if (path == "/health") {
        respond(socket, 200, "application/json", R"({"ok": true})");
    } else if (path == "/" || path.isEmpty()) {
        respond(socket, 200, "text/plain; charset=utf-8", QByteArray::fromStdString(plan_api_help()));
    } else {
        respond(socket, 404, "application/json",
                R"({"error": "unknown path; try POST /plan, GET /ingredients, GET /health or GET /"})");
    }
}

void PlanServer::respond(QTcpSocket *socket, int status, const QByteArray &type, const QByteArray &body)
{
    QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + " " + reason(status) + "\r\n";
    out += "Content-Type: " + type + "\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Connection: close\r\n\r\n";
    out += body;
    pending_.remove(socket);
    socket->write(out);
    socket->disconnectFromHost();
}

}  // namespace bowlfill
