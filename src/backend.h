#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

#include "camerastream.h"
#include "linegeometry.h"
#include "modelfetcher.h"
#include "mqttclient.h"
#include "toolpath.h"
#include "watchdog.h"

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

    // The watchdog: "ok", "watch" or "alert", why, and a number for the why
    // (minutes stalled, an error code, percent of the picture changed).
    Q_PROPERTY(QString watchLevel READ watchLevel NOTIFY watchChanged)
    Q_PROPERTY(QString watchReason READ watchReason NOTIFY watchChanged)
    Q_PROPERTY(int watchDetail READ watchDetail NOTIFY watchChanged)
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY watchChanged)
    Q_PROPERTY(double sceneChange READ sceneChange NOTIFY sceneChanged)
    // The camera: whether pictures are arriving, whether the user wants to see
    // them, and a counter that changes with each so the picture reloads.
    Q_PROPERTY(bool cameraLive READ cameraLive NOTIFY cameraChanged)
    Q_PROPERTY(bool cameraVisible READ cameraVisible WRITE setCameraVisible NOTIFY cameraChanged)
    Q_PROPERTY(int cameraSerial READ cameraSerial NOTIFY cameraChanged)
    // Whether the camera can see anything: false when the chamber light is off.
    Q_PROPERTY(bool cameraDark READ cameraDark NOTIFY cameraChanged)
    Q_PROPERTY(bool chamberLight READ chamberLight NOTIFY statusChanged)
    // The link for looking at the camera from another device on the tailnet, or empty while remote view is off.
    Q_PROPERTY(QString remoteUrl READ remoteUrl NOTIFY remoteChanged)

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

    QString watchLevel() const { return m_watchdog.level(); }
    QString watchReason() const { return m_watchdog.reason(); }
    int watchDetail() const { return m_watchdog.detail(); }
    bool watching() const { return m_watching; }
    void setWatching(bool on);
    double sceneChange() const { return m_watchdog.sceneChange(); }
    bool cameraLive() const { return m_camera.live(); }
    bool cameraVisible() const { return m_cameraVisible; }
    void setCameraVisible(bool on);
    int cameraSerial() const { return m_cameraSerial; }
    bool cameraDark() const { return m_cameraDark; }
    bool chamberLight() const;
    // The latest camera picture (null before the first), and how old it is in ms (-1 if none).
    QImage latestFrame() const { return m_frames.get(); }
    qint64 frameAgeMs() const { return m_frameAt.isValid() ? m_frameAt.elapsed() : -1; }
    // Takes in one picture from the camera (also how tests feed one).
    void takeFrame(const QImage &image);
    // Someone is looking through the remote view: keep the camera streaming for the next 20 seconds.
    void remoteSeen();
    QString remoteUrl() const { return m_remoteUrl; }
    void setRemoteUrl(const QString &url);
    // Puts the remote link on the clipboard; false while remote view is off.
    Q_INVOKABLE bool copyRemoteLink();
    // The provider QML asks for pictures; the caller (the QML engine) owns it.
    QQuickImageProvider *makeCameraProvider() const { return m_frames.makeProvider(); }

    // What the user can ask of the running print. Each does nothing, and
    // returns false, unless the printer is connected and the print is in the
    // state that command makes sense for. Never in the demo.
    Q_INVOKABLE bool pausePrint();
    Q_INVOKABLE bool resumePrint();
    // Stops the job for good; the caller asks first.
    Q_INVOKABLE bool abortPrint();
    Q_INVOKABLE bool toggleChamberLight();
    Q_INVOKABLE void dismissAlert();
    // Raises an alert by hand, to see one.
    Q_INVOKABLE void testAlert();
    // The watchdog's reason in words.
    Q_INVOKABLE QString watchText(const QString &reason, int detail) const;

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
    void watchChanged();
    void sceneChanged();
    void cameraChanged();
    void remoteChanged();

private:
    bool sendCommand(const QByteArray &json);
    void updateCamera();
    void notifyAlert(const QString &reason, int detail);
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

    CameraStream m_camera;
    CameraFrames m_frames;
    Watchdog m_watchdog;
    QTimer m_watchTick;
    QElapsedTimer m_clock;
    int m_cameraSerial = 0;
    QElapsedTimer m_frameAt;
    QTimer m_remoteHold;
    QString m_remoteUrl;
    bool m_watching = true, m_cameraVisible = false, m_cameraDark = false;

    QTimer m_demo;
    QElapsedTimer m_demoClock;
    qint64 m_demoOffset = 0;
};
