#include "toolpath.h"

#include <QtMath>
#include <cmath>
#include <cstdlib>
#include <limits>

float Toolpath::topOfLayer(int layer) const {
    if (layerTops.isEmpty() || layer <= 0)
        return min.z() - 1.0f;
    if (layer > layerTops.size())
        return max.z() + 1.0f;
    return layerTops[layer - 1];
}

namespace {

// Walks the G-code once, following the nozzle and emitting the moves that
// extrude, joined into chords of at least `minLength` millimetres.
class Parser {
public:
    Parser(const QByteArray &gcode, float minLength) : m_gcode(gcode), m_minLength(minLength) {
        // Slicers that mark layers and features let the parser skip the purge
        // line before the first layer and pick out the outer wall; without the
        // marks every extruded move counts, and all of it is wall.
        m_layerMarks = gcode.contains("; CHANGE_LAYER");
        m_featureMarks = gcode.contains("; FEATURE:") || gcode.contains(";TYPE:");
        m_started = !m_layerMarks;
        m_outer = !m_featureMarks;
    }

    Toolpath run() {
        const char *data = m_gcode.constData();
        const qsizetype size = m_gcode.size();
        qsizetype start = 0;
        while (start < size) {
            qsizetype end = start;
            while (end < size && data[end] != '\n')
                ++end;
            line(data + start, data + end);
            start = end + 1;
        }
        finishStroke();

        if (!m_out.points.isEmpty()) {
            const float inf = std::numeric_limits<float>::max();
            QVector3D lo(inf, inf, inf), hi(-inf, -inf, -inf);
            for (const QVector3D &p : std::as_const(m_out.points)) {
                lo = QVector3D(qMin(lo.x(), p.x()), qMin(lo.y(), p.y()), qMin(lo.z(), p.z()));
                hi = QVector3D(qMax(hi.x(), p.x()), qMax(hi.y(), p.y()), qMax(hi.z(), p.z()));
            }
            m_out.min = lo;
            m_out.max = hi;
        }
        return std::move(m_out);
    }

private:
    void line(const char *begin, const char *end) {
        const char *comment = begin;
        while (comment < end && *comment != ';')
            ++comment;
        if (comment < end)
            note(QByteArray::fromRawData(comment, end - comment).trimmed());

        const char *p = begin;
        while (p < comment && (*p == ' ' || *p == '\t'))
            ++p;
        if (p >= comment || (*p != 'G' && *p != 'M' && *p != 'g' && *p != 'm'))
            return;
        const char kind = char(*p & ~0x20);
        char *after = nullptr;
        const long code = std::strtol(p + 1, &after, 10);

        // The words after the command: X10.5 Y-3 E.02 and so on.
        double words[26];
        bool has[26] = {};
        for (const char *w = after; w < comment; ++w) {
            const char letter = char(*w & ~0x20);
            if (letter < 'A' || letter > 'Z')
                continue;
            char *next = nullptr;
            const double value = std::strtod(w + 1, &next);
            if (next == w + 1)
                continue;
            words[letter - 'A'] = value;
            has[letter - 'A'] = true;
            w = next - 1;
        }
        auto word = [&](char letter, double fallback) { return has[letter - 'A'] ? words[letter - 'A'] : fallback; };

        if (kind == 'M') {
            if (code == 82)
                m_absoluteE = true;
            else if (code == 83)
                m_absoluteE = false;
            return;
        }
        switch (code) {
        case 0:
        case 1: {
            const QVector3D to = target(word);
            move(to, extrusion(word));
            break;
        }
        case 2:
        case 3:
            arc(code == 2, target(word), word('I', 0), word('J', 0), extrusion(word));
            break;
        case 90:
            m_absolute = true;
            break;
        case 91:
            m_absolute = false;
            break;
        case 92:
            if (has['E' - 'A'])
                m_e = word('E', 0);
            m_position = QVector3D(word('X', m_position.x()), word('Y', m_position.y()), word('Z', m_position.z()));
            break;
        default:
            break;
        }
    }

