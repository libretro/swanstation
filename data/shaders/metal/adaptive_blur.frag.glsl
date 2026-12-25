#version 460

/* The smallest level's alpha, blurred: how much of the smaller levels each
 * part of the picture is made of. */

layout(std140, binding = 0) uniform BlurUBOData {
  ivec2 u_first; /* the picture's first texel, and its last that is read */
  ivec2 u_last;
};

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) out vec4 o_col0;

float Bias(ivec2 offset)
{
  return texelFetch(samp0, clamp(ivec2(gl_FragCoord.xy) + offset, u_first, u_last), 0).a;
}

void main()
{
  float bias = 0.0625 * (Bias(ivec2(-1, -1)) + Bias(ivec2(1, -1)) + Bias(ivec2(-1, 1)) + Bias(ivec2(1, 1)));
  bias += 0.125 * (Bias(ivec2(0, -1)) + Bias(ivec2(-1, 0)) + Bias(ivec2(1, 0)) + Bias(ivec2(0, 1)));
  bias += 0.25 * Bias(ivec2(0, 0));
  o_col0 = vec4(bias, bias, bias, bias);
}
