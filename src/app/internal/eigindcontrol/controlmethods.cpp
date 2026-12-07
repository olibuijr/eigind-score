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
#include "controlmethods.h"

#include <algorithm>

#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QJsonArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "appshell/appshellcommands.h"
#include "async/async.h"
#include "async/notifylist.h"
#include "engraving/types/constants.h"
#include "global/io/fileinfo.h"
#include "notation/imasternotation.h"
#include "notation/inotation.h"
#include "notation/inotationparts.h"
#include "project/inotationproject.h"
#include "project/projectcommands.h"
#include "project/types/migrationtypes.h"

#include "log.h"

#ifdef EIGIND_SCORE_VERSION
#define EIGIND_CONTROL_APP_VERSION EIGIND_SCORE_VERSION
#else
#define EIGIND_CONTROL_APP_VERSION "unknown"
#endif

using namespace mu::app::eigindcontrol;

namespace {
ControlMethods::Outcome okOutcome(const QJsonValue& result = QJsonValue::Null)
{
    ControlMethods::Outcome o;
    o.ok = true;
    o.result = result;
    return o;
}

ControlMethods::Outcome errorOutcome(const QString& error)
{
    ControlMethods::Outcome o;
    o.ok = false;
    o.error = error;
    return o;
}

//! NOTE A Ret without a text (the export scenario answers NotSupported like that) still gets an error text.
ControlMethods::Outcome retOutcome(const muse::Ret& ret, const QJsonValue& result, const QString& what)
{
    if (ret) {
        return okOutcome(result);
    }
    const std::string text = ret.text();
    if (!text.empty()) {
        return errorOutcome(QString::fromStdString(text));
    }
    return errorOutcome(QString("%1 failed (code %2)").arg(what).arg(ret.code()));
}

muse::Val toVal(const QJsonValue& value)
{
    if (value.isBool()) {
        return muse::Val(value.toBool());
    }
    if (value.isDouble()) {
        return muse::Val(value.toDouble());
    }
    if (value.isString()) {
        return muse::Val(value.toString());
    }
    return muse::Val();
}

bool isAbsolutePath(const QString& path)
{
    return QFileInfo(path).isAbsolute();
}

constexpr int kProjectOpenTimeoutMs = 60 * 1000;

const QStringList& allMethods()
{
    static const QStringList methods {
        "app.ping",
        "app.methods",
        "app.quit",
        "action.list",
        "action.dispatch",
        "project.open",
        "project.info",
        "project.save",
        "project.export",
        "window.screenshot",
    };
    return methods;
}
}

ControlMethods::ControlMethods(const muse::modularity::ContextPtr& ctx)
    : muse::Contextable(ctx)
{
    m_openTimeout.setSingleShot(true);
    m_openTimeout.setInterval(kProjectOpenTimeoutMs);
    QObject::connect(&m_openTimeout, &QTimer::timeout, [this]() {
        finishProjectOpen(errorOutcome("timed out after 60 s waiting for the project to open"));
    });
}

QStringList ControlMethods::methodNames()
{
    return allMethods();
}

void ControlMethods::call(const QString& method, const QJsonObject& params, const Done& done)
{
    if (method == "app.ping") {
        appPing(done);
    } else if (method == "app.methods") {
        QJsonArray names;
        for (const QString& name : allMethods()) {
            names.append(name);
        }
        done(okOutcome(names));
    } else if (method == "app.quit") {
        appQuit(done);
    } else if (method == "action.list") {
        actionList(done);
    } else if (method == "action.dispatch") {
        actionDispatch(params, done);
    } else if (method == "project.open") {
        projectOpen(params, done);
    } else if (method == "project.info") {
        projectInfo(done);
    } else if (method == "project.save") {
        projectSave(params, done);
    } else if (method == "project.export") {
        projectExport(params, done);
    } else if (method == "window.screenshot") {
        windowScreenshot(params, done);
    } else {
        done(errorOutcome("unknown method: " + method));
    }
}

