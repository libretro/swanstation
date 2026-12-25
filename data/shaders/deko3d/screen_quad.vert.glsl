#version 460

/* One triangle over the whole viewport, from the vertex index alone.
 * v_tex0 runs 0..1 across the viewport with (0, 0) at its upper left. */

layout(location = 0) out VertexData {
  vec2 v_tex0;
};

void main()
{
  v_tex0 = vec2(float((uint(gl_VertexID) << 1) & 2u), float(uint(gl_VertexID) & 2u));
  gl_Position = vec4(v_tex0 * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}
