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
#ifndef MU_APP_EIGINDCONTROL_CONTROLMETHODS_H
#define MU_APP_EIGINDCONTROL_CONTROLMETHODS_H

#include <functional>

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include "async/asyncable.h"
#include "modularity/ioc.h"

#include "global/types/ret.h"
#include "rcommand/icommanddispatcher.h"
#include "rcommand/icommandsregister.h"
#include "ui/imainwindow.h"

#include "project/iexportprojectscenario.h"
#include "project/iopenprojectscenario.h"
#include "project/iprojectsession.h"
#include "project/isaveprojectscenario.h"

namespace mu::app::eigindcontrol {
//! The methods of the control channel. Each call answers once, through `done`, which may
//! run later (on the Qt main thread) when the work is asynchronous.
class ControlMethods : public muse::Contextable, public muse::async::Asyncable
{
public:
    struct Outcome {
        bool ok = true;
        QJsonValue result;
        QString error;
    };

    using Done = std::function<void (const Outcome& outcome)>;

    explicit ControlMethods(const muse::modularity::ContextPtr& ctx);

    static QStringList methodNames();

    void call(const QString& method, const QJsonObject& params, const Done& done);

private:
    void appPing(const Done& done) const;
    void actionList(const Done& done) const;
    void actionDispatch(const QJsonObject& params, const Done& done);
    void projectOpen(const QJsonObject& params, const Done& done);
    void projectInfo(const Done& done) const;
    void projectSave(const QJsonObject& params, const Done& done);
    void projectExport(const QJsonObject& params, const Done& done);
    void windowScreenshot(const QJsonObject& params, const Done& done);
    void appQuit(const Done& done);

    muse::GlobalInject<muse::rcommand::ICommandsRegister> commandsRegister;
    muse::ContextInject<muse::rcommand::ICommandDispatcher> commandDispatcher = { this };
    muse::ContextInject<muse::ui::IMainWindow> mainWindow = { this };
    muse::ContextInject<project::IProjectSession> projectSession = { this };
    muse::ContextInject<project::IOpenProjectScenario> openProjectScenario = { this };
    muse::ContextInject<project::ISaveProjectScenario> saveProjectScenario = { this };
    muse::ContextInject<project::IExportProjectScenario> exportProjectScenario = { this };
};
}

#endif // MU_APP_EIGINDCONTROL_CONTROLMETHODS_H
