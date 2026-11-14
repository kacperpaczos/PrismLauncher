// SPDX-FileCopyrightText: 2026 Rachel Powers <508861+Ryex@users.noreply.github.com>
//
// SPDX-License-Identifier: GPL-3.0-only

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QTcpServer>
#include <QTcpSocket>

#include <algorithm>
#include <string>
#include <variant>
#include <vector>

#include <CLI/CLI.hpp>

#include "archive/ArchiveWriter.h"
#include "minecraft/ServersDat.h"
#include "cli/Parser.h"
#include "cli/Output.h"

namespace {

Cli::Args parseOk(std::vector<std::string> argv)
{
    // CLI11's `parse(std::vector<std::string>&)` takes the argument list without
    // the program name and reversed (it pops from the back).
    argv.erase(argv.begin());
    std::reverse(argv.begin(), argv.end());

    Cli::Args args{};
    CLI::App app{};
    Cli::Cli cli{};
    cli.attach(app, args);

    app.parse(argv);
    cli.modCli.flush(args);
    cli.instanceCli.flush(args);
    cli.settingsCli.flush(args);
    cli.versionCli.flush(args);
    cli.packCli.flush(args);
    cli.worldCli.flush(args);
    cli.serverCli.flush(args);
    cli.logCli.flush(args);
    cli.screenshotCli.flush(args);
    cli.notesCli.flush(args);
    cli.statusCli.flush(args);
    return args;
}

bool parseThrows(const std::vector<std::string>& argv)
{
    try {
        parseOk(argv);
    } catch (const CLI::ParseError&) {
        return true;
    }
    return false;
}

template <typename T>
const T& onlyCommand(const Cli::Args& args)
{
    return std::get<T>(args.commands.front());
}

/// The name of the CLI group of a pack kind.
const char* packGroupName(Cli::Cmd::PackGroup group)
{
    switch (group) {
        case Cli::Cmd::PackGroup::Resource:
            return "resource";
        case Cli::Cmd::PackGroup::Shader:
            return "shader";
        case Cli::Cmd::PackGroup::Texture:
            return "texture";
    }
    return "resource";
}

/// The pack kinds that the parser knows about.
const std::vector<Cli::Cmd::PackGroup>& testedPackGroups()
{
    static const std::vector<Cli::Cmd::PackGroup> groups{ Cli::Cmd::PackGroup::Resource,
                                                          Cli::Cmd::PackGroup::Shader,
                                                          Cli::Cmd::PackGroup::Texture };
    return groups;
}

/// Path to the launcher binary under test, so the exit-code/JSON contract can be
/// exercised end-to-end (parseArgs() exits the process).
QString launcherBinary()
{
#ifdef PRISM_TEST_LAUNCHER_BINARY
    return QString::fromUtf8(PRISM_TEST_LAUNCHER_BINARY);
#else
    return QCoreApplication::applicationDirPath() + QStringLiteral("/prismlauncher");
#endif
}

struct ProcessResult {
    int exitCode = -1;
    QByteArray out;
};

/**
 * Creates a data directory with a fixture instance in it.
 *
 * The settings of an instance are stored in `instance.cfg`, so a fixture
 * instance is enough to check the schema of the commands.
 */
bool makeFixtureInstance(QTemporaryDir& dir)
{
    const auto instanceDir = dir.filePath(QStringLiteral("instances/spike-test"));
    if (!QDir().mkpath(instanceDir + QStringLiteral("/minecraft"))) {
        return false;
    }

    QFile config(instanceDir + QStringLiteral("/instance.cfg"));
    if (!config.open(QIODevice::WriteOnly)) {
        return false;
    }
    config.write("[General]\nConfigVersion=1.3\nInstanceType=OneSix\nname=spike-test\niconKey=default\n"
                 "uuid=11111111-2222-3333-4444-555555555555\n");
    config.close();
    return true;
}

/// The `code` of the error of an error envelope.
QString errorCode(const QByteArray& out)
{
    const QJsonDocument doc = QJsonDocument::fromJson(out);
    if (!doc.isObject()) {
        return {};
    }
    return doc.object().value("error").toObject().value("code").toString();
}

ProcessResult runLauncher(const QStringList& args)
{
    QProcess proc;
    proc.start(launcherBinary(), args);
    if (!proc.waitForStarted(30000)) {
        return {};
    }
    if (!proc.waitForFinished(60000)) {
        proc.kill();
        proc.waitForFinished();
        return {};
    }
    return { proc.exitCode(), proc.readAllStandardOutput() };
}

}  // namespace

class CliParserTest : public QObject {
    Q_OBJECT

   private slots:
    void test_offlineTaskFailureByGroup_data()
    {
        QTest::addColumn<QString>("group");
        for (const auto* group : { "mod", "resource", "shader", "texture", "instance", "version", "server", "log", "screenshot" }) {
            QTest::newRow(group) << QString(group);
        }
    }

