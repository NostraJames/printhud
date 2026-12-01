#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

#include "linegeometry.h"
#include "modelfetcher.h"
#include "mqttclient.h"
#include "toolpath.h"

// One printer, watched: its reports over MQTT become the properties the HUD
// shows, and the file it prints becomes the model that turns in the window.
class Backend : public QObject {
    Q_OBJECT
    // Where the link stands: "setup" before a printer is set, then
    // "connecting", "online", "offline", or "demo".
    Q_PROPERTY(QString connection READ connection NOTIFY connectionChanged)
    // Why the link is down: "", "refused", "unreachable", or "lost".
    Q_PROPERTY(QString connectionError READ connectionError NOTIFY connectionChanged)
    Q_PROPERTY(QString host READ host NOTIFY settingsChanged)
    Q_PROPERTY(QString serial READ serial NOTIFY settingsChanged)
    Q_PROPERTY(QString accessCode READ accessCode NOTIFY settingsChanged)

    Q_PROPERTY(double nozzleTemp READ nozzleTemp NOTIFY statusChanged)
    Q_PROPERTY(double nozzleTarget READ nozzleTarget NOTIFY statusChanged)
    Q_PROPERTY(double bedTemp READ bedTemp NOTIFY statusChanged)
    Q_PROPERTY(double bedTarget READ bedTarget NOTIFY statusChanged)
    Q_PROPERTY(int percent READ percent NOTIFY statusChanged)
    Q_PROPERTY(int layer READ layer NOTIFY statusChanged)
    Q_PROPERTY(int totalLayers READ totalLayers NOTIFY statusChanged)
    Q_PROPERTY(int remainingMinutes READ remainingMinutes NOTIFY statusChanged)
    // The printer's gcode_state: IDLE, PREPARE, RUNNING, PAUSE, FINISH, FAILED.
    Q_PROPERTY(QString state READ state NOTIFY statusChanged)
    // The printer's stg_cur: what it is doing within the job, -1 for nothing.
    Q_PROPERTY(int stage READ stage NOTIFY statusChanged)
    Q_PROPERTY(QString jobName READ jobName NOTIFY statusChanged)
    // How much of the job the printer has downloaded to its card, while it
    // is downloading one; -1 otherwise.
    Q_PROPERTY(int downloadPercent READ downloadPercent NOTIFY statusChanged)

    // "none", "waiting" (for the printer to finish downloading the job),
    // "loading", "ready", or why there is none: "notOnPrinter",
    // "downloadFailed", "missingTool", "noGcode".
    Q_PROPERTY(QString model READ model NOTIFY modelChanged)
    Q_PROPERTY(QQuick3DGeometry *toolpath READ toolpath CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *grid READ grid CONSTANT)
    // The model's size in millimetres, for framing it, and the height it is
    // filled to, both in the toolpath's coordinates.
    Q_PROPERTY(double modelHeight READ modelHeight NOTIFY modelChanged)
    Q_PROPERTY(double modelSpan READ modelSpan NOTIFY modelChanged)
    Q_PROPERTY(double layerHeight READ layerHeight NOTIFY modelChanged)
    Q_PROPERTY(double fillHeight READ fillHeight NOTIFY fillChanged)

public:
    explicit Backend(const QString &configPath = {}, QObject *parent = nullptr);

    QString connection() const { return m_connection; }
    QString connectionError() const { return m_connectionError; }
    QString host() const { return m_host; }
    QString serial() const { return m_serial; }
    QString accessCode() const { return m_accessCode; }

    double nozzleTemp() const { return number("nozzle_temper"); }
    double nozzleTarget() const { return number("nozzle_target_temper"); }
    double bedTemp() const { return number("bed_temper"); }
    double bedTarget() const { return number("bed_target_temper"); }
    int percent() const { return int(number("mc_percent")); }
    int layer() const { return int(number("layer_num")); }
    int totalLayers() const;
    int remainingMinutes() const { return int(number("mc_remaining_time")); }
    QString state() const { return m_print.value("gcode_state").toString(); }
    int stage() const;
    QString jobName() const { return m_print.value("subtask_name").toString(); }
    int downloadPercent() const;
    // Whether the job's file may still be arriving on the card.
    bool downloading() const;
    int preparePercent() const;

    QString model() const { return m_model; }
    QQuick3DGeometry *toolpath() { return &m_toolpath; }
    QQuick3DGeometry *grid() { return &m_grid; }
    double modelHeight() const;
    double modelSpan() const;
    double layerHeight() const;
    double fillHeight() const;

    // Connects to the printer saved in the config, if there is one.
    void start();
    // Saves the printer and connects to it.
    Q_INVOKABLE void connectPrinter(const QString &host, const QString &serial, const QString &accessCode);
    // A made-up print that runs from heating to finished, then again.
    Q_INVOKABLE void startDemo();
    // Shows a sliced file from this computer in place of the printer's.
    void loadModelFile(const QString &path);

    // Takes in one report from the printer; P1 and A1 printers send only what
    // changed, so each is merged into what is known.
    void applyReport(const QJsonObject &report);

signals:
    void connectionChanged();
    void settingsChanged();
    void statusChanged();
    void modelChanged();
    void fillChanged();

private:
    double number(const char *key) const;
    void setConnection(const QString &connection, const QString &error = {});
    void setModel(const QString &model);
    void openLink();
    void reconnectLater();
    void fetchModelIfNeeded();
    void demoTick();

    QString m_configPath;
    QString m_host, m_serial, m_accessCode;
    QString m_connection = "setup";
    QString m_connectionError;
    QJsonObject m_print;

    MqttClient m_mqtt;
    QTimer m_retry;
    int m_retryDelay = 2000;

    ModelFetcher m_fetcher;
    QString m_modelJob;
    // A fetch that failed is tried again a few times, and once more when the
    // print starts, in case the file wasn't on the card yet.
    QTimer m_refetch;
    int m_fetchAttempts = 0;
    QString m_attemptedJob;
    QString m_fetchState;
    QString m_localModel;
    QString m_model = "none";
    Toolpath m_path;
    LineGeometry m_toolpath;
    LineGeometry m_grid;

    QTimer m_demo;
    QElapsedTimer m_demoClock;
    qint64 m_demoOffset = 0;
};
