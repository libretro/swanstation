#version 460

/* The picture with each part from the level its weight asks for. */

layout(std140, binding = 0) uniform CompositeUBOData {
  vec2  u_offset; /* from the target's pixels to the picture's */
  vec2  u_rcp_size;
  float u_max_level;
};

layout(binding = 0) uniform sampler2D samp0;
layout(binding = 1) uniform sampler2D samp1;

layout(location = 0) out vec4 o_col0;

void main()
{
  vec2  uv  = (gl_FragCoord.xy + u_offset) * u_rcp_size;
  float mip = u_max_level * textureLod(samp1, uv, 0.0).r;
#ifdef SHOW_LEVEL /* tests/metal/sample_forms.py */
  o_col0 = vec4(vec3(mip / 3.0), 1.0);
#else
  o_col0 = vec4(textureLod(samp0, uv, mip).rgb, 1.0);
#endif
}
