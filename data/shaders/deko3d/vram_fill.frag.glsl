#version 460

layout(std140, binding = 0) uniform FillUBOData {
  uvec2 u_dst_coords;
  uvec2 u_end_coords;
  vec4  u_fill_color;
  uint  u_interlaced_displayed_field;
  uint  u_interlaced;
  uint  u_wrapped;
  uint  u_pgxp_depth;
};

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

void main()
{
  uvec2 dst_coords = uvec2(gl_FragCoord.x, gl_FragCoord.y);

  if (u_interlaced != 0u)
  {
    if ((dst_coords.y & 1u) == u_interlaced_displayed_field)
      discard;
  }

  if (u_wrapped != 0u)
  {
    if ((dst_coords.x < u_dst_coords.x && dst_coords.x >= u_end_coords.x) ||
        (dst_coords.y < u_dst_coords.y && dst_coords.y >= u_end_coords.y))
    {
      discard;
    }
  }

  o_col0 = u_fill_color;
  gl_FragDepth = (u_pgxp_depth != 0u) ? 1.0 : u_fill_color.a;
}
