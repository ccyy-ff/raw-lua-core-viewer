#include "analysis_worker.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>

#include <utility>

namespace {

QString elapsedText(qint64 elapsedMs)
{
    const qint64 totalSeconds = qMax<qint64>(0, elapsedMs / 1000);
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds % 3600) / 60;
    const qint64 seconds = totalSeconds % 60;
    if (hours > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hours, 2, 10, QLatin1Char('0'))
            .arg(minutes, 2, 10, QLatin1Char('0'))
            .arg(seconds, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'));
}

QString fileSizeText(qint64 bytes)
{
    static const QStringList units = {
        QStringLiteral("B"),
        QStringLiteral("KB"),
        QStringLiteral("MB"),
        QStringLiteral("GB"),
        QStringLiteral("TB"),
    };
    const qint64 safeBytes = qMax<qint64>(0, bytes);
    double value = static_cast<double>(safeBytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size()) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0
        ? QStringLiteral("%1B").arg(safeBytes)
        : QStringLiteral("%1%2").arg(value, 0, 'f', 2).arg(units.at(unit));
}

} // namespace

AnalysisWorker::AnalysisWorker(AnalysisRequest request, QObject *parent)
    : QObject(parent),
      m_request(std::move(request))
{
}

void AnalysisWorker::cancel()
{
    m_cancelled.store(true);
}

QString AnalysisWorker::toWslPath(const QString &path) const
{
    QString p = QDir::fromNativeSeparators(path.trimmed());
    if (p.startsWith(QLatin1Char('/'))) {
        return p;
    }

    static const QRegularExpression driveRegex(QStringLiteral("^([A-Za-z]):/(.*)$"));
    const QRegularExpressionMatch match = driveRegex.match(p);
    if (match.hasMatch()) {
        const QString drive = match.captured(1).toLower();
        return QStringLiteral("/mnt/%1/%2").arg(drive, match.captured(2));
    }
    return p;
}

