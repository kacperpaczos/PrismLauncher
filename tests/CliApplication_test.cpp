// SPDX-License-Identifier: GPL-3.0-only
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

#include "Application.h"
#include "cli/Commands.h"
#include "cli/Output.h"

class CliApplicationTest : public QObject {
    Q_OBJECT
   private slots:
    void initTestCase() { QTRY_COMPARE_WITH_TIMEOUT(APPLICATION->status(), Application::Initialized, 15000); }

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
