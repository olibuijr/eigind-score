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
#ifndef MU_APP_EIGINDCONTROL_CONTROLSERVER_H
#define MU_APP_EIGINDCONTROL_CONTROLSERVER_H

#include <memory>
#include <optional>

#include <QTcpServer>

#include "global/iglobalconfiguration.h"
#include "global/io/path.h"
#include "modularity/ioc.h"

#include "controlmethods.h"

namespace mu::app::eigindcontrol {
//! The local control channel of --control <port>: newline-delimited JSON on 127.0.0.1 only.
//! Lives on the Qt main thread; it is kept alive by the application for its whole lifetime.
class ControlServer
{
public:
    //! Returns null (and logs why) when the port can't be bound or the token can't be set up.
    static std::shared_ptr<ControlServer> create(const muse::modularity::ContextPtr& ctx, const std::optional<int>& port,
                                                 const std::optional<muse::io::path_t>& tokenFile);

    ~ControlServer();

    int port() const;

private:
    explicit ControlServer(const muse::modularity::ContextPtr& ctx);

    bool start(int port, const std::optional<muse::io::path_t>& tokenFile);
    bool writeTokenFile(int port, const QByteArray& token) const;
    void onNewConnection();

    muse::GlobalInject<muse::IGlobalConfiguration> globalConfiguration;

    // Declared before the server: the connections (children of the server) go first and
    // still find the methods.
    std::unique_ptr<ControlMethods> m_methods;
    QTcpServer m_server;
    QByteArray m_token;
    std::shared_ptr<int> m_activeConnections = std::make_shared<int>(0);
    int m_port = 0;
};
}

#endif // MU_APP_EIGINDCONTROL_CONTROLSERVER_H
