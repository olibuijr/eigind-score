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
#include <QElapsedTimer>
#include <QJsonArray>
#include <QCoreApplication>
#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>
#include <QWindow>

#include <QFile>

#include "appshell/appshellcommands.h"
#include "async/async.h"
#include "async/notifylist.h"
#include "engraving/dom/score.h"
#include "engraving/types/constants.h"
#include "global/io/fileinfo.h"
#include "global/io/path.h"
#include "notation/imasternotation.h"
#include "notation/inotation.h"
#include "notation/inotationelements.h"
#include "notation/inotationparts.h"
#include "project/inotationproject.h"
#include "project/projectcommands.h"
#include "project/types/migrationtypes.h"
#include "playback/iplaybackcontroller.h"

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

//! NOTE The audio export polls the audio engine this often, for at most kAudioWaitTimeoutMs.
constexpr int kAudioPollIntervalMs = 200;
constexpr int kAudioWaitTimeoutMs = 15 * 1000;
const char* const kNoAudioEngineError = "audio export needs a working audio output device (the audio engine did not start)";

//! NOTE The suffixes of the audio writers (registered by the audio export module, see importexport/audioexport).
bool isAudioSuffix(const std::string& suffix)
{
    return suffix == "mp3" || suffix == "wav" || suffix == "ogg" || suffix == "flac";
}

//! NOTE After the upstream quit has been dispatched, the app exits within this time even if a dialog holds it.
constexpr int kQuitFallbackMs = 3000;

//! NOTE Upstream asks a person about an existing file, or about a write error, in a dialog that the call
//! would wait for. The checks below answer those cases before anything is written.

//! The folder of a file must exist and be writable; a write that cannot start asks for a retry.
QString unwritableFolderError(const QString& file)
{
    const QFileInfo dir(QFileInfo(file).absolutePath());
    if (!dir.isDir() || !dir.isWritable() || !dir.isExecutable()) {
        return "cannot write to " + dir.absoluteFilePath();
    }
    return {};
}

//! The existing <base>-<N>.<ext> files in the folder of path, N being one or more decimal digits, sorted by
//! N. The page count is not used: MuseScore lays pages out lazily, so it is not known before the export.
//! A folder with such a name is listed too, so that the caller reports it.
QStringList pageFilesOf(const QString& path)
{
    const QFileInfo target(path);
    const QString base = target.completeBaseName();
    const QString suffix = target.suffix();
    const QRegularExpression pattern("^" + QRegularExpression::escape(base) + "-([0-9]+)\\."
                                     + QRegularExpression::escape(suffix) + "$");
    const QDir dir(target.absolutePath());

    struct PageFile {
        QString number;
        QString file;
    };
    QList<PageFile> pages;
    for (const QString& name : dir.entryList({ base + "-*." + suffix }, QDir::Files | QDir::Dirs)) {
        const QRegularExpressionMatch match = pattern.match(name);
        if (match.hasMatch()) {
            pages << PageFile { match.captured(1), dir.filePath(name) };
        }
    }

    QCollator collator;
    collator.setNumericMode(true);
    std::sort(pages.begin(), pages.end(), [&collator](const PageFile& a, const PageFile& b) {
        return collator.compare(a.number, b.number) < 0;
    });

    QStringList files;
    for (const PageFile& page : pages) {
        files << page.file;
    }
    return files;
}

//! The files an export to path replaces: path itself and, for a per-page (image) export, its page files.
QStringList exportTargets(const QString& path, bool perPage)
{
    QStringList files { path };
    if (perPage) {
        files << pageFilesOf(path);
    }
    return files;
}

//! The files an export to path has written: path when it exists (a one-page image, or a PDF and the like),
//! then the page files when the export is per page.
QStringList writtenExportFiles(const QString& path, bool perPage)
{
    QStringList files;
    if (QFileInfo(path).exists()) {
        files << path;
    }
    if (perPage) {
        files << pageFilesOf(path);
    }
    return files;
}

