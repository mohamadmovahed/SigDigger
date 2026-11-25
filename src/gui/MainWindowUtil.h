// SPDX-License-Identifier: GPL-3.0-or-later
// Small helpers shared by the MainWindow*.cpp files (not part of the public interface).
#pragma once

#include "core/Types.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QStandardPaths>
#include <QString>

#include <string>
#include <vector>

namespace sd::mainwindow {

inline QString qs(const std::string& s) {
    return QString::fromStdString(s);
}

constexpr int kMaxRecent = 12;

inline QString fileFilter() {
    return QObject::tr("Signal files (*.sigmf-meta *.sigmf-data *.wav *.cf32 *.cfile *.fc32 *.cs16 *.ci16 *.sc16 *.cs8 *.ci8 "
                       "*.sc8 *.cu8 *.u8 *.cf64 *.rf32 *.ri16 *.ri8 *.raw *.iq *.bin *.dat);;All files (*)");
}

inline QJsonArray annotationsToJson(const std::vector<Annotation>& anns) {
    QJsonArray a;
    for (const Annotation& x : anns) {
        a.append(QJsonObject{{"start", QString::number(x.start)},
                             {"length", QString::number(x.length)},
                             {"freqLow", x.freqLow},
                             {"freqHigh", x.freqHigh},
                             {"label", qs(x.label)},
                             {"comment", qs(x.comment)}});
    }
    return a;
}

inline std::vector<Annotation> annotationsFromJson(const QJsonArray& a) {
    std::vector<Annotation> out;
    for (const auto& v : a) {
        const QJsonObject o = v.toObject();
        Annotation x;
        x.start = o["start"].toString().toULongLong();
        x.length = o["length"].toString().toULongLong();
        x.freqLow = o["freqLow"].toDouble();
        x.freqHigh = o["freqHigh"].toDouble();
        x.label = o["label"].toString().toStdString();
        x.comment = o["comment"].toString().toStdString();
        out.push_back(x);
    }
    return out;
}

inline QString projectPathFor(const QString& dataPath, bool fallback) {
    if (!fallback) return dataPath + QStringLiteral(".sigdigger");
    const QByteArray hash = QCryptographicHash::hash(QFileInfo(dataPath).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1).toHex();
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/projects/") +
           QFileInfo(dataPath).fileName() + QLatin1Char('-') + QString::fromLatin1(hash.left(12)) + QStringLiteral(".sigdigger");
}


} // namespace sd::mainwindow