void ControlMethods::appPing(const Done& done) const
{
    QJsonObject result;
    result.insert("app", "eigind-score");
    result.insert("version", QString::fromLatin1(EIGIND_CONTROL_APP_VERSION));
    result.insert("pid", QJsonValue(qint64(QCoreApplication::applicationPid())));
    done(okOutcome(result));
}

void ControlMethods::actionList(const Done& done) const
{
    QJsonArray actions;
    for (const muse::rcommand::CommandInfo& info : commandsRegister()->commandInfoList()) {
        QJsonObject item;
        item.insert("code", QString::fromStdString(info.command.toString()));
        item.insert("title", info.title.qTranslatedWithoutMnemonic());
        item.insert("description", info.description.qTranslated());
        actions.append(item);
    }
    done(okOutcome(actions));
}

void ControlMethods::actionDispatch(const QJsonObject& params, const Done& done)
{
    const QString action = params.value("action").toString();
    if (action.isEmpty()) {
        done(errorOutcome("action is required"));
        return;
    }

    //! NOTE Commands (command://<module>/<name>) are the actions of this version; a bare
    //! name such as "project/save" is taken as "command://project/save".
    const QString code = action.contains("://") ? action : "command://" + action;

    const std::vector<muse::rcommand::CommandInfo> infos = commandsRegister()->commandInfoList();
    const bool known = std::any_of(infos.cbegin(), infos.cend(), [&code](const muse::rcommand::CommandInfo& info) {
        return QString::fromStdString(info.command.toString()) == code;
    });
    if (!known) {
        done(errorOutcome("unknown action: " + action + " (use a code from action.list)"));
        return;
    }

    muse::rcommand::Params args;
    const QJsonObject argsObject = params.value("args").toObject();
    for (auto it = argsObject.constBegin(); it != argsObject.constEnd(); ++it) {
        args[it.key().toStdString()] = toVal(it.value());
    }

    auto promise = commandDispatcher()->dispatch(muse::rcommand::Command(code.toStdString()), args);
    promise.onResolve(this, [done, action](const muse::rcommand::Response& response) {
        if (response.ret) {
            done(okOutcome(QJsonObject { { "action", action } }));
        } else {
            done(retOutcome(response.ret, QJsonValue::Null, "action"));
        }
    });
}

void ControlMethods::projectOpen(const QJsonObject& params, const Done& done)
{
    const QString path = params.value("path").toString();
    if (!isAbsolutePath(path)) {
        done(errorOutcome("path must be an absolute path"));
        return;
    }

    const QString target = QFileInfo(path).absoluteFilePath();
    if (!QFileInfo(target).isFile()) {
        done(errorOutcome("no such file: " + path));
        return;
    }

    if (m_pendingOpen) {
        done(errorOutcome("another project.open is still running"));
        return;
    }

    //! NOTE With a project already open here, upstream opens the file in a new window, which this
    //! channel cannot follow; so the request is answered as it is, without opening anything.
    if (project::INotationProjectPtr current = projectSession()->project()) {
        if (QFileInfo(current->path().toQString()).absoluteFilePath() == target) {
            done(okOutcome(projectInfoObject()));
        } else {
            done(errorOutcome("another project is open in this window; project.open does not open a second window"));
        }
        return;
    }

    PendingOpen pending;
    pending.path = target;
    pending.done = done;
    //! NOTE Upstream asks about the migration of old files in a modal dialog. A control call must not
    //! wait for a person: the answer the dialog gives by default is set for this session only.
    pending.savedMigration = silenceMigrationDialogs();
    m_pendingOpen = std::move(pending);

    auto progress = [this]() {
        muse::async::Async::call(this, [this]() { projectOpenProgress(); });
    };
    projectSession()->projectChanged().onNotify(this, progress);
    openProjectScenario()->busyChanged().onNotify(this, progress);
    m_openTimeout.start();

    //! NOTE The command answers at once (its flow runs in the background), so the reply waits for the
    //! project itself, in projectOpenProgress(). A failure to start the command ends the call here.
    auto promise = commandDispatcher()->dispatch(project::PROJECT_OPEN_COMMAND,
                                                 { { "url", muse::Val(QUrl::fromLocalFile(target).toString()) } });
    promise.onResolve(this, [this](const muse::rcommand::Response& response) {
        if (!response.ret) {
            finishProjectOpen(errorOutcome(QString::fromStdString(response.ret.text())));
        } else {
            projectOpenProgress();
        }
    });
}

