#include "watchdog.h"

#include <QJsonArray>
#include <array>
#include <cmath>

namespace {
// Pictures are compared at this size: small enough to be quick and to smooth
// away sensor noise, big enough to see a tangle.
constexpr int sampleWidth = 96, sampleHeight = 72;
constexpr double tooDark = 6;       // the chamber light is off; nothing to judge
constexpr int lightJump = 20;       // the whole picture moved this much: the light changed; start over
constexpr int pixelDifference = 40; // how different one pixel must be to count as changed

bool printing(const QString &state) {
    return state == "RUNNING" || state == "PAUSE" || state == "PREPARE";
}
} // namespace

double Watchdog::number(const QJsonObject &o, const char *key) {
    return o.value(QLatin1String(key)).toVariant().toDouble();
}

QString Watchdog::level() const {
    return !m_alertReason.isEmpty() ? "alert" : !m_watchReason.isEmpty() ? "watch" : "ok";
}

QString Watchdog::reason() const {
    return !m_alertReason.isEmpty() ? m_alertReason : m_watchReason;
}

int Watchdog::detail() const {
    return !m_alertReason.isEmpty() ? m_alertDetail : m_watchDetail;
}

void Watchdog::reset() {
    const QString before = level() + reason();
    m_alertReason.clear();
    m_watchReason.clear();
    m_samples.clear();
    m_streak = m_sceneLevel = 0;
    m_progressKey = -1;
    m_coldSince = -1;
    m_lastError = 0;
    if (m_scene != 0) {
        m_scene = 0;
        emit sceneChanged();
    }
    if (before != level() + reason())
        emit changed();
}

void Watchdog::latch(const QString &reason, int detail, qint64 now) {
    const QString key = reason == "error" ? reason + QString::number(detail) : reason;
    if (!m_alertReason.isEmpty() || m_quietUntil.value(key) > now)
        return;
    m_alertReason = reason;
    m_alertDetail = detail;
    emit changed();
    emit alerted(reason, detail);
}

void Watchdog::setWatch(const QString &reason, int detail) {
    // The first thing found is what is shown.
    if (m_watchReason.isEmpty()) {
        m_watchReason = reason;
        m_watchDetail = detail;
    }
}

void Watchdog::dismiss(qint64 now) {
    if (m_alertReason.isEmpty())
        return;
    // A different error code is news; the same one is not.
    m_quietUntil.insert(m_alertReason == "error" ? m_alertReason + QString::number(m_alertDetail) : m_alertReason,
                        now + m_limits.cooldown);
    m_alertReason.clear();
    emit changed();
}

void Watchdog::raise(const QString &reason, int detail) {
    m_alertReason = reason;
    m_alertDetail = detail;
    emit changed();
    emit alerted(reason, detail);
}

void Watchdog::onStatus(const QJsonObject &print, qint64 now) {
    m_print = print;
    m_prevState = m_state;
    m_state = print.value("gcode_state").toString();

    if (m_state == "FAILED" && printing(m_prevState))
        latch("failed", 0, now);
    else if (m_state == "IDLE" || m_state == "FINISH"
             || (m_state == "PREPARE" && (m_prevState == "IDLE" || m_prevState == "FINISH" || m_prevState == "FAILED")))
        reset(); // a new print, or the end of this one

    const int error = int(number(print, "print_error"));
    if ((m_state == "RUNNING" || m_state == "PAUSE") && error != 0 && error != m_lastError)
        latch("error", error, now);
    m_lastError = error;

    evaluate(now);
}

