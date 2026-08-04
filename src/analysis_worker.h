#pragma once

#include "tsv_store.h"

#include <QObject>
#include <QString>
#include <atomic>

struct AnalysisRequest {
    QString binaryPath;
    QString corePath;
    QString luaState = QStringLiteral("auto");
    QString outputDir;
    QString scriptPath;
    QString tsvPath;
    QString dbPath;
    int maxObjects = 8000000;
    int sampleLimit = 16;
    int edgeLimit = 0;
    int minSampleBytes = 1;
    bool runGdb = true;
};

class AnalysisWorker : public QObject
{
    Q_OBJECT

public:
    explicit AnalysisWorker(AnalysisRequest request, QObject *parent = nullptr);

public slots:
    void run();
    void cancel();

signals:
    void log(const QString &message);
    void finished(bool ok, const QString &tsvPath, const QString &dbPath, const QString &error);

private:
    bool runGdb(QString *error);
    QString toWslPath(const QString &path) const;

    AnalysisRequest m_request;
    std::atomic_bool m_cancelled {false};
    quint64 m_gdbObjects = 0;
    qint64 m_gdbElapsedMs = 0;
};
