#version 460


#if defined(INTERP_SAMPLE)
#  define INTERP sample
#elif defined(INTERP_CENTROID)
#  define INTERP centroid
#else
#  define INTERP
#endif

#if defined(NOPERSP)
#  define COLOR_INTERP noperspective INTERP
#else
#  define COLOR_INTERP INTERP
#endif

layout(std140, binding = 0) uniform BatchUBOData {
  uvec2 u_texture_window_and;
  uvec2 u_texture_window_or;
  float u_src_alpha_factor;
  float u_dst_alpha_factor;
  uint  u_interlaced_displayed_field;
  bool  u_set_mask_while_drawing;
  uint  u_resolution_scale;
  uint  u_true_color;
  uint  u_scaled_dithering;
  uint  u_dithering;
  uint  u_interlacing;
  uint  u_pgxp_depth;
  uint  u_uv_limits;
  uint  u_render_mode;
};

#define RESOLUTION_SCALE u_resolution_scale
#define DITHERING        (u_dithering != 0u)
#define INTERLACING      (u_interlacing != 0u)
#define DITHERING_SCALED (u_scaled_dithering != 0u)
#define TRUE_COLOR       (u_true_color != 0u)

/* Unsigned division by the resolution scale. The half added to the
 * dividend keeps the quotient exact however the division is carried
 * out in floating point. */
uvec2 DivideByScale(uvec2 v)
{
  return uvec2((vec2(v) + vec2(0.5, 0.5)) / float(RESOLUTION_SCALE));
}

layout(location = 0) COLOR_INTERP in vec4 v_col0;

layout(location = 0, index = 0) out vec4 o_col0;
#if defined(DUAL_SOURCE)
layout(location = 0, index = 1) out vec4 o_col1;
#endif

const int s_dither_values[16] = int[16](
  -4,  0, -3,  1,
   2, -2,  3, -1,
  -3,  1, -4,  0,
   3, -1,  2, -2
);

uvec3 ApplyDithering(uvec2 coord, uvec3 icol)
{
  uvec2 fc = DITHERING_SCALED
             ? (coord                     & uvec2(3u, 3u))
             : (DivideByScale(coord)       & uvec2(3u, 3u));
  int offset = s_dither_values[fc.y * 4u + fc.x];

  if (TRUE_COLOR)
    return uvec3(clamp(ivec3(icol) + ivec3(offset, offset, offset), 0, 255));
  else
    return uvec3(clamp((ivec3(icol) + ivec3(offset, offset, offset)) >> 3, 0, 31));
}

void main()
{
  uvec3 vertcol = uvec3(v_col0.rgb * vec3(255.0, 255.0, 255.0));

  if (INTERLACING)
  {
    if ((uint(gl_FragCoord.y) & 1u) == u_interlaced_displayed_field)
      discard;
  }

  uvec3 icolor = vertcol;
  float ialpha = 1.0;

  if (DITHERING)
  {
    icolor = ApplyDithering(uvec2(gl_FragCoord.xy), icolor);
  }
  else
  {
    if (!TRUE_COLOR)
      icolor >>= 3;
  }

  float oalpha = float(u_set_mask_while_drawing);

  float premultiply_alpha = (u_render_mode != 0u) ? (ialpha * u_src_alpha_factor) : ialpha;

  // Half of a color goes without its floor: the blend adds half of what is
  // there, and only the sum is to be rounded down. Neither the blend nor an
  // 8-bit target can do that, but with this much off (and GPU_HW_HALF_B)
  // the sum comes to the nearest 5 bits of what it should be.
  vec3 color = TRUE_COLOR
               ? ((vec3(icolor) * premultiply_alpha) / vec3(255.0, 255.0, 255.0))
               : (((premultiply_alpha == 0.5) ? (vec3(icolor) * 0.5 - vec3(0.22, 0.22, 0.22))
                                              : floor(vec3(icolor) * premultiply_alpha)) / vec3(31.0, 31.0, 31.0));

  o_col0 = vec4(color, oalpha);
#if defined(DUAL_SOURCE)
  if ((u_render_mode != 0u))
    o_col1 = vec4(0.0, 0.0, 0.0, u_dst_alpha_factor / ialpha);
  else
    o_col1 = vec4(0.0, 0.0, 0.0, 1.0 - ialpha);
#endif

  gl_FragDepth = (u_pgxp_depth != 0u) ? gl_FragCoord.z : (oalpha * gl_FragCoord.z);
}
