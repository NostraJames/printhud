#include "backend.h"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QProcess>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <cmath>

namespace {

constexpr int brokerPort = 8883;
constexpr int maxRetryDelay = 30000;

// The demo's run, in seconds from its start.
constexpr double demoHeatBed = 4, demoLevel = 7, demoHeatNozzle = 11, demoClean = 13, demoPrint = 103,
                 demoRest = 113;

} // namespace

Backend::Backend(const QString &configPath, QObject *parent)
    : QObject(parent),
      m_configPath(configPath.isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/printhud/printer.json"
                       : configPath) {
    QFile file(m_configPath);
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
        m_host = saved.value("host").toString();
        m_serial = saved.value("serial").toString();
        m_accessCode = saved.value("accessCode").toString();
    }

    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &Backend::openLink);

    connect(&m_mqtt, &MqttClient::connected, this, [this] {
        m_retryDelay = 2000;
        setConnection("online");
        m_mqtt.subscribe("device/" + m_serial + "/report");
        // Asks for the whole state once; after that the printer sends changes.
        m_mqtt.publish("device/" + m_serial + "/request",
                       R"({"pushing":{"sequence_id":"0","command":"pushall","version":1,"push_target":1}})");
    });
    connect(&m_mqtt, &MqttClient::message, this, [this](const QString &, const QByteArray &payload) {
        const QJsonObject message = QJsonDocument::fromJson(payload).object();
        if (message.value("print").isObject())
            applyReport(message.value("print").toObject());
    });
    connect(&m_mqtt, &MqttClient::failed, this, [this](MqttClient::Failure failure) {
        if (m_connection == "demo")
            return;
        setConnection("offline", failure == MqttClient::Refused       ? "refused"
                                 : failure == MqttClient::Unreachable ? "unreachable"
                                                                      : "lost");
        // A wrong access code won't get better by asking often.
        if (failure == MqttClient::Refused)
            m_retryDelay = maxRetryDelay;
        reconnectLater();
    });

    connect(&m_fetcher, &ModelFetcher::loaded, this, [this](const Toolpath &path) {
        m_path = path;
        m_toolpath.setToolpath(m_path);
        const double span = modelSpan();
        m_grid.setGrid(float(std::ceil(span * 1.6 / 10) * 10), span > 60 ? 10.0f : 5.0f);
        setModel("ready");
    });
    m_refetch.setSingleShot(true);
    connect(&m_refetch, &QTimer::timeout, this, [this] {
        m_modelJob.clear();
        fetchModelIfNeeded();
    });

    connect(&m_fetcher, &ModelFetcher::failed, this, [this](ModelFetcher::Failure failure) {
        if ((failure == ModelFetcher::NotOnPrinter || failure == ModelFetcher::DownloadFailed)
            && m_localModel.isEmpty() && m_connection != "demo" && m_fetchAttempts < 3)
            m_refetch.start(15000);
        m_path = {};
        m_toolpath.clear();
        m_grid.clear();
        setModel(failure == ModelFetcher::NotOnPrinter     ? "notOnPrinter"
                 : failure == ModelFetcher::DownloadFailed ? "downloadFailed"
                 : failure == ModelFetcher::MissingTool    ? "missingTool"
                                                           : "noGcode");
    });

    m_clock.start();
    connect(&m_watchdog, &Watchdog::changed, this, &Backend::watchChanged);
    connect(&m_watchdog, &Watchdog::sceneChanged, this, &Backend::sceneChanged);
    connect(&m_watchdog, &Watchdog::alerted, this, &Backend::notifyAlert);
    m_watchTick.setInterval(5000);
    connect(&m_watchTick, &QTimer::timeout, this, [this] {
        if (m_watching)
            m_watchdog.tick(m_clock.elapsed());
    });
    m_watchTick.start();
    m_remoteHold.setSingleShot(true);
    m_remoteHold.setInterval(20000);
    connect(&m_remoteHold, &QTimer::timeout, this, &Backend::updateCamera);
    connect(&m_camera, &CameraStream::liveChanged, this, &Backend::cameraChanged);
    connect(&m_camera, &CameraStream::frame, this, &Backend::takeFrame);

    m_demo.setInterval(100);
    connect(&m_demo, &QTimer::timeout, this, &Backend::demoTick);
}

