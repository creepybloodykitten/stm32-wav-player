#include "applogger.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTextStream>
#include <cstdio>

namespace {

constexpr qint64 kMaxLogFileBytes = 5 * 1024 * 1024;
constexpr char kDbConnection[] = "AppLoggerDb";

QMutex s_mutex;
bool s_initialized = false;
QString s_logFilePath;
QString s_dbPath;
QFile s_logFile;
QTextStream s_logStream;
QSqlDatabase s_db;

QString levelToString(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:    return QStringLiteral("DEBUG");
    case QtInfoMsg:     return QStringLiteral("INFO");
    case QtWarningMsg:  return QStringLiteral("WARN");
    case QtCriticalMsg: return QStringLiteral("ERROR");
    case QtFatalMsg:    return QStringLiteral("FATAL");
    }
    return QStringLiteral("DEBUG");
}

void parseSourceAndMessage(const QString &msg, QString &source, QString &cleanMsg)
{
    if (msg.startsWith(QLatin1Char('['))) {
        const int endBracket = msg.indexOf(QLatin1Char(']'));
        if (endBracket > 1) {
            source = msg.mid(1, endBracket - 1).trimmed();
            cleanMsg = msg.mid(endBracket + 1).trimmed();
            return;
        }
    }
    source = QStringLiteral("SYSTEM");
    cleanMsg = msg;
}

bool openTxtFile()
{
    s_logFile.setFileName(s_logFilePath);
    if (!s_logFile.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        fprintf(stderr, "[AppLogger] Failed to open log file (%s): %s\n",
                qPrintable(s_logFilePath), qPrintable(s_logFile.errorString()));
        return false;
    }
    s_logStream.setDevice(&s_logFile);
    s_logStream.setCodec("UTF-8");
    return true;
}

void rotateLogFile()
{
    if (s_logFile.isOpen()) {
        s_logStream.flush();
        s_logFile.close();
    }

    const QString oldPath = s_logFilePath + QStringLiteral(".old");
    QFile::remove(oldPath);
    QFile::rename(s_logFilePath, oldPath);

    if (openTxtFile()) {
        s_logStream << QStringLiteral("=== Log rotated [%1] ===\n")
                           .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz")));
        s_logStream.flush();
    }
}

void initDatabase()
{
    const QString connName = QString::fromLatin1(kDbConnection);
    s_db = QSqlDatabase::contains(connName)
               ? QSqlDatabase::database(connName)
               : QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
    s_db.setDatabaseName(s_dbPath);

    if (!s_db.open()) {
        fprintf(stderr, "[AppLogger] Failed to open SQLite DB (%s): %s\n",
                qPrintable(s_dbPath), qPrintable(s_db.lastError().text()));
        return;
    }

    QSqlQuery q(s_db);
    // Use DELETE journal so player_logs.sqlite remains a single self-contained file
    q.exec(QStringLiteral("PRAGMA journal_mode = DELETE;"));
    q.exec(QStringLiteral("PRAGMA synchronous = NORMAL;"));
    q.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS logs ("
                          "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                          "timestamp TEXT NOT NULL, "
                          "level TEXT NOT NULL, "
                          "source TEXT NOT NULL, "
                          "message TEXT NOT NULL"
                          ");"));
}

void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    Q_UNUSED(context);

    // Avoid deadlocks if Qt/SQLite emits a warning while writing a log entry
    static thread_local bool inLogger = false;
    if (inLogger) {
        fprintf(stderr, "%s\n", qPrintable(msg));
        fflush(stderr);
        return;
    }

    struct ReentrancyGuard {
        bool &flag;
        explicit ReentrancyGuard(bool &f) : flag(f) { flag = true; }
        ~ReentrancyGuard() { flag = false; }
    } guard(inLogger);

    fprintf(stderr, "%s\n", qPrintable(msg));
    fflush(stderr);

    const QString level = levelToString(type);
    QString source;
    QString cleanMsg;
    parseSourceAndMessage(msg, source, cleanMsg);

    const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz"));

    QMutexLocker locker(&s_mutex);
    if (!s_initialized) {
        return;
    }

    if (s_logFile.isOpen()) {
        if (s_logFile.size() > kMaxLogFileBytes) {
            rotateLogFile();
        }
        s_logStream << QStringLiteral("[%1] [%2] [%3] %4\n").arg(timestamp, level, source, cleanMsg);
        s_logStream.flush();
    }

    if (s_db.isOpen()) {
        QSqlQuery q(s_db);
        q.prepare(QStringLiteral("INSERT INTO logs (timestamp, level, source, message) "
                                 "VALUES (:ts, :lvl, :src, :msg)"));
        q.bindValue(QStringLiteral(":ts"), timestamp);
        q.bindValue(QStringLiteral(":lvl"), level);
        q.bindValue(QStringLiteral(":src"), source);
        q.bindValue(QStringLiteral(":msg"), cleanMsg);
        if (!q.exec()) {
            fprintf(stderr, "[AppLogger] SQLite insert error: %s\n", qPrintable(q.lastError().text()));
        }
    }

    if (type == QtFatalMsg && s_logFile.isOpen()) {
        s_logFile.flush();
    }
}

} // namespace

void AppLogger::init(const QString &logDir)
{
    {
        QMutexLocker locker(&s_mutex);
        if (s_initialized) {
            return;
        }

        QString baseDir = logDir;
        if (baseDir.isEmpty()) {
            baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        }

        QDir dir(baseDir);
        if (!dir.exists()) {
            dir.mkpath(QStringLiteral("."));
        }

        s_logFilePath = dir.filePath(QStringLiteral("player_log.txt"));
        s_dbPath = dir.filePath(QStringLiteral("player_logs.sqlite"));

        if (openTxtFile()) {
            s_logStream << QStringLiteral("=== Start [%1] ===\n")
                               .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz")));
            s_logStream.flush();
        }

        initDatabase();
        s_initialized = true;
    }

    fprintf(stderr, "[AppLogger] TXT: %s\n[AppLogger] SQLite: %s\n",
            qPrintable(s_logFilePath), qPrintable(s_dbPath));
    fflush(stderr);

    qInstallMessageHandler(messageHandler);
    qAddPostRoutine(AppLogger::shutdown);
}

void AppLogger::shutdown()
{
    qInstallMessageHandler(nullptr);

    QMutexLocker locker(&s_mutex);
    if (!s_initialized) {
        return;
    }
    s_initialized = false;

    if (s_logFile.isOpen()) {
        s_logStream.flush();
        s_logFile.flush();
        s_logFile.close();
    }
    s_logStream.setDevice(nullptr);

    if (s_db.isOpen()) {
        s_db.close();
    }
    s_db = QSqlDatabase();
    QSqlDatabase::removeDatabase(QString::fromLatin1(kDbConnection));
}
