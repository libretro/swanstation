#version 460

/* The multisampled VRAM, one sample a pixel: the mean of the pixel's. */

layout(std140, binding = 0) uniform ResolveUBOData {
  uint u_samples;
};

layout(binding = 0) uniform sampler2DMS samp0;

layout(location = 0) out vec4 o_col0;

void main()
{
  ivec2 coords = ivec2(gl_FragCoord.xy);
  vec4  value  = texelFetch(samp0, coords, 0);
  for (uint i = 1u; i < u_samples; i++)
    value += texelFetch(samp0, coords, int(i));
  o_col0 = value / float(u_samples);
}