double Backend::number(const char *key) const {
    // Most numbers come as numbers, but some firmware sends them as strings.
    return m_print.value(QLatin1String(key)).toVariant().toDouble();
}

int Backend::totalLayers() const {
    const int reported = int(number("total_layer_num"));
    return reported > 0 ? reported : int(m_path.layerTops.size());
}

int Backend::downloadPercent() const {
    return downloading() ? preparePercent() : -1;
}

int Backend::preparePercent() const {
    // The A1 calls it gcode_file_prepare_percent; other firmware drops "file".
    return int(number(m_print.contains("gcode_file_prepare_percent") ? "gcode_file_prepare_percent"
                                                                      : "gcode_prepare_percent"));
}

bool Backend::downloading() const {
    // The printer reports PREPARE from the moment a job arrives, and counts
    // gcode_file_prepare_percent up to 100 as the file comes down to its card.
    // Printing from the card, it may sit at 0 for the whole of PREPARE, so
    // a 0 counts only while the printer has nothing else under way.
    if (state() != "PREPARE"
        || (!m_print.contains("gcode_file_prepare_percent") && !m_print.contains("gcode_prepare_percent")))
        return false;
    const int percent = preparePercent();
    return percent > 0 ? percent < 100 : stage() <= 0;
}

int Backend::stage() const {
    if (!m_print.contains("stg_cur"))
        return -1;
    const int stage = int(number("stg_cur"));
    return stage == 255 ? -1 : stage;
}

double Backend::modelHeight() const {
    return m_path.isEmpty() ? 0 : m_path.max.z();
}

double Backend::modelSpan() const {
    if (m_path.isEmpty())
        return 0;
    const QVector3D size = m_path.max - m_path.min;
    return qMax(double(std::hypot(size.x(), size.y())), double(m_path.max.z()));
}

double Backend::layerHeight() const {
    const auto &tops = m_path.layerTops;
    if (tops.size() < 2)
        return 0.2;
    return (tops.last() - tops.first()) / (tops.size() - 1);
}

double Backend::fillHeight() const {
    if (m_path.isEmpty())
        return -1;
    const QString now = state();
    if (now == "FINISH")
        return m_path.max.z() + 1;
    if (now != "RUNNING" && now != "PAUSE" && now != "FAILED")
        return -1;
    const int total = totalLayers();
    const int pathLayers = int(m_path.layerTops.size());
    if (layer() > 0 && total > 0 && pathLayers > 0) {
        // The printer's count and the parser's can differ by a layer or two
        // when the G-code's marks don't match its own; scale one to the other.
        const int at = total == pathLayers ? layer() : int(std::lround(double(layer()) * pathLayers / total));
        return m_path.topOfLayer(qBound(1, at, pathLayers));
    }
    return m_path.min.z() + (m_path.max.z() - m_path.min.z()) * percent() / 100.0;
}

void Backend::start() {
    if (!m_host.isEmpty() && !m_serial.isEmpty() && !m_accessCode.isEmpty())
        openLink();
}

void Backend::connectPrinter(const QString &host, const QString &serial, const QString &accessCode) {
    m_demo.stop();
    m_host = host.trimmed();
    m_serial = serial.trimmed().toUpper();
    m_accessCode = accessCode.trimmed();
    emit settingsChanged();

    QDir().mkpath(QFileInfo(m_configPath).absolutePath());
    QSaveFile file(m_configPath);
    file.setDirectWriteFallback(false);
    const QJsonObject saved{{"host", m_host}, {"serial", m_serial}, {"accessCode", m_accessCode}};
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(saved).toJson());
        if (file.commit())
            // The access code is the printer's password: only its owner reads it.
            QFile::setPermissions(m_configPath, QFile::ReadOwner | QFile::WriteOwner);
    }

    m_print = {};
    m_modelJob.clear();
    m_localModel.clear();
    m_refetch.stop();
    m_fetcher.cancel();
    m_path = {};
    m_toolpath.clear();
    m_grid.clear();
    setModel("none");
    emit statusChanged();
    emit fillChanged();
    m_retryDelay = 2000;
    openLink();
}