//! Checks the file a save writes to. With overwrite, an existing file is removed here, since the save
//! would otherwise ask whether to replace it. Returns the error, or an empty string when the save can go on.
QString prepareSaveTarget(const QString& path, bool overwrite)
{
    const QFileInfo target(path);
    if (target.isDir()) {
        return "cannot write to " + path + ": it is a folder";
    }
    if (target.exists() && !overwrite) {
        return "file exists (pass overwrite: true)";
    }

    const QString folderError = unwritableFolderError(path);
    if (!folderError.isEmpty()) {
        return folderError;
    }

    if (target.exists() && !QFile::remove(path)) {
        return "cannot replace " + path;
    }
    return {};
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
    m_openTimeout.setSingleShot(true);
    m_openTimeout.setInterval(kProjectOpenTimeoutMs);
    m_audioWaitTimer.setInterval(kAudioPollIntervalMs);
    QObject::connect(&m_audioWaitTimer, &QTimer::timeout, [this]() {
        pollAudioEngine();
    });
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
        appQuit(params, done);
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
    saveProjectSilently(path, params.value("overwrite").toBool(false), done);
}

//! NOTE Same scenario as the File > Save and Save As menus, without the dialogs. Each case that would ask a
//! person (a project with problems, a project without a file, a cloud project saved in place, an existing
//! file) is answered here as an error instead.
void ControlMethods::saveProjectSilently(const QString& path, bool overwrite, const Done& done)
{
    project::INotationProjectPtr project = projectSession()->project();
    if (!project) {
        done(errorOutcome("no project is open"));
        return;
    }

    const muse::Ret canSave = project->canSave();
    if (!canSave) {
        done(retOutcome(canSave, QJsonValue::Null, "save"));
        return;
    }

    if (path.isEmpty()) {
        if (project->isNewlyCreated()) {
            done(errorOutcome("the project has never been saved: pass a path"));
            return;
        }
        if (project->isCloudProject()) {
            done(errorOutcome("the project is a cloud project, which project.save does not save in place: pass a path"));
            return;
        }
    } else {
        const QString error = prepareSaveTarget(path, overwrite);
        if (!error.isEmpty()) {
            done(errorOutcome(error));
            return;
        }
    }

    muse::async::Promise<muse::Ret> promise = path.isEmpty()
                                              ? saveProjectScenario()->saveProject(project::SaveMode::Save)
                                              : saveProjectScenario()->saveProject(muse::io::path_t(path));
    promise.onResolve(this, [done, path](const muse::Ret& ret) {
        done(retOutcome(ret, QJsonObject { { "path", path } }, "save"));
    });
}

//! NOTE Audio export waits for the audio engine: IStartAudioController::isAudioStarted() and then the score's
//! IPlaybackController::isPlaybackInited(), the two conditions AbstractAudioWriter waits for. The playback controller
//! lives in the context of the score (as the writer's does), so it is looked up there.
bool ControlMethods::audioEngineReady()
{
    if (!startAudioController()->isAudioStarted()) {
        return false;
    }
    notation::IMasterNotationPtr master = projectSession()->masterNotation();
    if (!master || !master->notation()) {
        return false;
    }
    muse::ContextInject<playback::IPlaybackController> playbackController = { master->notation()->iocContext() };
    return playbackController()->isPlaybackInited();
}

//! NOTE Polls the audio engine every kAudioPollIntervalMs (on the main thread, through m_audioWaitTimer) and
//! continues with onReady once it is ready, or answers done with the error after kAudioWaitTimeoutMs.
void ControlMethods::waitForAudioEngine(const std::function<void()>& onReady, const Done& done)
{
    PendingAudioWait wait;
    wait.clock.start();
    wait.onReady = onReady;
    wait.done = done;
    m_pendingAudioWait = wait;
    m_audioWaitTimer.start();
}

void ControlMethods::pollAudioEngine()
{
    if (!m_pendingAudioWait) {
        m_audioWaitTimer.stop();
        return;
    }

    if (audioEngineReady()) {
        const std::function<void()> onReady = m_pendingAudioWait->onReady;
        finishAudioWait();
        onReady();
        return;
    }

    if (m_pendingAudioWait->clock.hasExpired(kAudioWaitTimeoutMs)) {
        const Done done = m_pendingAudioWait->done;
        finishAudioWait();
        done(errorOutcome(kNoAudioEngineError));
    }
}

