// SPDX-FileCopyrightText: 2026 Rachel Powers <508861+Ryex@users.noreply.github.com>
//
// SPDX-License-Identifier: GPL-3.0-only

/*
 *  Prism Launcher - Minecraft Launcher
 *  Copyright (C) 2026 Rachel Powers <508861+Ryex@users.noreply.github.com>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "cli/InstanceCommands.h"

#include "cli/CommandUtils.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QUrl>

#include "Application.h"
#include "BaseInstance.h"
#include "FileSystem.h"
#include "InstanceCopyPrefs.h"
#include "InstanceCopyTask.h"
#include "InstanceImportTask.h"
#include "InstanceList.h"
#include "InstanceTask.h"
#include "cli/InstanceSupport.h"
#include "cli/TaskRunner.h"
#include "icons/IconList.h"
#include "icons/IconUtils.h"
#include "meta/Index.h"
#include "meta/Version.h"
#include "meta/VersionList.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/MinecraftLoadAndCheck.h"
#include "minecraft/PackProfile.h"
#include "net/HttpMetaCache.h"
#include "minecraft/VanillaInstanceCreationTask.h"
#include "net/Mode.h"
#include "tasks/SequentialTask.h"

namespace Cli {
namespace {

/// Upper bound for the download of the files of an instance.
constexpr int g_DownloadTimeoutMs = 900000;

/**
 * The icon of an instance - it is either an icon key or the path of an image
 * file.
 *
 * A relative path is resolved against the working directory of the client -
 * the launcher runs in the data path. A path that does not point at a file is
 * an icon key, so it is used as it is.
 */
QString resolveIconPath(const QString& icon)
{
    const auto resolved = resolveClientPath(icon);
    const QFileInfo info(resolved);
    if (info.exists() && info.isFile()) {
        return resolved;
    }
    return icon;
}

/**
 * The icon key of a new instance. A path of an image file is installed into
 * the icon directory of the launcher, everything else is used as it is.
 */
QString resolveIconKey(CommandContext& ctx, const QString& icon, QString* installedFrom)
{
    auto* icons = ctx.app.icons();
    if (!icons) {
        return icon;
    }

    QFileInfo info(icon);
    if (!info.exists() || !info.isFile()) {
        return icon;
    }
    if (!IconUtils::isIconSuffix(info.suffix())) {
        return icon;
    }

    const auto key = info.completeBaseName();
    const auto target = key + "." + info.suffix();
    const auto targetPath = FS::PathCombine(icons->getDirectory(), target);
    if (isSameFile(info.absoluteFilePath(), targetPath)) {
        // The file is the icon of the launcher already - it is used as it is.
        // Installing it again would copy it onto itself and the old icon
        // would be removed before the copy - the source would be gone.
        if (installedFrom) {
            *installedFrom = targetPath;
        }
        return key;
    }
    // `QFile::copy` refuses to overwrite, so the old icon is removed first.
    QFile::remove(targetPath);
    icons->installIcon(icon, target);
    if (installedFrom) {
        *installedFrom = targetPath;
    }
    return key;
}

/**
 * Check that the files of an instance are there.
 *
 * The tasks of the launcher can finish without doing anything when the
 * metadata of the components could not be loaded, so the result is checked
 * here: the components of the instance have to be resolved and the jar of
 * the Minecraft version has to be downloaded.
 */
