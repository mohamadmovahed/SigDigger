// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: Python scripting (console, script tools, running scripts).
#include "gui/MainWindow.h"

#include "gui/ConsolePanel.h"
#include "gui/MainWindowUtil.h"
#include "gui/ToolRegistry.h"
#include "python/PythonEngine.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QMenu>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUrl>

#include <algorithm>

namespace sd {

using namespace mainwindow;

QStringList MainWindow::scriptFolders() {
    QStringList folders{QCoreApplication::applicationDirPath() + "/scripts",
                        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/scripts"};
    const QString env = qEnvironmentVariable("SIGDIGGER_SCRIPT_PATH");
    if (!env.isEmpty()) folders += env.split(QDir::listSeparator(), Qt::SkipEmptyParts);
    return folders;
}

void MainWindow::setupPython() {
    PythonEngine::setModuleDirectory(QCoreApplication::applicationDirPath().toUtf8().toStdString());
    auto& engine = PythonEngine::instance();
    std::string error;
    if (!engine.initialize(&error)) {
        m_tools->addMessages({tr("Python scripting: not available (%1)").arg(qs(error))});
        return;
    }
    PythonEngine::Host host;
    host.currentSignal = [this]() -> std::shared_ptr<const SignalSource> {
        const Document* d = current();
        return d ? d->source : nullptr;
    };
    host.info = [this] {
        const SignalModel* m = currentModel();
        return m ? m->info() : SignalInfo{};
    };
    host.selection = [this] {
        const SignalModel* m = currentModel();
        if (!m || !m->hasSelection()) return std::pair<SamplePos, SamplePos>{0, 0};
        return std::pair<SamplePos, SamplePos>{m->selectionStart(), m->selectionEnd()};
    };
    host.band = [this] {
        const SignalModel* m = currentModel();
        if (!m || !m->hasBand()) return std::pair<double, double>{0.0, 0.0};
        return std::pair<double, double>{m->bandLow(), m->bandHigh()};
    };
    host.view = [this] {
        const SignalModel* m = currentModel();
        return m ? std::pair<double, double>{m->viewStart(), m->viewLength()} : std::pair<double, double>{0.0, 0.0};
    };
    host.measurements = [this] { return currentMeasurements(); };
    host.openSignal = [this](std::shared_ptr<const SignalSource> src, const SignalInfo& info, const std::string& name) {
        addDerivedDocument(std::move(src), info, qs(name), tr("Created from the Python console"));
    };
    host.select = [this](SamplePos start, SamplePos end) {
        SignalModel* m = currentModel();
        if (!m) throw std::runtime_error("No signal is open");
        if (end > start) {
            m->setSelection(start, end);
        } else {
            m->clearSelection();
        }
    };
    host.setBand = [this](double low, double high) {
        SignalModel* m = currentModel();
        if (!m) throw std::runtime_error("No signal is open");
        if (high > low) {
            m->setBand(low, high);
        } else {
            m->clearBand();
        }
    };
    host.setView = [this](double start, double length) {
        SignalModel* m = currentModel();
        if (!m) throw std::runtime_error("No signal is open");
        m->setView(start, length);
    };
    host.annotate = [this](const Annotation& a) {
        SignalModel* m = currentModel();
        if (!m) throw std::runtime_error("No signal is open");
        m->addAnnotations({a});
    };
    engine.setHost(host);
    reloadPythonTools();
}

void MainWindow::addPythonMenu() {
    QMenu* python = m_toolsMenu->addMenu(tr("P&ython"));
    python->addAction(tr("Python &Console"), QKeySequence(tr("Ctrl+Shift+P")), this, [this] {
        m_consoleDock->show();
        m_consoleDock->raise();
        m_console->focusInput();
    });
    python->addAction(tr("&Run Python Script..."), this, &MainWindow::runPythonScript);
    python->addAction(tr("Re&load Python Tools"), this, &MainWindow::reloadPythonTools);
    python->addAction(tr("Open &Scripts Folder"), this, [] {
        const QString dir = scriptFolders().value(1);
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    if (!PythonEngine::instance().isAvailable()) {
        std::string why;
        PythonEngine::instance().initialize(&why);
        python->setTitle(tr("Python (not available)"));
        python->setToolTip(qs(why));
        python->setToolTipsVisible(true);
        for (QAction* a : python->actions()) a->setEnabled(false);
        python->actions().first()->setEnabled(true); // the console says why
    }
}

void MainWindow::reloadPythonTools() {
    auto& engine = PythonEngine::instance();
    if (!engine.isAvailable()) return;
    if (jobRunning()) {
        statusBar()->showMessage(tr("Wait for the running task before reloading Python tools"), 3000);
        return;
    }
    for (const std::string& id : m_pythonToolIds) m_tools->remove(id);
    m_pythonToolIds.clear();

    struct Collect : ToolSink {
        std::vector<std::unique_ptr<ITool>> tools;
        void add(std::unique_ptr<ITool> t) override { tools.push_back(std::move(t)); }
    } collect;
    std::vector<std::string> folders;
    for (const QString& f : scriptFolders()) folders.push_back(f.toUtf8().toStdString());
    QStringList messages;
    for (const std::string& m : engine.loadToolScripts(folders, collect)) messages << qs(m);
    for (auto& tool : collect.tools) {
        const std::string id = tool->info().id;
        const std::size_t before = m_tools->tools().size();
        m_tools->add(std::move(tool));
        if (m_tools->tools().size() > before) m_pythonToolIds.push_back(id);
    }
    m_tools->addMessages(messages);
    if (m_toolsMenu) {
        buildToolsMenu();
        statusBar()->showMessage(tr("Loaded %n Python tool(s)", nullptr, static_cast<int>(m_pythonToolIds.size())), 3000);
    }
    if (m_console) {
        for (const QString& m : messages) {
            if (m.contains(QStringLiteral("error"))) m_console->appendOutput(m + '\n');
        }
    }
}

void MainWindow::runPythonScript() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Run Python Script"), scriptFolders().value(1),
                                                      tr("Python scripts (*.py)"));
    if (path.isEmpty()) return;
    m_consoleDock->show();
    m_consoleDock->raise();
    m_console->appendOutput(tr("# running %1\n").arg(QDir::toNativeSeparators(path)));
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const std::string out = PythonEngine::instance().runFile(path.toUtf8().toStdString());
    QApplication::restoreOverrideCursor();
    m_console->appendOutput(qs(out));
}

} // namespace sd
