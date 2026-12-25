#version 460

layout(std140, binding = 0) uniform ReadbackUBOData {
  uvec2 u_base_coords;
  uvec2 u_size;
  uint  u_resolution_scale;
};

layout(binding = 0) uniform sampler2D samp0;

layout(location = 0) in VertexData {
  vec2 v_tex0;
};

layout(location = 0) out vec4 o_col0;

uint RGBA8ToRGBA5551(vec4 v)
{
  uint r = uint(roundEven(v.r * 31.0));
  uint g = uint(roundEven(v.g * 31.0));
  uint b = uint(roundEven(v.b * 31.0));
  uint a = (v.a != 0.0) ? 1u : 0u;
  return r | (g << 5) | (b << 10) | (a << 15);
}

uint SampleVRAM(uvec2 coords)
{
  if (u_resolution_scale == 1u)
    return RGBA8ToRGBA5551(texelFetch(samp0, ivec2(coords), 0));

  /* Box filter back down to native resolution. */
  vec4  value       = vec4(0.0);
  uvec2 base_coords = coords * u_resolution_scale;
  for (uint oy = 0u; oy < u_resolution_scale; oy++)
    for (uint ox = 0u; ox < u_resolution_scale; ox++)
      value += texelFetch(samp0, ivec2(base_coords + uvec2(ox, oy)), 0);
  value /= float(u_resolution_scale * u_resolution_scale);
  return RGBA8ToRGBA5551(value);
}

/* Two 16-bit VRAM pixels go into each RGBA8 output texel, so the target
 * rows are the VRAM rows as the CPU keeps them. */
void main()
{
  uvec2 sample_coords = uvec2(uint(gl_FragCoord.x) * 2u,
                              uint(gl_FragCoord.y));
  sample_coords += u_base_coords;

  uint left  = SampleVRAM(sample_coords);
  uint right = SampleVRAM(uvec2(sample_coords.x + 1u, sample_coords.y));

  o_col0 = vec4(float( left         & 0xFFu),
                float((left  >> 8u) & 0xFFu),
                float( right        & 0xFFu),
                float((right >> 8u) & 0xFFu)) / 255.0;
}
