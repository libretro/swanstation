#version 460

/* One level of the picture from the level above it: the mean of four
 * texels, and in the alpha how even the picture is there. FIRST_PASS is
 * set by the bake script for the level made of the picture itself, whose
 * alpha is something else. */

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) out vec4 o_col0;

void main()
{
  ivec2 coords = ivec2(gl_FragCoord.xy) * 2;
  vec4  c00    = texelFetch(samp0, coords, 0);
  vec4  c01    = texelFetch(samp0, coords + ivec2(0, 1), 0);
  vec4  c10    = texelFetch(samp0, coords + ivec2(1, 0), 0);
  vec4  c11    = texelFetch(samp0, coords + ivec2(1, 1), 0);
  vec3  avg    = 0.25 * (c00.rgb + c01.rgb + c10.rgb + c11.rgb);
  float s00    = dot(c00.rgb - avg, c00.rgb - avg);
  float s01    = dot(c01.rgb - avg, c01.rgb - avg);
  float s10    = dot(c10.rgb - avg, c10.rgb - avg);
  float s11    = dot(c11.rgb - avg, c11.rgb - avg);
  float bias   = 1.0 - log2(1000.0 * (s00 + s01 + s10 + s11) + 1.0);
#if !defined(FIRST_PASS)
  bias *= 0.25 * (c00.a + c01.a + c10.a + c11.a);
#endif
  o_col0 = vec4(avg, bias);
}
