#include "linegeometry.h"

#include <cmath>

namespace {

constexpr int floatsPerVertex = 7; // x, y, z, then r, g, b, a

void append(QByteArray &data, const QVector3D &p, float flag) {
    const float vertex[floatsPerVertex] = {p.x(), p.y(), p.z(), flag, 0, 0, 1};
    data.append(reinterpret_cast<const char *>(vertex), sizeof(vertex));
}

} // namespace

LineGeometry::LineGeometry(QQuick3DObject *parent) : QQuick3DGeometry(parent) {
    clear();
}

void LineGeometry::clear() {
    QQuick3DGeometry::clear();
    setStride(floatsPerVertex * sizeof(float));
    setPrimitiveType(PrimitiveType::Lines);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::ColorSemantic, 3 * sizeof(float), Attribute::F32Type);
    setVertexData({});
    update();
}

void LineGeometry::setToolpath(const Toolpath &path) {
    clear();
    if (path.isEmpty())
        return;
    const float cx = (path.min.x() + path.max.x()) / 2, cy = (path.min.y() + path.max.y()) / 2;
    // Plate x stays x, height goes up y, and plate y comes toward the viewer
    // as -z, so the object stands the way it does on the printer.
    auto place = [&](const QVector3D &p) { return QVector3D(p.x() - cx, p.z(), -(p.y() - cy)); };

    QByteArray data;
    data.reserve(path.points.size() * floatsPerVertex * sizeof(float));
    for (int s = 0; s < path.segmentCount(); ++s) {
        const float flag = path.outer[s] ? 1.0f : 0.0f;
        append(data, place(path.points[2 * s]), flag);
        append(data, place(path.points[2 * s + 1]), flag);
    }
    setVertexData(data);
    setBounds(place(QVector3D(path.min.x(), path.max.y(), path.min.z())),
              place(QVector3D(path.max.x(), path.min.y(), path.max.z())));
    update();
}

void LineGeometry::setGrid(float size, float step) {
    clear();
    const int lines = qMax(1, int(std::round(size / step)));
    const float half = lines * step / 2;
    QByteArray data;
    for (int i = 0; i <= lines; ++i) {
        const float at = -half + i * step;
        append(data, QVector3D(at, 0, -half), 0);
        append(data, QVector3D(at, 0, half), 0);
        append(data, QVector3D(-half, 0, at), 0);
        append(data, QVector3D(half, 0, at), 0);
    }
    setVertexData(data);
    setBounds(QVector3D(-half, 0, -half), QVector3D(half, 0, half));
    update();
}