//! NOTE Clears the wait, whichever way it ends, so that no timer or callback is left behind.
void ControlMethods::finishAudioWait()
{
    m_audioWaitTimer.stop();
    m_pendingAudioWait.reset();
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

    const std::string suffix = muse::io::suffix(muse::io::path_t(path));

    //! NOTE Audio formats wait for the audio engine before anything is written. The check comes before the file
    //! checks below, so a refused or still waiting export touches no file.
    if (isAudioSuffix(suffix) && !audioEngineReady()) {
        if (m_pendingAudioWait) {
            done(errorOutcome("another audio export is already waiting for the audio engine"));
            return;
        }
        waitForAudioEngine([this, path, done]() { writeExport(path, done); }, done);
        return;
    }
    writeExport(path, done);
}

//! Runs the export once the audio engine is ready (for audio formats) or straight away (for the others).
void ControlMethods::writeExport(const QString& path, const Done& done)
{
    //! NOTE The score may have been closed while an audio export waited, so it is looked up again.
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

    //! NOTE The files are checked and the existing ones removed before the export, so that upstream
    //! asks nothing: it would ask to replace a file that exists, and to retry a failed write. A per-page
    //! export replaces every existing <base>-<N>.<ext> in the folder, whatever the page count.
    const bool perPage = unitType == project::INotationWriter::UnitType::PER_PAGE;
    const QStringList replaced = exportTargets(path, perPage);
    for (const QString& file : replaced) {
        if (QFileInfo(file).isDir()) {
            done(errorOutcome("cannot write to " + file + ": it is a folder"));
            return;
        }
        const QString folderError = unwritableFolderError(file);
        if (!folderError.isEmpty()) {
            done(errorOutcome(folderError));
            return;
        }
    }
    for (const QString& file : replaced) {
        if (QFileInfo(file).exists() && !QFile::remove(file)) {
            done(errorOutcome("cannot replace " + file));
            return;
        }
    }

    const notation::INotationPtr score = master->notation();
    notation::INotationPtrList notations { score };
    muse::async::Promise<muse::Ret> promise = exportProjectScenario()->exportScores(notations, muse::io::path_t(path), unitType);
    promise.onResolve(this, [done, path, perPage](const muse::Ret& ret) {
        QJsonArray files;
        if (ret) {
            for (const QString& file : writtenExportFiles(path, perPage)) {
                files.append(file);
            }
        }
        done(retOutcome(ret, QJsonObject { { "path", path }, { "files", files } }, "export"));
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

void ControlMethods::appQuit(const QJsonObject& params, const Done& done)
{
    //! NOTE The File > Quit flow asks about unsaved changes in a dialog, which a control call must not wait for.
    //! With save, the project is saved as project.save does, and a failed save keeps the app open. Without it,
    //! the changes are discarded: the project is marked as saved, so the quit asks nothing.
    const bool save = params.value("save").toBool(false);

    auto quitNow = [this, done]() {
        //! NOTE The reply is written first; the quit runs on the next event loop turn, as the
        //! File > Quit menu does.
        done(okOutcome(QJsonObject { { "quitting", true } }));
        QTimer::singleShot(50, [this]() {
            commandDispatcher()->dispatch(appshell::APP_QUIT_COMMAND, { { "all_instances", muse::Val(false) } });

            //! NOTE Upstream closes the project but does not exit while a dialog is open (the first-run "Getting
            //! started" one, for example), which left an empty window and a live process. If the app still runs
            //! after the dispatch, its visible modal windows and dialogs are closed and the event loops exit.
            //! The context is qApp, so the timer does nothing once the application is gone.
            QTimer::singleShot(kQuitFallbackMs, QCoreApplication::instance(), []() {
                if (QCoreApplication::closingDown()) {
                    return;
                }
                for (QWindow* window : QGuiApplication::topLevelWindows()) {
                    const bool isDialog = (window->type() & Qt::WindowType_Mask) == Qt::Dialog;
                    if (window->isVisible() && (window->modality() != Qt::NonModal || isDialog)) {
                        window->close();
                    }
                }
                QCoreApplication::exit(0);
            });
        });
    };

    project::INotationProjectPtr project = projectSession()->project();
    if (!project) {
        quitNow();
        return;
    }

    if (!save) {
        project->markAsSaved();
        quitNow();
        return;
    }

    saveProjectSilently(QString(), false, [quitNow, done](const Outcome& outcome) {
        if (outcome.ok) {
            quitNow();
        } else {
            done(outcome);
        }
    });
}