    template <typename Word> QVector3D target(Word word) const {
        if (m_absolute)
            return QVector3D(word('X', m_position.x()), word('Y', m_position.y()), word('Z', m_position.z()));
        return m_position + QVector3D(word('X', 0), word('Y', 0), word('Z', 0));
    }

    // How much filament a move pushes, whichever way E is counted.
    template <typename Word> double extrusion(Word word) {
        const double e = word('E', m_absoluteE ? m_e : 0);
        if (!m_absoluteE)
            return e;
        const double delta = e - m_e;
        m_e = e;
        return delta;
    }

    void note(const QByteArray &comment) {
        // "; CHANGE_LAYER", "; Z_HEIGHT: 0.4", "; FEATURE: Outer wall",
        // and Orca's ";TYPE:Outer wall".
        const QByteArray text = comment.mid(1).trimmed();
        if (text == "CHANGE_LAYER") {
            finishStroke();
            m_started = true;
            m_needTop = true;
        } else if (text.startsWith("Z_HEIGHT:") && m_needTop) {
            pushTop(text.mid(9).trimmed().toFloat());
            m_needTop = false;
        } else if (text.startsWith("FEATURE:") || text.startsWith("TYPE:")) {
            finishStroke();
            const QByteArray feature = text.mid(text.indexOf(':') + 1).trimmed().toLower();
            m_outer = feature == "outer wall" || feature == "external perimeter";
        }
    }

    void pushTop(float z) {
        if (m_out.layerTops.isEmpty() || z > m_out.layerTops.last() + 1e-4f)
            m_out.layerTops << z;
    }

    void move(const QVector3D &to, double e) {
        const bool lays = e > 0 && (to.toVector2D() - m_position.toVector2D()).lengthSquared() > 1e-8f;
        if (lays && m_started) {
            if (m_needTop || !m_layerMarks) {
                if (m_layerMarks || m_out.layerTops.isEmpty() || to.z() > m_out.layerTops.last() + 1e-4f)
                    pushTop(to.z());
                m_needTop = false;
            }
            if (!m_drawing) {
                m_drawing = true;
                m_anchor = m_pending = m_position;
            }
            m_pending = to;
            if ((to - m_anchor).lengthSquared() >= m_minLength * m_minLength) {
                emitSegment(m_anchor, to);
                m_anchor = to;
            }
        } else {
            finishStroke();
        }
        m_position = to;
    }

    // An arc about the point (i, j) from where the nozzle is, cut into short
    // straight moves.
    void arc(bool clockwise, const QVector3D &to, double i, double j, double e) {
        const QVector2D centre = m_position.toVector2D() + QVector2D(float(i), float(j));
        const QVector2D from = m_position.toVector2D() - centre, end = to.toVector2D() - centre;
        const double radius = from.length();
        double start = std::atan2(from.y(), from.x()), stop = std::atan2(end.y(), end.x());
        double sweep = stop - start;
        if (clockwise && sweep >= -1e-9)
            sweep -= 2 * M_PI;
        else if (!clockwise && sweep <= 1e-9)
            sweep += 2 * M_PI;
        const int steps = qBound(1, int(std::ceil(std::abs(sweep) * radius / 0.5)), 720);
        const QVector3D origin = m_position;
        for (int s = 1; s <= steps; ++s) {
            const double t = double(s) / steps;
            const double angle = start + sweep * t;
            const QVector3D point = s == steps ? to
                                               : QVector3D(centre.x() + float(radius * std::cos(angle)),
                                                           centre.y() + float(radius * std::sin(angle)),
                                                           origin.z() + float((to.z() - origin.z()) * t));
            move(point, e / steps);
        }
    }

    void finishStroke() {
        if (m_drawing && m_pending != m_anchor)
            emitSegment(m_anchor, m_pending);
        m_drawing = false;
    }

    void emitSegment(const QVector3D &a, const QVector3D &b) {
        m_out.points << a << b;
        m_out.outer << m_outer;
    }