    void test_offlineTaskFailureByGroup()
    {
        QFETCH(QString, group);
        QTemporaryDir dir;
        QVERIFY(makeFixtureInstance(dir));
        QFile settings(dir.filePath("prismlauncher.cfg"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("[General]\nProxyType=HTTP\nProxyAddr=127.0.0.1\nProxyPort=1\nMetaURLOverride=http://127.0.0.1:1/\n");
        settings.close();
        QStringList arguments{ "-d", dir.path() };
        QString expectedError = "network_error";
        int expectedExit = int(Cli::ExitCode::Network);
        if (group == "mod" || group == "resource" || group == "shader" || group == "texture") {
            arguments << group << "search" << "offline-fixture";
        } else if (group == "version") {
            arguments << "version" << "list-available";
        } else if (group == "instance") {
            const auto source = dir.filePath("invalid.zip");
            QFile file(source);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("not an archive");
            file.close();
            arguments << "instance" << "create" << "--name" << "invalid" << "--from" << source << "--no-download";
            expectedError = "create_failed";
            expectedExit = int(Cli::ExitCode::Conflict);
        } else if (group == "server") {
            ServersDat servers(dir.filePath("instances/spike-test/minecraft/servers.dat"));
            servers.add(Server("closed loopback", "127.0.0.1:1"));
            QVERIFY(servers.save());
            arguments << "server" << "list" << "-i" << "spike-test" << "--ping";
            expectedError.clear();
            expectedExit = int(Cli::ExitCode::OK);
        } else if (group == "log") {
            QVERIFY(QDir().mkpath(dir.filePath("instances/spike-test/minecraft/logs")));
            QFile file(dir.filePath("instances/spike-test/minecraft/logs/latest.log"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("offline log upload fixture\n");
            file.close();
            arguments << "log" << "upload" << "-i" << "spike-test" << "--yes";
            expectedError = "upload_failed";
        } else {
            QVERIFY(QDir().mkpath(dir.filePath("instances/spike-test/minecraft/screenshots")));
            QImage image(1, 1, QImage::Format_RGB32);
            image.fill(Qt::red);
            QVERIFY(image.save(dir.filePath("instances/spike-test/minecraft/screenshots/fixture.png")));
            arguments << "screenshot" << "upload" << "fixture.png" << "-i" << "spike-test" << "--yes";
            expectedError = "upload_failed";
        }
        const auto result = runLauncher(arguments);
        QCOMPARE(result.exitCode, expectedExit);
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.out, &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        QCOMPARE(errorCode(result.out), expectedError);
        if (group == "server") {
            QVERIFY(document.object().value("ok").toBool());
            QVERIFY(document.object().value("servers").toArray().at(0).toObject().value("players").isNull());
        } else {
            QCOMPARE(document.object().value("ok").toBool(), false);
        }
    }

    void test_modUpdateMetadataFailureIsOneEnvelope()
    {
        QTemporaryDir dir;
        QVERIFY(makeFixtureInstance(dir));
        QFile settings(dir.filePath("prismlauncher.cfg"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("[General]\nProxyType=HTTP\nProxyAddr=127.0.0.1\nProxyPort=1\nMetaURLOverride=http://127.0.0.1:1/\n");
        settings.close();
        QFile pack(dir.filePath("instances/spike-test/mmc-pack.json"));
        QVERIFY(pack.open(QIODevice::WriteOnly));
        pack.write(R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.21.1","cachedVersion":"1.21.1"}]})");
        pack.close();
        const auto mods = dir.filePath("instances/spike-test/minecraft/mods");
        QVERIFY(QDir().mkpath(mods));
        MMCZip::ArchiveWriter archive(mods + "/fixture.jar.disabled");
        QVERIFY(archive.open());
        QVERIFY(archive.addFile(QStringLiteral("fabric.mod.json"),
                                QByteArray(R"({"schemaVersion":1,"id":"fixture","version":"1","name":"Fixture"})")));
        QVERIFY(archive.close());
        const auto result = runLauncher({ "-d", dir.path(), "mod", "update", "--all", "-i", "spike-test", "--force", "--no-deps" });
        QCOMPARE(result.exitCode, int(Cli::ExitCode::Network));
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(result.out, &error);
        QCOMPARE(error.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        QCOMPARE(errorCode(result.out), QStringLiteral("check_failed"));
        QVERIFY(QFile::exists(mods + "/fixture.jar.disabled"));
        QVERIFY(!QFile::exists(mods + "/fixture.jar"));
    }

    void test_groupFailureIsOneEnvelope_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QString>("expectedError");
        QTest::addColumn<int>("expectedExit");
        for (const auto* group : { "mod", "resource", "shader", "texture", "world", "server", "log", "screenshot" }) {
            QTest::newRow(group) << QStringList{ group, "list", "-i", "missing-instance" } << QString("instance_not_found")
                                 << int(Cli::ExitCode::NotFound);
        }
        QTest::newRow("instance") << QStringList{ "instance", "duplicate", "missing-instance" } << QString("instance_not_found")
                                  << int(Cli::ExitCode::NotFound);
        QTest::newRow("version") << QStringList{ "version", "reinstall", "missing-instance" } << QString("instance_not_found")
                                 << int(Cli::ExitCode::NotFound);
        QTest::newRow("settings") << QStringList{ "settings", "get", "missing-instance", "memory.max" } << QString("instance_not_found")
                                  << int(Cli::ExitCode::NotFound);
        QTest::newRow("notes") << QStringList{ "notes", "show", "-i", "missing-instance" } << QString("instance_not_found")
                               << int(Cli::ExitCode::NotFound);
        QTest::newRow("status") << QStringList{ "status", "--invalid-option" } << QString("parse_error") << int(Cli::ExitCode::Usage);
    }

    void test_groupFailureIsOneEnvelope()
    {
        QFETCH(QStringList, arguments);
        QFETCH(QString, expectedError);
        QFETCH(int, expectedExit);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        arguments.prepend(dir.path());
        arguments.prepend("--dir");
        const auto result = runLauncher(arguments);
        QCOMPARE(result.exitCode, expectedExit);
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.out, &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        QCOMPARE(document.object().value("ok").toBool(), false);
        QCOMPARE(errorCode(result.out), expectedError);
    }

    void test_legacyImportsHonorDownload_data()
    {
        QTest::addColumn<bool>("technic");
        QTest::addColumn<bool>("download");
        QTest::newRow("MultiMC-local") << false << false;
        QTest::newRow("MultiMC-download-failure") << false << true;
        QTest::newRow("Technic-local") << true << false;
        QTest::newRow("Technic-download-failure") << true << true;
    }

    void test_legacyImportsHonorDownload()
    {
        QFETCH(bool, technic);
        QFETCH(bool, download);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile settings(dir.filePath("prismlauncher.cfg"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("[General]\nMetaURLOverride=http://127.0.0.1:1/\n");
        settings.close();
        const auto path = dir.filePath("legacy.zip");
        MMCZip::ArchiveWriter archive(path);
        QVERIFY(archive.open());
        if (technic) {
            QVERIFY(archive.addFile(QStringLiteral("bin/version.json"),
                                    QByteArray(R"({"id":"fixture","inheritsFrom":"1.21.1","libraries":[]})")));
        } else {
            QVERIFY(archive.addFile(QStringLiteral("instance.cfg"), QByteArray("[General]\nInstanceType=OneSix\nname=fixture\n")));
            QVERIFY(archive.addFile(QStringLiteral("mmc-pack.json"), QByteArray(R"({"formatVersion":1,"components":[
                {"uid":"net.minecraft","version":"1.21.1","cachedVersion":"1.21.1"}]})")));
        }
        QVERIFY(archive.close());
        QStringList arguments{ "-d", dir.path(), "instance", "create", "--name", "legacy fixture", "--from", path };
        if (!download) {
            arguments.append("--no-download");
        }
        const auto result = runLauncher(arguments);
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.out, &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        if (download) {
            QCOMPARE(result.exitCode, int(Cli::ExitCode::Network));
            QCOMPARE(errorCode(result.out), QString("download_failed"));
            QCOMPARE(document.object().value("ok").toBool(), false);
        } else {
            QCOMPARE(result.exitCode, int(Cli::ExitCode::OK));
            QVERIFY(!document.object().value("id").toString().isEmpty());
        }
    }

    void test_modrinthImportDefaultsAndDownloadFailure_data()
    {
        QTest::addColumn<bool>("missingDownload");
        QTest::addColumn<bool>("optional");
        QTest::newRow("optional-default-disabled") << false << true;
        QTest::newRow("download-error-one-envelope") << true << false;
        QTest::newRow("optional-download-error-decisions") << true << true;
    }

    void test_modrinthImportDefaultsAndDownloadFailure()
    {
        QFETCH(bool, missingDownload);
        QFETCH(bool, optional);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray payload("optional configuration");
        const auto source = dir.filePath(missingDownload ? "missing.cfg" : "source.cfg");
        if (!missingDownload) {
            QFile file(source);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(payload);
        }
        const QJsonObject entry{
            { "path", "config/optional.cfg" },
            { "env", QJsonObject{ { "client", optional ? "optional" : "required" } } },
            { "hashes",
              QJsonObject{ { "sha512", QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha512).toHex()) } } },
            { "downloads", QJsonArray{ QUrl::fromLocalFile(source).toString() } }
        };
        const QJsonObject manifest{
            { "formatVersion", 1 },      { "game", "minecraft" },          { "versionId", "1" },
            { "name", "local fixture" }, { "files", QJsonArray{ entry } }, { "dependencies", QJsonObject{ { "minecraft", "1.21.1" } } }
        };
        const auto path = dir.filePath("fixture.mrpack");
        MMCZip::ArchiveWriter archive(path);
        QVERIFY(archive.open());
        QVERIFY(archive.addFile(QStringLiteral("modrinth.index.json"), QJsonDocument(manifest).toJson()));
        QVERIFY(archive.close());
        const auto result =
            runLauncher({ "-d", dir.path(), "instance", "create", "--name", "local fixture", "--from", path, "--no-download" });
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.out, &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        QVERIFY(document.object().value("warnings").isArray());
        const auto warnings = document.object().value("warnings").toArray();
        if (optional) {
            QVERIFY(!warnings.isEmpty());
            QVERIFY(warnings.at(0).toString().contains("config/optional.cfg"));
        }
        if (missingDownload) {
            QCOMPARE(result.exitCode, int(Cli::ExitCode::Conflict));
            QCOMPARE(errorCode(result.out), QString("create_failed"));
            QCOMPARE(document.object().value("ok").toBool(), false);
        } else {
            QCOMPARE(result.exitCode, int(Cli::ExitCode::OK));
            const auto root = document.object().value("path").toString();
            QVERIFY(QFileInfo::exists(root + "/minecraft/config/optional.cfg.disabled"));
            QVERIFY(!QFileInfo::exists(root + "/minecraft/config/optional.cfg"));
        }
    }

    void test_uncachedRecommendedImportIsOneTypedError()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile settings(dir.filePath("prismlauncher.cfg"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("[General]\nMetaURLOverride=http://127.0.0.1:1/\n");
        settings.close();
        const auto path = dir.filePath("recommended.zip");
        MMCZip::ArchiveWriter archive(path);
        QVERIFY(archive.open());
        const QByteArray manifest = R"({"manifestType":"minecraftModpack","manifestVersion":1,
            "name":"recommended","version":"1","minecraft":{"version":"1.21.1",
            "modLoaders":[{"id":"forge-recommended","primary":true}]},"files":[]})";
        QVERIFY(archive.addFile(QStringLiteral("manifest.json"), manifest));
        QVERIFY(archive.close());
        const auto result = runLauncher({ "-d", dir.path(), "instance", "create", "--name", "recommended", "--from", path });
        QCOMPARE(result.exitCode, static_cast<int>(Cli::ExitCode::Generic));
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(result.out, &parseError);
        QCOMPARE(parseError.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
        QCOMPARE(errorCode(result.out), QString("unsupported_unattended"));
        QCOMPARE(document.object().value("ok").toBool(), false);
    }

    void test_metadataFailureReturnsOneError()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(makeFixtureInstance(dir));
        QFile pack(dir.filePath("instances/spike-test/mmc-pack.json"));
        QVERIFY(pack.open(QIODevice::WriteOnly));
        pack.write(R"({"formatVersion":1,"components":[
            {"uid":"net.minecraft","version":"1.21.1","cachedVersion":"1.21.1"},
            {"uid":"net.fabricmc.fabric-loader","version":"0.16.9","cachedVersion":"0.16.9"}]})");
        pack.close();

        // Serve deterministic failures on loopback; never contact the metadata service.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        int requests = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (auto* socket = server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, &server, [socket, &requests] {
                    socket->readAll();
                    ++requests;
                    socket->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        QFile settings(dir.filePath("prismlauncher.cfg"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("[General]\nMetaURLOverride=http://127.0.0.1:" + QByteArray::number(server.serverPort()) + "/\n");
        settings.close();
        QProcess process;
        process.start(launcherBinary(), { "--dir", dir.path(), "version", "install-loader", "spike-test", "fabric", "0.16.9" });
        QVERIFY(process.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 10000);
        QVERIFY(requests > 0);
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), static_cast<int>(Cli::ExitCode::Network));
        const auto output = process.readAllStandardOutput();
        QCOMPARE(errorCode(output), QString("network_error"));
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(output, &error);
        QCOMPARE(error.error, QJsonParseError::NoError);
        QVERIFY(document.isObject());
    }

    void test_status()
    {
        const auto args = parseOk({ "prismlauncher", "status" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QVERIFY(std::holds_alternative<Cli::Cmd::Status>(args.commands.front()));
    }

    void test_status_jsonFlag()
    {
        // The output of the command is always JSON - the flag only says it.
        const auto args = parseOk({ "prismlauncher", "status", "--json" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QVERIFY(std::holds_alternative<Cli::Cmd::Status>(args.commands.front()));
    }

    void test_status_isNotMixedWithTheOtherCommands()
    {
        // The other groups are not affected by the new subcommand.
        const auto args = parseOk({ "prismlauncher", "instance", "list" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QVERIFY(std::holds_alternative<Cli::Cmd::InstanceList>(args.commands.front()));
    }

    void test_ipcTimeout()
    {
        const auto args = parseOk({ "prismlauncher", "--ipc-timeout", "42", "status" });
        QCOMPARE(args.ipcTimeout, 42);
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QVERIFY(std::holds_alternative<Cli::Cmd::Status>(args.commands.front()));
    }

    void test_ipcTimeout_default()
    {
        const auto args = parseOk({ "prismlauncher", "status" });
        QCOMPARE(args.ipcTimeout, 300);
    }

    void test_modList()
    {
        const auto args = parseOk({ "prismlauncher", "mod", "list", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::ModList>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.includeDisabled, false);
    }

    void test_modList_includeDisabled()
    {
        const auto args = parseOk({ "prismlauncher", "mod", "list", "-i", "X", "--include-disabled", "--json" });
        const auto& cmd = onlyCommand<Cli::Cmd::ModList>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.includeDisabled, true);
    }

    void test_modSearch()
    {
        const auto args = parseOk({ "prismlauncher", "mod", "search", "jei", "--mc", "1.20.1", "--mc", "1.21", "--loader", "fabric",
                                    "--limit", "5", "--offset", "10" });
        const auto& cmd = onlyCommand<Cli::Cmd::ModSearch>(args);
        QCOMPARE(cmd.query, QString("jei"));
        QCOMPARE(cmd.mcVersions.size(), std::size_t{ 2 });
        QCOMPARE(cmd.mcVersions.at(0), QString("1.20.1"));
        QCOMPARE(cmd.mcVersions.at(1), QString("1.21"));
        QCOMPARE(cmd.loaders.size(), std::size_t{ 1 });
        QCOMPARE(cmd.loaders.at(0), QString("fabric"));
        QCOMPARE(cmd.limit, 5);
        QCOMPARE(cmd.offset, 10);
    }

    void test_modSearch_queryAfterFilterOptions()
    {
        // Regression (review W1): `--mc <version>` used to greedily consume the
        // positional query, silently turning `mod search --mc 1.20.1 jei` into a
        // search for "1.20.1".
        const auto afterMc = parseOk({ "prismlauncher", "mod", "search", "--mc", "1.20.1", "jei" });
        const auto& cmdA = onlyCommand<Cli::Cmd::ModSearch>(afterMc);
        QCOMPARE(cmdA.query, QString("jei"));
        QCOMPARE(cmdA.mcVersions.size(), std::size_t{ 1 });
        QCOMPARE(cmdA.mcVersions.at(0), QString("1.20.1"));

        const auto afterLoader = parseOk({ "prismlauncher", "mod", "search", "--loader", "fabric", "jei" });
        const auto& cmdB = onlyCommand<Cli::Cmd::ModSearch>(afterLoader);
        QCOMPARE(cmdB.query, QString("jei"));
        QCOMPARE(cmdB.loaders.size(), std::size_t{ 1 });
        QCOMPARE(cmdB.loaders.at(0), QString("fabric"));

        // no query at all is still a valid (browse) search
        const auto noQuery = parseOk({ "prismlauncher", "mod", "search", "--mc", "1.20.1" });
        const auto& cmdC = onlyCommand<Cli::Cmd::ModSearch>(noQuery);
        QCOMPARE(cmdC.query, QString());
        QCOMPARE(cmdC.mcVersions.size(), std::size_t{ 1 });
    }

    void test_modSearch_valueRanges()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "search", "--limit", "101", "jei" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "search", "--offset", "1001", "jei" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "search", "--limit", "-1", "jei" }), true);
        // boundary values are fine
        const auto args = parseOk({ "prismlauncher", "mod", "search", "--limit", "100", "--offset", "1000", "jei" });
        const auto& cmd = onlyCommand<Cli::Cmd::ModSearch>(args);
        QCOMPARE(cmd.limit, 100);
        QCOMPARE(cmd.offset, 1000);
    }

    void test_modInfo_optionalInstance()
    {
        const auto withoutInstance = parseOk({ "prismlauncher", "mod", "info", "jei" });
        const auto& cmdA = onlyCommand<Cli::Cmd::ModInfo>(withoutInstance);
        QCOMPARE(cmdA.project, QString("jei"));
        QCOMPARE(cmdA.instance.has_value(), false);

        const auto withInstance = parseOk({ "prismlauncher", "mod", "info", "jei", "-i", "X" });
        const auto& cmdB = onlyCommand<Cli::Cmd::ModInfo>(withInstance);
        QCOMPARE(cmdB.instance.has_value(), true);
        QCOMPARE(*cmdB.instance, QString("X"));
    }

    void test_modInstall_optionalVersion()
    {
        const auto withVersion = parseOk({ "prismlauncher", "mod", "install", "jei", "-i", "X", "--version", "1.2", "--no-deps",
                                           "--no-metadata" });
        const auto& cmdA = onlyCommand<Cli::Cmd::ModInstall>(withVersion);
        QCOMPARE(cmdA.project, QString("jei"));
        QCOMPARE(cmdA.instance, QString("X"));
        QVERIFY(cmdA.version.has_value());
        QCOMPARE(*cmdA.version, QString("1.2"));
        QCOMPARE(cmdA.noDeps, true);
        QCOMPARE(cmdA.noMetadata, true);

        const auto withoutVersion = parseOk({ "prismlauncher", "mod", "install", "jei", "-i", "X" });
        const auto& cmdB = onlyCommand<Cli::Cmd::ModInstall>(withoutVersion);
        QCOMPARE(cmdB.version.has_value(), false);
        QCOMPARE(cmdB.noDeps, false);
    }

    void test_modRemove_targets()
    {
        const auto args = parseOk({ "prismlauncher", "mod", "remove", "jei", "sodium", "-i", "X", "--force" });
        const auto& cmd = onlyCommand<Cli::Cmd::ModRemove>(args);
        QCOMPARE(cmd.targets.size(), std::size_t{ 2 });
        QCOMPARE(cmd.targets.at(0), QString("jei"));
        QCOMPARE(cmd.targets.at(1), QString("sodium"));
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.force, true);
    }

    void test_modRemoveEnableDisable_requireTargets()
    {
        // Review W3: mutating commands without a target used to parse fine and
        // then fail (or, worse, act on everything) at runtime.
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "remove", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "enable", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "disable", "-i", "X" }), true);
    }

    void test_modEnableDisable()
    {
        const auto enable = parseOk({ "prismlauncher", "mod", "enable", "jei", "-i", "X", "--recursive" });
        const auto& enableCmd = onlyCommand<Cli::Cmd::ModEnable>(enable);
        QCOMPARE(enableCmd.targets.size(), std::size_t{ 1 });
        QCOMPARE(enableCmd.recursive, true);

        const auto disable = parseOk({ "prismlauncher", "mod", "disable", "jei", "-i", "X" });
        const auto& disableCmd = onlyCommand<Cli::Cmd::ModDisable>(disable);
        QCOMPARE(disableCmd.instance, QString("X"));
        QCOMPARE(disableCmd.recursive, false);
    }

    void test_modUpdate()
    {
        const auto all = parseOk({ "prismlauncher", "mod", "update", "--all", "-i", "X", "--dry-run" });
        const auto& allCmd = onlyCommand<Cli::Cmd::ModUpdate>(all);
        QCOMPARE(allCmd.all, true);
        QCOMPARE(allCmd.dryRun, true);
        QCOMPARE(allCmd.targets.size(), std::size_t{ 0 });

        const auto targets = parseOk({ "prismlauncher", "mod", "update", "jei", "-i", "X", "--no-deps", "--force" });
        const auto& targetsCmd = onlyCommand<Cli::Cmd::ModUpdate>(targets);
        QCOMPARE(targetsCmd.all, false);
        QCOMPARE(targetsCmd.targets.size(), std::size_t{ 1 });
        QCOMPARE(targetsCmd.noDeps, true);
        QCOMPARE(targetsCmd.force, true);
    }

    void test_modUpdate_requiresTargetsOrDefault()
    {
        // Review W3: neither `--all` nor an explicit target is a usage error...
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "update", "-i", "X" }), true);
        // ...and the two are mutually exclusive.
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "update", "--all", "jei", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "update", "jei", "--all", "-i", "X" }), true);
    }

    void test_modAssumeYes_perCommand()
    {
        // Review W4: `-y/--yes` used to be one shared variable, so a flag on one
        // command could leak into the state observed by another. It is now stored
        // on each command.
        const auto install = parseOk({ "prismlauncher", "mod", "install", "jei", "-i", "X", "-y" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModInstall>(install).assumeYes, true);

        const auto remove = parseOk({ "prismlauncher", "mod", "remove", "jei", "-i", "X", "--yes" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModRemove>(remove).assumeYes, true);

        const auto enable = parseOk({ "prismlauncher", "mod", "enable", "jei", "-i", "X", "-y" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModEnable>(enable).assumeYes, true);

        const auto disable = parseOk({ "prismlauncher", "mod", "disable", "jei", "-i", "X", "-y" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModDisable>(disable).assumeYes, true);

        const auto update = parseOk({ "prismlauncher", "mod", "update", "--all", "-i", "X", "-y" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModUpdate>(update).assumeYes, true);

        // default is false
        const auto plain = parseOk({ "prismlauncher", "mod", "remove", "jei", "-i", "X" });
        QCOMPARE(onlyCommand<Cli::Cmd::ModRemove>(plain).assumeYes, false);
    }

    void test_globalDir_acceptedAfterModSubcommand()
    {
        // Review W8: `-d/--dir` is declared on the top-level app, so the mod
        // subcommands need fallthrough for it to work in any position.
        const auto afterLeaf = parseOk({ "prismlauncher", "mod", "list", "-i", "X", "-d", "/tmp" });
        QCOMPARE(afterLeaf.dataPath.source, Startup::DataPathSource::Commandline);
        QCOMPARE(QString::fromStdString(afterLeaf.dataPath.dataPath.string()), QString("/tmp"));

        const auto afterGroup = parseOk({ "prismlauncher", "mod", "-d", "/tmp", "list", "-i", "X" });
        QCOMPARE(QString::fromStdString(afterGroup.dataPath.dataPath.string()), QString("/tmp"));

        // fallthrough must not turn unknown options or stray positionals into
        // silently ignored input.
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "list", "-i", "X", "--bogus" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "list", "-i", "X", "stray" }), true);
    }

    void test_legacyLaunch_untouched()
    {
        const auto args = parseOk({ "prismlauncher", "--launch", "foo" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::Launch>(args);
        QCOMPARE(cmd.id, std::string("foo"));
    }

    void test_instanceList()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "list" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceList>(args);
        QVERIFY(!cmd.group.has_value());

        const auto grouped = parseOk({ "prismlauncher", "instance", "list", "--group", "modded" });
        const auto& groupedCmd = onlyCommand<Cli::Cmd::InstanceList>(grouped);
        QVERIFY(groupedCmd.group.has_value());
        QCOMPARE(*groupedCmd.group, QString("modded"));
    }

    void test_instanceInfo()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "info", "My Instance" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QCOMPARE(onlyCommand<Cli::Cmd::InstanceInfo>(args).id, QString("My Instance"));

        // the id is required
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "info" }), true);
    }

    void test_instanceCreate()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "create", "--name", "Test", "--mc", "1.21.1", "--loader", "fabric",
                                    "--loader-version", "latest", "--group", "modded", "--icon", "default" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceCreate>(args);
        QCOMPARE(cmd.name, QString("Test"));
        QCOMPARE(cmd.mcVersion, QString("1.21.1"));
        QVERIFY(cmd.loader.has_value());
        QCOMPARE(*cmd.loader, QString("fabric"));
        QVERIFY(cmd.loaderVersion.has_value());
        QCOMPARE(*cmd.loaderVersion, QString("latest"));
        QVERIFY(cmd.group.has_value());
        QCOMPARE(*cmd.group, QString("modded"));
        QVERIFY(cmd.icon.has_value());
        QCOMPARE(*cmd.icon, QString("default"));
        QVERIFY(!cmd.from.has_value());
        // the files are downloaded unless `--no-download` is used
        QCOMPARE(cmd.download, true);
    }

    void test_instanceCreate_noDownload()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "create", "--name", "Test", "--mc", "1.21.1", "--no-download" });
        QCOMPARE(onlyCommand<Cli::Cmd::InstanceCreate>(args).download, false);
    }

    void test_instanceCreate_from()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "create", "--from", "https://example.com/pack.mrpack" });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceCreate>(args);
        QVERIFY(cmd.from.has_value());
        QCOMPARE(*cmd.from, QString("https://example.com/pack.mrpack"));
        // a vanilla instance needs a name and a Minecraft version
        QCOMPARE(cmd.name, QString());
        QCOMPARE(cmd.mcVersion, QString());

        // any scheme reaches the command struct unchanged - the resolution of
        // the source decides whether it is a file or a URL
        const auto local = parseOk({ "prismlauncher", "instance", "create", "--from", "file:///home/user/pack.mrpack" });
        QCOMPARE(*onlyCommand<Cli::Cmd::InstanceCreate>(local).from, QString("file:///home/user/pack.mrpack"));
    }

    void test_instanceCreate_requiresNameOrFrom()
    {
        // a vanilla instance needs a name and a Minecraft version
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "create" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "create", "--name", "Test" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "create", "--mc", "1.21.1" }), true);
        // ...an imported one does not
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "create", "--from", "pack.mrpack" }), false);
        // the loader is validated
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "create", "--name", "T", "--mc", "1.21.1", "--loader", "bukkit" }), true);
    }

    void test_instanceDuplicate()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "duplicate", "X", "--name", "Y", "--hardlinks", "--no-saves",
                                    "--no-mods" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceDuplicate>(args);
        QCOMPARE(cmd.id, QString("X"));
        QVERIFY(cmd.name.has_value());
        QCOMPARE(*cmd.name, QString("Y"));
        QCOMPARE(cmd.copyMode, QString("hardlinks"));
        QCOMPARE(cmd.noSaves, true);
        QCOMPARE(cmd.noMods, true);
        QCOMPARE(cmd.noConfigs, false);
    }

    void test_instanceDuplicate_copyModeIsExclusive()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "duplicate", "X", "--copy", "--links" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "duplicate", "X", "--clone", "--hardlinks" }), true);
        // the default is a plain copy
        const auto args = parseOk({ "prismlauncher", "instance", "duplicate", "X" });
        QCOMPARE(onlyCommand<Cli::Cmd::InstanceDuplicate>(args).copyMode, QString("copy"));
    }

    void test_instanceRename()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "rename", "X", "New Name" });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceRename>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.newName, QString("New Name"));
        // the folder is renamed unless `--keep-folder` is used
        QCOMPARE(cmd.renameFolder, true);

        const auto kept = parseOk({ "prismlauncher", "instance", "rename", "X", "New Name", "--keep-folder" });
        QCOMPARE(onlyCommand<Cli::Cmd::InstanceRename>(kept).renameFolder, false);

        // the two flags contradict each other
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "rename", "X", "Y", "--keep-folder", "--rename-folder" }), true);
        // the new name is required
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "rename", "X" }), true);
    }

    void test_instanceDelete()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "delete", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceDelete>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.purge, false);

        const auto purged = parseOk({ "prismlauncher", "instance", "delete", "X", "--purge" });
        QCOMPARE(onlyCommand<Cli::Cmd::InstanceDelete>(purged).purge, true);
    }

    void test_instanceIconSet()
    {
        const auto args = parseOk({ "prismlauncher", "instance", "icon", "set", "X", "default" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::InstanceIconSet>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.icon, QString("default"));

        // the icon is required
        QCOMPARE(parseThrows({ "prismlauncher", "instance", "icon", "set", "X" }), true);
    }

    void test_settingsList()
    {
        const auto args = parseOk({ "prismlauncher", "settings", "list", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::SettingsList>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.all, false);
        QCOMPARE(cmd.modified, false);

        const auto all = parseOk({ "prismlauncher", "settings", "list", "X", "--all" });
        QCOMPARE(onlyCommand<Cli::Cmd::SettingsList>(all).all, true);

        const auto modified = parseOk({ "prismlauncher", "settings", "list", "X", "--modified" });
        QCOMPARE(onlyCommand<Cli::Cmd::SettingsList>(modified).modified, true);

        // the instance is required
        QCOMPARE(parseThrows({ "prismlauncher", "settings", "list" }), true);
    }

    void test_settingsGet()
    {
        const auto args = parseOk({ "prismlauncher", "settings", "get", "X", "memory.max", "memory.min" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::SettingsGet>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.keys.size(), std::size_t{ 2 });
        QCOMPARE(cmd.keys[0], QString("memory.max"));
        QCOMPARE(cmd.keys[1], QString("memory.min"));

        // at least one key is required
        QCOMPARE(parseThrows({ "prismlauncher", "settings", "get", "X" }), true);
    }

    void test_settingsSet()
    {
        const auto args = parseOk({ "prismlauncher", "settings", "set", "X", "memory.max=4096", "env.FOO=bar=baz" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::SettingsSet>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.values.size(), std::size_t{ 2 });
        QCOMPARE(cmd.values[0].first, QString("memory.max"));
        QCOMPARE(cmd.values[0].second, QString("4096"));
        QCOMPARE(cmd.values[1].first, QString("env.FOO"));
        // only the first `=` separates the key from the value
        QCOMPARE(cmd.values[1].second, QString("bar=baz"));

        // the values have to be in the `key=value` form
        QCOMPARE(parseThrows({ "prismlauncher", "settings", "set", "X", "memory.max" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "settings", "set", "X" }), true);
    }

    void test_settingsUnset()
    {
        const auto args = parseOk({ "prismlauncher", "settings", "unset", "X", "memory.max", "memory.min" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::SettingsUnset>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.keys.size(), std::size_t{ 2 });
        QCOMPARE(cmd.keys[0], QString("memory.max"));

        QCOMPARE(parseThrows({ "prismlauncher", "settings", "unset", "X" }), true);
    }

    void test_versionShow()
    {
        const auto args = parseOk({ "prismlauncher", "version", "show", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QCOMPARE(onlyCommand<Cli::Cmd::VersionShow>(args).id, QString("X"));

        QCOMPARE(parseThrows({ "prismlauncher", "version", "show" }), true);
    }

    void test_versionListAvailable()
    {
        const auto args = parseOk({ "prismlauncher", "version", "list-available" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::VersionListAvailable>(args);
        QVERIFY(!cmd.loader.has_value());
        QVERIFY(!cmd.mcVersion.has_value());
        QCOMPARE(cmd.type, QString("all"));

        const auto loader = parseOk({ "prismlauncher", "version", "list-available", "--loader", "fabric", "--mc-version", "1.21.1",
                                      "--type", "release" });
        const auto& loaderCmd = onlyCommand<Cli::Cmd::VersionListAvailable>(loader);
        QVERIFY(loaderCmd.loader.has_value());
        QCOMPARE(*loaderCmd.loader, QString("fabric"));
        QVERIFY(loaderCmd.mcVersion.has_value());
        QCOMPARE(*loaderCmd.mcVersion, QString("1.21.1"));
        QCOMPARE(loaderCmd.type, QString("release"));

        // the loader and the type are validated
        QCOMPARE(parseThrows({ "prismlauncher", "version", "list-available", "--loader", "bukkit" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "version", "list-available", "--type", "beta" }), true);
    }

    void test_versionChangeMc()
    {
        const auto args = parseOk({ "prismlauncher", "version", "change-mc", "X", "1.21.1" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::VersionChangeMc>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.version, QString("1.21.1"));

        // the version is required
        QCOMPARE(parseThrows({ "prismlauncher", "version", "change-mc", "X" }), true);
    }

    void test_versionInstallLoader()
    {
        const auto args = parseOk({ "prismlauncher", "version", "install-loader", "X", "fabric", "latest" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::VersionInstallLoader>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.loader, QString("fabric"));
        QCOMPARE(cmd.version, QString("latest"));
        // the conflicts are disabled by default
        QCOMPARE(cmd.forceConflict, QString("disable"));

        const auto keep = parseOk({ "prismlauncher", "version", "install-loader", "X", "quilt", "1.0.0", "--force-conflict",
                                    "keep" });
        QCOMPARE(onlyCommand<Cli::Cmd::VersionInstallLoader>(keep).forceConflict, QString("keep"));

        // the loader and the version are required and validated
        QCOMPARE(parseThrows({ "prismlauncher", "version", "install-loader", "X", "fabric" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "version", "install-loader", "X", "bukkit", "latest" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "version", "install-loader", "X", "fabric", "latest", "--force-conflict", "nope" }),
                 true);
    }

    void test_versionRemoveLoader()
    {
        const auto args = parseOk({ "prismlauncher", "version", "remove-loader", "X", "fabric" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::VersionRemoveLoader>(args);
        QCOMPARE(cmd.id, QString("X"));
        QCOMPARE(cmd.loader, QString("fabric"));

        QCOMPARE(parseThrows({ "prismlauncher", "version", "remove-loader", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "version", "remove-loader", "X", "bukkit" }), true);
    }

    void test_versionReinstall()
    {
        const auto args = parseOk({ "prismlauncher", "version", "reinstall", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        QCOMPARE(onlyCommand<Cli::Cmd::VersionReinstall>(args).id, QString("X"));

        QCOMPARE(parseThrows({ "prismlauncher", "version", "reinstall" }), true);
    }

    void test_positionalUri_untouched()
    {
        const auto args = parseOk({ "prismlauncher", "https://example.com/foo.mrpack" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::ProcessURI>(args);
        QCOMPARE(cmd.uri, std::string("https://example.com/foo.mrpack"));
    }

    void test_modMissingRequiredInstance()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "list" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod", "update", "--all" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "mod" }), true);
    }

    void test_parseError_jsonEnvelopeAndExitCode()
    {
        const auto result = runLauncher({ "mod", "list" });
        QCOMPARE(result.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        const QJsonDocument doc = QJsonDocument::fromJson(result.out);
        QVERIFY2(doc.isObject(), qPrintable(QString::fromUtf8(result.out)));

        const QJsonObject root = doc.object();
        QCOMPARE(root.value("ok").toBool(), false);
        const QJsonObject error = root.value("error").toObject();
        QCOMPARE(error.value("code").toString(), QStringLiteral("parse_error"));
        QVERIFY(!error.value("message").toString().isEmpty());
        // newlines are stripped so the envelope is a single line
        QVERIFY(!error.value("message").toString().contains(QLatin1Char('\n')));
    }

    void test_helpAndVersion_keepExitZero()
    {
        const auto version = runLauncher({ "--version" });
        QCOMPARE(version.exitCode, 0);
        QVERIFY(!version.out.trimmed().isEmpty());

        const auto help = runLauncher({ "--help" });
        QCOMPARE(help.exitCode, 0);
        QVERIFY(!help.out.trimmed().isEmpty());
    }

    void test_settingsSetGet_fixtureInstance()
    {
        // The settings of an instance are stored in `instance.cfg`, so a
        // fixture instance is enough to check the schema of the commands.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto instanceDir = dir.filePath(QStringLiteral("instances/spike-test"));
        QVERIFY(QDir().mkpath(instanceDir + QStringLiteral("/minecraft")));

        QFile config(instanceDir + QStringLiteral("/instance.cfg"));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("[General]\nConfigVersion=1.3\nInstanceType=OneSix\nname=spike-test\niconKey=default\n"
                     "uuid=11111111-2222-3333-4444-555555555555\n");
        config.close();

        qputenv("QT_QPA_PLATFORM", "offscreen");

        const auto set = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "memory.min=1024", "memory.max=8192" });
        QCOMPARE(set.exitCode, static_cast<int>(Cli::ExitCode::OK));

        const auto get = runLauncher({ "-d", dir.path(), "settings", "get", "spike-test", "memory.max", "memory.min" });
        QCOMPARE(get.exitCode, static_cast<int>(Cli::ExitCode::OK));

        const QJsonDocument doc = QJsonDocument::fromJson(get.out);
        QVERIFY2(doc.isObject(), qPrintable(QString::fromUtf8(get.out)));
        const QJsonObject root = doc.object();
        QCOMPARE(root.value("ok").toBool(), true);
        const QJsonArray settings = root.value("settings").toArray();
        QCOMPARE(settings.size(), 2);

        // the value of the instance is used, and the group is overridden
        QCOMPARE(settings.at(0).toObject().value("key").toString(), QStringLiteral("memory.max"));
        QCOMPARE(settings.at(0).toObject().value("value").toInt(), 8192);
        QCOMPARE(settings.at(0).toObject().value("type").toString(), QStringLiteral("int"));
        QCOMPARE(settings.at(0).toObject().value("source").toString(), QStringLiteral("instance"));
        QCOMPARE(settings.at(0).toObject().value("overridden").toBool(), true);
        QCOMPARE(settings.at(0).toObject().value("ini_key").toString(), QStringLiteral("MaxMemAlloc"));
        QCOMPARE(settings.at(0).toObject().value("gate").toString(), QStringLiteral("OverrideMemory"));
        QCOMPARE(settings.at(1).toObject().value("key").toString(), QStringLiteral("memory.min"));
        QCOMPARE(settings.at(1).toObject().value("value").toInt(), 1024);

        // the value is written to the file of the instance, together with the
        // flag of the group
        QFile written(instanceDir + QStringLiteral("/instance.cfg"));
        QVERIFY(written.open(QIODevice::ReadOnly));
        const auto content = QString::fromUtf8(written.readAll());
        QVERIFY2(content.contains(QStringLiteral("MaxMemAlloc=8192")), qPrintable(content));
        QVERIFY2(content.contains(QStringLiteral("MinMemAlloc=1024")), qPrintable(content));
        QVERIFY2(content.contains(QStringLiteral("OverrideMemory=true")), qPrintable(content));

        // an unknown key is a usage error
        const auto unknown = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "nosuchkey=1" });
        QCOMPARE(unknown.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // the minimum memory cannot be bigger than the maximum memory
        const auto invalid = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "memory.min=99999" });
        QCOMPARE(invalid.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // unsetting the setting brings back the global value
        const auto unset = runLauncher({ "-d", dir.path(), "settings", "unset", "spike-test", "memory.max" });
        QCOMPARE(unset.exitCode, static_cast<int>(Cli::ExitCode::OK));
        const auto afterUnset = runLauncher({ "-d", dir.path(), "settings", "get", "spike-test", "memory.max" });
        QCOMPARE(afterUnset.exitCode, static_cast<int>(Cli::ExitCode::OK));
        const QJsonDocument unsetDoc = QJsonDocument::fromJson(afterUnset.out);
        const QJsonObject unsetSettings = unsetDoc.object().value("settings").toArray().at(0).toObject();
        QCOMPARE(unsetSettings.value("overridden").toBool(), false);
        QCOMPARE(unsetSettings.value("source").toString(), QStringLiteral("default"));
    }

    void test_settingsSet_rejectsNotWritableKeys()
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");

        // The settings the launcher manages itself cannot be written with the
        // raw settings commands.
        const QStringList keys = {
            "uuid",
            "name",
            "notes",
            "instanceType",
            "InstanceType",
            "lastLaunchTime",
            "totalTimePlayed",
            "lastTimePlayed",
            "ManagedPack",
            "ManagedPackType",
        };
        for (const auto& key : keys) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QVERIFY(makeFixtureInstance(dir));

            const auto result = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", key + QStringLiteral("=value") });
            QCOMPARE(result.exitCode, static_cast<int>(Cli::ExitCode::Usage));
            QCOMPARE(errorCode(result.out), QStringLiteral("key_not_writable"));

            // the value is not written to the file of the instance
            QFile written(dir.filePath(QStringLiteral("instances/spike-test/instance.cfg")));
            QVERIFY(written.open(QIODevice::ReadOnly));
            const auto content = QString::fromUtf8(written.readAll());
            QVERIFY2(!content.contains(QStringLiteral("=value")), qPrintable(content));
        }
    }

    void test_settingsUnset_rejectsNotWritableKeys()
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");

        const QStringList keys = {
            "uuid",
            "name",
            "notes",
            "instanceType",
            "lastLaunchTime",
            "totalTimePlayed",
            "lastTimePlayed",
            "ManagedPackType",
        };
        for (const auto& key : keys) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QVERIFY(makeFixtureInstance(dir));

            const auto result = runLauncher({ "-d", dir.path(), "settings", "unset", "spike-test", key });
            QCOMPARE(result.exitCode, static_cast<int>(Cli::ExitCode::Usage));
            QCOMPARE(errorCode(result.out), QStringLiteral("key_not_writable"));
        }
    }

    void test_settingsSet_rejectsNotWritableKeys_tellsTheAlternative()
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(makeFixtureInstance(dir));

        // the name of the instance is changed with `instance rename`
        const auto name = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "name=other" });
        QCOMPARE(name.exitCode, static_cast<int>(Cli::ExitCode::Usage));
        QVERIFY2(name.out.contains("instance rename"), name.out.constData());

        // the notes of the instance are changed with `notes set`
        const auto notes = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "notes=other" });
        QCOMPARE(notes.exitCode, static_cast<int>(Cli::ExitCode::Usage));
        QVERIFY2(notes.out.contains("notes set"), notes.out.constData());
    }

    void test_settingsSet_validatesTheValues()
    {
        qputenv("QT_QPA_PLATFORM", "offscreen");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(makeFixtureInstance(dir));

        // the memory of the instance has to be bigger than 16 MB
        const auto smallMemory = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "memory.min=16" });
        QCOMPARE(smallMemory.exitCode, static_cast<int>(Cli::ExitCode::Usage));
        const auto smallMaxMemory = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "memory.max=16" });
        QCOMPARE(smallMaxMemory.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // the window of the instance has to be at least a pixel big
        const auto smallWindow = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "window.width=0" });
        QCOMPARE(smallWindow.exitCode, static_cast<int>(Cli::ExitCode::Usage));
        const auto smallHeight = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "window.height=0" });
        QCOMPARE(smallHeight.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // negative values are rejected
        const auto negative = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "memory.max=-1" });
        QCOMPARE(negative.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // the environment of the instance has to be a JSON object
        const auto badEnv = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "env=notjson" });
        QCOMPARE(badEnv.exitCode, static_cast<int>(Cli::ExitCode::Usage));
        const auto arrayEnv = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "env=[\"A\"]" });
        QCOMPARE(arrayEnv.exitCode, static_cast<int>(Cli::ExitCode::Usage));

        // a JSON object is accepted
        const auto goodEnv = runLauncher({ "-d", dir.path(), "settings", "set", "spike-test", "env={\"A\":\"B\"}" });
        QCOMPARE(goodEnv.exitCode, static_cast<int>(Cli::ExitCode::OK));

        const auto get = runLauncher({ "-d", dir.path(), "settings", "get", "spike-test", "env" });
        QCOMPARE(get.exitCode, static_cast<int>(Cli::ExitCode::OK));
        const QJsonDocument doc = QJsonDocument::fromJson(get.out);
        const QJsonObject env = doc.object().value("settings").toArray().at(0).toObject().value("value").toObject();
        QCOMPARE(env.value("A").toString(), QStringLiteral("B"));
    }

    void test_packList()
    {
        for (const auto group : testedPackGroups()) {
            const auto args = parseOk({ "prismlauncher", packGroupName(group), "list", "-i", "X" });
            QCOMPARE(args.commands.size(), std::size_t{ 1 });
            const auto& cmd = onlyCommand<Cli::Cmd::PackList>(args);
            QCOMPARE(cmd.group, group);
            QCOMPARE(cmd.instance, QString("X"));
            QCOMPARE(cmd.includeDisabled, false);
        }
    }

    void test_packList_includeDisabled()
    {
        for (const auto group : testedPackGroups()) {
            const auto args = parseOk({ "prismlauncher", packGroupName(group), "list", "-i", "X", "--include-disabled", "--json" });
            const auto& cmd = onlyCommand<Cli::Cmd::PackList>(args);
            QCOMPARE(cmd.group, group);
            QCOMPARE(cmd.instance, QString("X"));
            QCOMPARE(cmd.includeDisabled, true);
        }
    }

    void test_packSearch()
    {
        for (const auto group : testedPackGroups()) {
            const auto args = parseOk({ "prismlauncher", packGroupName(group), "search", "faithful", "--mc", "1.20.1", "--mc", "1.21",
                                        "--limit", "5", "--offset", "10" });
            const auto& cmd = onlyCommand<Cli::Cmd::PackSearch>(args);
            QCOMPARE(cmd.group, group);
            QCOMPARE(cmd.query, QString("faithful"));
            QCOMPARE(cmd.mcVersions.size(), std::size_t{ 2 });
            QCOMPARE(cmd.mcVersions.at(0), QString("1.20.1"));
            QCOMPARE(cmd.mcVersions.at(1), QString("1.21"));
            QCOMPARE(cmd.limit, 5);
            QCOMPARE(cmd.offset, 10);
        }
    }

    void test_packSearch_queryAfterFilterOptions()
    {
        // The `--mc` option must not swallow the positional query.
        const auto args = parseOk({ "prismlauncher", "resource", "search", "--mc", "1.20.1", "faithful" });
        const auto& cmd = onlyCommand<Cli::Cmd::PackSearch>(args);
        QCOMPARE(cmd.query, QString("faithful"));
        QCOMPARE(cmd.mcVersions.size(), std::size_t{ 1 });
        QCOMPARE(cmd.mcVersions.at(0), QString("1.20.1"));

        // no query at all is still a valid (browse) search
        const auto noQuery = parseOk({ "prismlauncher", "resource", "search", "--mc", "1.20.1" });
        const auto& noQueryCmd = onlyCommand<Cli::Cmd::PackSearch>(noQuery);
        QCOMPARE(noQueryCmd.query, QString());
        QCOMPARE(noQueryCmd.mcVersions.size(), std::size_t{ 1 });
    }

    void test_packSearch_valueRanges()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "resource", "search", "--limit", "101", "faithful" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "resource", "search", "--offset", "1001", "faithful" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "resource", "search", "--limit", "-1", "faithful" }), true);
        // boundary values are fine
        const auto args = parseOk({ "prismlauncher", "resource", "search", "--limit", "100", "--offset", "1000", "faithful" });
        const auto& cmd = onlyCommand<Cli::Cmd::PackSearch>(args);
        QCOMPARE(cmd.limit, 100);
        QCOMPARE(cmd.offset, 1000);
    }

    void test_packInfo_optionalInstance()
    {
        for (const auto group : testedPackGroups()) {
            const auto withoutInstance = parseOk({ "prismlauncher", packGroupName(group), "info", "faithful" });
            const auto& cmdA = onlyCommand<Cli::Cmd::PackInfo>(withoutInstance);
            QCOMPARE(cmdA.group, group);
            QCOMPARE(cmdA.project, QString("faithful"));
            QCOMPARE(cmdA.instance.has_value(), false);

            const auto withInstance = parseOk({ "prismlauncher", packGroupName(group), "info", "faithful", "-i", "X" });
            const auto& cmdB = onlyCommand<Cli::Cmd::PackInfo>(withInstance);
            QCOMPARE(cmdB.group, group);
            QCOMPARE(cmdB.instance.has_value(), true);
            QCOMPARE(*cmdB.instance, QString("X"));
        }
    }

    void test_packInstall_optionalVersion()
    {
        for (const auto group : testedPackGroups()) {
            const auto withVersion = parseOk({ "prismlauncher", packGroupName(group), "install", "faithful", "-i", "X", "--version", "32",
                                               "--no-metadata" });
            const auto& cmdA = onlyCommand<Cli::Cmd::PackInstall>(withVersion);
            QCOMPARE(cmdA.group, group);
            QCOMPARE(cmdA.project, QString("faithful"));
            QCOMPARE(cmdA.instance, QString("X"));
            QVERIFY(cmdA.version.has_value());
            QCOMPARE(*cmdA.version, QString("32"));
            QCOMPARE(cmdA.noMetadata, true);

            const auto withoutVersion = parseOk({ "prismlauncher", packGroupName(group), "install", "faithful", "-i", "X" });
            const auto& cmdB = onlyCommand<Cli::Cmd::PackInstall>(withoutVersion);
            QCOMPARE(cmdB.group, group);
            QCOMPARE(cmdB.version.has_value(), false);
            QCOMPARE(cmdB.noMetadata, false);
        }
    }

    void test_packRemove_targets()
    {
        for (const auto group : testedPackGroups()) {
            const auto args = parseOk({ "prismlauncher", packGroupName(group), "remove", "faithful", "fabulous", "-i", "X", "--force" });
            const auto& cmd = onlyCommand<Cli::Cmd::PackRemove>(args);
            QCOMPARE(cmd.group, group);
            QCOMPARE(cmd.targets.size(), std::size_t{ 2 });
            QCOMPARE(cmd.targets.at(0), QString("faithful"));
            QCOMPARE(cmd.targets.at(1), QString("fabulous"));
            QCOMPARE(cmd.instance, QString("X"));
            QCOMPARE(cmd.force, true);
        }
    }

    void test_packRemoveEnableDisable_requireTargets()
    {
        // Mutating commands without a target have to be a usage error.
        for (const auto group : testedPackGroups()) {
            const auto name = std::string(packGroupName(group));
            QCOMPARE(parseThrows({ "prismlauncher", name, "remove", "-i", "X" }), true);
            QCOMPARE(parseThrows({ "prismlauncher", name, "enable", "-i", "X" }), true);
            QCOMPARE(parseThrows({ "prismlauncher", name, "disable", "-i", "X" }), true);
        }
    }

    void test_packEnableDisable()
    {
        for (const auto group : testedPackGroups()) {
            const auto enable = parseOk({ "prismlauncher", packGroupName(group), "enable", "faithful", "-i", "X" });
            const auto& enableCmd = onlyCommand<Cli::Cmd::PackEnable>(enable);
            QCOMPARE(enableCmd.group, group);
            QCOMPARE(enableCmd.targets.size(), std::size_t{ 1 });
            QCOMPARE(enableCmd.instance, QString("X"));

            const auto disable = parseOk({ "prismlauncher", packGroupName(group), "disable", "faithful", "-i", "X" });
            const auto& disableCmd = onlyCommand<Cli::Cmd::PackDisable>(disable);
            QCOMPARE(disableCmd.group, group);
            QCOMPARE(disableCmd.targets.size(), std::size_t{ 1 });
            QCOMPARE(disableCmd.instance, QString("X"));
        }
    }

    void test_packAssumeYes_perCommand()
    {
        for (const auto group : testedPackGroups()) {
            const auto name = std::string(packGroupName(group));
            const auto install = parseOk({ "prismlauncher", name, "install", "faithful", "-i", "X", "-y" });
            QCOMPARE(onlyCommand<Cli::Cmd::PackInstall>(install).assumeYes, true);

            const auto remove = parseOk({ "prismlauncher", name, "remove", "faithful", "-i", "X", "--yes" });
            QCOMPARE(onlyCommand<Cli::Cmd::PackRemove>(remove).assumeYes, true);

            const auto enable = parseOk({ "prismlauncher", name, "enable", "faithful", "-i", "X", "-y" });
            QCOMPARE(onlyCommand<Cli::Cmd::PackEnable>(enable).assumeYes, true);

            const auto disable = parseOk({ "prismlauncher", name, "disable", "faithful", "-i", "X", "-y" });
            QCOMPARE(onlyCommand<Cli::Cmd::PackDisable>(disable).assumeYes, true);

            // default is false
            const auto plain = parseOk({ "prismlauncher", name, "remove", "faithful", "-i", "X" });
            QCOMPARE(onlyCommand<Cli::Cmd::PackRemove>(plain).assumeYes, false);
        }
    }

    void test_packMissingRequiredArguments()
    {
        for (const auto group : testedPackGroups()) {
            const auto name = std::string(packGroupName(group));
            QCOMPARE(parseThrows({ "prismlauncher", name, "list" }), true);
            QCOMPARE(parseThrows({ "prismlauncher", name, "install", "faithful" }), true);
            QCOMPARE(parseThrows({ "prismlauncher", name, "info" }), true);
            // the group needs a subcommand
            QCOMPARE(parseThrows({ "prismlauncher", name }), true);
            // the pack groups have no `update` verb - that is mod only
            QCOMPARE(parseThrows({ "prismlauncher", name, "update", "--all", "-i", "X" }), true);
        }
    }

    void test_packGlobalDir_acceptedAfterSubcommand()
    {
        for (const auto group : testedPackGroups()) {
            const auto afterLeaf = parseOk({ "prismlauncher", packGroupName(group), "list", "-i", "X", "-d", "/tmp" });
            QCOMPARE(afterLeaf.dataPath.source, Startup::DataPathSource::Commandline);
            QCOMPARE(QString::fromStdString(afterLeaf.dataPath.dataPath.string()), QString("/tmp"));

            // fallthrough must not turn unknown options or stray positionals
            // into silently ignored input.
            const auto name = std::string(packGroupName(group));
            QCOMPARE(parseThrows({ "prismlauncher", name, "list", "-i", "X", "--bogus" }), true);
            QCOMPARE(parseThrows({ "prismlauncher", name, "list", "-i", "X", "stray" }), true);
        }
    }

    void test_packGroupsAreIndependent()
    {
        // Every group has its own options - the value of one group must not
        // leak into another one.
        int index = 0;
        for (const auto group : testedPackGroups()) {
            const auto instance = QStringLiteral("instance-%1").arg(index++);
            const auto args = parseOk({ "prismlauncher", packGroupName(group), "list", "-i", instance.toStdString() });
            const auto& cmd = onlyCommand<Cli::Cmd::PackList>(args);
            QCOMPARE(cmd.group, group);
            QCOMPARE(cmd.instance, instance);
        }
    }

    void test_worldList()
    {
        const auto args = parseOk({ "prismlauncher", "world", "list", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldList>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.withSize, false);
    }

    void test_worldList_withSize()
    {
        const auto args = parseOk({ "prismlauncher", "world", "list", "-i", "X", "--size", "--json" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldList>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.withSize, true);
    }

    void test_worldInfo()
    {
        const auto args = parseOk({ "prismlauncher", "world", "info", "My World", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldInfo>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("My World"));
        QCOMPARE(cmd.withSize, false);
    }

    void test_worldCopy()
    {
        const auto args = parseOk({ "prismlauncher", "world", "copy", "My World", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldCopy>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("My World"));
        QCOMPARE(cmd.name.has_value(), false);
    }

    void test_worldCopy_withName()
    {
        const auto args = parseOk({ "prismlauncher", "world", "copy", "My World", "-i", "X", "--name", "Copy" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldCopy>(args);
        QCOMPARE(cmd.target, QString("My World"));
        QCOMPARE(cmd.name.has_value(), true);
        QCOMPARE(cmd.name.value(), QString("Copy"));
    }

    void test_worldRename_requiresName()
    {
        const auto args = parseOk({ "prismlauncher", "world", "rename", "My World", "-i", "X", "--name", "New" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldRename>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("My World"));
        QCOMPARE(cmd.name, QString("New"));

        // the name of a rename is required
        QCOMPARE(parseThrows({ "prismlauncher", "world", "rename", "My World", "-i", "X" }), true);
    }

    void test_worldDelete()
    {
        const auto args = parseOk({ "prismlauncher", "world", "delete", "My World", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldDelete>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("My World"));
        QCOMPARE(cmd.permanent, false);

        const auto permanent = parseOk({ "prismlauncher", "world", "delete", "My World", "-i", "X", "--permanent" });
        QCOMPARE(onlyCommand<Cli::Cmd::WorldDelete>(permanent).permanent, true);
    }

    void test_worldImport()
    {
        const auto args = parseOk({ "prismlauncher", "world", "import", "/tmp/world.zip", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldImport>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.path, QString("/tmp/world.zip"));
        QCOMPARE(cmd.name.has_value(), false);
    }

    void test_worldImport_withName()
    {
        const auto args = parseOk({ "prismlauncher", "world", "import", "/tmp/world.zip", "-i", "X", "--name", "Imported" });
        const auto& cmd = onlyCommand<Cli::Cmd::WorldImport>(args);
        QCOMPARE(cmd.path, QString("/tmp/world.zip"));
        QCOMPARE(cmd.name.has_value(), true);
        QCOMPARE(cmd.name.value(), QString("Imported"));
    }

    void test_worldMissingRequiredArguments()
    {
        // the instance is required
        QCOMPARE(parseThrows({ "prismlauncher", "world", "list" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "world", "info", "My World" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "world", "copy", "My World" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "world", "delete", "My World" }), true);
        // the target is required
        QCOMPARE(parseThrows({ "prismlauncher", "world", "info", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "world", "copy", "-i", "X" }), true);
        // the path of an import is required
        QCOMPARE(parseThrows({ "prismlauncher", "world", "import", "-i", "X" }), true);
    }

    void test_worldRejectsStrayPositional()
    {
        // a stray positional must not end up in the top level `uri` import
        // option.
        QCOMPARE(parseThrows({ "prismlauncher", "world", "list", "-i", "X", "stray" }), true);
    }

    void test_serverList()
    {
        const auto args = parseOk({ "prismlauncher", "server", "list", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::ServerList>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.ping, false);
    }

    void test_serverList_ping()
    {
        const auto args = parseOk({ "prismlauncher", "server", "list", "-i", "X", "--ping" });
        const auto& cmd = onlyCommand<Cli::Cmd::ServerList>(args);
        QCOMPARE(cmd.ping, true);
    }

    void test_serverAdd()
    {
        const auto args = parseOk({ "prismlauncher", "server", "add", "Hypixel", "mc.hypixel.net", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::ServerAdd>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.name, QString("Hypixel"));
        QCOMPARE(cmd.address, QString("mc.hypixel.net"));
        QCOMPARE(cmd.index.has_value(), false);
        QCOMPARE(cmd.acceptsTextures, Cli::Cmd::AcceptsTextures::Ask);
    }

    void test_serverAdd_withIndexAndTextures()
    {
        const auto args = parseOk({ "prismlauncher", "server", "add", "Hypixel", "mc.hypixel.net", "-i", "X", "--index", "2",
                                    "--accepts-textures", "never" });
        const auto& cmd = onlyCommand<Cli::Cmd::ServerAdd>(args);
        QCOMPARE(cmd.index.has_value(), true);
        QCOMPARE(cmd.index.value(), 2);
        QCOMPARE(cmd.acceptsTextures, Cli::Cmd::AcceptsTextures::Never);
    }

    void test_serverAdd_acceptsTexturesIsValidated()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "server", "add", "A", "example.com", "-i", "X", "--accepts-textures", "maybe" }), true);
    }

    void test_serverRemove()
    {
        const auto args = parseOk({ "prismlauncher", "server", "remove", "0", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::ServerRemove>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("0"));
        QCOMPARE(cmd.force, false);

        const auto forced = parseOk({ "prismlauncher", "server", "remove", "Hypixel", "-i", "X", "--force" });
        QCOMPARE(onlyCommand<Cli::Cmd::ServerRemove>(forced).force, true);
    }

    void test_serverMissingRequiredArguments()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "server", "list" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "server", "add", "Hypixel", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "server", "add", "Hypixel", "mc.hypixel.net" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "server", "remove", "-i", "X" }), true);
    }

    void test_logList()
    {
        const auto args = parseOk({ "prismlauncher", "log", "list", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::LogList>(args);
        QCOMPARE(cmd.instance, QString("X"));
    }

    void test_logRead()
    {
        const auto args = parseOk({ "prismlauncher", "log", "read", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::LogRead>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.file.has_value(), false);
        QCOMPARE(cmd.head.has_value(), false);
        QCOMPARE(cmd.tail.has_value(), false);
        QCOMPARE(cmd.json, false);
    }

    void test_logRead_options()
    {
        const auto args = parseOk({ "prismlauncher", "log", "read", "-i", "X", "--file", "logs/latest.log", "--tail", "10",
                                    "--grep", "ERROR", "--level", "warning", "--json" });
        const auto& cmd = onlyCommand<Cli::Cmd::LogRead>(args);
        QCOMPARE(cmd.file.value(), QString("logs/latest.log"));
        QCOMPARE(cmd.tail.value(), 10);
        QCOMPARE(cmd.grep.value(), QString("ERROR"));
        QCOMPARE(cmd.level.value(), QString("warning"));
        QCOMPARE(cmd.json, true);
    }

    void test_logRead_headAndTailAreExclusive()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "log", "read", "-i", "X", "--head", "5", "--tail", "5" }), true);
    }

    void test_logUpload()
    {
        const auto args = parseOk({ "prismlauncher", "log", "upload", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::LogUpload>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.service, QString("mclogs"));
        QCOMPARE(cmd.anonymize, false);
        QCOMPARE(cmd.assumeYes, false);
    }

    void test_logUpload_options()
    {
        const auto args = parseOk({ "prismlauncher", "log", "upload", "-i", "X", "--file", "logs/latest.log", "--service", "paste.gg",
                                    "--anonymize", "--yes" });
        const auto& cmd = onlyCommand<Cli::Cmd::LogUpload>(args);
        QCOMPARE(cmd.file.value(), QString("logs/latest.log"));
        QCOMPARE(cmd.service, QString("paste.gg"));
        QCOMPARE(cmd.anonymize, true);
        QCOMPARE(cmd.assumeYes, true);
    }

    void test_logUpload_serviceIsValidated()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "log", "upload", "-i", "X", "--service", "not-a-service" }), true);
    }

    void test_logMissingRequiredArguments()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "log", "list" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "log", "read" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "log", "upload" }), true);
    }

    void test_screenshotList()
    {
        const auto args = parseOk({ "prismlauncher", "screenshot", "list", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::ScreenshotList>(args);
        QCOMPARE(cmd.instance, QString("X"));
    }

    void test_screenshotUpload()
    {
        const auto args = parseOk({ "prismlauncher", "screenshot", "upload", "all", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::ScreenshotUpload>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.target, QString("all"));
        QCOMPARE(cmd.limit.has_value(), false);
        QCOMPARE(cmd.assumeYes, false);
    }

    void test_screenshotUpload_options()
    {
        const auto args = parseOk({ "prismlauncher", "screenshot", "upload", "shot.png", "-i", "X", "--limit", "3", "--yes" });
        const auto& cmd = onlyCommand<Cli::Cmd::ScreenshotUpload>(args);
        QCOMPARE(cmd.target, QString("shot.png"));
        QCOMPARE(cmd.limit.value(), 3);
        QCOMPARE(cmd.assumeYes, true);
    }

    void test_screenshotCopy()
    {
        const auto args = parseOk({ "prismlauncher", "screenshot", "copy", "shot.png", "/tmp/shot.png", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::ScreenshotCopy>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.id, QString("shot.png"));
        QCOMPARE(cmd.destination, QString("/tmp/shot.png"));
        QCOMPARE(cmd.force, false);

        const auto forced = parseOk({ "prismlauncher", "screenshot", "copy", "shot.png", "/tmp/shot.png", "-i", "X", "--force" });
        QCOMPARE(onlyCommand<Cli::Cmd::ScreenshotCopy>(forced).force, true);
    }

    void test_screenshotMissingRequiredArguments()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "screenshot", "list" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "screenshot", "upload", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "screenshot", "upload", "all" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "screenshot", "copy", "shot.png", "-i", "X" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "screenshot", "copy", "-i", "X" }), true);
    }

    void test_notesShow()
    {
        const auto args = parseOk({ "prismlauncher", "notes", "show", "-i", "X" });
        QCOMPARE(args.commands.size(), std::size_t{ 1 });
        const auto& cmd = onlyCommand<Cli::Cmd::NotesShow>(args);
        QCOMPARE(cmd.instance, QString("X"));
    }

    void test_notesSet()
    {
        const auto args = parseOk({ "prismlauncher", "notes", "set", "-i", "X" });
        const auto& cmd = onlyCommand<Cli::Cmd::NotesSet>(args);
        QCOMPARE(cmd.instance, QString("X"));
        QCOMPARE(cmd.text.has_value(), false);
        QCOMPARE(cmd.file.has_value(), false);
        QCOMPARE(cmd.append, false);
    }

    void test_notesSet_withText()
    {
        const auto args = parseOk({ "prismlauncher", "notes", "set", "some notes", "-i", "X", "--append" });
        const auto& cmd = onlyCommand<Cli::Cmd::NotesSet>(args);
        QCOMPARE(cmd.text.value(), QString("some notes"));
        QCOMPARE(cmd.append, true);
    }

    void test_notesSet_withFile()
    {
        const auto args = parseOk({ "prismlauncher", "notes", "set", "-i", "X", "--file", "/tmp/notes.txt" });
        const auto& cmd = onlyCommand<Cli::Cmd::NotesSet>(args);
        QCOMPARE(cmd.file.value(), QString("/tmp/notes.txt"));
        QCOMPARE(cmd.text.has_value(), false);
    }

    void test_notesMissingRequiredArguments()
    {
        QCOMPARE(parseThrows({ "prismlauncher", "notes", "show" }), true);
        QCOMPARE(parseThrows({ "prismlauncher", "notes", "set" }), true);
    }

    void test_allCommandsHeadless()
    {
        // pure headless startup: the only case that may exit the launcher
        Cli::Args pure{};
        pure.commands.emplace_back(Cli::Cmd::ModList{ .instance = QStringLiteral("X") });
        QCOMPARE(Cli::allCommandsHeadless(pure.commands), true);

        // mixed startup: headless commands must run without exiting the app
        Cli::Args mixed{};
        mixed.commands.emplace_back(Cli::Cmd::ModList{ .instance = QStringLiteral("X") });
        mixed.commands.emplace_back(Cli::Cmd::Launch{ .id = "foo" });
        QCOMPARE(Cli::allCommandsHeadless(mixed.commands), false);

        // empty command set is a normal GUI startup
        Cli::Args empty{};
        QCOMPARE(Cli::allCommandsHeadless(empty.commands), false);
    }
};

QTEST_GUILESS_MAIN(CliParserTest)
#include "CliParser_test.moc"
