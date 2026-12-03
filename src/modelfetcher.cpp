#include "modelfetcher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <memory>

ModelFetcher::ModelFetcher(const QString &cacheDir, QObject *parent)
    : QObject(parent),
      m_cacheDir(cacheDir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/models"
                                    : cacheDir) {
    m_pool.setMaxThreadCount(1);
}

ModelFetcher::~ModelFetcher() {
    cancel();
}

void ModelFetcher::cancel() {
    ++m_generation;
    for (QProcess *process : std::as_const(m_running)) {
        process->disconnect(this);
        process->kill();
        process->waitForFinished(1000);
        process->deleteLater();
    }
    m_running.clear();
}

void ModelFetcher::fetch(const QString &host, const QString &accessCode, const QString &jobName,
                         const QString &gcodeFile) {
    cancel();
    m_host = host;
    m_accessCode = accessCode;
    m_jobName = jobName;
    m_gcodeFile = gcodeFile;
    // Bambu Studio sends a print to the card's top folder, and the printer
    // keeps cloud prints in cache/; model/ holds files copied on by hand.
    listNext({"/", "/cache/", "/model/"}, {});
}

void ModelFetcher::loadFile(const QString &path, int plate) {
    cancel();
    if (!path.endsWith(".3mf", Qt::CaseInsensitive)) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return fail(NoGcode);
        return parse(file.readAll());
    }
    const int generation = m_generation;
    run("bsdtar", {"-tf", path}, {}, [this, generation, path, plate](bool ok, const QByteArray &out) {
        if (!ok)
            return fail(NoGcode);
        static const QRegularExpression plateGcode("^Metadata/plate_(\\d+)\\.gcode$");
        QString entry;
        for (const QByteArray &line : out.split('\n')) {
            const auto match = plateGcode.match(QString::fromUtf8(line.trimmed()));
            if (match.hasMatch() && (entry.isEmpty() || match.captured(1).toInt() == plate))
                entry = match.captured(0);
        }
        if (entry.isEmpty())
            return fail(NoGcode);
        run("bsdtar", {"-xOf", path, entry}, {}, [this, generation](bool ok, const QByteArray &gcode) {
            if (generation != m_generation)
                return;
            if (!ok || gcode.isEmpty())
                return fail(NoGcode);
            parse(gcode);
        });
    });
}

void ModelFetcher::loadGcode(const QByteArray &gcode) {
    cancel();
    parse(gcode);
}

QString ModelFetcher::pickFile(const QStringList &listing, const QString &jobName, const QString &gcodeFile) {
    auto name = [](const QString &path) { return path.section('/', -1); };
    // The report names the file itself when printing one from the card.
    const QString wanted = name(gcodeFile);
    if (wanted.endsWith(".3mf", Qt::CaseInsensitive) || wanted.endsWith(".gcode", Qt::CaseInsensitive)) {
        for (const QString &path : listing)
            if (name(path).compare(wanted, Qt::CaseInsensitive) == 0)
                return path;
    }
    if (jobName.isEmpty())
        return {};
    // Otherwise the job's name is the file's, less .gcode.3mf.
    for (const QString &suffix : {QString(".gcode.3mf"), QString(".3mf"), QString(".gcode")})
        for (const QString &path : listing)
            if (name(path).compare(jobName + suffix, Qt::CaseInsensitive) == 0)
                return path;
    for (const QString &path : listing)
        if (name(path).startsWith(jobName, Qt::CaseInsensitive) && name(path).endsWith(".3mf", Qt::CaseInsensitive))
            return path;
    return {};
}