void ControlMethods::projectOpenProgress()
{
    if (!m_pendingOpen) {
        return;
    }

    const bool busy = openProjectScenario()->isBusy(project::BusyStatus::Opening);
    if (busy) {
        m_pendingOpen->busySeen = true;
    }

    project::INotationProjectPtr current = projectSession()->project();
    if (current && QFileInfo(current->path().toQString()).absoluteFilePath() == m_pendingOpen->path) {
        finishProjectOpen(okOutcome(projectInfoObject()));
    } else if (m_pendingOpen->busySeen && !busy) {
        //! NOTE The flow has ended without a project; its reason is in the log
        finishProjectOpen(errorOutcome("the project could not be opened (see the log for the reason)"));
    }
}

void ControlMethods::finishProjectOpen(const Outcome& outcome)
{
    if (!m_pendingOpen) {
        return;
    }

    PendingOpen pending = std::move(*m_pendingOpen);
    m_pendingOpen.reset();
    m_openTimeout.stop();
    projectSession()->projectChanged().disconnect(this);
    openProjectScenario()->busyChanged().disconnect(this);
    restoreMigrationOptions(pending.savedMigration);

    pending.done(outcome);
}

ControlMethods::MigrationSnapshot ControlMethods::silenceMigrationDialogs()
{
    MigrationSnapshot saved;
    for (project::MigrationType type : project::allMigrationTypes()) {
        saved[type] = projectConfiguration()->migrationOptions(type);
    }

    for (project::MigrationType type : project::allMigrationTypes()) {
        //! NOTE These are the answers of the dialog when OK is pressed without changing anything: migrate,
        //! and every option on, except Leland and Edwin for 3.6 files (the dialog turns those two off there).
        project::MigrationOptions opt;
        opt.appVersion = mu::engraving::Constants::MSC_VERSION;
        opt.isApplyMigration = true;
        opt.isAskAgain = false;
        opt.isApplyLeland = type == project::MigrationType::Pre_3_6;
        opt.isApplyEdwin = type == project::MigrationType::Pre_3_6;
        opt.isRemapPercussion = true;
        //! NOTE persistent = false: the settings file keeps what the person chose
        projectConfiguration()->setMigrationOptions(type, opt, false);
    }

    return saved;
}

void ControlMethods::restoreMigrationOptions(const MigrationSnapshot& saved)
{
    for (const auto& [type, opt] : saved) {
        projectConfiguration()->setMigrationOptions(type, opt, false);
    }
}

QJsonObject ControlMethods::projectInfoObject() const
{
    QJsonObject result;
    project::INotationProjectPtr project = projectSession()->project();
    if (!project) {
        result.insert("open", false);
        return result;
    }

    result.insert("open", true);
    result.insert("path", project->path().toQString());
    result.insert("title", project->displayName());
    result.insert("modified", project->isNeedSave());

    int parts = 0;
    if (notation::IMasterNotationPtr master = projectSession()->masterNotation()) {
        if (notation::INotationPartsPtr partsPtr = master->parts()) {
            parts = static_cast<int>(partsPtr->partList().size());
        }
    }
    result.insert("parts", parts);
    return result;
}

void ControlMethods::projectInfo(const Done& done) const
{
    done(okOutcome(projectInfoObject()));
}

