/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Eigind Score
 *
 * Copyright (C) 2026 Eigind
 *
 * This file is part of a modified version of MuseScore Studio, which is
 * free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License version 3 as published by the Free
 * Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "controlserver.h"

#include <algorithm>
#include <deque>
#include <iterator>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QTimer>

#include "log.h"

using namespace mu::app::eigindcontrol;

namespace {
constexpr qsizetype MAX_LINE_BYTES = 32LL * 1024 * 1024;
constexpr int MAX_CONNECTIONS = 8;
constexpr int AUTH_TIMEOUT_MS = 5000;
constexpr int IDLE_TIMEOUT_MS = 60000;
constexpr qsizetype MIN_TOKEN_LENGTH = 32;
const char* TOKEN_ENV = "EIGIND_SCORE_CONTROL_TOKEN";

QByteArray randomToken()
{
    quint32 words[8] = {};
    QRandomGenerator::system()->generate(std::begin(words), std::end(words));
    return QByteArray(reinterpret_cast<const char*>(words), sizeof(words)).toHex();
}

//! One client. It reads request lines, runs them one at a time (replies keep the order) and
//! closes the connection on a protocol error, a bad token, an oversized line or a timeout.
class Connection : public QObject
{
public:
    Connection(QTcpSocket* socket, const QByteArray& token, ControlMethods* methods, std::shared_ptr<int> active, QObject* parent)
        : QObject(parent), m_socket(socket), m_token(token), m_methods(methods), m_active(std::move(active))
    {
        ++*m_active;
        m_socket->setParent(this);

        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, [this]() { m_socket->abort(); });
        connect(m_socket, &QTcpSocket::readyRead, this, [this]() { onReadyRead(); });
        connect(m_socket, &QTcpSocket::disconnected, this, [this]() {
            m_timer.stop();
            deleteLater();
        });

        touch();
    }

    ~Connection() override
    {
        --*m_active;
    }

private:
    void onReadyRead()
    {
        m_buffer += m_socket->readAll();
        if (m_closing) {
            return;
        }
        touch();

        bool tooLarge = false;
        for (;;) {
            const qsizetype newline = m_buffer.indexOf('\n');
            if (newline < 0) {
                tooLarge = m_buffer.size() > MAX_LINE_BYTES;
                break;
            }
            if (newline > MAX_LINE_BYTES) {
                tooLarge = true;
                break;
            }
            QByteArray line = m_buffer.left(newline);
            m_buffer.remove(0, newline + 1);
            if (!line.trimmed().isEmpty()) {
                m_queue.push_back(line);
            }
        }

        if (tooLarge) {
            failAndClose(QJsonValue(QJsonValue::Null), "message too large");
            return;
        }
        pump();
    }

    void pump()
    {
        while (!m_busy && !m_closing && !m_queue.empty()) {
            const QByteArray line = m_queue.front();
            m_queue.pop_front();
            handle(line);
        }
    }

    void handle(const QByteArray& line)
    {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError) {
            failAndClose(QJsonValue(QJsonValue::Null), "bad JSON: " + error.errorString());
            return;
        }
        if (!doc.isObject()) {
            failAndClose(QJsonValue(QJsonValue::Null), "bad JSON: a request is a JSON object");
            return;
        }

        const QJsonObject request = doc.object();
        const QJsonValue id = request.contains("id") ? request.value("id") : QJsonValue(QJsonValue::Null);

        const QJsonValue token = request.value("token");
        if (!m_authenticated) {
            if (!token.isString()) {
                failAndClose(id, "the first request must carry the token");
                return;
            }
            if (!sameToken(token.toString().toUtf8())) {
                failAndClose(id, "bad token");
                return;
            }
            m_authenticated = true;
        } else if (token.isString() && !sameToken(token.toString().toUtf8())) {
            failAndClose(id, "bad token");
            return;
        }

        const QString method = request.value("method").toString();
        if (method.isEmpty()) {
            finish(id, ControlMethods::Outcome { false, QJsonValue(), "missing method" });
            return;
        }

        m_busy = true;
        m_timer.stop();

