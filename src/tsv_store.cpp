#include "tsv_store.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextStream>
#include <QUuid>
#include <QVariant>
#include <QRegularExpression>

#include <limits>

namespace {

struct TypeStat {
    quint64 count = 0;
    quint64 bytes = 0;
};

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

QString makeConnectionName(const QString &prefix)
{
    return prefix + "_" + QUuid::createUuid().toString(QUuid::Id128);
}

bool execSql(QSqlQuery &query, const QString &sql, QString *error)
{
    if (query.exec(sql)) {
        return true;
    }
    if (error) {
        *error = query.lastError().text() + "\nSQL: " + sql;
    }
    return false;
}

qlonglong toSqlInt(quint64 value)
{
    return value > static_cast<quint64>(std::numeric_limits<qlonglong>::max())
        ? std::numeric_limits<qlonglong>::max()
        : static_cast<qlonglong>(value);
}

quint64 parseU64(const QString &value)
{
    bool ok = false;
    const QString trimmed = value.trimmed();
    quint64 parsed = trimmed.toULongLong(&ok, 0);
    return ok ? parsed : 0;
}

bool prepare(QSqlQuery &query, const QString &sql, QString *error)
{
    if (query.prepare(sql)) {
        return true;
    }
    if (error) {
        *error = query.lastError().text() + "\nSQL: " + sql;
    }
    return false;
}

bool execPrepared(QSqlQuery &query, QString *error)
{
    if (query.exec()) {
        return true;
    }
    if (error) {
        *error = query.lastError().text();
    }
    return false;
}

} // namespace

QString normalizeAddr(QString value)
{
    value = value.trimmed().toLower();
    static const QRegularExpression hexAddress(QStringLiteral("(0x[0-9a-f]+)"));
    const QRegularExpressionMatch match = hexAddress.match(value);
    if (match.hasMatch()) {
        return match.captured(1);
    }
    if (value.isEmpty()) {
        return QStringLiteral("0x0");
    }
    if (value.startsWith(QStringLiteral("0x"))) {
        return value;
    }
    bool ok = false;
    quint64 parsed = value.toULongLong(&ok, 0);
    return ok ? QStringLiteral("0x%1").arg(parsed, 0, 16) : value;
}

TsvStore::TsvStore(QObject *parent)
    : QObject(parent)
{
}

TsvStore::~TsvStore()
{
    close();
}

bool TsvStore::open(const QString &dbPath, QString *error)
{
    close();
    m_connectionName = makeConnectionName(QStringLiteral("raw_view"));
    m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    m_db.setDatabaseName(dbPath);
    if (!m_db.open()) {
        if (error) {
            *error = m_db.lastError().text();
        }
        return false;
    }
    m_dbPath = dbPath;
    return true;
}

void TsvStore::close()
{
    const QString connectionName = m_connectionName;
    if (m_db.isValid()) {
        m_db.close();
    }
    m_db = QSqlDatabase();
    m_connectionName.clear();
    m_dbPath.clear();
    if (!connectionName.isEmpty()) {
        QSqlDatabase::removeDatabase(connectionName);
    }
}

bool TsvStore::isOpen() const
{
    return m_db.isValid() && m_db.isOpen();
}

