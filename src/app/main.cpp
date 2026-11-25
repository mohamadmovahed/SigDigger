// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/MainWindow.h"
#include "gui/Playback.h"
#include "core/Units.h"
#include "gui/Theme.h"
#include "python/PythonEngine.h"
#include "sdr/SdrDevice.h"

#include <QAction>
#include <QApplication>
#include <QCommandLineParser>
#include <QSettings>
#include <QTimer>

#include <cstdio>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("SigDigger");
    QApplication::setApplicationName("SigDigger");
    QApplication::setApplicationVersion(SIGDIGGER_VERSION);
    QApplication::setWindowIcon(sd::appIcon());
    sd::applyTheme(static_cast<sd::ThemeMode>(QSettings().value("view/theme", 0).toInt()));

    QCommandLineParser parser;
    parser.setApplicationDescription("IQ signal analyzer");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument("files", "Signal files to open (raw IQ, SigMF, WAV)", "[files...]");
    const QCommandLineOption shot("screenshot", "Save a picture of the window to <file> after opening the files, then exit",
                                  "file");
    const QCommandLineOption size("size", "Window size for --screenshot, e.g. 1400x900", "WxH", "1400x900");
    const QCommandLineOption waterfall("waterfall", "Start in the waterfall layout");
    const QCommandLineOption windowSeconds("window", "Show a time window of this many seconds (e.g. 0.1)", "seconds");
    const QCommandLineOption live("live",
                                  "Start receiving: <backend>[:<device arguments>], e.g. Simulated, SoapySDR:driver=rtlsdr or "
                                  "IIO:ip:192.168.2.1",
                                  "device");
    const QCommandLineOption liveRate("rate", "Sample rate for --live (default 2.4M)", "S/s", "2.4M");
    const QCommandLineOption liveFreq("frequency", "Center frequency for --live (default 100M)", "Hz", "100M");
    const QCommandLineOption selfTest("python-self-test", "Check that Python scripting with NumPy works, then exit");
    parser.addOptions({shot, size, waterfall, windowSeconds, live, liveRate, liveFreq, selfTest});
    parser.process(app);

    if (parser.isSet(selfTest)) {
        sd::PythonEngine::setModuleDirectory(QCoreApplication::applicationDirPath().toUtf8().toStdString());
        std::string error;
        if (!sd::PythonEngine::instance().initialize(&error)) {
            std::fprintf(stderr, "Python is not available: %s\n", error.c_str());
            return 1;
        }
        const std::string out = sd::PythonEngine::instance().execute(
            "import sys, numpy; print('Python', sys.version.split()[0], 'NumPy', numpy.__version__, 'from', sys.prefix)");
        std::fputs(out.c_str(), stdout);
        return out.rfind("Python ", 0) == 0 ? 0 : 1;
    }

    sd::MainWindow window;
    if (parser.isSet(shot)) {
        const QStringList wh = parser.value(size).split(QLatin1Char('x'));
        if (wh.size() == 2) window.resize(wh[0].toInt(), wh[1].toInt());
    }
    window.show();
    for (const QString& f : parser.positionalArguments()) window.openFile(f, !parser.isSet(shot));
    if (parser.isSet(live)) {
        const QString spec = parser.value(live);
        const QString name = spec.section(QLatin1Char(':'), 0, 0);
        const QString args = spec.section(QLatin1Char(':'), 1);
        sd::SdrSettings s;
        const bool ok = sd::parseSI(parser.value(liveRate).toStdString(), s.sampleRate) &&
                        sd::parseSI(parser.value(liveFreq).toStdString(), s.centerFrequency);
        sd::SdrBackend* backend = nullptr;
        for (const auto& b : window.sdrBackends()) {
            if (QString::fromStdString(b->name()).compare(name, Qt::CaseInsensitive) == 0) backend = b.get();
        }
        QString error = ok ? QString() : QStringLiteral("bad --rate or --frequency");
        if (!backend) error = QStringLiteral("no backend \"%1\"").arg(name);
        if (error.isEmpty() && window.openLive(*backend, args, s, 2.0, &error) < 0) backend = nullptr;
        if (!error.isEmpty()) std::fprintf(stderr, "--live: %s\n", error.toLocal8Bit().constData());
    }
    if (parser.isSet(windowSeconds)) window.playback()->setWindowSeconds(parser.value(windowSeconds).toDouble());
    if (parser.isSet(waterfall)) {
        for (QAction* a : window.findChildren<QAction*>()) {
            if (a->shortcut() == QKeySequence(QStringLiteral("Ctrl+2"))) a->trigger();
        }
    }
    if (parser.isSet(shot)) {
        const QString out = parser.value(shot);
        QTimer::singleShot(3000, &window, [&window, out] {
            const bool ok = window.grab().save(out);
            std::fprintf(ok ? stdout : stderr, "%s %s\n", ok ? "saved" : "cannot save", out.toLocal8Bit().constData());
            QApplication::exit(ok ? 0 : 1);
        });
    }
    return QApplication::exec();
}