bool AnalysisWorker::runGdb(QString *error)
{
    if (!QFileInfo::exists(m_request.scriptPath)) {
        if (error) {
            *error = QStringLiteral("raw_dump.py not found: %1").arg(m_request.scriptPath);
        }
        return false;
    }

    QDir().mkpath(QFileInfo(m_request.tsvPath).absolutePath());

    QStringList args;
    args << QStringLiteral("gdb")
         << QStringLiteral("-q")
         << QStringLiteral("--batch")
         << toWslPath(m_request.binaryPath)
         << toWslPath(m_request.corePath)
         << QStringLiteral("-ex") << QStringLiteral("set confirm off")
         << QStringLiteral("-ex") << QStringLiteral("set pagination off")
         << QStringLiteral("-ex") << QStringLiteral("source %1").arg(toWslPath(m_request.scriptPath))
         << QStringLiteral("-ex") << QStringLiteral("lua_mem_dump %1 %2 %3 %4 %5 %6")
                .arg(m_request.luaState.isEmpty() ? QStringLiteral("auto") : m_request.luaState)
                .arg(toWslPath(m_request.tsvPath))
                .arg(m_request.maxObjects)
                .arg(m_request.sampleLimit)
                .arg(m_request.edgeLimit)
                .arg(m_request.minSampleBytes);

    emit log(QStringLiteral("[1/3] Command: wsl.exe %1").arg(args.join(QLatin1Char(' '))));
    QProcess process;
    process.setProgram(QStringLiteral("wsl.exe"));
    process.setArguments(args);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start();
    if (!process.waitForStarted(10000)) {
        if (error) {
            *error = QStringLiteral("failed to start wsl.exe: %1").arg(process.errorString());
        }
        return false;
    }

    emit log(QStringLiteral("[1/3] WSL/GDB started; loading binary and core..."));
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 nextHeartbeatMs = 30000;
    QByteArray pendingOutput;
    auto handleOutputLine = [&](const QByteArray &rawLine) {
        const QString line = QString::fromLocal8Bit(rawLine).trimmed();
        if (line.isEmpty()) {
            return;
        }
        if (line.startsWith(QLatin1String("RAW_PROGRESS\t"))) {
            const QStringList fields = line.split(QLatin1Char('\t'));
            if (fields.size() >= 2) {
                m_gdbObjects = fields.at(1).toULongLong();
            }
            return;
        }
        if (line.startsWith(QLatin1String("RAW_SCAN\t"))) {
            emit log(QStringLiteral(
                "[1/3] Traversing allgc and exporting objects, samples and edges..."));
            return;
        }
        if (line.startsWith(QLatin1String("RAW_DONE\t"))) {
            const QStringList fields = line.split(QLatin1Char('\t'));
            if (fields.size() >= 2) {
                m_gdbObjects = fields.at(1).toULongLong();
            }
            return;
        }
        if (line.startsWith(QLatin1String("auto: selected "))) {
            emit log(QStringLiteral("[1/3] lua_State found: %1")
                         .arg(line.mid(QStringLiteral("auto: selected ").size())));
            return;
        }
        emit log(line);
    };
    auto consumeOutput = [&](bool flushTail) {
        pendingOutput += process.readAll();
        int newline = -1;
        while ((newline = pendingOutput.indexOf('\n')) >= 0) {
            handleOutputLine(pendingOutput.left(newline));
            pendingOutput.remove(0, newline + 1);
        }
        if (flushTail && !pendingOutput.isEmpty()) {
            handleOutputLine(pendingOutput);
            pendingOutput.clear();
        }
    };

    while (process.state() != QProcess::NotRunning) {
        if (m_cancelled.load()) {
            process.kill();
            process.waitForFinished(3000);
            if (error) {
                *error = QStringLiteral("cancelled");
            }
            return false;
        }
        process.waitForReadyRead(250);
        consumeOutput(false);
        if (elapsed.elapsed() >= nextHeartbeatMs) {
            const qint64 tsvSize = QFileInfo(m_request.tsvPath).size();
            emit log(QStringLiteral(
                "[1/3] Still running | elapsed=%1 | objects=%2 | TSV=%3")
                         .arg(elapsedText(elapsed.elapsed()))
                         .arg(m_gdbObjects)
                         .arg(fileSizeText(tsvSize)));
            do {
                nextHeartbeatMs += 30000;
            } while (nextHeartbeatMs <= elapsed.elapsed());
        }
    }
    consumeOutput(true);
    m_gdbElapsedMs = elapsed.elapsed();

    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error) {
            *error = QStringLiteral("gdb failed, exit=%1: %2")
                         .arg(process.exitCode())
                         .arg(QString::fromLocal8Bit(process.readAllStandardError()));
        }
        return false;
    }
    if (!QFileInfo::exists(m_request.tsvPath)) {
        if (error) {
            *error = QStringLiteral("GDB finished but TSV was not created: %1").arg(m_request.tsvPath);
        }
        return false;
    }
    return true;
}

void AnalysisWorker::run()
{
    QString error;

    if (m_request.runGdb) {
        emit log(QStringLiteral("[1/3] Starting WSL/GDB TSV export..."));
        if (m_request.luaState.isEmpty() ||
            m_request.luaState == QLatin1String("auto")) {
            emit log(QStringLiteral("[1/3] Locating lua_State automatically..."));
        } else {
            emit log(QStringLiteral("[1/3] Using lua_State: %1")
                         .arg(m_request.luaState));
        }
        if (!runGdb(&error)) {
            emit finished(false, m_request.tsvPath, m_request.dbPath, error);
            return;
        }
        emit log(QStringLiteral(
            "[1/3] Complete | objects=%1 | TSV=%2 | elapsed=%3")
                     .arg(m_gdbObjects)
                     .arg(fileSizeText(QFileInfo(m_request.tsvPath).size()))
                     .arg(elapsedText(m_gdbElapsedMs)));
    }

    if (m_cancelled.load()) {
        emit finished(false, m_request.tsvPath, m_request.dbPath, QStringLiteral("cancelled"));
        return;
    }

    const QString importStage = m_request.runGdb
        ? QStringLiteral("[2/3]")
        : QStringLiteral("[1/2]");
    emit log(QStringLiteral("%1 Importing TSV into SQLite...").arg(importStage));
    ImportOptions options;
    options.stagePrefix = importStage;
    options.heartbeatMs = 30000;
    const bool imported = TsvStore::importTsvToSqlite(
        m_request.tsvPath,
        m_request.dbPath,
        options,
        [this](const QString &message) { emit log(message); },
        [this]() { return m_cancelled.load(); },
        &error);

    emit finished(imported, m_request.tsvPath, m_request.dbPath, imported ? QString() : error);
}
