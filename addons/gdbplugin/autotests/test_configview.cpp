/*
    SPDX-FileCopyrightText: 2026 Dinesh Yadav <ydvvdinesh01@gmail.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "../target_json_keys.h"
#include "kateapptest.h"

#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QTest>

#include <memory>

using namespace Qt::StringLiterals;

class ConfigViewTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        m_app = std::make_unique<KateAppTest>(QStringList{u"kategdbplugin"_s, u"kateprojectplugin"_s});
    }

    void cleanupTestCase()
    {
        m_app.reset();
    }

    void testLaunchJsonTargetsInConfigView()
    {
        const QString mainPath = m_app->writeFile(u"main.cpp"_s, u"int main() { return 0; }\n"_s);
        QVERIFY(!mainPath.isEmpty());
        const QDir baseDir(QFileInfo(mainPath).absolutePath());

        QVERIFY(!m_app->writeFile(u".kateproject"_s, u"{\"name\":\"testproj\"}\n"_s).isEmpty());
        QVERIFY(!m_app->writeFile(u"pubspec.yaml"_s, u"name: my_app\ndependencies:\n  flutter:\n    sdk: flutter\n"_s).isEmpty());
        QVERIFY(!m_app
                     ->writeFile(u".vscode/launch.json"_s,
                                 uR"({
            // Launch config with comments and trailing commas
            "configurations": [
                {
                    "name": "Debug App",
                    "type": "cppdbg",
                    "request": "launch",
                    "program": "${workspaceFolder}/build/${workspaceFolderBasename}",
                    "cwd": "${workspaceFolder}/build",
                    "args": ["--cfg", "${workspaceFolder}/cfg.json",],
                },
                {
                    "name": "Flutter App",
                    "type": "dart",
                    "request": "launch",
                },
            ],
        })"_s)
                     .isEmpty());

        QVERIFY(m_app->openFile(mainPath));
        QVERIFY(m_app->showToolView(u"Debug View"_s));

        QWidget *debugToolView = m_app->toolView(u"Debug View"_s);
        QVERIFY(debugToolView);

        auto *targetCombo = debugToolView->findChild<QComboBox *>(u"targetCombo"_s);
        QVERIFY(targetCombo);
        QTRY_VERIFY_WITH_TIMEOUT(targetCombo->findText(u"Debug App"_s) != -1, 10000);

        const int debugIdx = targetCombo->findText(u"Debug App"_s);
        QVERIFY(debugIdx != -1);
        const QJsonObject debugObj = targetCombo->itemData(debugIdx).toJsonObject();
        QCOMPARE(debugObj.value(TargetKeys::F_FILE).toString(), baseDir.absolutePath() + u"/build/"_s + baseDir.dirName());
        QCOMPARE(debugObj.value(TargetKeys::F_WORKDIR).toString(), baseDir.absolutePath() + u"/build"_s);
        QCOMPARE(debugObj.value(TargetKeys::F_ARGS).toString(), u"--cfg "_s + baseDir.absolutePath() + u"/cfg.json"_s);
        QCOMPARE(debugObj.value(TargetKeys::F_DEBUGGER).toString(), u"cppdbg"_s);

        const int flutterIdx = targetCombo->findText(u"Flutter App"_s);
        QVERIFY(flutterIdx != -1);
        const QJsonObject flutterObj = targetCombo->itemData(flutterIdx).toJsonObject();
        QCOMPARE(flutterObj.value(TargetKeys::F_DEBUGGER).toString(), u"flutter"_s);
    }

private:
    std::unique_ptr<KateAppTest> m_app;
};

QTEST_MAIN(ConfigViewTest)

#include "test_configview.moc"