void Backend::openLink() {
    m_retry.stop();
    if (m_connection == "demo" || m_host.isEmpty())
        return;
    setConnection("connecting", m_connectionError);
    const QString clientId = QString("printhud-%1").arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
    m_mqtt.connectToHost(m_host, brokerPort, clientId, "bblp", m_accessCode);
}

void Backend::reconnectLater() {
    if (m_retry.isActive())
        return;
    m_retry.start(m_retryDelay);
    m_retryDelay = qMin(m_retryDelay * 2, maxRetryDelay);
}

void Backend::setConnection(const QString &connection, const QString &error) {
    if (connection == m_connection && error == m_connectionError)
        return;
    m_connection = connection;
    m_connectionError = error;
    emit connectionChanged();
}

void Backend::setModel(const QString &model) {
    m_model = model;
    emit modelChanged();
    emit fillChanged();
}

void Backend::applyReport(const QJsonObject &report) {
    for (auto it = report.begin(); it != report.end(); ++it)
        m_print.insert(it.key(), it.value());
    emit statusChanged();
    emit fillChanged();
    fetchModelIfNeeded();
    // The demo's made-up print is nothing to watch.
    if (m_connection != "demo" && m_watching)
        m_watchdog.onStatus(m_print, m_clock.elapsed());
    updateCamera();
}

bool Backend::chamberLight() const {
    for (const QJsonValue &light : m_print.value("lights_report").toArray())
        if (light.toObject().value("node").toString() == "chamber_light")
            return light.toObject().value("mode").toString() == "on";
    return false;
}

void Backend::setWatching(bool on) {
    if (on == m_watching)
        return;
    m_watching = on;
    if (!on)
        m_watchdog.reset();
    else if (m_connection != "demo")
        m_watchdog.onStatus(m_print, m_clock.elapsed());
    emit watchChanged();
}

void Backend::takeFrame(const QImage &image) {
    m_frames.set(image);
    m_frameAt.start();
    ++m_cameraSerial;
    // A frame the chamber light isn't lighting is mostly black.
    const QImage small = image.scaled(16, 12, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    long sum = 0;
    for (int y = 0; y < small.height(); ++y)
        for (int x = 0; x < small.width(); ++x)
            sum += qGray(small.pixel(x, y));
    m_cameraDark = sum / (small.width() * small.height()) < 6;
    emit cameraChanged();
    if (m_watching && m_connection == "online")
        m_watchdog.onFrame(image, m_clock.elapsed());
}

void Backend::remoteSeen() {
    const bool was = m_remoteHold.isActive();
    m_remoteHold.start();
    if (!was)
        updateCamera();
}

void Backend::setRemoteUrl(const QString &url) {
    if (url == m_remoteUrl)
        return;
    m_remoteUrl = url;
    emit remoteChanged();
}

bool Backend::copyRemoteLink() {
    if (m_remoteUrl.isEmpty())
        return false;
    QGuiApplication::clipboard()->setText(m_remoteUrl);
    return true;
}

void Backend::setCameraVisible(bool on) {
    if (on == m_cameraVisible)
        return;
    m_cameraVisible = on;
    updateCamera();
    emit cameraChanged();
}

// The camera streams while there is a print to watch, or while it is on screen.
void Backend::updateCamera() {
    const QString now = state();
    const bool printing = now == "RUNNING" || now == "PAUSE" || now == "PREPARE";
    const bool want = m_connection == "online" && !m_host.isEmpty() && !m_accessCode.isEmpty()
                      && ((printing && m_watching) || m_cameraVisible || m_remoteHold.isActive());
    if (want)
        m_camera.start(m_host, m_accessCode);
    else if (m_camera.running())
        m_camera.stop();
}

bool Backend::sendCommand(const QByteArray &json) {
    if (m_connection != "online")
        return false;
    m_mqtt.publish("device/" + m_serial + "/request", json);
    return true;
}

bool Backend::pausePrint() {
    return state() == "RUNNING"
           && sendCommand(R"({"print":{"sequence_id":"0","command":"pause"}})");
}

bool Backend::resumePrint() {
    return state() == "PAUSE"
           && sendCommand(R"({"print":{"sequence_id":"0","command":"resume"}})");
}

bool Backend::abortPrint() {
    const QString now = state();
    return (now == "RUNNING" || now == "PAUSE" || now == "PREPARE")
           && sendCommand(R"({"print":{"sequence_id":"0","command":"stop"}})");
}

bool Backend::toggleChamberLight() {
    const QByteArray mode = chamberLight() ? "off" : "on";
    return sendCommand(
        R"({"system":{"sequence_id":"0","command":"ledctl","led_node":"chamber_light","led_mode":")" + mode
        + R"(","led_on_time":500,"led_off_time":500,"loop_times":0,"interval_time":0}})");
}

