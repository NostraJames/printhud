#pragma once

#include <QByteArray>
#include <QVector>
#include <QVector3D>

// What a print lays down, read from its G-code: every extruded move as a line
// segment, and the height of each layer, so the window can draw the object and
// fill it in up to the layer the printer is on.
struct Toolpath {
    // Two points per segment, in millimetres: x and y on the plate, z up.
    QVector<QVector3D> points;
    // One flag per segment: whether it is the outer wall, the part of the
    // object still drawn as a wireframe above the nozzle.
    QVector<bool> outer;
    // The top of each layer, in the order printed: layer n (from 1) ends at
    // layerTops[n - 1].
    QVector<float> layerTops;
    QVector3D min, max;

    bool isEmpty() const { return points.isEmpty(); }
    int segmentCount() const { return int(outer.size()); }
    // The height everything is filled up to while the printer works on
    // `layer` (from 1); below the object before the first layer.
    float topOfLayer(int layer) const;
};

// Reads Bambu Studio's or Orca Slicer's G-code. Short moves along a curve are
// joined until the path holds at most `maxSegments` segments, so a large print
// stays light enough to turn smoothly.
Toolpath parseGcode(const QByteArray &gcode, int maxSegments = 400000);

// The G-code of a made-up print, a twisted vase, for demo mode.
QByteArray demoGcode();
