#version 460

/* DEPTH_24BIT and SMOOTH_CHROMA are set by the bake script. */

layout(std140, binding = 0) uniform DisplayUBOData {
  uvec2 u_vram_offset;
  uint  u_crop_left;
  uint  u_field_offset;
  uint  u_resolution_scale;
  uint  u_interlaced;
  uint  u_interleaved;
  uint  u_output_scale;
  uvec2 u_dst_offset;
};

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

#if defined(DEPTH_24BIT)
vec3 RGBToYUV(vec3 rgb)
{
  return vec3(dot(rgb, vec3( 0.299,    0.587,    0.114)),
              dot(rgb, vec3(-0.14713, -0.28886,  0.436)),
              dot(rgb, vec3( 0.615,   -0.51499, -0.10001)));
}

vec3 YUVToRGB(vec3 yuv)
{
  return vec3(dot(yuv, vec3(1.0,  0.0,      1.13983)),
              dot(yuv, vec3(1.0, -0.39465, -0.58060)),
              dot(yuv, vec3(1.0,  2.03211,  0.0)));
}

uint RGBA8ToRGBA5551(vec4 v)
{
  uint r = uint(roundEven(v.r * 31.0));
  uint g = uint(roundEven(v.g * 31.0));
  uint b = uint(roundEven(v.b * 31.0));
  uint a = (v.a != 0.0) ? 1u : 0u;
  return r | (g << 5) | (b << 10) | (a << 15);
}

/* Three bytes of a 24-bit pixel out of two neighbouring 16-bit ones. */
vec3 SampleVRAM24(uvec2 icoords)
{
  const uvec2 clamp_mask = uvec2(1023u, 511u);

  uvec2 vram_coords = u_vram_offset + uvec2((icoords.x * 3u) / 2u, icoords.y);
  uint s0 = RGBA8ToRGBA5551(texelFetch(samp0, ivec2((vram_coords                   & clamp_mask) * u_resolution_scale), 0));
  uint s1 = RGBA8ToRGBA5551(texelFetch(samp0, ivec2(((vram_coords + uvec2(1u, 0u)) & clamp_mask) * u_resolution_scale), 0));

  uint s1s0 = ((s1 << 16u) | s0) >> ((icoords.x & 1u) * 8u);
  return vec3(float( s1s0         & 0xFFu) / 255.0,
              float((s1s0 >>  8u) & 0xFFu) / 255.0,
              float((s1s0 >> 16u) & 0xFFu) / 255.0);
}

#if defined(SMOOTH_CHROMA)
vec3 SampleVRAMAverage2x2(uvec2 icoords)
{
  vec3 value = SampleVRAM24(icoords);
  value     += SampleVRAM24(icoords + uvec2(0u, 1u));
  value     += SampleVRAM24(icoords + uvec2(1u, 0u));
  value     += SampleVRAM24(icoords + uvec2(1u, 1u));
  return value * 0.25;
}

/* Luma of the pixel itself, chroma interpolated between the 2x2 block
 * means around it. */
vec3 SampleVRAM24Smoothed(uvec2 icoords)
{
  ivec2 base  = ivec2(icoords) - 1;
  uvec2 low   = uvec2(max(base & ~1, ivec2(0, 0)));
  uvec2 high  = low + 2u;
  vec2  coeff = vec2(base & 1) * 0.5 + 0.25;

  vec3 p   = SampleVRAM24(icoords);
  vec3 p00 = SampleVRAMAverage2x2(low);
  vec3 p01 = SampleVRAMAverage2x2(uvec2(low.x,  high.y));
  vec3 p10 = SampleVRAMAverage2x2(uvec2(high.x, low.y));
  vec3 p11 = SampleVRAMAverage2x2(high);

  vec3 s = mix(mix(p00, p10, coeff.x),
               mix(p01, p11, coeff.x),
               coeff.y);

  float y  = RGBToYUV(p).x;
  vec2  uv = RGBToYUV(s).yz;
  return YUVToRGB(vec3(y, uv));
}
#endif
#endif

void main()
{
  /* u_dst_offset is where the display area starts in the target. */
  uvec2 icoords = uvec2(gl_FragCoord.xy) - u_dst_offset;

#if defined(DEPTH_24BIT)
  /* 24-bit pixels exist at native resolution only; the target is
   * u_output_scale times that. The half added to the dividend keeps the
   * quotient exact however the division is carried out in floating
   * point. */
  icoords = uvec2((vec2(icoords) + vec2(0.5, 0.5)) / float(u_output_scale));
#endif

  icoords.x += u_crop_left;

  if (u_interlaced != 0u)
  {
    /* The other field's rows keep what the target already holds. */
    if ((icoords.y & 1u) != u_field_offset)
      discard;

    if (u_interleaved != 0u)
      icoords.y &= ~1u;
    else
      icoords.y >>= 1u;
  }

#if defined(DEPTH_24BIT)
#if defined(SMOOTH_CHROMA)
  o_col0 = vec4(SampleVRAM24Smoothed(icoords), 1.0);
#else
  o_col0 = vec4(SampleVRAM24(icoords), 1.0);
#endif
#else
  /* Both terms are below the VRAM size, so one subtraction wraps the sum. */
  uvec2 vram_size = uvec2(1024u, 512u) * u_resolution_scale;
  uvec2 coords = icoords + u_vram_offset;
  if (coords.x >= vram_size.x)
    coords.x -= vram_size.x;
  if (coords.y >= vram_size.y)
    coords.y -= vram_size.y;
  o_col0 = vec4(texelFetch(samp0, ivec2(coords), 0).rgb, 1.0);
#endif
}
