// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/Recipe.h"

#include "core/Units.h"
#include "gui/ToolRegistry.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>

namespace sd {

namespace {
QString qs(const std::string& s) {
    return QString::fromStdString(s);
}
bool isText(ParamDef::Type t) {
    return t == ParamDef::Type::Text || t == ParamDef::Type::SaveFile;
}
} // namespace

QJsonObject recipeStep(const ITool& tool, const ParamValues& values, const ToolInput& in, bool selectionOnly) {
    QJsonObject step;
    const ToolInfo info = tool.info();
    step["tool"] = qs(info.id);
    step["name"] = qs(info.name);
    QJsonObject params;
    for (const ParamDef& p : tool.params()) {
        if (isText(p.type)) params[qs(p.id)] = qs(values.text(p.id));
        else if (p.type == ParamDef::Type::Real) params[qs(p.id)] = values.real(p.id);
        else params[qs(p.id)] = static_cast<qint64>(values.integer(p.id));
    }
    step["params"] = params;
    if (selectionOnly) {
        step["begin"] = QString::number(in.begin);
        step["end"] = QString::number(in.end);
    }
    if (in.hasBand) {
        step["band"] = QJsonArray{in.bandLow, in.bandHigh};
    }
    return step;
}

ParamValues recipeValues(const ITool& tool, const QJsonObject& step) {
    ParamValues values;
    const QJsonObject p = step["params"].toObject();
    for (const ParamDef& d : tool.params()) {
        const QJsonValue jv = p.value(qs(d.id));
        if (isText(d.type)) values.setText(d.id, jv.isString() ? jv.toString().toStdString() : d.defaultText);
        else if (d.type == ParamDef::Type::Real) values.setReal(d.id, jv.isDouble() ? jv.toDouble() : d.defaultReal);
        else values.set(d.id, jv.isDouble() ? jv.toInteger() : d.defaultValue);
    }
    return values;
}

QStringList describeRecipe(const QJsonArray& steps) {
    QStringList lines;
    int n = 1;
    for (const auto& v : steps) {
        const QJsonObject s = v.toObject();
        QStringList params;
        const QJsonObject p = s["params"].toObject();
        for (auto it = p.begin(); it != p.end(); ++it) {
            QString value;
            if (it.value().isString()) value = it.value().toString();
            else value = QString::fromStdString(formatSI(it.value().toDouble(), 6));
            params << QStringLiteral("%1 %2").arg(it.key(), value);
        }
        QString line = QStringLiteral("%1. %2").arg(n++).arg(s["name"].toString());
        if (!params.isEmpty()) line += QStringLiteral(" (") + params.join(QStringLiteral(", ")) + QLatin1Char(')');
        if (s.contains("begin")) line += QObject::tr(", samples %1-%2 only").arg(s["begin"].toString(), s["end"].toString());
        if (s.contains("band")) {
            const QJsonArray b = s["band"].toArray();
            line += QObject::tr(", band %1 .. %2")
                        .arg(QString::fromStdString(formatFrequency(b[0].toDouble(), 6)),
                             QString::fromStdString(formatFrequency(b[1].toDouble(), 6)));
        }
        lines << line;
    }
    return lines;
}

QString checkRecipe(const ToolRegistry& tools, const QJsonArray& steps) {
    if (steps.isEmpty()) return QObject::tr("The recipe has no steps.");
    for (const auto& v : steps) {
        const QJsonObject s = v.toObject();
        if (!tools.find(s["tool"].toString().toStdString())) {
            return QObject::tr("The tool \"%1\" (%2) is not available. Is its plugin loaded?")
                .arg(s["name"].toString(), s["tool"].toString());
        }
    }
    return {};
}

RecipeResult runRecipe(const ToolRegistry& tools, const QJsonArray& steps, std::shared_ptr<const SignalSource> input,
                       const SignalInfo& inputInfo, std::map<std::string, double> measurements, JobControl& control) {
    RecipeResult result;
    std::shared_ptr<const SignalSource> current = std::move(input);
    SignalInfo info = inputInfo;
    int n = 0;
    for (const auto& v : steps) {
        ++n;
        if (control.cancelled()) return result;
        const QJsonObject s = v.toObject();
        const ITool* tool = tools.find(s["tool"].toString().toStdString());
        if (!tool) {
            result.error = "Step " + std::to_string(n) + ": tool " + s["tool"].toString().toStdString() + " not available.";
            return result;
        }
        const ParamValues values = recipeValues(*tool, s);
        const SamplePos size = current->sampleCount();
        ToolInput in{*current, info, 0, size, false, 0.0, 0.0, measurements};
        if (s.contains("begin")) {
            in.begin = std::min<SamplePos>(size, s["begin"].toString().toULongLong());
            in.end = std::min<SamplePos>(size, s["end"].toString().toULongLong());
        }
        if (s.contains("band")) {
            const QJsonArray b = s["band"].toArray();
            in.hasBand = true;
            in.bandLow = b[0].toDouble();
            in.bandHigh = b[1].toDouble();
        }
        const std::string invalid = tool->validate(values, in);
        if (!invalid.empty()) {
            result.error = "Step " + std::to_string(n) + " (" + tool->info().name + "): " + invalid;
            return result;
        }
        SignalWriter writer;
        ToolOutput out{writer, info, {}, {}, {}, 0, {}, {}, {}};
        tool->run(in, values, out, control);
        if (control.cancelled()) return result;
        if (!out.report.empty()) {
            result.report += "== " + std::to_string(n) + ". " + tool->info().name + " ==\n" + out.report + "\n";
        }
        for (const auto& [k, val] : out.measurements) measurements[k] = val;
        if (!out.bits.empty()) {
            result.bits = std::make_shared<BitBuffer>(std::move(out.bits));
            result.bitsPerSymbol = out.bitsPerSymbol;
        }
        if (!out.constellation.empty()) result.constellation = out.constellation;
        if (writer.sampleCount() > 0) {
            current = writer.finish(tool->info().name);
            info = out.info;
            result.samples = current;
            result.info = info;
            // Measurements of the input (carrier, band) do not apply to a new signal, except the symbol rate.
            std::map<std::string, double> keep;
            if (measurements.count("symbol_rate")) keep["symbol_rate"] = measurements["symbol_rate"];
            measurements = keep;
        }
    }
    result.measurements = measurements;
    return result;
}

QString recipesFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/recipes");
}

