/**
 * Description: Debugger backend selector
 *
 *  SPDX-FileCopyrightText: 2022 Héctor Mesa Jiménez <wmj.py@gmx.com>
 *
 *  SPDX-License-Identifier: LGPL-2.0-or-later
 */
#pragma once

#include "backendinterface.h"

#include <QString>

#include <map>
#include <optional>

class QUrl;
template<typename T>
class QList;

struct DAPTargetConf;

class Backend final : public BackendInterface
{
    Q_OBJECT
public:
    Backend(QObject *parent);
    ~Backend() override;

    void runDebugger(const DAPTargetConf &conf, std::map<QUrl, QList<dap::SourceBreakpoint>>, QList<dap::FunctionBreakpoint> functionBreakpoints);

    [[nodiscard]] bool debuggerRunning() const override;
    [[nodiscard]] bool debuggerBusy() const override;
    [[nodiscard]] bool supportsMovePC() const override;
    [[nodiscard]] bool supportsRunToCursor() const override;
    [[nodiscard]] bool supportsFunctionBreakpoints() const override;
    [[nodiscard]] bool canSetBreakpoints() const override;
    [[nodiscard]] bool canMove() const override;
    [[nodiscard]] bool canContinue() const override;
    [[nodiscard]] QList<dap::ExceptionBreakpointsFilter> exceptionBreakpointFilters() const override;
    void setBreakpoints(const QUrl &url, const QList<dap::SourceBreakpoint> &breakpoints) override;
    void movePC(QUrl const &url, int line) override;
    void issueCommand(QString const &cmd) override;
    [[nodiscard]] QString targetName() const override;
    void setFileSearchPaths(const QStringList &paths) override;
    QList<dap::Module> modules();
    void setFunctionBreakpoints(const QList<dap::FunctionBreakpoint> &breakpoints) override;
    void setExceptionBreakpoints(const QStringList &filters) override;

    [[nodiscard]] bool canHotReload() const;
    [[nodiscard]] bool canHotRestart() const;

public Q_SLOTS:
    void slotInterrupt() override;
    void slotStepInto() override;
    void slotStepOver() override;
    void slotStepOut() override;
    void slotContinue() override;
    void slotKill() override;
    void slotReRun() override;
    QString slotPrintVariable(const QString &variable) override;
    void slotHotReload();
    void slotHotRestart();
    void slotQueryLocals(bool display) override;
    void changeStackFrame(int index) override;
    void changeThread(int thread) override;
    void requestVariables(int variablesReference) override;

private:
    void bind();
    void unbind();

    BackendInterface *m_debugger;
    std::optional<bool> m_displayQueryLocals = std::nullopt;
};