ExitCode verifyInstanceFiles(CommandContext& ctx, MinecraftInstance* instance, const QJsonObject& details = {})
{
    auto* profile = instance->getPackProfile();
    if (!profile) {
        return outputError(QStringLiteral("verification_failed"), QStringLiteral("The instance has no component profile"),
                           ExitCode::Conflict, details);
    }

    const auto mcVersion = profile->getComponentVersion(QStringLiteral("net.minecraft"));
    if (mcVersion.isEmpty()) {
        return outputError(QStringLiteral("verification_failed"), QStringLiteral("The components of the instance could not be resolved"),
                           ExitCode::Conflict, details);
    }

    auto launch = profile->getProfile();
    if (!launch || launch->getMinecraftVersion().isEmpty()) {
        return outputError(QStringLiteral("verification_failed"), QStringLiteral("The launch profile of the instance could not be built"),
                           ExitCode::Conflict, details);
    }

    // The jar of the Minecraft version is downloaded into the shared library
    // directory of the launcher, so the path of the file is the one of the
    // cache of the launcher.
    auto mainJar = launch->getMainJar();
    if (mainJar) {
        const auto storage = mainJar->rawName().toPath(mainJar->filename(instance->runtimeContext()));
        auto* cache = ctx.app.metacache();
        if (!cache) {
            return outputError(QStringLiteral("verification_failed"),
                               QStringLiteral("The launcher has no cache for the files of the libraries"), ExitCode::Conflict, details);
        }
        const auto entry = cache->resolveEntry(QStringLiteral("libraries"), storage);
        if (!entry || !QFileInfo::exists(entry->getFullPath())) {
            return outputError(QStringLiteral("verification_failed"),
                               QStringLiteral("The files of the Minecraft version '%1' were not downloaded").arg(mcVersion),
                               ExitCode::Conflict, details);
        }
    }

    return ExitCode::OK;
}

/**
 * Download the files of an instance and check that the instance loads.
 */
ExitCode downloadInstanceFiles(CommandContext& ctx, MinecraftInstance* instance, ExitCode failureCode, const QJsonObject& details = {})
{
    auto task = makeShared<SequentialTask>(QStringLiteral("Download the files of the instance"));
    task->addTask(makeShared<MinecraftLoadAndCheck>(instance, Net::Mode::Online));
    for (const auto& updateTask : instance->createUpdateTask()) {
        task->addTask(updateTask);
    }

    if (auto result = runUnattendedTask(task, g_DownloadTimeoutMs); !result) {
        const auto failure = taskFailure("download_failed", result.error(), failureCode);
        QJsonObject out = details;
        out.insert(QStringLiteral("reason"), result.error().message);
        return outputError(failure.code,
                           QStringLiteral("The files of the instance could not be downloaded: %1").arg(result.error().message),
                           failure.exitCode, out);
    }
    // The download of the creation task of the launcher cannot report its
    // failures, so the result is verified here: the components of the
    // instance have to be resolved and the files of the instance have to be
    // there.
    if (auto code = verifyInstanceFiles(ctx, instance, details); code != ExitCode::OK) {
        return code;
    }
    return ExitCode::OK;
}

/**
 * The instance that a creation task committed. The id of a new instance is
 * the (sanitized) name of the instance, so it can be computed upfront.
 */