void Backend::dismissAlert() {
    m_watchdog.dismiss(m_clock.elapsed());
}

void Backend::testAlert() {
    m_watchdog.raise("test");
}

QString Backend::watchText(const QString &reason, int detail) const {
    if (reason == "failed")
        return tr("The printer says the print failed");
    if (reason == "error")
        return tr("The printer reports error %1").arg(detail);
    if (reason == "stalled")
        return tr("No progress for %1 min").arg(detail);
    if (reason == "cold")
        return tr("The nozzle has lost its heat (%1°)").arg(detail);
    if (reason == "hms")
        return tr("The printer has a warning");
    if (reason == "scene")
        return tr("The picture changed by %1%: spaghetti or a part knocked off?").arg(detail);
    if (reason == "test")
        return tr("Test alert");
    return {};
}

void Backend::notifyAlert(const QString &reason, int detail) {
    // High-confidence alerts pause the print by themselves: an error code, a
    // nozzle that lost its heat, or the picture changing far more than a print
    // explains (spaghetti, a part knocked off). Resume with P. "failed" needs
    // nothing (the printer already stopped), and stalls/warnings only alert.
    // PRINTHUD_NO_AUTOPAUSE=1 turns this off.
    bool paused = false;
    if ((reason == "error" || reason == "cold" || reason == "scene")
        && !qEnvironmentVariableIsSet("PRINTHUD_NO_AUTOPAUSE"))
        paused = pausePrint();
    // A desktop notification with the last picture, so the alert reaches
    // someone who isn't looking at the window.
    if (qEnvironmentVariableIsSet("PRINTHUD_NO_NOTIFY"))
        return;
    const QString notify = QStandardPaths::findExecutable("notify-send");
    if (notify.isEmpty())
        return;
    QStringList args{"-u", "critical", "-a", "Print HUD"};
    const QImage picture = m_frames.get();
    if (!picture.isNull()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(dir);
        const QString path = dir + "/alert.jpg";
        if (picture.scaledToWidth(640).save(path, "JPG", 80))
            args << "-i" << path;
    }
    QString body = paused ? tr("%1 (paused)").arg(watchText(reason, detail)) : watchText(reason, detail);
    if (!m_remoteUrl.isEmpty())
        body += "\n" + tr("Look from anywhere: %1").arg(m_remoteUrl);
    args << (jobName().isEmpty() ? tr("The print needs a look") : tr("%1 needs a look").arg(jobName())) << body;
    QProcess::startDetached(notify, args);
}

void Backend::fetchModelIfNeeded() {
    if (m_connection == "demo" || !m_localModel.isEmpty())
        return;
    static const QStringList printing{"PREPARE", "RUNNING", "PAUSE", "FINISH", "FAILED"};
    const QString file = m_print.value("gcode_file").toString();
    if (!printing.contains(state()) || (jobName().isEmpty() && file.isEmpty()))
        return;
    // Fetching a file still arriving gets a piece of it, or nothing.
    if (downloading()) {
        if (m_model != "waiting") {
            m_fetcher.cancel();
            m_refetch.stop();
            m_modelJob.clear();
            setModel("waiting");
        }
        return;
    }
    const QString job = jobName() + "|" + file;
    // A fetch that failed during PREPARE gets another go once printing starts.
    const bool startedSinceFailing = m_model != "ready" && m_model != "loading" && m_fetchState == "PREPARE"
                                     && state() != "PREPARE";
    if (job == m_modelJob && !startedSinceFailing)
        return;
    m_fetchAttempts = job == m_attemptedJob && !startedSinceFailing ? m_fetchAttempts + 1 : 1;
    m_attemptedJob = job;
    m_refetch.stop();
    m_modelJob = job;
    m_fetchState = state();
    setModel("loading");
    m_fetcher.fetch(m_host, m_accessCode, jobName(), file);
}

