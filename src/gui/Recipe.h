// SPDX-License-Identifier: GPL-3.0-or-later
// Tool recipes ("flows"): the chain of tools (with their settings) that produced a tab, saved as JSON and run
// again on other recordings in one go, e.g. extract channel -> resample -> PSK demodulator.
#pragma once

#include "plugin_api/SigDiggerPlugin.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <memory>

namespace sd {

class ToolRegistry;

/// One step: the tool, its settings, and the range / band it ran on when only the selection was used.
QJsonObject recipeStep(const ITool& tool, const ParamValues& values, const ToolInput& input, bool selectionOnly);

/// Readable one-line description of each step, e.g. "1. Extract Channel (center 12.5 kHz, bw 25 kHz)".
QStringList describeRecipe(const QJsonArray& steps);

/// Reads a step's parameter values (missing ones get the tool's defaults).
ParamValues recipeValues(const ITool& tool, const QJsonObject& step);

struct RecipeResult {
    std::shared_ptr<const SignalSource> samples; ///< output of the last step that produced samples (null if none)
    SignalInfo info;
    std::string report;          ///< reports of all steps, with headings
    std::shared_ptr<BitBuffer> bits; ///< bits of the last step that produced bits
    unsigned bitsPerSymbol = 0;
    std::vector<cf> constellation;
    std::map<std::string, double> measurements;
    std::string error;
};

/// Checks that every tool of the recipe is available. Returns an error message or "".
QString checkRecipe(const ToolRegistry& tools, const QJsonArray& steps);

/// Runs the steps one after another (on a worker thread): each step reads the previous step's output. Measurements
/// (symbol rate, carrier) carry over from step to step.
RecipeResult runRecipe(const ToolRegistry& tools, const QJsonArray& steps, std::shared_ptr<const SignalSource> input,
                       const SignalInfo& info, std::map<std::string, double> measurements, JobControl& control);

/// Saved recipes: <folder>/<name>.sigdigger-recipe (JSON). The default folder is in the user's app data.
QString recipesFolder();
bool saveRecipe(const QString& folder, const QString& name, const QJsonArray& steps, QString* error = nullptr);
/// Name -> file path, sorted by name.
QList<QPair<QString, QString>> listRecipes(const QString& folder);
QJsonArray loadRecipe(const QString& path, QString* error = nullptr);

} // namespace sd
