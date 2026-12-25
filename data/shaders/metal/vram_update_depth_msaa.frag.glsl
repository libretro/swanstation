#version 460

layout(binding = 0) uniform sampler2DMS samp0;

/* The mask bit of every sample of the VRAM becomes that sample's depth. */
void main()
{
  gl_FragDepth = texelFetch(samp0, ivec2(gl_FragCoord.xy), gl_SampleID).a;
}
