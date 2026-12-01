// Passes the toolpath's position and its outer-wall flag (the vertex color's
// red) on to the fragment shader, which decides what is printed yet.
VARYING vec3 vPosition;
VARYING float vOuter;

void MAIN()
{
    vPosition = VERTEX;
    vOuter = COLOR.r;
    POSITION = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