bool TsvStore::importTsvToSqlite(const QString &tsvPath,
                                 const QString &dbPath,
                                 const ImportOptions &options,
                                 const std::function<void(const QString &)> &log,
                                 const std::function<bool()> &cancelled,
                                 QString *error)
{
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 nextHeartbeatMs = qMax(1000, options.heartbeatMs);
    QFile input(tsvPath);
    if (!input.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) {
            *error = QStringLiteral("cannot open TSV: %1").arg(tsvPath);
        }
        return false;
    }

    if (QFileInfo::exists(dbPath) && !QFile::remove(dbPath)) {
        if (error) {
            *error = QStringLiteral("cannot overwrite SQLite cache: %1").arg(dbPath);
        }
        return false;
    }

    const QString connectionName = makeConnectionName(QStringLiteral("raw_import"));
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(dbPath);
    if (!db.open()) {
        if (error) {
            *error = db.lastError().text();
        }
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        return false;
    }

    QSqlQuery q(db);
    execSql(q, QStringLiteral("PRAGMA journal_mode=OFF"), error);
    execSql(q, QStringLiteral("PRAGMA synchronous=OFF"), error);
    execSql(q, QStringLiteral("PRAGMA temp_store=MEMORY"), error);

    const QStringList schema = {
        QStringLiteral("CREATE TABLE meta(key TEXT, value TEXT)"),
        QStringLiteral("CREATE TABLE objects(addr TEXT PRIMARY KEY, type TEXT, bytes INTEGER, extra TEXT)"),
        QStringLiteral("CREATE TABLE samples(obj_addr TEXT, \"key\" TEXT, value TEXT, key_type TEXT, key_addr TEXT, value_type TEXT, value_addr TEXT)"),
        QStringLiteral("CREATE TABLE value_types(obj_addr TEXT, type TEXT, count INTEGER)"),
        QStringLiteral("CREATE TABLE edges(from_addr TEXT, to_addr TEXT, label TEXT)"),
        QStringLiteral("CREATE TABLE roots(to_addr TEXT, label TEXT)"),
        QStringLiteral("CREATE TABLE types(type TEXT PRIMARY KEY, count INTEGER, bytes INTEGER)")
    };
    for (const QString &sql : schema) {
        if (!execSql(q, sql, error)) {
            db.close();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connectionName);
            return false;
        }
    }

    QSqlQuery metaInsert(db);
    QSqlQuery objInsert(db);
    QSqlQuery sampleInsert(db);
    QSqlQuery valueTypeInsert(db);
    QSqlQuery edgeInsert(db);
    QSqlQuery rootInsert(db);
    if (!prepare(metaInsert, QStringLiteral("INSERT INTO meta VALUES(?, ?)"), error) ||
        !prepare(objInsert, QStringLiteral("INSERT INTO objects VALUES(?, ?, ?, ?)"), error) ||
        !prepare(sampleInsert, QStringLiteral("INSERT INTO samples VALUES(?, ?, ?, ?, ?, ?, ?)"), error) ||
        !prepare(valueTypeInsert, QStringLiteral("INSERT INTO value_types VALUES(?, ?, ?)"), error) ||
        !prepare(edgeInsert, QStringLiteral("INSERT INTO edges VALUES(?, ?, ?)"), error) ||
        !prepare(rootInsert, QStringLiteral("INSERT INTO roots VALUES(?, ?)"), error)) {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        return false;
    }

    if (!db.transaction()) {
        if (error) {
            *error = db.lastError().text();
        }
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        return false;
    }

    QTextStream stream(&input);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    stream.setCodec("UTF-8");
