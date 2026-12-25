#version 460

layout(std140, binding = 0) uniform WriteUBOData {
  uvec2 u_base_coords;
  uvec2 u_end_coords;
  uvec2 u_size;
  uint  u_buffer_base_offset;
  uint  u_mask_or_bits;
  float u_depth_value;
  uint  u_resolution_scale;
  uint  u_pgxp_depth;
};

/* The 16-bit pixels of the transfer, two to a word, as the CPU wrote
 * them into the upload ring. */
layout(std430, binding = 0) readonly restrict buffer UploadData {
  uint ssbo_data[];
};

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

vec4 RGBA5551ToRGBA8(uint v)
{
  uint r = (v       ) & 31u;
  uint g = (v >>  5u) & 31u;
  uint b = (v >> 10u) & 31u;
  uint a = (v >> 15u) &  1u;
  return vec4(float(r) / 31.0, float(g) / 31.0, float(b) / 31.0, float(a));
}

void main()
{
  const uvec2 native_size = uvec2(1024u, 512u);

  /* The half added to the dividend keeps the quotient exact however
   * the division is carried out in floating point. */
  uvec2 coords = uvec2((floor(gl_FragCoord.xy) + vec2(0.5, 0.5)) / float(u_resolution_scale));

  /* Leave the pixels outside a wrapped write alone. */
  if ((coords.x < u_base_coords.x && coords.x >= u_end_coords.x) ||
      (coords.y < u_base_coords.y && coords.y >= u_end_coords.y))
  {
    discard;
  }

  uvec2 offset;
  offset.x = (coords.x < u_base_coords.x)
             ? (native_size.x - u_base_coords.x + coords.x)
             : (coords.x - u_base_coords.x);
  offset.y = (coords.y < u_base_coords.y)
             ? (native_size.y - u_base_coords.y + coords.y)
             : (coords.y - u_base_coords.y);

  uint buffer_offset = u_buffer_base_offset + (offset.y * u_size.x) + offset.x;
  uint word          = ssbo_data[buffer_offset >> 1u];
  uint shift         = (buffer_offset & 1u) * 16u;
  uint value         = (word >> shift) | u_mask_or_bits;

  o_col0 = RGBA5551ToRGBA8(value);
  gl_FragDepth = (u_pgxp_depth != 0u) ? 1.0
                                      : ((o_col0.a == 1.0) ? u_depth_value : 0.0);
}