QString expectedInstanceId(CommandContext& ctx, const QString& name)
{
    return FS::DirNameFromString(name, ctx.app.instances()->instanceDirs());
}

}  // namespace

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceList& cmd)
{
    auto* instances = ctx.app.instances();
    if (!instances) {
        return outputError(QStringLiteral("no_instances"), QStringLiteral("The launcher has no instance list"), ExitCode::Generic);
    }

    QJsonArray list;
    for (int i = 0; i < instances->count(); ++i) {
        auto* instance = instances->at(i);
        if (cmd.group.has_value() && instances->getInstanceGroup(instance->id()) != cmd.group.value()) {
            continue;
        }
        loadProfile(instance);
        list.append(instanceToJson(instance, instances));
    }

    QJsonObject out;
    out.insert(QStringLiteral("total"), static_cast<int>(list.size()));
    out.insert(QStringLiteral("instances"), list);
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceInfo& cmd)
{
    MinecraftInstance* instance = nullptr;
    if (auto code = resolveInstance(ctx.app, cmd.id, instance); code != ExitCode::OK) {
        return code;
    }
    auto* instances = ctx.app.instances();

    loadProfile(instance);

    auto object = instanceToJson(instance, instances);
    object.insert(QStringLiteral("game_root"), instance->gameRoot());
    object.insert(QStringLiteral("instance_root"), instance->instanceRoot());
    object.insert(QStringLiteral("mods_root"), instance->modsRoot());
    object.insert(QStringLiteral("uuid"), instance->uuid());
    object.insert(QStringLiteral("instance_type"), instance->instanceType());

    QJsonArray components;
    if (auto* profile = instance->getPackProfile(); profile) {
        for (int i = 0; i < profile->rowCount(); ++i) {
            auto component = profile->getComponent(static_cast<size_t>(i));
            if (!component) {
                continue;
            }
            QJsonObject entry;
            entry.insert(QStringLiteral("uid"), component->getID());
            entry.insert(QStringLiteral("name"), component->getName());
            entry.insert(QStringLiteral("version"), componentVersion(component));
            entry.insert(QStringLiteral("enabled"), component->isEnabled());
            components.append(entry);
        }
    }
    object.insert(QStringLiteral("components"), components);

    QJsonObject out;
    out.insert(QStringLiteral("instance"), object);
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceCreate& cmd)
{
    auto* instances = ctx.app.instances();
    if (!instances) {
        return outputError(QStringLiteral("no_instances"), QStringLiteral("The launcher has no instance list"), ExitCode::Generic);
    }

    // The icon of a new instance is either an icon key or the path of an
    // image file that is installed into the icon directory. A relative path
    // is resolved against the working directory of the client.
    QString installedIcon;
    const auto iconKey = cmd.icon.has_value() ? resolveIconKey(ctx, resolveIconPath(cmd.icon.value()), &installedIcon) : QString();

    if (cmd.from.has_value()) {
        // ---- import an instance from a URL or a file ----
        // The source is normalized exactly like the URIs of the launcher
        // (`Application::normalizeImportUrl`): an existing file becomes a
        // local file URL - a relative one resolved against the working
        // directory of the client - while a URL reaches the import task
        // unchanged.
        const auto source = resolveClientPath(cmd.from.value());
        const auto url = Application::normalizeImportUrl(cmd.from.value());
        if (!url.isValid()) {
            return outputError(QStringLiteral("invalid_source"),
                               QStringLiteral("'%1' is not a valid URL or file").arg(source),
                               ExitCode::Usage);
        }

        auto* task = new InstanceImportTask(url, /*trustedSource=*/true, /*parent=*/nullptr);
        task->setName(cmd.name);
        task->setGroup(cmd.group.value_or(QString()));
        task->setIcon(iconKey.isEmpty() ? QStringLiteral("default") : iconKey);
        task->setTargetDir(instances->primaryDir());
        // A headless run cannot answer the question whether an existing
        // instance should be updated, so the question is never asked.
        task->setConfirmUpdate(false);
        // A headless run has nobody to answer the dialogs of the launcher -
        // the defaults are taken and the warnings are written to the
        // standard error.
        task->setInteractive(false);
        // Download game files through the same typed path for every import type.
        task->setDownloadDuringCreation(false);

        shared_qobject_ptr<Task> wrapped(instances->wrapInstanceTask(task));
        const auto result = runUnattendedTask(wrapped, g_DownloadTimeoutMs);
        const QJsonObject decisions{ { "warnings", QJsonArray::fromStringList(wrapped->warnings()) } };
        if (!result) {
            const auto failure = taskFailure("create_failed", result.error(), ExitCode::Conflict);
            return outputError(failure.code, QStringLiteral("The instance could not be imported: %1").arg(result.error().message),
                               failure.exitCode, decisions);
        }

        instances->loadList();
        // The id of the instance is decided when it is committed - a folder
        // with the same name may exist already - so it is not predicted.
        const auto committedId = instances->committedInstanceId();
        auto* instance = committedId.isEmpty() ? nullptr : instances->getInstanceById(committedId);
        if (!instance) {
            return outputError(QStringLiteral("create_failed"),
                               QStringLiteral("The instance was imported, but it could not be found afterwards"), ExitCode::Generic,
                               decisions);
        }

        if (cmd.download) {
            if (auto code = downloadInstanceFiles(ctx, instance, ExitCode::Conflict, decisions); code != ExitCode::OK) {
                return code;
            }
        }
        QJsonObject out;
        out.insert(QStringLiteral("id"), instance->id());
        out.insert(QStringLiteral("name"), instance->name());
        out.insert(QStringLiteral("path"), instance->instanceRoot());
        out.insert(QStringLiteral("imported_from"), source);
        out.insert("warnings", decisions.value("warnings"));
        if (!installedIcon.isEmpty()) {
            out.insert(QStringLiteral("icon_file"), installedIcon);
        }
        outputJson(QJsonDocument(out));
        return ExitCode::OK;
    }

    // ---- create a vanilla instance ----
    auto loaded = fetchVersionList(ctx, "net.minecraft");
    if (!loaded) {
        const bool unavailable = loaded.error().code == Task::FailureCode::InvalidTask;
        const auto failure =
            taskFailure(unavailable ? "no_versions" : "network_error", loaded.error(), unavailable ? ExitCode::Generic : ExitCode::Network);
        return outputError(failure.code, QStringLiteral("The versions of Minecraft could not be loaded"), failure.exitCode);
    }
    auto* mcList = *loaded;
    if (!mcList->hasVersion(cmd.mcVersion)) {
        return outputError(QStringLiteral("version_not_found"),
                           QStringLiteral("There is no Minecraft version '%1'").arg(cmd.mcVersion),
                           ExitCode::NotFound);
    }

    auto minecraftTask = ctx.app.metadataIndex()->loadVersion("net.minecraft", cmd.mcVersion);
    if (auto result = runUnattendedTask(minecraftTask, g_DownloadTimeoutMs); !result) {
        const auto failure = taskFailure("version_not_found", result.error(), ExitCode::Network);
        return outputError(failure.code, result.error().message, failure.exitCode);
    }
    auto mcVersion = ctx.app.metadataIndex()->get("net.minecraft", cmd.mcVersion);
    if (!mcVersion) {
        return outputError(QStringLiteral("version_not_found"),
                           QStringLiteral("The metadata of the Minecraft version '%1' could not be loaded").arg(cmd.mcVersion),
                           ExitCode::Network);
    }

    QString loaderUid;
    BaseVersion::Ptr loaderVersion;
    if (cmd.loader.has_value() && cmd.loader.value().compare(QStringLiteral("none"), Qt::CaseInsensitive) != 0) {
        const auto name = cmd.loader.value().toLower();
        loaderUid = loaderUids().value(name);
        if (loaderUid.isEmpty()) {
            return outputError(QStringLiteral("invalid_loader"),
                               QStringLiteral("'%1' is not a known mod loader").arg(cmd.loader.value()),
                               ExitCode::Usage);
        }

        const auto wanted = cmd.loaderVersion.value_or(QStringLiteral("latest"));
        auto resolved = fetchLoaderVersion(ctx, loaderUid, wanted, cmd.mcVersion);
        if (!resolved) {
            const bool missing =
                resolved.error().code == Task::FailureCode::NotFound || resolved.error().code == Task::FailureCode::InvalidTask;
            const auto failure = taskFailure(missing ? "version_not_found" : "network_error", resolved.error(),
                                             missing ? ExitCode::NotFound : ExitCode::Network);
            return outputError(failure.code, resolved.error().message, failure.exitCode);
        }
        auto loaderTask = ctx.app.metadataIndex()->loadVersion(loaderUid, resolved.value());
        if (auto result = runUnattendedTask(loaderTask, g_DownloadTimeoutMs); !result) {
            const auto failure = taskFailure("version_not_found", result.error(), ExitCode::Network);
            return outputError(failure.code, result.error().message, failure.exitCode);
        }
        loaderVersion = ctx.app.metadataIndex()->get(loaderUid, resolved.value());
        if (!loaderVersion) {
            return outputError(QStringLiteral("version_not_found"),
                               QStringLiteral("The metadata of the mod loader version '%1' could not be loaded").arg(resolved.value()),
                               ExitCode::Network);
        }
    }

    // Keep game-file downloads on the same typed path as imported instances.
    auto* task = loaderUid.isEmpty() ? new VanillaCreationTask(mcVersion) : new VanillaCreationTask(mcVersion, loaderUid, loaderVersion);
    task->setDownloadDuringCreation(false);
    task->setName(cmd.name);
    task->setGroup(cmd.group.value_or(QString()));
    task->setIcon(iconKey.isEmpty() ? QStringLiteral("default") : iconKey);
    task->setTargetDir(instances->primaryDir());

    shared_qobject_ptr<Task> wrapped(instances->wrapInstanceTask(task));
    auto result = runUnattendedTask(wrapped, g_DownloadTimeoutMs);

    if (!result) {
        const auto failure = taskFailure("create_failed", result.error(), ExitCode::Conflict);
        return outputError(failure.code, QStringLiteral("The instance could not be created: %1").arg(result.error().message),
                           failure.exitCode);
    }

    instances->loadList();
    // The id of the instance is decided when it is committed - a folder with
    // the same name may exist already - so it is not predicted.
    const auto committedId = instances->committedInstanceId();
    auto* instance = committedId.isEmpty() ? nullptr : instances->getInstanceById(committedId);
    if (!instance) {
        return outputError(QStringLiteral("create_failed"),
                           QStringLiteral("The instance was created, but it could not be found afterwards"),
                           ExitCode::Generic);
    }

    if (cmd.download) {
        if (auto code = downloadInstanceFiles(ctx, instance, ExitCode::Conflict); code != ExitCode::OK) {
            return code;
        }
    }

    QJsonObject out;
    out.insert(QStringLiteral("id"), instance->id());
    out.insert(QStringLiteral("name"), instance->name());
    out.insert(QStringLiteral("path"), instance->instanceRoot());
    out.insert(QStringLiteral("mc_version"), cmd.mcVersion);
    if (!loaderUid.isEmpty()) {
        out.insert(QStringLiteral("loader"), cmd.loader.value());
        out.insert(QStringLiteral("loader_version"), loaderVersion->descriptor());
    }
    out.insert(QStringLiteral("downloaded"), cmd.download);
    if (!installedIcon.isEmpty()) {
        out.insert(QStringLiteral("icon_file"), installedIcon);
    }
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceDuplicate& cmd)
{
    MinecraftInstance* instance = nullptr;
    if (auto code = resolveInstance(ctx.app, cmd.id, instance); code != ExitCode::OK) {
        return code;
    }
    if (auto code = checkInstanceRunning(instance, cmd.id, QStringLiteral("duplicate the instance")); code != ExitCode::OK) {
        return code;
    }

    auto* instances = ctx.app.instances();

    InstanceCopyPrefs prefs;
    if (cmd.copyMode == QStringLiteral("links")) {
        prefs.enableUseSymLinks(true);
        prefs.enableLinkRecursively(true);
    } else if (cmd.copyMode == QStringLiteral("hardlinks")) {
        prefs.enableUseSymLinks(true);
        prefs.enableLinkRecursively(true);
        prefs.enableUseHardLinks(true);
    } else if (cmd.copyMode == QStringLiteral("clone")) {
        prefs.enableUseClone(true);
    }
    if (cmd.noSaves) {
        prefs.enableCopySaves(false);
    }
    if (cmd.noMods) {
        prefs.enableCopyMods(false);
    }
    if (cmd.noResourcePacks) {
        prefs.enableCopyResourcePacks(false);
    }
    if (cmd.noShaderPacks) {
        prefs.enableCopyShaderPacks(false);
    }
    if (cmd.noOptions) {
        prefs.enableCopyGameOptions(false);
    }

    const auto name = cmd.name.value_or(instance->name() + QStringLiteral(" (copy)"));

    auto* task = new InstanceCopyTask(instance, prefs);
    task->setName(name);
    task->setGroup(instances->getInstanceGroup(cmd.id));
    task->setIcon(instance->iconKey());
    task->setTargetDir(instances->primaryDir());

    const auto expectedId = expectedInstanceId(ctx, name);
    shared_qobject_ptr<Task> wrapped(instances->wrapInstanceTask(task));
    if (auto result = runUnattendedTask(wrapped, g_DownloadTimeoutMs); !result) {
        const auto failure = taskFailure("duplicate_failed", result.error(), ExitCode::Conflict);
        return outputError(failure.code, QStringLiteral("The instance could not be duplicated: %1").arg(result.error().message),
                           failure.exitCode);
    }

    instances->loadList();
    auto* copy = instances->getInstanceById(expectedId);
    if (!copy) {
        return outputError(QStringLiteral("duplicate_failed"),
                           QStringLiteral("The copy was created, but it could not be found afterwards"),
                           ExitCode::Generic);
    }

    if (cmd.noConfigs) {
        // The copy preferences of the launcher have no switch for the
        // configs, so the folder is removed from the copy afterwards.
        FS::deletePath(FS::PathCombine(copy->gameRoot(), QStringLiteral("config")));
    }

    QJsonObject out;
    out.insert(QStringLiteral("id"), copy->id());
    out.insert(QStringLiteral("name"), copy->name());
    out.insert(QStringLiteral("path"), copy->instanceRoot());
    out.insert(QStringLiteral("source"), cmd.id);
    out.insert(QStringLiteral("copy_mode"), cmd.copyMode);
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceRename& cmd)
{
    MinecraftInstance* instance = nullptr;
    if (auto code = resolveInstance(ctx.app, cmd.id, instance); code != ExitCode::OK) {
        return code;
    }
    if (auto code = checkInstanceRunning(instance, cmd.id, QStringLiteral("rename the instance")); code != ExitCode::OK) {
        return code;
    }

    auto* instances = ctx.app.instances();
    const auto oldId = instance->id();
    const auto oldName = instance->name();

    if (!instance->getLinkedInstances().isEmpty()) {
        // The GUI asks the user whether the linked instances should be
        // renamed too - a headless run cannot ask, so the rename is refused.
        return outputError(QStringLiteral("linked_instances"),
                           QStringLiteral("The instance '%1' has linked instances, refusing to rename it").arg(cmd.id),
                           ExitCode::Conflict);
    }

    instance->setName(cmd.newName);

    auto newId = oldId;
    if (cmd.renameFolder) {
        const auto newDirName = FS::DirNameFromString(cmd.newName, instances->instanceDirs());
        const auto newRoot = FS::PathCombine(QFileInfo(instance->instanceRoot()).dir().absolutePath(), newDirName);
        if (newRoot != instance->instanceRoot()) {
            if (QDir(newRoot).exists()) {
                return outputError(QStringLiteral("instance_exists"),
                                   QStringLiteral("The folder '%1' already exists").arg(newDirName),
                                   ExitCode::Conflict);
            }
            if (!instance->syncInstanceDirName(newRoot)) {
                return outputError(QStringLiteral("rename_failed"),
                                   QStringLiteral("The folder of the instance could not be renamed to '%1'").arg(newDirName),
                                   ExitCode::Conflict);
            }
            newId = QFileInfo(newRoot).fileName();

            // The group of the instance belongs to its id, so it has to
            // follow the instance to its new folder.
            const auto group = instances->getInstanceGroup(oldId);
            if (!group.isEmpty() && oldId != newId) {
                instances->setInstanceGroup(oldId, GroupId());
                instances->loadList();
                instances->setInstanceGroup(newId, group);
            }
        }
    }

    instances->loadList();

    QJsonObject out;
    out.insert(QStringLiteral("old_id"), oldId);
    out.insert(QStringLiteral("new_id"), newId);
    out.insert(QStringLiteral("old_name"), oldName);
    out.insert(QStringLiteral("name"), cmd.newName);
    out.insert(QStringLiteral("folder_renamed"), newId != oldId);
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceDelete& cmd)
{
    MinecraftInstance* instance = nullptr;
    if (auto code = resolveInstance(ctx.app, cmd.id, instance); code != ExitCode::OK) {
        return code;
    }
    if (auto code = checkInstanceRunning(instance, cmd.id, QStringLiteral("delete the instance")); code != ExitCode::OK) {
        return code;
    }

    auto* instances = ctx.app.instances();
    const auto path = instance->instanceRoot();

    // The instance is moved to the trash by default. The trash is not
    // available everywhere (a headless machine has no desktop), so the
    // command fails when the trash cannot be used - it never falls back to
    // the permanent deletion on its own, that is what `--purge` is for.
    bool trashed = false;
    if (cmd.purge) {
        instances->deleteInstance(cmd.id);
        // The deletion of the launcher only logs its failures, so the folder
        // is checked here - the command must not report a success that did
        // not happen.
        if (QFileInfo::exists(path)) {
            instances->loadList();
            return outputError(QStringLiteral("delete_failed"),
                               QStringLiteral("The instance '%1' could not be deleted").arg(cmd.id),
                               ExitCode::Generic);
        }
    } else {
        trashed = instances->trashInstance(cmd.id);
        if (!trashed) {
            return outputError(QStringLiteral("trash_failed"),
                               QStringLiteral("The instance '%1' could not be moved to the trash - use --purge to delete it permanently")
                                   .arg(cmd.id),
                               ExitCode::Ambiguous);
        }
    }

    instances->loadList();

    QJsonObject out;
    out.insert(QStringLiteral("id"), cmd.id);
    out.insert(QStringLiteral("path"), path);
    out.insert(QStringLiteral("method"), trashed ? QStringLiteral("trash") : QStringLiteral("delete"));
    out.insert(QStringLiteral("purged"), cmd.purge);
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

ExitCode runInstanceCommand(CommandContext& ctx, const Cmd::InstanceIconSet& cmd)
{
    MinecraftInstance* instance = nullptr;
    if (auto code = resolveInstance(ctx.app, cmd.id, instance); code != ExitCode::OK) {
        return code;
    }
    if (auto code = checkInstanceRunning(instance, cmd.id, QStringLiteral("change the icon of the instance")); code != ExitCode::OK) {
        return code;
    }

    auto* icons = ctx.app.icons();
    if (!icons) {
        return outputError(QStringLiteral("no_icons"), QStringLiteral("The launcher has no icon list"), ExitCode::Generic);
    }

    QString installedIcon;
    const auto key = resolveIconKey(ctx, resolveIconPath(cmd.icon), &installedIcon);
    if (installedIcon.isEmpty()) {
        // The icon is not a file, so it has to be an existing icon key.
        if (!icons->icon(key)) {
            return outputError(QStringLiteral("icon_not_found"),
                               QStringLiteral("There is no icon with the key '%1'").arg(cmd.icon),
                               ExitCode::NotFound);
        }
    }

    instance->setIconKey(key);

    QJsonObject out;
    out.insert(QStringLiteral("id"), cmd.id);
    out.insert(QStringLiteral("icon_key"), key);
    if (!installedIcon.isEmpty()) {
        out.insert(QStringLiteral("icon_file"), installedIcon);
    }
    outputJson(QJsonDocument(out));
    return ExitCode::OK;
}

}  // namespace Cli
