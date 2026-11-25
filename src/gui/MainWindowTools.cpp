// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: tools, recipes and background jobs.
#include "gui/MainWindow.h"

#include "core/Paths.h"
#include "core/Units.h"
#include "gui/ConstellationView.h"
#include "gui/OpenRawDialog.h"
#include "gui/Playback.h"
#ifdef SIGDIGGER_HAVE_DVBS2
#include "gui/Dvbs2Monitor.h"
#include "gui/Dvbs2Panel.h"
#endif
#include "gui/Panels.h"
#include "gui/Recipe.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/Theme.h"
#include "gui/TimeView.h"
#include "gui/ToolDialog.h"
#include "gui/ToolRegistry.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>

#include <cmath>

#include "gui/MainWindowUtil.h"

namespace sd {

using namespace mainwindow;

ToolInput MainWindow::makeInput(const Document& d) const {
    ToolInput in{*d.source, d.model->info(), 0, d.model->sampleCount(), d.model->hasBand(), d.model->bandLow(), d.model->bandHigh(),
                 d.measurements};
    const double r = d.model->cursorRate();
    if (r > 0) in.measurements["cursor_rate"] = r;
    else in.measurements.erase("cursor_rate");
    return in;
}

void MainWindow::runToolById(const QString& id) {
    if (const ITool* t = m_tools->find(id.toStdString())) runTool(t);
}

void MainWindow::runTool(const ITool* tool) {
    Document* d = current();
    if (!d) {
        QMessageBox::information(this, tr("Tools"), tr("Open a signal first."));
        return;
    }
    if (jobRunning()) {
        QMessageBox::information(this, tr("Tools"), tr("Another job is running."));
        return;
    }
    const ToolInput in = makeInput(*d);
    const auto viewStart = static_cast<SamplePos>(std::max(0.0, std::floor(d->model->viewStart())));
    const auto viewEnd = static_cast<SamplePos>(std::min(static_cast<double>(d->model->sampleCount()), std::ceil(d->model->viewEnd())));
    ToolDialog dialog(*tool, in, d->model->selectionStart(), d->model->selectionEnd(), this, viewStart, viewEnd);
    if (dialog.exec() != QDialog::Accepted) return;
    SamplePos begin = 0, end = 0;
    dialog.range(begin, end);
    if (begin == 0 && end == d->model->sampleCount()) end = 0; // whole signal
    runToolOnRange(*tool, dialog.values(), begin, end);
}

bool MainWindow::runToolWith(const ITool& tool, const ParamValues& values, bool selectionOnly) {
    Document* d = current();
    if (!d) return false;
    if (selectionOnly && d->model->hasSelection()) {
        return runToolOnRange(tool, values, d->model->selectionStart(), d->model->selectionEnd());
    }
    return runToolOnRange(tool, values, 0, 0);
}

bool MainWindow::runToolOnRange(const ITool& tool, const ParamValues& values, SamplePos begin, SamplePos end) {
    Document* d = current();
    if (!d || jobRunning()) return false;
    m_playback->pause();
    ToolInput in = makeInput(*d);
    const bool part = end > begin;
    if (part) {
        in.begin = std::min<SamplePos>(begin, d->model->sampleCount());
        in.end = std::min<SamplePos>(end, d->model->sampleCount());
    }
    const QJsonObject step = recipeStep(tool, values, in, part);
    auto task = std::make_shared<Task>();
    task->label = qs(tool.info().name);
    auto src = d->source;
    auto writer = std::make_shared<SignalWriter>();
    auto out = std::make_shared<ToolOutput>(ToolOutput{*writer, in.info, {}, {}, {}, 0, {}, {}, {}});
    auto samples = std::make_shared<std::shared_ptr<const SignalSource>>();
    const ITool* toolPtr = &tool;
    Task* t = task.get();
    // The input refers to the source by reference: keep it alive in the closure.
    task->work = [=]() {
        ToolInput input{*src, in.info, in.begin, in.end, in.hasBand, in.bandLow, in.bandHigh, in.measurements};
        toolPtr->run(input, values, *out, *t->control);
        if (!t->control->cancelled() && writer->sampleCount() > 0) *samples = writer->finish(toolPtr->info().name);
    };
    Document* source = d;
    task->done = [this, source, step, samples, out, name = qs(tool.info().name)] { toolFinished(source, name, step, *samples, *out); };
    return startTask(task);
}

void MainWindow::toolFinished(Document* source, const QString& toolName, const QJsonObject& step,
                              std::shared_ptr<const SignalSource> samples, const ToolOutput& out) {
    // The source tab may have been closed meanwhile (not possible while a job runs, but be safe).
    bool alive = false;
    for (auto& d : m_docs) alive = alive || d.get() == source;
    if (!alive) return;
    for (const auto& [k, v] : out.measurements) source->measurements[k] = v;
    if (!out.annotations.empty()) source->model->addAnnotations(out.annotations);
    QString heading = QStringLiteral("== %1 ==\n").arg(toolName);
    if (samples) {
        QJsonArray recipe = source->recipe;
        recipe.append(step);
        const QString title = out.outputName.empty() ? toolName : qs(out.outputName);
        const int index = addDerivedDocument(samples, out.info, title, tr("%1 of %2").arg(toolName, source->title), recipe);
        Document* d = m_docs[static_cast<std::size_t>(index)].get();
        if (!out.bits.empty()) {
            d->bits = std::make_shared<BitBuffer>(out.bits);
            d->bitsPerSymbol = out.bitsPerSymbol;
        }
        if (!out.constellation.empty()) d->model->setConstellation(out.constellation);
        if (out.measurements.count("symbol_rate")) d->measurements["symbol_rate"] = out.measurements.at("symbol_rate");
        if (!out.report.empty()) {
            d->report = heading + qs(out.report);
            source->report += heading + qs(out.report) + QLatin1Char('\n');
        }
        setCurrentDocument(index);
        onTabChanged(index); // refresh the panels with the new tab's report and measurements
        if (!out.report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
    } else {
        // Analysis steps are part of the tab's flow too: replaying the recipe repeats them (and their reports).
        source->recipe.append(step);
        if (!out.constellation.empty()) source->model->setConstellation(out.constellation);
        if (!out.report.empty()) source->report += heading + qs(out.report) + QLatin1Char('\n');
        if (source == current()) {
            m_report->setText(source->report);
            m_measurements->setMeasurements(source->measurements);
        }
        if (!out.report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
        if (!out.constellation.empty()) {
            m_constellationDock->show();
            m_constellationDock->raise();
        }
        if (out.report.empty() && out.annotations.empty()) {
            statusBar()->showMessage(tr("%1: no output").arg(toolName), 4000);
        }
    }
    updateActions();
    updateStatus();
}

void MainWindow::showPlugins() {
    QString text = m_tools->messages().isEmpty() ? tr("No plugin libraries were found.") : m_tools->messages().join(QLatin1Char('\n'));
    text += tr("\n\nPlugin folders:\n") + ToolRegistry::defaultPluginFolders().join(QLatin1Char('\n'));
    QMessageBox::information(this, tr("Plugins"), text);
}

void MainWindow::saveRecipeOfTab() {
    Document* d = current();
    if (!d || d->recipe.isEmpty()) {
        QMessageBox::information(this, tr("Save Recipe"), tr("This tab was not made by tools, so there is no recipe to save."));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save Recipe"),
                                               tr("Steps:\n%1\n\nRecipe name:").arg(describeRecipe(d->recipe).join(QLatin1Char('\n'))),
                                               QLineEdit::Normal, d->title, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    QString err;
    if (!saveRecipe(recipesFolder(), name.trimmed(), d->recipe, &err)) QMessageBox::warning(this, tr("Save Recipe"), err);
    else statusBar()->showMessage(tr("Recipe \"%1\" saved").arg(name.trimmed()), 4000);
}

void MainWindow::runSavedRecipe(const QString& path) {
    QString err;
    const QJsonArray steps = loadRecipe(path, &err);
    if (steps.isEmpty()) {
        QMessageBox::warning(this, tr("Run Recipe"), err.isEmpty() ? tr("The recipe is empty.") : err);
        return;
    }
    if (!current()) {
        QMessageBox::information(this, tr("Run Recipe"), tr("Open a signal first."));
        return;
    }
    if (QMessageBox::question(this, tr("Run Recipe"),
                              tr("Run these steps on \"%1\"?\n\n%2").arg(current()->title, describeRecipe(steps).join(QLatin1Char('\n')))) !=
        QMessageBox::Yes) {
        return;
    }
    runRecipeSteps(steps, QFileInfo(path).completeBaseName());
}

bool MainWindow::runRecipeSteps(const QJsonArray& steps, const QString& name) {
    Document* d = current();
    if (!d || jobRunning()) return false;
    const QString problem = checkRecipe(*m_tools, steps);
    if (!problem.isEmpty()) {
        QMessageBox::warning(this, tr("Run Recipe"), problem);
        return false;
    }
    auto task = std::make_shared<Task>();
    task->label = tr("Recipe %1").arg(name);
    auto src = d->source;
    const SignalInfo info = d->model->info();
    const auto meas = d->measurements;
    auto result = std::make_shared<RecipeResult>();
    Task* t = task.get();
    const ToolRegistry* tools = m_tools.get();
    task->work = [=] { *result = runRecipe(*tools, steps, src, info, meas, *t->control); };
    Document* source = d;
    task->done = [this, result, source, steps, name] {
        bool alive = false;
        for (auto& doc : m_docs) alive = alive || doc.get() == source;
        if (!alive) return;
        if (!result->error.empty()) {
            QMessageBox::warning(this, tr("Run Recipe"), qs(result->error));
            return;
        }
        if (result->samples) {
            QJsonArray recipe = source->recipe;
            for (const auto& s : steps) recipe.append(s);
            const int index = addDerivedDocument(result->samples, result->info, name, tr("Recipe %1 on %2").arg(name, source->title), recipe);
            Document* doc = m_docs[static_cast<std::size_t>(index)].get();
            doc->bits = result->bits;
            doc->bitsPerSymbol = result->bitsPerSymbol;
            doc->report = qs(result->report);
            doc->measurements = result->measurements;
            if (!result->constellation.empty()) doc->model->setConstellation(result->constellation);
            setCurrentDocument(index);
            onTabChanged(index);
        } else {
            source->report += qs(result->report);
            for (const auto& [k, v] : result->measurements) source->measurements[k] = v;
            if (source == current()) m_report->setText(source->report);
        }
        if (!result->report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
        updateActions();
        updateStatus();
    };
    return startTask(task);
}

bool MainWindow::jobRunning() const {
    return m_task != nullptr;
}

bool MainWindow::startTask(std::shared_ptr<Task> task) {
    if (m_task) return false;
    m_task = task;
    m_jobProgress->setValue(0);
    m_jobProgress->setFormat(task->label + QStringLiteral(" %p%"));
    m_jobProgress->show();
    m_jobCancel->show();
    Task* t = task.get();
    m_jobThread = std::thread([t] {
        try {
            t->work();
        } catch (const std::exception& e) {
            t->error = e.what();
        } catch (...) {
            t->error = "unknown error";
        }
        t->finished = true;
    });
    m_jobTimer->start();
    return true;
}

void MainWindow::onJobTick() {
    if (!m_task) {
        m_jobTimer->stop();
        return;
    }
    m_jobProgress->setValue(static_cast<int>(m_task->control->fraction() * 1000));
    if (!m_task->finished) return;
    m_jobTimer->stop();
    m_jobThread.join();
    std::shared_ptr<Task> task = std::move(m_task);
    m_task.reset();
    m_jobProgress->hide();
    m_jobCancel->hide();
    if (task->control->cancelled()) {
        statusBar()->showMessage(tr("%1 cancelled").arg(task->label), 4000);
        return;
    }
    if (!task->error.empty()) {
        QMessageBox::warning(this, task->label, tr("Failed: %1").arg(qs(task->error)));
        return;
    }
    if (task->done) task->done();
}

void MainWindow::cancelJob() {
    if (m_task) m_task->control->cancel();
}

bool MainWindow::waitForJob(int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (m_task && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (m_task && m_task->finished) onJobTick();
    }
    return !m_task;
}

} // namespace sd