void Backend::loadModelFile(const QString &path) {
    m_localModel = path;
    setModel("loading");
    m_fetcher.loadFile(path, 1);
}

void Backend::startDemo() {
    m_camera.stop();
    m_watchdog.reset();
    m_retry.stop();
    m_mqtt.disconnectFromHost();
    setConnection("demo");
    m_print = {};
    m_localModel.clear();
    m_modelJob.clear();
    m_refetch.stop();
    setModel("loading");
    m_fetcher.loadGcode(demoGcode());
    m_demoClock.start();
    // PRINTHUD_DEMO_SECONDS starts the demo part way through its run, for
    // screenshots of a print half done.
    m_demoOffset = qEnvironmentVariableIntValue("PRINTHUD_DEMO_SECONDS") * 1000;
    m_demo.start();
    demoTick();
}

void Backend::demoTick() {
    double t = std::fmod((m_demoClock.elapsed() + m_demoOffset) / 1000.0, demoRest);
    const double roomTemp = 24;
    auto approach = [](double from, double to, double progress) {
        return from + (to - from) * (1 - std::exp(-4 * qBound(0.0, progress, 1.0)));
    };
    const double wobble = 0.4 * std::sin(t * 2.3);

    QJsonObject report{{"subtask_name", "Twisted vase"}, {"gcode_file", "Twisted vase.gcode.3mf"}};
    double bed = 65, nozzle = 220, bedTarget = 65, nozzleTarget = 220, progress = 0;
    int stage = 0;
    QString state = "RUNNING";
    if (t < demoHeatBed) {
        state = "PREPARE";
        stage = 2;
        bed = approach(roomTemp, 65, t / demoHeatBed);
        nozzle = roomTemp + 4;
        nozzleTarget = 0;
    } else if (t < demoLevel) {
        state = "PREPARE";
        stage = 1;
        nozzle = approach(roomTemp, 140, (t - demoHeatBed) / 3);
        nozzleTarget = 140;
    } else if (t < demoHeatNozzle) {
        state = "PREPARE";
        stage = 7;
        nozzle = approach(140, 220, (t - demoLevel) / (demoHeatNozzle - demoLevel));
    } else if (t < demoClean) {
        state = "PREPARE";
        stage = 14;
    } else if (t < demoPrint) {
        progress = (t - demoClean) / (demoPrint - demoClean);
        // A filament change part way up, the kind that purges.
        if (progress > 0.55 && progress < 0.6)
            stage = 4;
    } else {
        state = "FINISH";
        stage = -1;
        progress = 1;
        bedTarget = nozzleTarget = 0;
        bed = approach(65, roomTemp, (t - demoPrint) / 20);
        nozzle = approach(220, roomTemp, (t - demoPrint) / 8);
    }
    const int layers = qMax(1, int(m_path.layerTops.size()));
    report.insert("gcode_state", state);
    report.insert("stg_cur", stage < 0 ? 255 : stage);
    report.insert("bed_temper", bed + wobble);
    report.insert("bed_target_temper", bedTarget);
    report.insert("nozzle_temper", nozzle + wobble);
    report.insert("nozzle_target_temper", nozzleTarget);
    report.insert("mc_percent", int(progress * 100));
    report.insert("total_layer_num", layers);
    report.insert("layer_num", state == "PREPARE" ? 0 : qBound(1, int(progress * layers) + 1, layers));
    report.insert("mc_remaining_time", int(std::ceil((1 - progress) * 192)));
    applyReport(report);
}