    const QByteArray &m_gcode;
    const float m_minLength;
    Toolpath m_out;
    QVector3D m_position;
    double m_e = 0;
    bool m_absolute = true;
    bool m_absoluteE = true;
    bool m_layerMarks = false;
    bool m_featureMarks = false;
    bool m_started = false;
    bool m_needTop = false;
    bool m_outer = false;
    bool m_drawing = false;
    QVector3D m_anchor, m_pending;
};

} // namespace

Toolpath parseGcode(const QByteArray &gcode, int maxSegments) {
    // Chords start at a fifth of a millimetre, finer than a line of plastic is
    // wide, and grow until the print fits under the limit.
    float minLength = 0.2f;
    for (int attempt = 0;; ++attempt) {
        Toolpath path = Parser(gcode, minLength).run();
        if (path.segmentCount() <= maxSegments || attempt == 4)
            return path;
        minLength *= qMax(1.5f, float(path.segmentCount()) / maxSegments * 1.3f);
    }
}

QByteArray demoGcode() {
    QByteArray g;
    g.reserve(12 << 20);
    auto add = [&g](const QString &text) { g += text.toUtf8(); };
    add("; printhud demo: a twisted vase\nG90\nM83\n");
    // A purge line along the front, before the first layer: not part of the object.
    add("G1 X18 Y4 Z0.3 F6000\nG1 X120 E12 F1500\n");

    constexpr double cx = 128, cy = 128, layerHeight = 0.2, height = 64;
    constexpr int layers = int(height / layerHeight), around = 144;
    auto radius = [](double theta, double z) {
        const double t = z / height;
        const double r = 15 + 8 * std::sin(t * M_PI * 0.95 + 0.25);
        return r * (1 + 0.09 * std::cos(6 * theta + t * 2.6));
    };
    auto loop = [&](double z, double inset) {
        for (int k = 0; k <= around; ++k) {
            const double theta = 2 * M_PI * k / around;
            const double r = radius(theta, z) - inset;
            add(QString::asprintf(k == 0 ? "G0 X%.3f Y%.3f\n" : "G1 X%.3f Y%.3f E0.04\n", cx + r * std::cos(theta),
                                  cy + r * std::sin(theta)));
        }
    };

    for (int layer = 0; layer < layers; ++layer) {
        const double z = (layer + 1) * layerHeight;
        add(QString::asprintf("; CHANGE_LAYER\n; Z_HEIGHT: %.2f\n; LAYER_HEIGHT: 0.2\nG1 Z%.2f F600\n", z, z));
        add("; FEATURE: Outer wall\n");
        loop(z, 0);
        add("; FEATURE: Inner wall\n");
        loop(z, 0.45);
        loop(z, 0.9);

        const double inner = (15 + 8 * std::sin(z / height * M_PI * 0.95 + 0.25)) * 0.91 - 1.4;
        if (layer < 4 || layer >= layers - 3) {
            add(layer < 4 ? "; FEATURE: Bottom surface\n" : "; FEATURE: Top surface\n");
            for (double r = inner; r > 1; r -= 0.9) {
                for (int k = 0; k <= 72; ++k) {
                    const double theta = 2 * M_PI * k / 72;
                    add(QString::asprintf(k == 0 ? "G0 X%.3f Y%.3f\n" : "G1 X%.3f Y%.3f E0.03\n",
                                          cx + r * std::cos(theta), cy + r * std::sin(theta)));
                }
            }
        } else {
            // Straight sparse infill, crossing the other way each layer.
            add("; FEATURE: Sparse infill\n");
            const double angle = (layer % 2 ? 1 : -1) * M_PI / 4;
            const double ux = std::cos(angle), uy = std::sin(angle);
            for (double d = -inner + 3; d < inner; d += 6) {
                const double half = std::sqrt(inner * inner - d * d);
                const double px = cx - uy * d, py = cy + ux * d;
                add(QString::asprintf("G0 X%.3f Y%.3f\nG1 X%.3f Y%.3f E0.6\n", px - ux * half, py - uy * half,
                                      px + ux * half, py + uy * half));
            }
        }
    }
    return g;
}
