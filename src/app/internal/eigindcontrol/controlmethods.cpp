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
#include "async/notifylist.h"
#include "notation/imasternotation.h"
#include "notation/inotation.h"
#include "notation/inotationparts.h"
#include "project/inotationproject.h"
#include "project/projectcommands.h"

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

ControlMethods::Outcome retOutcome(const muse::Ret& ret, const QJsonValue& result = QJsonValue::Null)
{
    if (ret) {
        return okOutcome(result);
    }
    return errorOutcome(QString::fromStdString(ret.text()));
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
        done(errorOutcome("unknown action: " + action));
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
            done(errorOutcome(QString::fromStdString(response.ret.text())));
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

    //! NOTE The same command the File > Open menu and the launcher's file arguments use
    auto promise = commandDispatcher()->dispatch(project::PROJECT_OPEN_COMMAND,
                                                 { { "url", muse::Val(QUrl::fromLocalFile(path).toString()) } });
    promise.onResolve(this, [done, path](const muse::rcommand::Response& response) {
        done(retOutcome(response.ret, QJsonObject { { "path", path } }));
    });
}

void ControlMethods::projectInfo(const Done& done) const
{
    project::INotationProjectPtr project = projectSession()->project();
    if (!project) {
        QJsonObject result;
        result.insert("open", false);
        done(okOutcome(result));
        return;
    }

    QJsonObject result;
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
    done(okOutcome(result));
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
        done(retOutcome(ret, QJsonObject { { "path", path } }));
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

    //! NOTE The writer is chosen by the extension, as in the Export dialog; no dialog is shown
    notation::INotationPtrList notations { master->notation() };
    muse::async::Promise<muse::Ret> promise = exportProjectScenario()->exportScores(notations, muse::io::path_t(path));
    promise.onResolve(this, [done, path](const muse::Ret& ret) {
        done(retOutcome(ret, QJsonObject { { "path", path } }));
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