#endif

    QHash<QString, TypeStat> types;
    quint64 lineNo = 0;
    while (!stream.atEnd()) {
        if (cancelled && cancelled()) {
            db.rollback();
            if (error) {
                *error = QStringLiteral("cancelled");
            }
            db.close();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connectionName);
            return false;
        }
        const QString line = stream.readLine();
        ++lineNo;
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const QStringList f = line.split(QLatin1Char('\t'), Qt::KeepEmptyParts);
        const QString tag = f.value(0);
        if (tag == QLatin1String("META") && f.size() >= 3) {
            metaInsert.bindValue(0, f.value(1));
            metaInsert.bindValue(1, f.value(2));
            if (!execPrepared(metaInsert, error)) return false;
        } else if (tag == QLatin1String("OBJ") && f.size() >= 5) {
            const QString addr = normalizeAddr(f.value(1));
            const QString type = f.value(2);
            const quint64 bytes = parseU64(f.value(3));
            objInsert.bindValue(0, addr);
            objInsert.bindValue(1, type);
            objInsert.bindValue(2, toSqlInt(bytes));
            objInsert.bindValue(3, f.value(4));
            if (!execPrepared(objInsert, error)) return false;
            TypeStat &stat = types[type];
            stat.count++;
            stat.bytes += bytes;
        } else if (tag == QLatin1String("SAMPLE") && f.size() >= 4) {
            sampleInsert.bindValue(0, normalizeAddr(f.value(1)));
            sampleInsert.bindValue(1, f.value(2));
            sampleInsert.bindValue(2, f.value(3));
            sampleInsert.bindValue(3, f.size() >= 8 ? f.value(4) : QString());
            sampleInsert.bindValue(4, f.size() >= 8 ? normalizeAddr(f.value(5)) : QStringLiteral("0x0"));
            sampleInsert.bindValue(5, f.size() >= 8 ? f.value(6) : QString());
            sampleInsert.bindValue(6, f.size() >= 8 ? normalizeAddr(f.value(7)) : QStringLiteral("0x0"));
            if (!execPrepared(sampleInsert, error)) return false;
        } else if (tag == QLatin1String("VTYPE") && f.size() >= 4) {
            valueTypeInsert.bindValue(0, normalizeAddr(f.value(1)));
            valueTypeInsert.bindValue(1, f.value(2));
            valueTypeInsert.bindValue(2, toSqlInt(parseU64(f.value(3))));
            if (!execPrepared(valueTypeInsert, error)) return false;
        } else if (tag == QLatin1String("EDGE") && f.size() >= 4) {
            edgeInsert.bindValue(0, normalizeAddr(f.value(1)));
            edgeInsert.bindValue(1, normalizeAddr(f.value(2)));
            edgeInsert.bindValue(2, f.value(3));
            if (!execPrepared(edgeInsert, error)) return false;
        } else if (tag == QLatin1String("ROOT") && f.size() >= 3) {
            rootInsert.bindValue(0, normalizeAddr(f.value(1)));
            rootInsert.bindValue(1, f.value(2));
            if (!execPrepared(rootInsert, error)) return false;
        }

        if (options.heartbeatMs > 0 && elapsed.elapsed() >= nextHeartbeatMs && log) {
            log(QStringLiteral(
                "%1 Still running | elapsed=%2 | lines=%3 | SQLite=%4")
                    .arg(options.stagePrefix,
                         elapsedText(elapsed.elapsed()))
                    .arg(lineNo)
                    .arg(fileSizeText(QFileInfo(dbPath).size())));
            do {
                nextHeartbeatMs += options.heartbeatMs;
            } while (nextHeartbeatMs <= elapsed.elapsed());
        }
    }

    QSqlQuery typeInsert(db);
    if (!prepare(typeInsert, QStringLiteral("INSERT INTO types VALUES(?, ?, ?)"), error)) {
        return false;
    }
    for (auto it = types.cbegin(); it != types.cend(); ++it) {
        typeInsert.bindValue(0, it.key());
        typeInsert.bindValue(1, toSqlInt(it.value().count));
        typeInsert.bindValue(2, toSqlInt(it.value().bytes));
        if (!execPrepared(typeInsert, error)) return false;
    }

    if (!db.commit()) {
        if (error) {
            *error = db.lastError().text();
        }
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        return false;
    }
    if (log) {
        log(QStringLiteral("%1 TSV records imported | lines=%2")
                .arg(options.stagePrefix)
                .arg(lineNo));
        log(QStringLiteral("%1 Creating SQLite indexes...").arg(options.stagePrefix));
    }

    const QStringList indexes = {
        QStringLiteral("CREATE INDEX idx_objects_type ON objects(type)"),
        QStringLiteral("CREATE INDEX idx_objects_bytes ON objects(bytes DESC)"),
        QStringLiteral("CREATE INDEX idx_samples_obj ON samples(obj_addr)"),
        QStringLiteral("CREATE INDEX idx_value_types_obj ON value_types(obj_addr)"),
        QStringLiteral("CREATE INDEX idx_edges_from ON edges(from_addr)"),
        QStringLiteral("CREATE INDEX idx_edges_to ON edges(to_addr)"),
        QStringLiteral("CREATE INDEX idx_roots_to ON roots(to_addr)")
    };
    for (int index = 0; index < indexes.size(); ++index) {
        const QString &sql = indexes.at(index);
        if (cancelled && cancelled()) {
            if (error) {
                *error = QStringLiteral("cancelled");
            }
            db.close();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connectionName);
            return false;
        }
        if (!execSql(q, sql, error)) {
            db.close();
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connectionName);
            return false;
        }
        if (log) {
            log(QStringLiteral("%1 SQLite indexes ready | %2/%3")
                    .arg(options.stagePrefix)
                    .arg(index + 1)
                    .arg(indexes.size()));
        }
    }

    if (log) {
        log(QStringLiteral(
            "%1 Complete | lines=%2 | SQLite=%3 | elapsed=%4")
                .arg(options.stagePrefix)
                .arg(lineNo)
                .arg(fileSizeText(QFileInfo(dbPath).size()))
                .arg(elapsedText(elapsed.elapsed())));
    }
    db.close();
    db = QSqlDatabase();
    QSqlDatabase::removeDatabase(connectionName);
    return true;
}
