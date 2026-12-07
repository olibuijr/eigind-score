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
#include <map>
#include <optional>

#include <QJsonObject>
#include <QElapsedTimer>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "async/asyncable.h"
#include "modularity/ioc.h"

#include "global/types/ret.h"
#include "rcommand/icommanddispatcher.h"
#include "rcommand/icommandsregister.h"
#include "ui/imainwindow.h"

#include "project/iexportprojectscenario.h"
#include "project/inotationwritersregister.h"
#include "project/iopenprojectscenario.h"
#include "project/iprojectconfiguration.h"
#include "project/iprojectsession.h"
#include "project/types/migrationtypes.h"
#include "project/isaveprojectscenario.h"

#include "audio/main/istartaudiocontroller.h"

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
    QJsonObject projectInfoObject() const;
    void projectInfo(const Done& done) const;
    void projectSave(const QJsonObject& params, const Done& done);
    void saveProjectSilently(const QString& path, bool overwrite, const Done& done);
    void projectExport(const QJsonObject& params, const Done& done);
    void writeExport(const QString& path, const Done& done);
    bool audioEngineReady();
    void waitForAudioEngine(const std::function<void()>& onReady, const Done& done);
    void pollAudioEngine();
    void finishAudioWait();
    void windowScreenshot(const QJsonObject& params, const Done& done);
    void appQuit(const QJsonObject& params, const Done& done);

    using MigrationSnapshot = std::map<project::MigrationType, project::MigrationOptions>;

    //! The options in force before a control open, and the open's state until it answers
    struct PendingOpen {
        QString path;                      //!< the absolute path being opened
        Done done;
        MigrationSnapshot savedMigration;  //!< restored when the open ends
        bool busySeen = false;             //!< the open flow has started (opening is busy)
    };

    MigrationSnapshot silenceMigrationDialogs();
    void restoreMigrationOptions(const MigrationSnapshot& saved);
    void projectOpenProgress();
    void finishProjectOpen(const Outcome& outcome);

    //! The audio export waiting for the audio engine to start (see projectExport)
    struct PendingAudioWait {
        QElapsedTimer clock;               //!< since the wait started
        std::function<void()> onReady;     //!< continues the export when the engine is ready
        Done done;                         //!< answers the error when the engine does not start in time
    };

    std::optional<PendingOpen> m_pendingOpen;
    QTimer m_openTimeout;
    std::optional<PendingAudioWait> m_pendingAudioWait;
    QTimer m_audioWaitTimer;

    muse::GlobalInject<muse::rcommand::ICommandsRegister> commandsRegister;
    muse::GlobalInject<project::IProjectConfiguration> projectConfiguration;
    muse::GlobalInject<project::INotationWritersRegister> writersRegister;
    muse::GlobalInject<muse::audio::IStartAudioController> startAudioController;
    muse::ContextInject<muse::rcommand::ICommandDispatcher> commandDispatcher = { this };
    muse::ContextInject<muse::ui::IMainWindow> mainWindow = { this };
    muse::ContextInject<project::IProjectSession> projectSession = { this };
    muse::ContextInject<project::IOpenProjectScenario> openProjectScenario = { this };
    muse::ContextInject<project::ISaveProjectScenario> saveProjectScenario = { this };
    muse::ContextInject<project::IExportProjectScenario> exportProjectScenario = { this };
};
}

#endif // MU_APP_EIGINDCONTROL_CONTROLMETHODS_H