        QPointer<Connection> self(this);
        m_methods->call(method, request.value("params").toObject(), [self, id](const ControlMethods::Outcome& outcome) {
            if (self) {
                self->finish(id, outcome);
            }
        });
    }

    void finish(const QJsonValue& id, const ControlMethods::Outcome& outcome)
    {
        m_busy = false;
        if (m_closing) {
            return;
        }

        QJsonObject reply;
        reply.insert("id", id);
        reply.insert("ok", outcome.ok);
        if (outcome.ok) {
            reply.insert("result", outcome.result);
        } else {
            reply.insert("error", outcome.error);
        }
        write(reply);

        touch();
        pump();
    }

    void failAndClose(const QJsonValue& id, const QString& error)
    {
        QJsonObject reply;
        reply.insert("id", id);
        reply.insert("ok", false);
        reply.insert("error", error);
        write(reply);

        m_closing = true;
        m_queue.clear();
        m_timer.stop();
        m_socket->disconnectFromHost();   // flushes the reply first
    }

    void write(const QJsonObject& reply)
    {
        QByteArray line = QJsonDocument(reply).toJson(QJsonDocument::Compact);
        line.append('\n');
        m_socket->write(line);
    }

    //! The idle clock: 5 s to sign in, then 60 s between requests. It does not run while a
    //! request is being answered.
    void touch()
    {
        if (m_closing || m_busy) {
            return;
        }
        m_timer.start(m_authenticated ? IDLE_TIMEOUT_MS : AUTH_TIMEOUT_MS);
    }

    bool sameToken(const QByteArray& given) const
    {
        // Compares every byte, so the time taken does not show where two tokens differ.
        unsigned char diff = given.size() == m_token.size() ? 0 : 1;
        const qsizetype n = std::max(given.size(), m_token.size());
        for (qsizetype i = 0; i < n; ++i) {
            const unsigned char a = i < given.size() ? static_cast<unsigned char>(given[i]) : 0;
            const unsigned char b = i < m_token.size() ? static_cast<unsigned char>(m_token[i]) : 0;
            diff |= static_cast<unsigned char>(a ^ b);
        }
        return diff == 0;
    }

    QTcpSocket* m_socket = nullptr;
    const QByteArray m_token;
    ControlMethods* m_methods = nullptr;
    std::shared_ptr<int> m_active;

    QByteArray m_buffer;
    std::deque<QByteArray> m_queue;
    bool m_authenticated = false;
    bool m_busy = false;
    bool m_closing = false;
    QTimer m_timer;
};
}

std::shared_ptr<ControlServer> ControlServer::create(const muse::modularity::ContextPtr& ctx, const std::optional<int>& port,
                                                     const std::optional<muse::io::path_t>& tokenFile)
{
    if (!port) {
        return nullptr;
    }
    if (*port < 1 || *port > 65535) {
        LOGW() << "control: invalid port " << *port << ", not listening";
        return nullptr;
    }

    std::shared_ptr<ControlServer> server(new ControlServer(ctx));
    if (!server->start(*port, tokenFile)) {
        return nullptr;
    }
    return server;
}

ControlServer::ControlServer(const muse::modularity::ContextPtr& ctx)
    : m_methods(std::make_unique<ControlMethods>(ctx))
{
}

ControlServer::~ControlServer() = default;

int ControlServer::port() const
{
    return m_port;
}

bool ControlServer::start(int port, const std::optional<muse::io::path_t>& tokenFile)
{
    // The token comes first: the file, the environment, or a new one (which is written below).
    QByteArray token;
    bool generated = false;
    if (tokenFile) {
        QFile file(tokenFile->toQString());
        if (!file.open(QIODevice::ReadOnly)) {
            LOGW() << "control: cannot read the token file " << tokenFile->toQString() << ", not listening";
            return false;
        }
        token = file.readAll().trimmed();
    } else {
        token = qEnvironmentVariable(TOKEN_ENV).toUtf8().trimmed();
        generated = token.isEmpty();
    }

    if (generated) {
        token = randomToken();
    } else if (token.size() < MIN_TOKEN_LENGTH) {
        LOGW() << "control: the token is shorter than " << MIN_TOKEN_LENGTH << " characters, not listening";
        return false;
    }

    QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this]() { onNewConnection(); });

    // Bind first: a second launch on a taken port must not replace the running app's token file.
    if (!m_server.listen(QHostAddress::LocalHost, static_cast<quint16>(port))) {
        LOGW() << "control: cannot listen on 127.0.0.1:" << port << ": " << m_server.errorString();
        return false;
    }

    if (generated && !writeTokenFile(port, token)) {
        m_server.close();
        return false;
    }

    m_token = token;
    m_port = port;
    LOGI() << "control: listening on 127.0.0.1:" << port;
    return true;
}

bool ControlServer::writeTokenFile(int port, const QByteArray& token) const
{
    const QString dir = globalConfiguration()->userAppDataPath().toQString() + "/control";
    if (!QDir().mkpath(dir)) {
        LOGW() << "control: cannot create " << dir << ", not listening";
        return false;
    }

    const QString path = dir + "/" + QString::number(port) + ".token";
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        LOGW() << "control: cannot write the token file " << path << ", not listening";
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(token);
    return true;
}

void ControlServer::onNewConnection()
{
    while (QTcpSocket* socket = m_server.nextPendingConnection()) {
        if (*m_activeConnections >= MAX_CONNECTIONS) {
            LOGW() << "control: refused a connection, all " << MAX_CONNECTIONS << " slots are in use";
            socket->abort();
            socket->deleteLater();
            continue;
        }
        new Connection(socket, m_token, m_methods.get(), m_activeConnections, &m_server);
    }
}
