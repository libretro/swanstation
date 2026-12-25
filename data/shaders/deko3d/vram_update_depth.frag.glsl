#version 460

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

/* The mask bit of every VRAM pixel becomes its depth. */
void main()
{
  gl_FragDepth = texelFetch(samp0, ivec2(gl_FragCoord.xy), 0).a;
}
