#version 460

layout(std140, binding = 0) uniform DownsampleUBOData {
  uvec2 u_src_offset;
  uvec2 u_dst_offset;
  uint  u_resolution_scale;
};

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

/* Each output pixel is the mean of the scale x scale block under it.
 * The pixel at u_dst_offset in the target takes the block at
 * u_src_offset in the source. */
void main()
{
  vec3 color = vec3(0.0, 0.0, 0.0);
  uvec2 base_coords = u_src_offset + (uvec2(gl_FragCoord.xy) - u_dst_offset) * u_resolution_scale;
  for (uint offset_x = 0u; offset_x < u_resolution_scale; offset_x++)
  {
    for (uint offset_y = 0u; offset_y < u_resolution_scale; offset_y++)
      color += texelFetch(samp0, ivec2(base_coords + uvec2(offset_x, offset_y)), 0).rgb;
  }
  color /= float(u_resolution_scale * u_resolution_scale);
  o_col0 = vec4(color, 1.0);
}