int ModelFetcher::plateNumber(const QString &gcodeFile) {
    static const QRegularExpression plate("plate_(\\d+)\\.gcode$");
    const auto match = plate.match(gcodeFile);
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

void ModelFetcher::run(const QString &program, const QStringList &arguments, const QByteArray &input,
                       const Done &done) {
    if (QStandardPaths::findExecutable(program).isEmpty())
        return fail(MissingTool);
    auto *process = new QProcess(this);
    m_running << process;
    const int generation = m_generation;
    connect(process, &QProcess::finished, this, [this, process, generation, done](int code, QProcess::ExitStatus status) {
        m_running.removeOne(process);
        process->deleteLater();
        if (generation == m_generation)
            done(status == QProcess::NormalExit && code == 0, process->readAllStandardOutput());
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, generation, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_running.removeOne(process);
        process->deleteLater();
        if (generation == m_generation)
            done(false, {});
    });
    process->start(program, arguments);
    process->write(input);
    process->closeWriteChannel();
}

// curl reads the login from stdin, so the access code never shows up in the
// process list.
static QByteArray curlConfig(const QString &accessCode) {
    QString code = accessCode;
    code.remove('"').remove('\\').remove('\n').remove('\r');
    return QString("user = \"bblp:%1\"\n").arg(code).toUtf8();
}

static QStringList curlArguments() {
    // The printer serves implicit FTPS on 990 with a certificate no one vouches for.
    return {"--silent", "--show-error", "--insecure", "--connect-timeout", "8", "--config", "-"};
}

static QString ftpUrl(const QString &host, const QString &path) {
    QStringList parts = path.split('/');
    for (QString &part : parts)
        part = QString::fromUtf8(QUrl::toPercentEncoding(part));
    return QString("ftps://%1:990%2").arg(host, parts.join('/'));
}

void ModelFetcher::listNext(QStringList directories, QStringList found) {
    if (directories.isEmpty()) {
        const QString remote = pickFile(found, m_jobName, m_gcodeFile);
        return remote.isEmpty() ? fail(NotOnPrinter) : download(remote);
    }
    const QString directory = directories.takeFirst();
    run("curl", curlArguments() << "--list-only" << ftpUrl(m_host, directory), curlConfig(m_accessCode),
        [this, directories, found, directory](bool ok, const QByteArray &out) mutable {
            if (ok)
                for (const QByteArray &line : out.split('\n'))
                    if (const QString name = QString::fromUtf8(line.trimmed()); !name.isEmpty())
                        found << directory + name;
            listNext(directories, found);
        });
}

void ModelFetcher::download(const QString &remote) {
    QDir().mkpath(m_cacheDir);
    // A file of the same name and place on the same printer is the same file
    // only while it is the same size, which curl can't tell cheaply; a new
    // print of the same name is rare enough to fetch every time a job starts.
    const QString key = QCryptographicHash::hash((m_host + remote).toUtf8(), QCryptographicHash::Sha1).toHex();
    const QString local = m_cacheDir + "/" + key + (remote.endsWith(".gcode", Qt::CaseInsensitive) ? ".gcode" : ".3mf");
    const QString partial = local + ".part";
    const int plate = plateNumber(m_gcodeFile);
    run("curl", curlArguments() << "--output" << partial << ftpUrl(m_host, remote), curlConfig(m_accessCode),
        [this, local, partial, plate](bool ok, const QByteArray &) {
            if (!ok || !QFileInfo(partial).size()) {
                QFile::remove(partial);
                return fail(DownloadFailed);
            }
            QFile::remove(local);
            QFile::rename(partial, local);
            loadFile(local, plate);
        });
}

void ModelFetcher::parse(QByteArray gcode) {
    const int generation = m_generation;
    m_pool.start([this, generation, gcode = std::move(gcode)] {
        auto path = std::make_shared<Toolpath>(parseGcode(gcode));
        QMetaObject::invokeMethod(this, [this, generation, path] {
            if (generation != m_generation)
                return;
            if (path->isEmpty())
                fail(NoGcode);
            else
                emit loaded(*path);
        }, Qt::QueuedConnection);
    });
}

void ModelFetcher::fail(Failure failure) {
    emit failed(failure);
}
