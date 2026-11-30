// SPDX-License-Identifier: GPL-3.0-only
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

#include "Application.h"
#include "InstanceList.h"
#include "cli/Commands.h"
#include "cli/Output.h"
#include "meta/Index.h"
#include "minecraft/PackProfile.h"
#include "settings/SettingsObject.h"

class CliApplicationTest : public QObject {
    Q_OBJECT
   private slots:
    void initTestCase() { QTRY_COMPARE_WITH_TIMEOUT(APPLICATION->status(), Application::Initialized, 15000); }

    void test_failedChangeMcPreservesConfigurationBytes()
    {
#ifndef Q_MOC_RUN
        const QString root = QDir::current().filePath("instances/rollback");
        QVERIFY(QDir().mkpath(root + "/minecraft"));
        auto write = [](const QString& path, const QByteArray& bytes) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        auto read = [](const QString& path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray oldMeta =
            R"({"formatVersion":1,"uid":"net.minecraft","version":"1.0","name":"Minecraft","releaseTime":"2020-01-01T00:00:00Z","type":"release","libraries":[]})";
        const auto oldHash = QCryptographicHash::hash(oldMeta, QCryptographicHash::Sha256).toHex();
        const QByteArray list =
            R"({"formatVersion":1,"uid":"net.minecraft","name":"Minecraft","versions":[{"version":"1.0","releaseTime":"2020-01-01T00:00:00Z","sha256":")" +
            oldHash + R"("},{"version":"2.0","releaseTime":"2020-01-02T00:00:00Z"}]})";
        QVERIFY(write("meta/net.minecraft/1.0.json", oldMeta));
        QVERIFY(write(root + "/instance.cfg",
                      "[General]\nInstanceType=OneSix\nname=rollback\nuuid=11111111-2222-3333-4444-555555555555\nUseLatestMinecraftVersion="
                      "true\nAutomaticJava=true\nOverrideJavaLocation=true\nJavaPath=/original/java\n"));
        QVERIFY(write(
            root + "/mmc-pack.json",
            R"({"formatVersion":1,"components":[{"uid":"net.minecraft","version":"1.0","cachedVersion":"1.0","cachedName":"Minecraft","important":true}]})"));
        QCOMPARE(APPLICATION->instances()->loadList(), InstanceList::NoError);
        auto* instance = APPLICATION->instances()->getInstanceById("rollback");
        QVERIFY(instance);
        auto* profile = instance->getPackProfile();
        profile->saveNow();
        const auto beforePack = read(root + "/mmc-pack.json");
        const auto beforeConfig = read(root + "/instance.cfg");
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (auto* socket = server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, &server, [socket, list, oldMeta] {
                    const auto request = socket->readAll();
                    QByteArray body;
                    if (request.startsWith("GET /net.minecraft/index.json "))
                        body = list;
                    else if (request.startsWith("GET /net.minecraft/1.0.json "))
                        body = oldMeta;
                    else if (request.startsWith("GET /index.json "))
                        body = R"({"formatVersion":1,"packages":[{"uid":"net.minecraft"}]})";
                    const auto status = body.isEmpty() ? "404 Not Found" : "200 OK";
                    socket->write(QByteArray("HTTP/1.1 ") + status + "\r\nContent-Length: " + QByteArray::number(body.size()) +
                                  "\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        const auto previous = APPLICATION->settings()->get("MetaURLOverride");
        APPLICATION->settings()->set("MetaURLOverride", QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort()));
        const auto restore = qScopeGuard([previous] { APPLICATION->settings()->set("MetaURLOverride", previous); });
        int envelopes = 0;
        Cli::setOutputSink({ .document = [&](const QJsonDocument&) { ++envelopes; }, .text = {} });
        const auto code = APPLICATION->processCommands({ Cli::Cmd::VersionChangeMc{ .id = "rollback", .version = "2.0" } });
        Cli::setOutputSink({});
        QVERIFY(code != Cli::ExitCode::OK);
        QCOMPARE(envelopes, 1);
        profile->saveNow();
        QCOMPARE(read(root + "/mmc-pack.json"), beforePack);
        QCOMPARE(read(root + "/instance.cfg"), beforeConfig);
        QCOMPARE(profile->getComponent("net.minecraft")->m_version, QStringLiteral("1.0"));
        QVERIFY(std::holds_alternative<UpdateActionNone>(profile->getComponent("net.minecraft")->getUpdateAction()));
#endif
    }

    void test_readOnlyDispatchPreservesWindowInput()
    {
        QWidget window;
        QLineEdit editor(&window);
        editor.setText("uncommitted edit");
        window.show();
        bool enabledDuringDispatch = false;
        Cli::setOutputSink({ .document = [&](const QJsonDocument&) { enabledDuringDispatch = window.isEnabled(); }, .text = {} });
        const auto code = APPLICATION->processCommands({ Cli::Cmd::Status{} });
        Cli::setOutputSink({});
        QCOMPARE(code, Cli::ExitCode::OK);
        QVERIFY(enabledDuringDispatch);
        QVERIFY(window.isEnabled());
        QCOMPARE(editor.text(), QStringLiteral("uncommitted edit"));
    }
};

int main(int argc, char** argv)
{
    QTemporaryDir directory;
    if (!directory.isValid()) {
        return 1;
    }
    const auto previous = QDir::currentPath();
    QFile config(directory.filePath("prismlauncher.cfg"));
    if (!config.open(QIODevice::WriteOnly)) {
        return 1;
    }
    config.write(
        "Language=en_US\nIgnoreJavaWizard=true\nUserAskedAboutAutomaticJavaDownload=true\n"
        "ApplicationTheme=system\nIconTheme=pe_colored\nMetaURLOverride=http://127.0.0.1:1/\n");
    config.close();
    Cli::Args args;
    // Skip first-run setup; dispatch still runs inside a real QApplication.
    args.commands.emplace_back(Cli::Cmd::Status{});
    args.dataPath = { std::filesystem::path(directory.path().toStdString()), Startup::DataPathSource::Commandline };
    int result;
    {
        Application application(argc, argv, args);
        CliApplicationTest test;
        result = QTest::qExec(&test, argc, argv);
    }
    QDir::setCurrent(previous);
    return result;
}

#include "CliApplication_test.moc"
