// Below `cutoff` the print is solid: outer wall in the fill color, the inside
// dimmer, and lower layers a little darker for depth. The layer under the
// nozzle glows. Above, the outer wall is drawn faintly every `ghostStep`, the
// wireframe of what is still to come.
VARYING vec3 vPosition;
VARYING float vOuter;

void MAIN()
{
    float y = vPosition.y;
    if (y > cutoff + 0.0005) {
        float rings = y / ghostStep;
        if (vOuter < 0.5 || abs(rings - floor(rings + 0.5)) * ghostStep > band * 0.5)
            discard;
        FRAGCOLOR = vec4(ghostColor.rgb, 1.0);
    } else if (y > cutoff - band) {
        FRAGCOLOR = vec4(hotColor.rgb, 1.0);
    } else {
        float depth = mix(0.7, 1.0, clamp(y / max(cutoff, 0.001), 0.0, 1.0));
        vec3 color = mix(backColor.rgb, fillColor.rgb, mix(0.45, 1.0, vOuter) * depth);
        FRAGCOLOR = vec4(color, 1.0);
    }
}
