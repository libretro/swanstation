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

layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col0;
#if defined(TEXTURED)
layout(location = 2) in uint a_texcoord;
layout(location = 3) in uint a_texpage;
layout(location = 4) in vec4 a_uv_limits;
#endif

layout(location = 0) COLOR_INTERP out vec4 v_col0;
#if defined(TEXTURED)
layout(location = 1) INTERP out vec2 v_tex0;
layout(location = 2) flat out uvec4 v_texpage;
layout(location = 3) flat out vec4 v_uv_limits;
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

void main()
{
  /* Native resolution samples at pixel centres; scaled up, the
   * coordinates are already where they have to be. */
  float vertex_offset = (u_resolution_scale == 1u) ? 0.5 : 0.0;

  /* 0..1024 x 0..512 to clip space, row 0 at the top. */
  float pos_x = ((a_pos.x + vertex_offset) /  512.0) - 1.0;
  float pos_y = ((a_pos.y + vertex_offset) / -256.0) + 1.0;

  float pos_z = (u_pgxp_depth != 0u) ? a_pos.w : a_pos.z;
  float pos_w = a_pos.w;

  gl_Position = vec4(pos_x * pos_w, pos_y * pos_w, pos_z * pos_w, pos_w);

  v_col0 = a_col0;

#if defined(TEXTURED)
  v_tex0 = vec2(float((a_texcoord & 0xFFFFu) * u_resolution_scale),
                float((a_texcoord >> 16)     * u_resolution_scale));

  v_texpage.x = ( a_texpage        & 15u ) * 64u  * u_resolution_scale;
  v_texpage.y = ((a_texpage >>  4) &  1u ) * 256u * u_resolution_scale;
  v_texpage.z = ((a_texpage >> 16) & 63u ) * 16u  * u_resolution_scale;
  v_texpage.w = ((a_texpage >> 22) & 511u)        * u_resolution_scale;

  v_uv_limits = a_uv_limits * vec4(255.0, 255.0, 255.0, 255.0);
#endif
}