void Watchdog::evaluate(qint64 now) {
    const QString before = level() + reason() + QString::number(detail());
    m_watchReason.clear();
    m_watchDetail = 0;

    if (m_state != "RUNNING") {
        m_progressKey = -1;
        m_coldSince = -1;
    } else {
        // Progress: the layer and percent moving. A filament change or another
        // stage in the middle doesn't count against it.
        const int stage = m_print.contains("stg_cur") ? int(number(m_print, "stg_cur")) : 0;
        const qint64 key = qint64(number(m_print, "layer_num")) * 1000 + qint64(number(m_print, "mc_percent"));
        if (key != m_progressKey || (stage != 0 && stage != 255)) {
            m_progressKey = key;
            m_progressAt = now;
        } else if (now - m_progressAt >= m_limits.stallAlert) {
            latch("stalled", int((now - m_progressAt) / 60000), now);
        } else if (now - m_progressAt >= m_limits.stallWatch) {
            setWatch("stalled", int((now - m_progressAt) / 60000));
        }

        // The nozzle should hold its heat once printing.
        const double target = number(m_print, "nozzle_target_temper"), temp = number(m_print, "nozzle_temper");
        if (target > 150 && temp < target - 40) {
            if (m_coldSince < 0)
                m_coldSince = now;
            if (now - m_coldSince >= m_limits.cold)
                latch("cold", int(temp), now);
            else
                setWatch("cold", int(temp));
        } else {
            m_coldSince = -1;
        }

        const QJsonValue hms = m_print.value("hms");
        if (hms.isArray() && !hms.toArray().isEmpty())
            setWatch("hms", hms.toArray().size());

        if (m_sceneLevel == 2)
            latch("scene", int(std::lround(m_scene * 100)), now);
        else if (m_sceneLevel == 1)
            setWatch("scene", int(std::lround(m_scene * 100)));
    }

    if (before != level() + reason() + QString::number(detail()))
        emit changed();
}

void Watchdog::onFrame(const QImage &image, qint64 now) {
    if (m_state != "RUNNING" || image.isNull())
        return;
    if (!m_samples.empty() && now - m_samples.back().at < m_limits.sample)
        return;

    QImage gray = image.scaled(sampleWidth, sampleHeight, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .convertToFormat(QImage::Format_Grayscale8);
    double sum = 0;
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < gray.width(); ++x)
            sum += row[x];
    }
    const double mean = sum / (gray.width() * gray.height());

    auto forget = [&] {
        m_samples.clear();
        m_streak = m_sceneLevel = 0;
        if (m_scene != 0) {
            m_scene = 0;
            emit sceneChanged();
        }
    };
    if (mean < tooDark) {
        forget();
        return;
    }
    // The one to compare with: the newest at least a window old.
    const Sample *reference = nullptr;
    for (const Sample &s : m_samples)
        if (now - s.at >= m_limits.sceneWindow)
            reference = &s;
    m_samples.push_back({now, gray, mean});
    while (!m_samples.empty() && now - m_samples.front().at > m_limits.sceneWindow * 2)
        m_samples.pop_front();
    if (!reference)
        return;

    // How the picture differs from the old one. A light switched on or off
    // moves nearly every pixel the same way (the median); a print, or a
    // tangle, moves only some.
    std::array<long, 511> histogram{};
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *a = gray.constScanLine(y), *b = reference->gray.constScanLine(y);
        for (int x = 0; x < gray.width(); ++x)
            ++histogram[int(a[x]) - int(b[x]) + 255];
    }
    const long total = long(gray.width()) * gray.height();
    long seen = 0;
    int shift = 0;
    for (int i = 0; i < 511; ++i)
        if ((seen += histogram[i]) * 2 >= total) {
            shift = i - 255;
            break;
        }
    if (std::abs(shift) > lightJump) {
        forget(); // the light was switched: what came before can't be compared
        m_samples.push_back({now, gray, mean});
        return;
    }
    long changed = 0;
    for (int i = 0; i < 511; ++i)
        if (std::abs(i - 255 - shift) > pixelDifference)
            changed += histogram[i];
    m_scene = double(changed) / (gray.width() * gray.height());
    emit sceneChanged();
    m_streak = m_scene >= m_limits.sceneWatch ? m_streak + 1 : 0;
    m_sceneLevel = m_streak < m_limits.sceneStreak ? 0 : m_scene >= m_limits.sceneAlert ? 2 : 1;
    evaluate(now);
}
