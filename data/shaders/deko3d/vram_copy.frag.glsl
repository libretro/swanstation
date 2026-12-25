#version 460

layout(std140, binding = 0) uniform CopyUBOData {
  uvec2 u_src_coords;
  uvec2 u_dst_coords;
  uvec2 u_end_coords;
  uvec2 u_size;
  bool  u_set_mask_bit;
  float u_depth_value;
  uint  u_resolution_scale;
  uint  u_pgxp_depth;
};

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

void main()
{
  uvec2 VRAM_SIZE = uvec2(1024u, 512u) * u_resolution_scale;
  uvec2 dst_coords = uvec2(gl_FragCoord.x, gl_FragCoord.y);

  /* Leave the pixels outside a wrapped copy alone. */
  if ((dst_coords.x < u_dst_coords.x && dst_coords.x >= u_end_coords.x) ||
      (dst_coords.y < u_dst_coords.y && dst_coords.y >= u_end_coords.y))
  {
    discard;
  }

  uvec2 offset;
  offset.x = (dst_coords.x < u_dst_coords.x)
             ? (VRAM_SIZE.x - u_dst_coords.x + dst_coords.x)
             : (dst_coords.x - u_dst_coords.x);
  offset.y = (dst_coords.y < u_dst_coords.y)
             ? (VRAM_SIZE.y - u_dst_coords.y + dst_coords.y)
             : (dst_coords.y - u_dst_coords.y);

  /* Both terms are below VRAM_SIZE, so one subtraction wraps the sum. */
  uvec2 src_coords = u_src_coords + offset;
  if (src_coords.x >= VRAM_SIZE.x)
    src_coords.x -= VRAM_SIZE.x;
  if (src_coords.y >= VRAM_SIZE.y)
    src_coords.y -= VRAM_SIZE.y;

  vec4 color = texelFetch(samp0, ivec2(src_coords), 0);
  o_col0     = vec4(color.xyz, u_set_mask_bit ? 1.0 : color.a);
  gl_FragDepth = (u_pgxp_depth != 0u)
                 ? 1.0
                 : (u_set_mask_bit ? 1.0
                                   : ((o_col0.a == 1.0) ? u_depth_value : 0.0));
}
