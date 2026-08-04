#pragma once

#include <QHash>
#include <QObject>
#include <QSqlDatabase>
#include <QString>
#include <functional>

class QSqlQueryModel;

struct ImportOptions {
    int heartbeatMs = 30000;
    QString stagePrefix;
};

class TsvStore : public QObject
{
    Q_OBJECT

public:
    explicit TsvStore(QObject *parent = nullptr);
    ~TsvStore() override;

    bool open(const QString &dbPath, QString *error);
    void close();
    bool isOpen() const;
    QString databasePath() const { return m_dbPath; }
    QSqlDatabase database() const { return m_db; }

    static bool importTsvToSqlite(const QString &tsvPath,
                                  const QString &dbPath,
                                  const ImportOptions &options,
                                  const std::function<void(const QString &)> &log,
                                  const std::function<bool()> &cancelled,
                                  QString *error);

private:
    QString m_connectionName;
    QString m_dbPath;
    QSqlDatabase m_db;
};

QString normalizeAddr(QString value);