void ControlMethods::projectSave(const QJsonObject& params, const Done& done)
{
    const QString path = params.value("path").toString();
    if (!path.isEmpty() && !isAbsolutePath(path)) {
        done(errorOutcome("path must be an absolute path"));
        return;
    }

    //! NOTE Same scenario as the File > Save and Save As menus, without the dialogs. A project
    //! that was never saved still needs a path (give one), or the save fails.
    muse::async::Promise<muse::Ret> promise = path.isEmpty()
                                              ? saveProjectScenario()->saveProject(project::SaveMode::Save)
                                              : saveProjectScenario()->saveProject(muse::io::path_t(path));
    promise.onResolve(this, [done, path](const muse::Ret& ret) {
        done(retOutcome(ret, QJsonObject { { "path", path } }, "save"));
    });
}

void ControlMethods::projectExport(const QJsonObject& params, const Done& done)
{
    const QString path = params.value("path").toString();
    if (!isAbsolutePath(path)) {
        done(errorOutcome("path must be an absolute path"));
        return;
    }
    if (QFileInfo(path).suffix().isEmpty()) {
        done(errorOutcome("the export path needs a file extension (pdf, png, svg, musicxml, mid, mp3, ...)"));
        return;
    }

    notation::IMasterNotationPtr master = projectSession()->masterNotation();
    if (!master) {
        done(errorOutcome("no score is open"));
        return;
    }

    //! NOTE The writer is chosen by the extension, as in the Export dialog; no dialog is shown.
    //! The scenario asserts that the writer supports the unit type it is given. The default (one file
    //! for the score) is used when the writer supports it; image writers only write one file per page,
    //! so for them the writer's first unit type is used.
    const std::string suffix = muse::io::suffix(muse::io::path_t(path));
    project::INotationWriterPtr writer = writersRegister()->writer(suffix);
    if (!writer) {
        done(errorOutcome("no exporter for the ." + QString::fromStdString(suffix) + " format"));
        return;
    }

    project::INotationWriter::UnitType unitType = project::INotationWriter::UnitType::PER_PART;
    if (!writer->supportsUnitType(unitType)) {
        const std::vector<project::INotationWriter::UnitType> supported = writer->supportedUnitTypes();
        if (supported.empty()) {
            done(errorOutcome("the ." + QString::fromStdString(suffix) + " format cannot be exported"));
            return;
        }
        unitType = supported.front();
    }

    notation::INotationPtrList notations { master->notation() };
    muse::async::Promise<muse::Ret> promise = exportProjectScenario()->exportScores(notations, muse::io::path_t(path), unitType);
    promise.onResolve(this, [done, path](const muse::Ret& ret) {
        done(retOutcome(ret, QJsonObject { { "path", path } }, "export"));
    });
}

void ControlMethods::windowScreenshot(const QJsonObject& params, const Done& done)
{
    const QString path = params.value("path").toString();
    if (!path.isEmpty() && !isAbsolutePath(path)) {
        done(errorOutcome("path must be an absolute path"));
        return;
    }

    QQuickWindow* window = mainWindow() ? qobject_cast<QQuickWindow*>(mainWindow()->qWindow()) : nullptr;
    if (!window) {
        done(errorOutcome("the main window is not a Qt Quick window"));
        return;
    }

    const QImage image = window->grabWindow();
    if (image.isNull()) {
        done(errorOutcome("the main window has no frame to grab (is it visible?)"));
        return;
    }

    if (!path.isEmpty()) {
        if (!image.save(path, "PNG")) {
            done(errorOutcome("cannot write the PNG to " + path));
            return;
        }
        done(okOutcome(QJsonObject { { "path", path } }));
        return;
    }

    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) {
        done(errorOutcome("cannot encode the window as PNG"));
        return;
    }
    done(okOutcome(QJsonObject { { "png_base64", QString::fromLatin1(png.toBase64()) } }));
}

void ControlMethods::appQuit(const Done& done)
{
    done(okOutcome(QJsonObject { { "quitting", true } }));

    //! NOTE The reply is written first; the quit runs on the next event loop turn, as the
    //! File > Quit menu does (it may still ask about unsaved changes).
    QTimer::singleShot(50, [this]() {
        commandDispatcher()->dispatch(appshell::APP_QUIT_COMMAND, { { "all_instances", muse::Val(false) } });
    });
}
