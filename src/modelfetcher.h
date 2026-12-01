#pragma once

#include <QObject>
#include <QProcess>
#include <QThreadPool>
#include <functional>

#include "toolpath.h"

// Finds the file a printer is printing on its SD card, fetches it over FTPS
// with curl, takes the plate's G-code out of the .gcode.3mf with bsdtar, and
// reads its toolpath on a worker thread.
class ModelFetcher : public QObject {
    Q_OBJECT

public:
    // Why a model couldn't be had, for the window to say.
    enum Failure { NotOnPrinter, DownloadFailed, MissingTool, NoGcode };
    Q_ENUM(Failure)

    explicit ModelFetcher(const QString &cacheDir = {}, QObject *parent = nullptr);
    ~ModelFetcher() override;

    void fetch(const QString &host, const QString &accessCode, const QString &jobName, const QString &gcodeFile);
    // A .gcode.3mf or .gcode already on this computer.
    void loadFile(const QString &path, int plate = 0);
    // Reads G-code text the caller already has, as demo mode does.
    void loadGcode(const QByteArray &gcode);
    void cancel();

    // Which of the printer's files is the job: `listing` holds paths such as
    // "/cache/Vase.gcode.3mf". Empty when none fits.
    static QString pickFile(const QStringList &listing, const QString &jobName, const QString &gcodeFile);
    // The plate in "/data/Metadata/plate_2.gcode", or 0 when it doesn't say.
    static int plateNumber(const QString &gcodeFile);

signals:
    void loaded(const Toolpath &path);
    void failed(ModelFetcher::Failure failure);

private:
    using Done = std::function<void(bool ok, const QByteArray &out)>;
    void run(const QString &program, const QStringList &arguments, const QByteArray &input, const Done &done);
    void listNext(QStringList directories, QStringList found);
    void download(const QString &remote);
    void parse(QByteArray gcode);
    void fail(Failure failure);

    QString m_cacheDir;
    QString m_host, m_accessCode, m_jobName, m_gcodeFile;
    int m_generation = 0;
    QList<QProcess *> m_running;
    // Last, so it is destroyed first: it waits for a parse still running,
    // which posts its result back to this object.
    QThreadPool m_pool;
};