bool saveRecipe(const QString& folder, const QString& name, const QJsonArray& steps, QString* error) {
    QDir().mkpath(folder);
    QString safe = name;
    safe.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    QFile f(folder + QLatin1Char('/') + safe + QStringLiteral(".sigdigger-recipe"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = f.errorString();
        return false;
    }
    const QJsonObject root{{"format", "sigdigger-recipe"}, {"version", 1}, {"name", name}, {"steps", steps}};
    f.write(QJsonDocument(root).toJson());
    return true;
}

QList<QPair<QString, QString>> listRecipes(const QString& folder) {
    QList<QPair<QString, QString>> out;
    const QDir dir(folder);
    for (const QFileInfo& fi : dir.entryInfoList({QStringLiteral("*.sigdigger-recipe")}, QDir::Files, QDir::Name)) {
        QFile f(fi.absoluteFilePath());
        QString name = fi.completeBaseName();
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            if (o.contains("name")) name = o["name"].toString();
        }
        out.append({name, fi.absoluteFilePath()});
    }
    return out;
}

QJsonArray loadRecipe(const QString& path, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return {};
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (o["format"].toString() != QStringLiteral("sigdigger-recipe")) {
        if (error) *error = QObject::tr("Not a SigDigger recipe file.");
        return {};
    }
    return o["steps"].toArray();
}

} // namespace sd
