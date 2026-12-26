#include "gl_shaders.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/gl/program.h"

/* The version, extensions and names for the rest, once the context is known. */
static struct
{
   char head[1024];
   bool interface_blocks;
   bool binding_layout;
} s_dialect;

/* GLSL. The names of types and a few functions are those of HLSL, in which the same shaders are kept for
 * Direct3D: see data/shaders. */

static const char s_language[] =
   "#define float2 vec2\n"
   "#define float3 vec3\n"
   "#define float4 vec4\n"
   "#define int2 ivec2\n"
   "#define int3 ivec3\n"
   "#define int4 ivec4\n"
   "#define uint2 uvec2\n"
   "#define uint3 uvec3\n"
   "#define uint4 uvec4\n"
   "#define nointerpolation flat\n"
   "#define frac fract\n"
   "#define lerp mix\n"
   "#define CONSTANT const\n"
   "#define FOR_UNROLL for\n"
   "#define VECTOR_EQ(a, b) ((a) == (b))\n"
   "#define VECTOR_NEQ(a, b) ((a) != (b))\n"
   "#define VECTOR_COMP_EQ(a, b) equal((a), (b))\n"
   "#define SAMPLE_TEXTURE(name, coords) texture(name, coords)\n"
   "#define LOAD_TEXTURE(name, coords, mip) texelFetch(name, coords, mip)\n"
   "#define LOAD_TEXTURE_MS(name, coords, sample) texelFetch(name, coords, int(sample))\n"
   "#define LOAD_TEXTURE_BUFFER(name, index) texelFetch(name, index)\n";

static const char s_screen_vertex_main[] =
   "{\n"
   "  v_tex0 = float2(float((v_id << 1) & 2u), float(v_id & 2u));\n"
   "  v_pos = float4(v_tex0 * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);\n"
   "    v_pos.y = -v_pos.y;\n"
   "}\n";

static const char s_common[] =
   "float fixYCoord(float y)\n"
   "{\n"
   "  return 1.0 - RCP_VRAM_SIZE.y - y;\n"
   "}\n"
   "uint fixYCoord(uint y)\n"
   "{\n"
   "  return VRAM_SIZE.y - y - 1u;\n"
   "}\n"
   "uint RGBA8ToRGBA5551(float4 v)\n"
   "{\n"
   "  uint r = uint(roundEven(v.r * 31.0));\n"
   "  uint g = uint(roundEven(v.g * 31.0));\n"
   "  uint b = uint(roundEven(v.b * 31.0));\n"
   "  uint a = (v.a != 0.0) ? 1u : 0u;\n"
   "  return (r) | (g << 5) | (b << 10) | (a << 15);\n"
   "}\n"
   "float4 RGBA5551ToRGBA8(uint v)\n"
   "{\n"
   "  uint r = (v & 31u);\n"
   "  uint g = ((v >> 5) & 31u);\n"
   "  uint b = ((v >> 10) & 31u);\n"
   "  uint a = ((v >> 15) & 1u);\n"
   "  return float4(float(r) / 31.0, float(g) / 31.0, float(b) / 31.0, float(a));\n"
   "}\n";

/* Without glClipControl, a pixel whose middle is on an edge comes out right, for all but the flattest of edges,
 * where everything is a little higher and, by more, to the left. */
static const char s_position_epsilon[] =
   "  #ifdef DRIVER_V3D\n"
   "    CONSTANT float POS_EPSILON = 0.0001;\n"
   "    CONSTANT float POS_EPSILON_X = 0.0001;\n"
   "  #else\n"
   "    #ifdef DRIVER_POWERVR\n"
   "      CONSTANT float POS_EPSILON = 0.001;\n"
   "      CONSTANT float POS_EPSILON_X = 0.0;\n"
   "    #else\n"
   "      CONSTANT float POS_EPSILON = 0.00001;\n"
   "      CONSTANT float POS_EPSILON_X = 0.00004;\n"
   "    #endif\n"
   "  #endif\n";

static const char s_batch_vertex_main[] =
   "{\n"
   "  float vertex_offset = (RESOLUTION_SCALE == 1u) ? 0.5 : 0.0;\n"
   "  float pos_x = ((a_pos.x + vertex_offset) / 512.0) - 1.0;\n"
   "  float pos_y = ((a_pos.y + vertex_offset) / -256.0) + 1.0;\n"
   "  #if CLIP_ORIGIN\n"
   "    pos_y = -pos_y;\n"
   "  #else\n"
   "    pos_x -= POS_EPSILON_X;\n"
   "    pos_y += POS_EPSILON;\n"
   "  #endif\n"
   "  float pos_z = (u_pgxp_depth != 0u) ? a_pos.w : a_pos.z;\n"
   "  float pos_w = a_pos.w;\n"
   "  pos_z = (pos_z * 2.0) - 1.0;\n"
   "  v_pos = float4(pos_x * pos_w, pos_y * pos_w, pos_z * pos_w, pos_w);\n"
   "  v_col0 = a_col0;\n"
   "  #if TEXTURED\n"
   "    v_tex0 = a_texcoord * float(RESOLUTION_SCALE);\n"
   "    v_texpage.x = (a_texpage & 15u) * 64u * RESOLUTION_SCALE;\n"
   "    v_texpage.y = ((a_texpage >> 4) & 1u) * 256u * RESOLUTION_SCALE;\n"
   "    v_texpage.z = ((a_texpage >> 16) & 63u) * 16u * RESOLUTION_SCALE;\n"
   "    v_texpage.w = ((a_texpage >> 22) & 511u) * RESOLUTION_SCALE;\n"
   "    v_uv_limits = a_uv_limits * float4(255.0, 255.0, 255.0, 255.0);\n"
   "  #endif\n"
   "}\n";

static const char s_filter_bilinear[] =
   "void FilteredSampleFromVRAM(uint4 texpage, float2 coords, float4 uv_limits,\n"
   "                            out float4 texcol, out float ialpha)\n"
   "{\n"
   "  float2 texel_top_left = frac(coords) - float2(0.5, 0.5);\n"
   "  float2 texel_offset = sign(texel_top_left);\n"
   "  float4 fcoords = max(coords.xyxy + float4(0.0, 0.0, texel_offset.x, texel_offset.y),\n"
   "                        float4(0.0, 0.0, 0.0, 0.0));\n"
   "  float4 s00 = SampleFromVRAM(texpage, clamp(fcoords.xy, uv_limits.xy, uv_limits.zw));\n"
   "  float4 s10 = SampleFromVRAM(texpage, clamp(fcoords.zy, uv_limits.xy, uv_limits.zw));\n"
   "  float4 s01 = SampleFromVRAM(texpage, clamp(fcoords.xw, uv_limits.xy, uv_limits.zw));\n"
   "  float4 s11 = SampleFromVRAM(texpage, clamp(fcoords.zw, uv_limits.xy, uv_limits.zw));\n"
   "  float a00 = float(VECTOR_NEQ(s00, TRANSPARENT_PIXEL_COLOR));\n"
   "  float a10 = float(VECTOR_NEQ(s10, TRANSPARENT_PIXEL_COLOR));\n"
   "  float a01 = float(VECTOR_NEQ(s01, TRANSPARENT_PIXEL_COLOR));\n"
   "  float a11 = float(VECTOR_NEQ(s11, TRANSPARENT_PIXEL_COLOR));\n"
   "  float2 weights = abs(texel_top_left);\n"
   "  texcol = lerp(lerp(s00, s10, weights.x), lerp(s01, s11, weights.x), weights.y);\n"
   "  ialpha = lerp(lerp(a00, a10, weights.x), lerp(a01, a11, weights.x), weights.y);\n"
   "  if (ialpha > 0.0)\n"
   "    texcol.rgb /= float3(ialpha, ialpha, ialpha);\n"
   "#if BINALPHA\n"
   "  ialpha = (ialpha >= 0.5) ? 1.0 : 0.0;\n"
   "#endif\n"
   "}\n";

static const char s_filter_jinc2[] =
   "CONSTANT float JINC2_WINDOW_SINC = 0.44;\n"
   "CONSTANT float JINC2_SINC = 0.82;\n"
   "CONSTANT float JINC2_AR_STRENGTH = 0.8;\n"
   "CONSTANT   float halfpi            = 1.5707963267948966192313216916398;\n"
   "CONSTANT   float pi                = 3.1415926535897932384626433832795;\n"
   "CONSTANT   float wa                = 1.382300768;\n"
   "CONSTANT   float wb                = 2.576105976;\n"
   "float d(float2 pt1, float2 pt2)\n"
   "{\n"
   "  float2 v = pt2 - pt1;\n"
   "  return sqrt(dot(v,v));\n"
   "}\n"
   "float min4(float a, float b, float c, float d)\n"
   "{\n"
   "    return min(a, min(b, min(c, d)));\n"
   "}\n"
   "float4 min4(float4 a, float4 b, float4 c, float4 d)\n"
   "{\n"
   "    return min(a, min(b, min(c, d)));\n"
   "}\n"
   "float max4(float a, float b, float c, float d)\n"
   "{\n"
   "  return max(a, max(b, max(c, d)));\n"
   "}\n"
   "float4 max4(float4 a, float4 b, float4 c, float4 d)\n"
   "{\n"
   "    return max(a, max(b, max(c, d)));\n"
   "}\n"
   "float4 resampler(float4 x)\n"
   "{\n"
   "   float4 res;\n"
   "   res = lerp(sin(x*wa)*sin(x*wb)/(x*x), float4(wa*wb, wa*wb, wa*wb, wa*wb), VECTOR_COMP_EQ(x,float4(0.0, 0.0, 0.0, 0.0)));\n"
   "   return res;\n"
   "}\n"
   "void FilteredSampleFromVRAM(uint4 texpage, float2 coords, float4 uv_limits,\n"
   "                            out float4 texcol, out float ialpha)\n"
   "{\n"
   "    float4 weights[4];\n"
   "    float2 dx = float2(1.0, 0.0);\n"
   "    float2 dy = float2(0.0, 1.0);\n"
   "    float2 pc = coords.xy;\n"
   "    float2 tc = (floor(pc-float2(0.5,0.5))+float2(0.5,0.5));\n"
   "    weights[0] = resampler(float4(d(pc, tc    -dx    -dy), d(pc, tc           -dy), d(pc, tc    +dx    -dy), d(pc, tc+2.0*dx    -dy)));\n"
   "    weights[1] = resampler(float4(d(pc, tc    -dx       ), d(pc, tc              ), d(pc, tc    +dx       ), d(pc, tc+2.0*dx       )));\n"
   "    weights[2] = resampler(float4(d(pc, tc    -dx    +dy), d(pc, tc           +dy), d(pc, tc    +dx    +dy), d(pc, tc+2.0*dx    +dy)));\n"
   "    weights[3] = resampler(float4(d(pc, tc    -dx+2.0*dy), d(pc, tc       +2.0*dy), d(pc, tc    +dx+2.0*dy), d(pc, tc+2.0*dx+2.0*dy)));\n"
   "    dx = dx;\n"
   "    dy = dy;\n"
   "    tc = tc;\n"
   "#define sample_texel(coords) SampleFromVRAM(texpage, clamp((coords), uv_limits.xy, uv_limits.zw))\n"
   "    float4 c00 = sample_texel(tc    -dx    -dy);\n"
   "    float a00 = float(VECTOR_NEQ(c00, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c10 = sample_texel(tc           -dy);\n"
   "    float a10 = float(VECTOR_NEQ(c10, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c20 = sample_texel(tc    +dx    -dy);\n"
   "    float a20 = float(VECTOR_NEQ(c20, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c30 = sample_texel(tc+2.0*dx    -dy);\n"
   "    float a30 = float(VECTOR_NEQ(c30, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c01 = sample_texel(tc    -dx       );\n"
   "    float a01 = float(VECTOR_NEQ(c01, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c11 = sample_texel(tc              );\n"
   "    float a11 = float(VECTOR_NEQ(c11, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c21 = sample_texel(tc    +dx       );\n"
   "    float a21 = float(VECTOR_NEQ(c21, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c31 = sample_texel(tc+2.0*dx       );\n"
   "    float a31 = float(VECTOR_NEQ(c31, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c02 = sample_texel(tc    -dx    +dy);\n"
   "    float a02 = float(VECTOR_NEQ(c02, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c12 = sample_texel(tc           +dy);\n"
   "    float a12 = float(VECTOR_NEQ(c12, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c22 = sample_texel(tc    +dx    +dy);\n"
   "    float a22 = float(VECTOR_NEQ(c22, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c32 = sample_texel(tc+2.0*dx    +dy);\n"
   "    float a32 = float(VECTOR_NEQ(c32, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c03 = sample_texel(tc    -dx+2.0*dy);\n"
   "    float a03 = float(VECTOR_NEQ(c03, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c13 = sample_texel(tc       +2.0*dy);\n"
   "    float a13 = float(VECTOR_NEQ(c13, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c23 = sample_texel(tc    +dx+2.0*dy);\n"
   "    float a23 = float(VECTOR_NEQ(c23, TRANSPARENT_PIXEL_COLOR));\n"
   "    float4 c33 = sample_texel(tc+2.0*dx+2.0*dy);\n"
   "    float a33 = float(VECTOR_NEQ(c33, TRANSPARENT_PIXEL_COLOR));\n"
   "#undef sample_texel\n"
   "    float4 min_sample = min4(c11, c21, c12, c22);\n"
   "    float min_sample_alpha = min4(a11, a21, a12, a22);\n"
   "    float4 max_sample = max4(c11, c21, c12, c22);\n"
   "    float max_sample_alpha = max4(a11, a21, a12, a22);\n"
   "    float4 color;\n"
   "    color = float4(dot(weights[0], float4(c00.x, c10.x, c20.x, c30.x)), dot(weights[0], float4(c00.y, c10.y, c20.y, c30.y)), dot(weights[0], float4(c00.z, c10.z, c20.z, c30.z)), dot(weights[0], float4(c00.w, c10.w, c20.w, c30.w)));\n"
   "    color+= float4(dot(weights[1], float4(c01.x, c11.x, c21.x, c31.x)), dot(weights[1], float4(c01.y, c11.y, c21.y, c31.y)), dot(weights[1], float4(c01.z, c11.z, c21.z, c31.z)), dot(weights[1], float4(c01.w, c11.w, c21.w, c31.w)));\n"
   "    color+= float4(dot(weights[2], float4(c02.x, c12.x, c22.x, c32.x)), dot(weights[2], float4(c02.y, c12.y, c22.y, c32.y)), dot(weights[2], float4(c02.z, c12.z, c22.z, c32.z)), dot(weights[2], float4(c02.w, c12.w, c22.w, c32.w)));\n"
   "    color+= float4(dot(weights[3], float4(c03.x, c13.x, c23.x, c33.x)), dot(weights[3], float4(c03.y, c13.y, c23.y, c33.y)), dot(weights[3], float4(c03.z, c13.z, c23.z, c33.z)), dot(weights[3], float4(c03.w, c13.w, c23.w, c33.w)));\n"
   "    color = color/(dot(weights[0], float4(1,1,1,1)) + dot(weights[1], float4(1,1,1,1)) + dot(weights[2], float4(1,1,1,1)) + dot(weights[3], float4(1,1,1,1)));\n"
   "    float alpha;\n"
   "    alpha = dot(weights[0], float4(a00, a10, a20, a30));\n"
   "    alpha+= dot(weights[1], float4(a01, a11, a21, a31));\n"
   "    alpha+= dot(weights[2], float4(a02, a12, a22, a32));\n"
   "    alpha+= dot(weights[3], float4(a03, a13, a23, a33));\n"
   "    alpha = alpha/(dot(weights[0], float4(1,1,1,1)) + dot(weights[1], float4(1,1,1,1)) + dot(weights[2], float4(1,1,1,1)) + dot(weights[3], float4(1,1,1,1)));\n"
   "    float4 aux = color;\n"
   "    float aux_alpha = alpha;\n"
   "    color = clamp(color, min_sample, max_sample);\n"
   "    alpha = clamp(alpha, min_sample_alpha, max_sample_alpha);\n"
   "    color = lerp(aux, color, JINC2_AR_STRENGTH);\n"
   "    alpha = lerp(aux_alpha, alpha, JINC2_AR_STRENGTH);\n"
   "    ialpha = alpha;\n"
   "    texcol = color;\n"
   "    if (ialpha > 0.0)\n"
   "      texcol.rgb /= float3(ialpha, ialpha, ialpha);\n"
   "#if BINALPHA\n"
   "  ialpha = (ialpha >= 0.5) ? 1.0 : 0.0;\n"
   "#endif\n"
   "}\n";

static const char s_filter_xbr[] =
   "CONSTANT int BLEND_NONE = 0;\n"
   "CONSTANT int BLEND_NORMAL = 1;\n"
   "CONSTANT int BLEND_DOMINANT = 2;\n"
   "CONSTANT float LUMINANCE_WEIGHT = 1.0;\n"
   "CONSTANT float EQUAL_COLOR_TOLERANCE = 0.1176470588235294;\n"
   "CONSTANT float STEEP_DIRECTION_THRESHOLD = 2.2;\n"
   "CONSTANT float DOMINANT_DIRECTION_THRESHOLD = 3.6;\n"
   "CONSTANT float4 w = float4(0.2627, 0.6780, 0.0593, 0.5);\n"
   "float DistYCbCr(float4 pixA, float4 pixB)\n"
   "{\n"
   "  const float scaleB = 0.5 / (1.0 - w.b);\n"
   "  const float scaleR = 0.5 / (1.0 - w.r);\n"
   "  float4 diff = pixA - pixB;\n"
   "  float Y = dot(diff, w);\n"
   "  float Cb = scaleB * (diff.b - Y);\n"
   "  float Cr = scaleR * (diff.r - Y);\n"
   "  return sqrt(((LUMINANCE_WEIGHT * Y) * (LUMINANCE_WEIGHT * Y)) + (Cb * Cb) + (Cr * Cr));\n"
   "}\n"
   "bool IsPixEqual(const float4 pixA, const float4 pixB)\n"
   "{\n"
   "  return (DistYCbCr(pixA, pixB) < EQUAL_COLOR_TOLERANCE);\n"
   "}\n"
   "float get_left_ratio(float2 center, float2 origin, float2 direction, float2 scale)\n"
   "{\n"
   "  float2 P0 = center - origin;\n"
   "  float2 proj = direction * (dot(P0, direction) / dot(direction, direction));\n"
   "  float2 distv = P0 - proj;\n"
   "  float2 orth = float2(-direction.y, direction.x);\n"
   "  float side = sign(dot(P0, orth));\n"
   "  float v = side * length(distv * scale);\n"
   "  return smoothstep(-sqrt(2.0)/2.0, sqrt(2.0)/2.0, v);\n"
   "}\n"
   "#define P(coord, xoffs, yoffs) SampleFromVRAM(texpage, clamp(coords + float2((xoffs), (yoffs)), uv_limits.xy, uv_limits.zw))\n"
   "void FilteredSampleFromVRAM(uint4 texpage, float2 coords, float4 uv_limits,\n"
   "                            out float4 texcol, out float ialpha)\n"
   "{\n"
   "  float2 scale = float2(8.0, 8.0);\n"
   "  float2 pos = frac(coords.xy) - float2(0.5, 0.5);\n"
   "  float2 coord = coords.xy - pos;\n"
   "  float4 A = P(coord, -1,-1);\n"
   "  float Aw = A.w;\n"
   "  A.w = float(VECTOR_NEQ(A, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 B = P(coord,  0,-1);\n"
   "  float Bw = B.w;\n"
   "  B.w = float(VECTOR_NEQ(B, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 C = P(coord,  1,-1);\n"
   "  float Cw = C.w;\n"
   "  C.w = float(VECTOR_NEQ(C, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 D = P(coord, -1, 0);\n"
   "  float Dw = D.w;\n"
   "  D.w = float(VECTOR_NEQ(D, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 E = P(coord, 0, 0);\n"
   "  float Ew = E.w;\n"
   "  E.w = float(VECTOR_NEQ(E, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 F = P(coord,  1, 0);\n"
   "  float Fw = F.w;\n"
   "  F.w = float(VECTOR_NEQ(F, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 G = P(coord, -1, 1);\n"
   "  float Gw = G.w;\n"
   "  G.w = float(VECTOR_NEQ(G, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 H = P(coord,  0, 1);\n"
   "  float Hw = H.w;\n"
   "  H.w = float(VECTOR_NEQ(H, TRANSPARENT_PIXEL_COLOR));\n"
   "  float4 I = P(coord,  1, 1);\n"
   "  float Iw = I.w;\n"
   "  I.w = float(VECTOR_NEQ(H, TRANSPARENT_PIXEL_COLOR));\n"
   "  int4 blendResult = int4(BLEND_NONE,BLEND_NONE,BLEND_NONE,BLEND_NONE);\n"
   "  if (!((VECTOR_EQ(E,F) && VECTOR_EQ(H,I)) || (VECTOR_EQ(E,H) && VECTOR_EQ(F,I))))\n"
   "  {\n"
   "    float dist_H_F = DistYCbCr(G, E) + DistYCbCr(E, C) + DistYCbCr(P(coord, 0,2), I) + DistYCbCr(I, P(coord, 2,0)) + (4.0 * DistYCbCr(H, F));\n"
   "    float dist_E_I = DistYCbCr(D, H) + DistYCbCr(H, P(coord, 1,2)) + DistYCbCr(B, F) + DistYCbCr(F, P(coord, 2,1)) + (4.0 * DistYCbCr(E, I));\n"
   "    bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_H_F) < dist_E_I;\n"
   "    blendResult.z = ((dist_H_F < dist_E_I) && VECTOR_NEQ(E,F) && VECTOR_NEQ(E,H)) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;\n"
   "  }\n"
   "  if (!((VECTOR_EQ(D,E) && VECTOR_EQ(G,H)) || (VECTOR_EQ(D,G) && VECTOR_EQ(E,H))))\n"
   "  {\n"
   "    float dist_G_E = DistYCbCr(P(coord, -2,1)  , D) + DistYCbCr(D, B) + DistYCbCr(P(coord, -1,2), H) + DistYCbCr(H, F) + (4.0 * DistYCbCr(G, E));\n"
   "    float dist_D_H = DistYCbCr(P(coord, -2,0)  , G) + DistYCbCr(G, P(coord, 0,2)) + DistYCbCr(A, E) + DistYCbCr(E, I) + (4.0 * DistYCbCr(D, H));\n"
   "    bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_D_H) < dist_G_E;\n"
   "    blendResult.w = ((dist_G_E > dist_D_H) && VECTOR_NEQ(E,D) && VECTOR_NEQ(E,H)) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;\n"
   "  }\n"
   "  if (!((VECTOR_EQ(B,C) && VECTOR_EQ(E,F)) || (VECTOR_EQ(B,E) && VECTOR_EQ(C,F))))\n"
   "  {\n"
   "    float dist_E_C = DistYCbCr(D, B) + DistYCbCr(B, P(coord, 1,-2)) + DistYCbCr(H, F) + DistYCbCr(F, P(coord, 2,-1)) + (4.0 * DistYCbCr(E, C));\n"
   "    float dist_B_F = DistYCbCr(A, E) + DistYCbCr(E, I) + DistYCbCr(P(coord, 0,-2), C) + DistYCbCr(C, P(coord, 2,0)) + (4.0 * DistYCbCr(B, F));\n"
   "    bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_B_F) < dist_E_C;\n"
   "    blendResult.y = ((dist_E_C > dist_B_F) && VECTOR_NEQ(E,B) && VECTOR_NEQ(E,F)) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;\n"
   "  }\n"
   "  if (!((VECTOR_EQ(A,B) && VECTOR_EQ(D,E)) || (VECTOR_EQ(A,D) && VECTOR_EQ(B,E))))\n"
   "  {\n"
   "    float dist_D_B = DistYCbCr(P(coord, -2,0), A) + DistYCbCr(A, P(coord, 0,-2)) + DistYCbCr(G, E) + DistYCbCr(E, C) + (4.0 * DistYCbCr(D, B));\n"
   "    float dist_A_E = DistYCbCr(P(coord, -2,-1), D) + DistYCbCr(D, H) + DistYCbCr(P(coord, -1,-2), B) + DistYCbCr(B, F) + (4.0 * DistYCbCr(A, E));\n"
   "    bool dominantGradient = (DOMINANT_DIRECTION_THRESHOLD * dist_D_B) < dist_A_E;\n"
   "    blendResult.x = ((dist_D_B < dist_A_E) && VECTOR_NEQ(E,D) && VECTOR_NEQ(E,B)) ? ((dominantGradient) ? BLEND_DOMINANT : BLEND_NORMAL) : BLEND_NONE;\n"
   "  }\n"
   "  float4 res = E;\n"
   "  float resW = Ew;\n"
   "  if(blendResult.z != BLEND_NONE)\n"
   "  {\n"
   "    float dist_F_G = DistYCbCr(F, G);\n"
   "    float dist_H_C = DistYCbCr(H, C);\n"
   "    bool doLineBlend = (blendResult.z == BLEND_DOMINANT ||\n"
   "                !((blendResult.y != BLEND_NONE && !IsPixEqual(E, G)) || (blendResult.w != BLEND_NONE && !IsPixEqual(E, C)) ||\n"
   "                  (IsPixEqual(G, H) && IsPixEqual(H, I) && IsPixEqual(I, F) && IsPixEqual(F, C) && !IsPixEqual(E, I))));\n"
   "    float2 origin = float2(0.0, 1.0 / sqrt(2.0));\n"
   "    float2 direction = float2(1.0, -1.0);\n"
   "    if(doLineBlend)\n"
   "    {\n"
   "      bool haveShallowLine = (STEEP_DIRECTION_THRESHOLD * dist_F_G <= dist_H_C) && VECTOR_NEQ(E,G) && VECTOR_NEQ(D,G);\n"
   "      bool haveSteepLine = (STEEP_DIRECTION_THRESHOLD * dist_H_C <= dist_F_G) && VECTOR_NEQ(E,C) && VECTOR_NEQ(B,C);\n"
   "      origin = haveShallowLine? float2(0.0, 0.25) : float2(0.0, 0.5);\n"
   "      direction.x += haveShallowLine? 1.0: 0.0;\n"
   "      direction.y -= haveSteepLine? 1.0: 0.0;\n"
   "    }\n"
   "    float4 blendPix = lerp(H,F, step(DistYCbCr(E, F), DistYCbCr(E, H)));\n"
   "    float blendW = lerp(Hw,Fw, step(DistYCbCr(E, F), DistYCbCr(E, H)));\n"
   "    res = lerp(res, blendPix, get_left_ratio(pos, origin, direction, scale));\n"
   "    resW = lerp(resW, blendW, get_left_ratio(pos, origin, direction, scale));\n"
   "  }\n"
   "  if(blendResult.w != BLEND_NONE)\n"
   "  {\n"
   "    float dist_H_A = DistYCbCr(H, A);\n"
   "    float dist_D_I = DistYCbCr(D, I);\n"
   "    bool doLineBlend = (blendResult.w == BLEND_DOMINANT ||\n"
   "                !((blendResult.z != BLEND_NONE && !IsPixEqual(E, A)) || (blendResult.x != BLEND_NONE && !IsPixEqual(E, I)) ||\n"
   "                  (IsPixEqual(A, D) && IsPixEqual(D, G) && IsPixEqual(G, H) && IsPixEqual(H, I) && !IsPixEqual(E, G))));\n"
   "    float2 origin = float2(-1.0 / sqrt(2.0), 0.0);\n"
   "    float2 direction = float2(1.0, 1.0);\n"
   "    if(doLineBlend)\n"
   "    {\n"
   "      bool haveShallowLine = (STEEP_DIRECTION_THRESHOLD * dist_H_A <= dist_D_I) && VECTOR_NEQ(E,A) && VECTOR_NEQ(B,A);\n"
   "      bool haveSteepLine  = (STEEP_DIRECTION_THRESHOLD * dist_D_I <= dist_H_A) && VECTOR_NEQ(E,I) && VECTOR_NEQ(F,I);\n"
   "      origin = haveShallowLine? float2(-0.25, 0.0) : float2(-0.5, 0.0);\n"
   "      direction.y += haveShallowLine? 1.0: 0.0;\n"
   "      direction.x += haveSteepLine? 1.0: 0.0;\n"
   "    }\n"
   "    origin = origin;\n"
   "    direction = direction;\n"
   "    float4 blendPix = lerp(H,D, step(DistYCbCr(E, D), DistYCbCr(E, H)));\n"
   "    float blendW = lerp(Hw,Dw, step(DistYCbCr(E, D), DistYCbCr(E, H)));\n"
   "    res = lerp(res, blendPix, get_left_ratio(pos, origin, direction, scale));\n"
   "    resW = lerp(resW, blendW, get_left_ratio(pos, origin, direction, scale));\n"
   "  }\n"
   "  if(blendResult.y != BLEND_NONE)\n"
   "  {\n"
   "    float dist_B_I = DistYCbCr(B, I);\n"
   "    float dist_F_A = DistYCbCr(F, A);\n"
   "    bool doLineBlend = (blendResult.y == BLEND_DOMINANT ||\n"
   "                !((blendResult.x != BLEND_NONE && !IsPixEqual(E, I)) || (blendResult.z != BLEND_NONE && !IsPixEqual(E, A)) ||\n"
   "                  (IsPixEqual(I, F) && IsPixEqual(F, C) && IsPixEqual(C, B) && IsPixEqual(B, A) && !IsPixEqual(E, C))));\n"
   "    float2 origin = float2(1.0 / sqrt(2.0), 0.0);\n"
   "    float2 direction = float2(-1.0, -1.0);\n"
   "    if(doLineBlend)\n"
   "    {\n"
   "      bool haveShallowLine = (STEEP_DIRECTION_THRESHOLD * dist_B_I <= dist_F_A) && VECTOR_NEQ(E,I) && VECTOR_NEQ(H,I);\n"
   "      bool haveSteepLine  = (STEEP_DIRECTION_THRESHOLD * dist_F_A <= dist_B_I) && VECTOR_NEQ(E,A) && VECTOR_NEQ(D,A);\n"
   "      origin = haveShallowLine? float2(0.25, 0.0) : float2(0.5, 0.0);\n"
   "      direction.y -= haveShallowLine? 1.0: 0.0;\n"
   "      direction.x -= haveSteepLine? 1.0: 0.0;\n"
   "    }\n"
   "    float4 blendPix = lerp(F,B, step(DistYCbCr(E, B), DistYCbCr(E, F)));\n"
   "    float blendW = lerp(Fw,Bw, step(DistYCbCr(E, B), DistYCbCr(E, F)));\n"
   "    res = lerp(res, blendPix, get_left_ratio(pos, origin, direction, scale));\n"
   "    resW = lerp(resW, blendW, get_left_ratio(pos, origin, direction, scale));\n"
   "  }\n"
   "  if(blendResult.x != BLEND_NONE)\n"
   "  {\n"
   "    float dist_D_C = DistYCbCr(D, C);\n"
   "    float dist_B_G = DistYCbCr(B, G);\n"
   "    bool doLineBlend = (blendResult.x == BLEND_DOMINANT ||\n"
   "                !((blendResult.w != BLEND_NONE && !IsPixEqual(E, C)) || (blendResult.y != BLEND_NONE && !IsPixEqual(E, G)) ||\n"
   "                  (IsPixEqual(C, B) && IsPixEqual(B, A) && IsPixEqual(A, D) && IsPixEqual(D, G) && !IsPixEqual(E, A))));\n"
   "    float2 origin = float2(0.0, -1.0 / sqrt(2.0));\n"
   "    float2 direction = float2(-1.0, 1.0);\n"
   "    if(doLineBlend)\n"
   "    {\n"
   "      bool haveShallowLine = (STEEP_DIRECTION_THRESHOLD * dist_D_C <= dist_B_G) && VECTOR_NEQ(E,C) && VECTOR_NEQ(F,C);\n"
   "      bool haveSteepLine  = (STEEP_DIRECTION_THRESHOLD * dist_B_G <= dist_D_C) && VECTOR_NEQ(E,G) && VECTOR_NEQ(H,G);\n"
   "      origin = haveShallowLine? float2(0.0, -0.25) : float2(0.0, -0.5);\n"
   "      direction.x -= haveShallowLine? 1.0: 0.0;\n"
   "      direction.y += haveSteepLine? 1.0: 0.0;\n"
   "    }\n"
   "    float4 blendPix = lerp(D,B, step(DistYCbCr(E, B), DistYCbCr(E, D)));\n"
   "    float blendW = lerp(Dw,Bw, step(DistYCbCr(E, B), DistYCbCr(E, D)));\n"
   "    res = lerp(res, blendPix, get_left_ratio(pos, origin, direction, scale));\n"
   "    resW = lerp(resW, blendW, get_left_ratio(pos, origin, direction, scale));\n"
   "  }\n"
   "  ialpha = res.w;\n"
   "  texcol = float4(res.xyz, resW);\n"
   "  if (ialpha > 0.0)\n"
   "    texcol.rgb /= float3(ialpha, ialpha, ialpha);\n"
   "#if BINALPHA\n"
   "  ialpha = (ialpha >= 0.5) ? 1.0 : 0.0;\n"
   "#endif\n"
   "}\n"
   "#undef P\n";

static const char s_batch_functions[] =
   "uint3 ApplyDithering(uint2 coord, uint3 icol)\n"
   "{\n"
   "  uint2 fc;\n"
   "  coord.y = fixYCoord(coord.y);\n"
   "  if (u_scaled_dithering != 0u)\n"
   "    fc = coord & uint2(3u, 3u);\n"
   "  else\n"
   "    fc = (coord / uint2(RESOLUTION_SCALE, RESOLUTION_SCALE)) & uint2(3u, 3u);\n"
   "  int offset = s_dither_values[fc.y * 4u + fc.x];\n"
   "  if (u_true_color != 0u)\n"
   "    return uint3(clamp(int3(icol) + int3(offset, offset, offset), 0, 255));\n"
   "  else\n"
   "    return uint3(clamp((int3(icol) + int3(offset, offset, offset)) >> 3, 0, 31));\n"
   "}\n"
   "#if TEXTURED\n"
   "CONSTANT float4 TRANSPARENT_PIXEL_COLOR = float4(0.0, 0.0, 0.0, 0.0);\n"
   "uint2 ApplyTextureWindow(uint2 coords)\n"
   "{\n"
   "  uint x = (uint(coords.x) & u_texture_window_and.x) | u_texture_window_or.x;\n"
   "  uint y = (uint(coords.y) & u_texture_window_and.y) | u_texture_window_or.y;\n"
   "  return uint2(x, y);\n"
   "}\n"
   "uint2 ApplyUpscaledTextureWindow(uint2 coords)\n"
   "{\n"
   "  uint2 native_coords = coords / uint2(RESOLUTION_SCALE, RESOLUTION_SCALE);\n"
   "  uint2 coords_offset = coords % uint2(RESOLUTION_SCALE, RESOLUTION_SCALE);\n"
   "  return (ApplyTextureWindow(native_coords) * uint2(RESOLUTION_SCALE, RESOLUTION_SCALE)) + coords_offset;\n"
   "}\n"
   "uint2 FloatToIntegerCoords(float2 coords)\n"
   "{\n"
   "  return uint2((RESOLUTION_SCALE == 1u) ? roundEven(coords) : floor(coords));\n"
   "}\n"
   "float4 SampleFromVRAM(uint4 texpage, float2 coords)\n"
   "{\n"
   "  #if PALETTE\n"
   "    uint2 icoord = ApplyTextureWindow(FloatToIntegerCoords(coords));\n"
   "    uint2 index_coord = icoord;\n"
   "    #if PALETTE_4_BIT\n"
   "      index_coord.x /= 4u;\n"
   "    #elif PALETTE_8_BIT\n"
   "      index_coord.x /= 2u;\n"
   "    #endif\n"
   "    uint2 vicoord = uint2(texpage.x + index_coord.x * RESOLUTION_SCALE, fixYCoord(texpage.y + index_coord.y * RESOLUTION_SCALE));\n"
   "    float4 texel = SAMPLE_TEXTURE(samp0, float2(vicoord) * RCP_VRAM_SIZE);\n"
   "    uint vram_value = RGBA8ToRGBA5551(texel);\n"
   "    #if PALETTE_4_BIT\n"
   "      uint subpixel = icoord.x & 3u;\n"
   "      uint palette_index = (vram_value >> (subpixel * 4u)) & 0x0Fu;\n"
   "    #elif PALETTE_8_BIT\n"
   "      uint subpixel = icoord.x & 1u;\n"
   "      uint palette_index = (vram_value >> (subpixel * 8u)) & 0xFFu;\n"
   "    #endif\n"
   "    uint2 palette_icoord = uint2(texpage.z + (palette_index * RESOLUTION_SCALE), fixYCoord(texpage.w));\n"
   "    return SAMPLE_TEXTURE(samp0, float2(palette_icoord) * RCP_VRAM_SIZE);\n"
   "  #else\n"
   "    uint2 icoord = ApplyUpscaledTextureWindow(FloatToIntegerCoords(coords));\n"
   "    uint2 direct_icoord = uint2(texpage.x + icoord.x, fixYCoord(texpage.y + icoord.y));\n"
   "    return SAMPLE_TEXTURE(samp0, float2(direct_icoord) * RCP_VRAM_SIZE);\n"
   "  #endif\n"
   "}\n"
   "#endif\n";

static const char s_batch_main[] =
   "{\n"
   "  uint3 vertcol = uint3(v_col0.rgb * float3(255.0, 255.0, 255.0));\n"
   "  bool semitransparent;\n"
   "  uint3 icolor;\n"
   "  float ialpha;\n"
   "  float oalpha;\n"
   "  if (u_interlacing != 0u && (fixYCoord(uint(v_pos.y)) & 1u) == u_interlaced_displayed_field)\n"
   "    discard;\n"
   "  #if TEXTURED\n"
   "    float2 coords = v_tex0;\n"
   "    #if PALETTE\n"
   "      coords /= float2(RESOLUTION_SCALE, RESOLUTION_SCALE);\n"
   "    #endif\n"
   "    float4 texcol;\n"
   "    #if TEXTURE_FILTERING\n"
   "      float4 uv_limits = v_uv_limits;\n"
   "      #if !PALETTE\n"
   "        uv_limits *= float(RESOLUTION_SCALE);\n"
   "        uv_limits.zw += float(RESOLUTION_SCALE - 1u);\n"
   "      #endif\n"
   "      FilteredSampleFromVRAM(v_texpage, coords, uv_limits, texcol, ialpha);\n"
   "      if (ialpha < 0.5)\n"
   "        discard;\n"
   "    #else\n"
   "      if (u_uv_limits != 0u)\n"
   "      {\n"
   "        float4 uv_limits = v_uv_limits;\n"
   "        #if !PALETTE\n"
   "          uv_limits *= float(RESOLUTION_SCALE);\n"
   "          uv_limits.zw += float(RESOLUTION_SCALE - 1u);\n"
   "        #endif\n"
   "        texcol = SampleFromVRAM(v_texpage, clamp(coords, uv_limits.xy, uv_limits.zw));\n"
   "      }\n"
   "      else\n"
   "      {\n"
   "        texcol = SampleFromVRAM(v_texpage, coords);\n"
   "      }\n"
   "      if (VECTOR_EQ(texcol, TRANSPARENT_PIXEL_COLOR))\n"
   "        discard;\n"
   "      ialpha = 1.0;\n"
   "    #endif\n"
   "    semitransparent = (texcol.a >= 0.5);\n"
   "    if (u_true_color != 0u)\n"
   "    {\n"
   "      icolor = uint3(texcol.rgb * float3(255.0, 255.0, 255.0));\n"
   "      #if !RAW_TEXTURE\n"
   "        icolor = (icolor * vertcol) >> 7;\n"
   "        if (u_dithering != 0u)\n"
   "          icolor = ApplyDithering(uint2(v_pos.xy), icolor);\n"
   "        else\n"
   "          icolor = min(icolor, uint3(255u, 255u, 255u));\n"
   "      #endif\n"
   "    }\n"
   "    else\n"
   "    {\n"
   "      icolor = uint3(texcol.rgb * float3(255.0, 255.0, 255.0)) >> 3;\n"
   "      #if !RAW_TEXTURE\n"
   "        icolor = (icolor * vertcol) >> 4;\n"
   "        if (u_dithering != 0u)\n"
   "          icolor = ApplyDithering(uint2(v_pos.xy), icolor);\n"
   "        else\n"
   "          icolor = min(icolor >> 3, uint3(31u, 31u, 31u));\n"
   "      #endif\n"
   "    }\n"
   "    oalpha = float(u_set_mask_while_drawing ? 1 : int(semitransparent));\n"
   "  #else\n"
   "    semitransparent = true;\n"
   "    icolor = vertcol;\n"
   "    ialpha = 1.0;\n"
   "    if (u_dithering != 0u)\n"
   "    {\n"
   "      icolor = ApplyDithering(uint2(v_pos.xy), icolor);\n"
   "    }\n"
   "    else\n"
   "    {\n"
   "      if (u_true_color == 0u)\n"
   "        icolor >>= 3;\n"
   "    }\n"
   "    oalpha = float(u_set_mask_while_drawing);\n"
   "  #endif\n"
   "  float premultiply_alpha = ialpha;\n"
   "  if (u_render_mode != 0u)\n"
   "    premultiply_alpha = ialpha * (semitransparent ? u_src_alpha_factor : 1.0);\n"
   "  float3 color;\n"
   "  if (u_true_color != 0u)\n"
   "  {\n"
   "    color = (float3(icolor) * premultiply_alpha) / float3(255.0, 255.0, 255.0);\n"
   "  }\n"
   "  else\n"
   "  {\n"
   /* Half of a color goes without its floor, see GPU_HW_HALF_B. */
   "    if (premultiply_alpha == 0.5)\n"
   "      color = (float3(icolor) * 0.5 - float3(0.22, 0.22, 0.22)) / float3(31.0, 31.0, 31.0);\n"
   "    else\n"
   "      color = floor(float3(icolor) * premultiply_alpha) / float3(31.0, 31.0, 31.0);\n"
   "  }\n"
   "#if TEXTURED\n"
   "  if (u_render_mode != 0u)\n"
   "  {\n"
   "    if (semitransparent)\n"
   "    {\n"
   "      #if USE_DUAL_SOURCE\n"
   "        o_col0 = float4(color, oalpha);\n"
   "        o_col1 = float4(0.0, 0.0, 0.0, u_dst_alpha_factor / ialpha);\n"
   "      #else\n"
   "        o_col0 = float4(color, oalpha);\n"
   "      #endif\n"
   "      if (u_render_mode == 2u)\n"
   "        discard;\n"
   "    }\n"
   "    else\n"
   "    {\n"
   "      #if USE_DUAL_SOURCE\n"
   "        o_col0 = float4(color, oalpha);\n"
   "        o_col1 = float4(0.0, 0.0, 0.0, 1.0 - ialpha);\n"
   "      #else\n"
   "        o_col0 = float4(color, oalpha);\n"
   "      #endif\n"
   "      if (u_render_mode == 3u)\n"
   "        discard;\n"
   "    }\n"
   "  }\n"
   "  else\n"
   "  {\n"
   "    o_col0 = float4(color, oalpha);\n"
   "    #if USE_DUAL_SOURCE\n"
   "      o_col1 = float4(0.0, 0.0, 0.0, 1.0 - ialpha);\n"
   "    #endif\n"
   "  }\n"
   "#else\n"
   "  if (u_render_mode != 0u)\n"
   "  {\n"
   "    #if USE_DUAL_SOURCE\n"
   "      o_col0 = float4(color, oalpha);\n"
   "      o_col1 = float4(0.0, 0.0, 0.0, u_dst_alpha_factor / ialpha);\n"
   "    #else\n"
   "      o_col0 = float4(color, oalpha);\n"
   "    #endif\n"
   "  }\n"
   "  else\n"
   "  {\n"
   "    o_col0 = float4(color, oalpha);\n"
   "    #if USE_DUAL_SOURCE\n"
   "      o_col1 = float4(0.0, 0.0, 0.0, 1.0 - ialpha);\n"
   "    #endif\n"
   "  }\n"
   "#endif\n"
   "  o_depth = (u_pgxp_depth != 0u) ? v_pos.z : (oalpha * v_pos.z);\n"
   "}\n";

static const char s_display_functions[] =
   "float3 RGBToYUV(float3 rgb)\n"
   "{\n"
   "  return float3(dot(rgb.rgb, float3(0.299f, 0.587f, 0.114f)),\n"
   "                dot(rgb.rgb, float3(-0.14713f, -0.28886f, 0.436f)),\n"
   "                dot(rgb.rgb, float3(0.615f, -0.51499f, -0.10001f)));\n"
   "}\n"
   "float3 YUVToRGB(float3 yuv)\n"
   "{\n"
   "  return float3(dot(yuv, float3(1.0f, 0.0f, 1.13983f)),\n"
   "                dot(yuv, float3(1.0f, -0.39465f, -0.58060f)),\n"
   "                dot(yuv, float3(1.0f, 2.03211f, 0.0f)));\n"
   "}\n"
   "float4 LoadVRAM(int2 coords)\n"
   "{\n"
   "#if MULTISAMPLING\n"
   "  float4 value = LOAD_TEXTURE_MS(samp0, coords, 0u);\n"
   "  FOR_UNROLL (uint sample_index = 1u; sample_index < MULTISAMPLES; sample_index++)\n"
   "    value += LOAD_TEXTURE_MS(samp0, coords, sample_index);\n"
   "  value /= float(MULTISAMPLES);\n"
   "  return value;\n"
   "#else\n"
   "  return LOAD_TEXTURE(samp0, coords, 0);\n"
   "#endif\n"
   "}\n"
   "float3 SampleVRAM24(uint2 icoords)\n"
   "{\n"
   "  uint2 clamp_size = uint2(1024, 512);\n"
   "  uint2 vram_coords = u_vram_offset + uint2((icoords.x * 3u) / 2u, icoords.y);\n"
   "  uint s0 = RGBA8ToRGBA5551(LoadVRAM(int2((vram_coords % clamp_size) * RESOLUTION_SCALE)));\n"
   "  uint s1 = RGBA8ToRGBA5551(LoadVRAM(int2(((vram_coords + uint2(1, 0)) % clamp_size) * RESOLUTION_SCALE)));\n"
   "  uint s1s0 = ((s1 << 16) | s0) >> ((icoords.x & 1u) * 8u);\n"
   "  return float3(float(s1s0 & 0xFFu) / 255.0, float((s1s0 >> 8u) & 0xFFu) / 255.0,\n"
   "                float((s1s0 >> 16u) & 0xFFu) / 255.0);\n"
   "}\n"
   "float3 SampleVRAMAverage2x2(uint2 icoords)\n"
   "{\n"
   "  float3 value = SampleVRAM24(icoords);\n"
   "  value += SampleVRAM24(icoords + uint2(0, 1));\n"
   "  value += SampleVRAM24(icoords + uint2(1, 0));\n"
   "  value += SampleVRAM24(icoords + uint2(1, 1));\n"
   "  return value * 0.25;\n"
   "}\n"
   "float3 SampleVRAM24Smoothed(uint2 icoords)\n"
   "{\n"
   "  int2 base = int2(icoords) - 1;\n"
   "  uint2 low = uint2(max(base & ~1, int2(0, 0)));\n"
   "  uint2 high = low + 2u;\n"
   "  float2 coeff = vec2(base & 1) * 0.5 + 0.25;\n"
   "  float3 p = SampleVRAM24(icoords);\n"
   "  float3 p00 = SampleVRAMAverage2x2(low);\n"
   "  float3 p01 = SampleVRAMAverage2x2(uint2(low.x, high.y));\n"
   "  float3 p10 = SampleVRAMAverage2x2(uint2(high.x, low.y));\n"
   "  float3 p11 = SampleVRAMAverage2x2(high);\n"
   "  float3 s = lerp(lerp(p00, p10, coeff.x),\n"
   "                  lerp(p01, p11, coeff.x),\n"
   "                  coeff.y);\n"
   "  float y = RGBToYUV(p).x;\n"
   "  float2 uv = RGBToYUV(s).yz;\n"
   "  return YUVToRGB(float3(y, uv));\n"
   "}\n";

static const char s_display_main[] =
   "{\n"
   "  uint2 icoords = uint2(v_pos.xy) + uint2(u_crop_left, 0u);\n"
   "  #if INTERLACED\n"
   "    if ((fixYCoord(icoords.y) & 1u) != u_field_offset)\n"
   "      discard;\n"
   "    #if !INTERLEAVED\n"
   "      icoords.y /= 2u;\n"
   "    #else\n"
   "      icoords.y &= ~1u;\n"
   "    #endif\n"
   "  #endif\n"
   "  #if DEPTH_24BIT\n"
   "    #if SMOOTH_CHROMA\n"
   "      o_col0 = float4(SampleVRAM24Smoothed(icoords), 1.0);\n"
   "    #else\n"
   "      o_col0 = float4(SampleVRAM24(icoords), 1.0);\n"
   "    #endif\n"
   "  #else\n"
   "    o_col0 = float4(LoadVRAM(int2((icoords + u_vram_offset) % VRAM_SIZE)).rgb, 1.0);\n"
   "  #endif\n"
   "}\n";

static const char s_read_functions[] =
   "float4 LoadVRAM(int2 coords)\n"
   "{\n"
   "#if MULTISAMPLING\n"
   "  float4 value = LOAD_TEXTURE_MS(samp0, coords, 0u);\n"
   "  FOR_UNROLL (uint sample_index = 1u; sample_index < MULTISAMPLES; sample_index++)\n"
   "    value += LOAD_TEXTURE_MS(samp0, coords, sample_index);\n"
   "  value /= float(MULTISAMPLES);\n"
   "  return value;\n"
   "#else\n"
   "  return LOAD_TEXTURE(samp0, coords, 0);\n"
   "#endif\n"
   "}\n"
   /* A pixel of the console's: its first texel, which is the nearest to where the console samples (the rows are the
    * other way around here), or with downsampling on the mean of all. The mask bit is what most of them have. */
   "float4 SampleTexels(uint2 coords)\n"
   "{\n"
   "  float4 value = float4(0.0, 0.0, 0.0, 0.0);\n"
   "  uint2 base_coords = coords * uint2(RESOLUTION_SCALE, RESOLUTION_SCALE);\n"
   "  if (u_average == 0u)\n"
   "    return LoadVRAM(int2(base_coords + uint2(0u, RESOLUTION_SCALE - 1u)));\n"
   "  for (uint offset_x = 0u; offset_x < RESOLUTION_SCALE; offset_x++)\n"
   "  {\n"
   "    for (uint offset_y = 0u; offset_y < RESOLUTION_SCALE; offset_y++)\n"
   "      value += LoadVRAM(int2(base_coords + uint2(offset_x, offset_y)));\n"
   "  }\n"
   "  return value / float(RESOLUTION_SCALE * RESOLUTION_SCALE);\n"
   "}\n"
   "uint SampleVRAM(uint2 coords)\n"
   "{\n"
   "  float4 value = SampleTexels(coords);\n"
   "  value.a = (value.a >= 0.5) ? 1.0 : 0.0;\n"
   "  return RGBA8ToRGBA5551(value);\n"
   "}\n";

static const char s_read_main[] =
   "{\n"
   "  uint2 sample_coords = uint2(uint(v_pos.x) * 2u, uint(v_pos.y));\n"
   "    sample_coords.y = u_size.y - sample_coords.y - 1u;\n"
   "  sample_coords += u_base_coords;\n"
   "  uint left = SampleVRAM(sample_coords);\n"
   "  uint right = SampleVRAM(uint2(sample_coords.x + 1u, sample_coords.y));\n"
   "  o_col0 = float4(float(left & 0xFFu), float((left >> 8) & 0xFFu),\n"
   "                  float(right & 0xFFu), float((right >> 8) & 0xFFu))\n"
   "            / float4(255.0, 255.0, 255.0, 255.0);\n"
   "}\n";

static const char s_write_main[] =
   "{\n"
   "  uint2 coords = uint2(uint(v_pos.x) / RESOLUTION_SCALE, fixYCoord(uint(v_pos.y)) / RESOLUTION_SCALE);\n"
   "  if ((coords.x < u_base_coords.x && coords.x >= u_end_coords.x) ||\n"
   "      (coords.y < u_base_coords.y && coords.y >= u_end_coords.y))\n"
   "  {\n"
   "    discard;\n"
   "  }\n"
   "  uint2 offset;\n"
   "  offset.x = (coords.x < u_base_coords.x) ? ((VRAM_SIZE.x / RESOLUTION_SCALE) - u_base_coords.x + coords.x) : (coords.x - u_base_coords.x);\n"
   "  offset.y = (coords.y < u_base_coords.y) ? ((VRAM_SIZE.y / RESOLUTION_SCALE) - u_base_coords.y + coords.y) : (coords.y - u_base_coords.y);\n"
   "  uint buffer_offset = u_buffer_base_offset + (offset.y * u_size.x) + offset.x;\n"
   "  uint value = GET_VALUE(buffer_offset) | u_mask_or_bits;\n"
   "  o_col0 = RGBA5551ToRGBA8(value);\n"
   "#if !PGXP_DEPTH\n"
   "  o_depth = (o_col0.a == 1.0) ? u_depth_value : 0.0;\n"
   "#else\n"
   "  o_depth = 1.0;\n"
   "#endif\n"
   "}\n";

static const char s_copy_main[] =
   "{\n"
   "  uint2 dst_coords = uint2(uint(v_pos.x), fixYCoord(uint(v_pos.y)));\n"
   "  if ((dst_coords.x < u_dst_coords.x && dst_coords.x >= u_end_coords.x) ||\n"
   "      (dst_coords.y < u_dst_coords.y && dst_coords.y >= u_end_coords.y))\n"
   "  {\n"
   "    discard;\n"
   "  }\n"
   "  uint2 offset;\n"
   "  offset.x = (dst_coords.x < u_dst_coords.x) ? (VRAM_SIZE.x - u_dst_coords.x + dst_coords.x) : (dst_coords.x - u_dst_coords.x);\n"
   "  offset.y = (dst_coords.y < u_dst_coords.y) ? (VRAM_SIZE.y - u_dst_coords.y + dst_coords.y) : (dst_coords.y - u_dst_coords.y);\n"
   "  uint2 src_coords = (u_src_coords + offset) % VRAM_SIZE;\n"
   "  src_coords.y = fixYCoord(src_coords.y);\n"
   "  float4 color = LOAD_TEXTURE(samp0, int2(src_coords), 0);\n"
   "  o_col0 = float4(color.xyz, u_set_mask_bit ? 1.0 : color.a);\n"
   "#if !PGXP_DEPTH\n"
   "  o_depth = (o_col0.a == 1.0) ? u_depth_value : 0.0;\n"
   "#else\n"
   "  o_depth = 1.0f;\n"
   "#endif\n"
   "}\n";

static const char s_fill_main[] =
   "{\n"
   "#if INTERLACED || WRAPPED\n"
   "  uint2 dst_coords = uint2(uint(v_pos.x), fixYCoord(uint(v_pos.y)));\n"
   "#endif\n"
   "#if INTERLACED\n"
   "  if ((dst_coords.y & 1u) == u_interlaced_displayed_field)\n"
   "    discard;\n"
   "#endif\n"
   "#if WRAPPED\n"
   "  if ((dst_coords.x < u_dst_coords.x && dst_coords.x >= u_end_coords.x) ||\n"
   "      (dst_coords.y < u_dst_coords.y && dst_coords.y >= u_end_coords.y))\n"
   "  {\n"
   "    discard;\n"
   "  }\n"
   "#endif\n"
   "  o_col0 = u_fill_color;\n"
   "#if !PGXP_DEPTH\n"
   "  o_depth = u_fill_color.a;\n"
   "#else\n"
   "  o_depth = 1.0f;\n"
   "#endif\n"
   "}\n";

static const char s_update_depth_main[] =
   "{\n"
   "#if MULTISAMPLING\n"
   "  o_depth = LOAD_TEXTURE_MS(samp0, int2(v_pos.xy), f_sample_index).a;\n"
   "#else\n"
   "  o_depth = LOAD_TEXTURE(samp0, int2(v_pos.xy), 0).a;\n"
   "#endif\n"
   "}\n";

static const char s_box_downsample_main[] =
   "{\n"
   "  float3 color = float3(0.0, 0.0, 0.0);\n"
   "  uint2 base_coords = uint2(v_pos.xy) * uint2(RESOLUTION_SCALE, RESOLUTION_SCALE);\n"
   "  for (uint offset_x = 0u; offset_x < RESOLUTION_SCALE; offset_x++)\n"
   "  {\n"
   "    for (uint offset_y = 0u; offset_y < RESOLUTION_SCALE; offset_y++)\n"
   "      color += LOAD_TEXTURE(samp0, int2(base_coords + uint2(offset_x, offset_y)), 0).rgb;\n"
   "  }\n"
   "  color /= float(RESOLUTION_SCALE * RESOLUTION_SCALE);\n"
   "  o_col0 = float4(color, 1.0);\n"
   "}\n";

/* Putting them together */

void gl_shader_text_free(gl_shader_text_t *text)
{
   free(text->data);
   memset(text, 0, sizeof(*text));
}

static void add_length(gl_shader_text_t *text, const char *string, size_t length)
{
   if (text->length + length >= text->capacity)
   {
      uint32_t capacity = text->capacity ? text->capacity : 16384u;
      char    *data;
      while (text->length + length >= capacity)
         capacity *= 2u;
      if (!(data = (char*)realloc(text->data, capacity)))
         return;
      text->data     = data;
      text->capacity = capacity;
   }
   memcpy(text->data + text->length, string, length + 1);
   text->length += (uint32_t)length;
}

#define ADD_LITERAL(text, literal) add_length(text, literal, sizeof(literal) - 1)

static void add(gl_shader_text_t *text, const char *string)
{
   add_length(text, string, strlen(string));
}

static void add_define(gl_shader_text_t *text, const char *name, bool value)
{
   ADD_LITERAL(text, "#define ");
   add(text, name);
   add_length(text, value ? " 1\n" : " 0\n", 3);
}

static void add_number(gl_shader_text_t *text, const char *before, uint32_t number, const char *after)
{
   char digits[16];
   sprintf(digits, "%u", (unsigned)number);
   add(text, before);
   add(text, digits);
   add(text, after);
}

static void begin(gl_shader_text_t *text)
{
   text->length = 0;
   add(text, s_dialect.head);
   ADD_LITERAL(text, s_language);
}

/* Members are "type name;" each. */
static void add_uniforms(gl_shader_text_t *text, const char *members)
{
   if (s_dialect.binding_layout)
      ADD_LITERAL(text, "layout(std140, binding = 1) uniform UBOBlock\n{\n");
   else
      ADD_LITERAL(text, "layout(std140) uniform UBOBlock\n{\n");
   add(text, members);
   ADD_LITERAL(text, "};\n");
}

/* RESOLUTION_SCALE and what depends on it: from the uniform, or as they are now. */
static void add_common(gl_shader_text_t *text, bool scale_is_uniform)
{
   if (scale_is_uniform)
      ADD_LITERAL(text,
         "#define RESOLUTION_SCALE u_resolution_scale\n"
         "#define VRAM_SIZE (uint2(1024u, 512u) * u_resolution_scale)\n"
         "#define RCP_VRAM_SIZE (float2(1.0, 1.0) / float2(VRAM_SIZE))\n");
   add_define(text, "MULTISAMPLING", g_gpu_hw.multisamples > 1);
   if (!scale_is_uniform)
   {
      add_number(text, "CONSTANT uint RESOLUTION_SCALE = ", g_gpu_hw.resolution_scale, "u;\n");
      ADD_LITERAL(text,
         "CONSTANT uint2 VRAM_SIZE = uint2(1024, 512) * RESOLUTION_SCALE;\n"
         "CONSTANT float2 RCP_VRAM_SIZE = float2(1.0, 1.0) / float2(VRAM_SIZE);\n");
   }
   add_number(text, "CONSTANT uint MULTISAMPLES = ", g_gpu_hw.multisamples, "u;\n");
   ADD_LITERAL(text, s_common);
}

/* The one texture there is, as samp0. */
static void add_texture(gl_shader_text_t *text, const char *type)
{
   if (s_dialect.binding_layout)
      ADD_LITERAL(text, "layout(binding = 0) ");
   ADD_LITERAL(text, "uniform ");
   add(text, type);
   ADD_LITERAL(text, " samp0;\n");
}

/* What goes from the vertex to the fragment shader */
#define VARYING_COLOR         (1u << 0)
#define VARYING_TEXCOORD      (1u << 1)
#define VARYING_TEXTURE       (1u << 2) /* the page and the limits */
#define VARYING_INTERPOLATION (1u << 3) /* per sample or centroid, if there are samples */

static void add_varying(gl_shader_text_t *text, const char *qualifier, const char *direction, const char *name)
{
   if (s_dialect.interface_blocks)
      direction = "";
   add(text, qualifier);
   add(text, direction);
   add(text, name);
}

static void add_varyings(gl_shader_text_t *text, bool is_output, uint32_t varyings)
{
   const char *direction = is_output ? "out " : "in ";
   const char *qualifier = "";

   if ((varyings & VARYING_INTERPOLATION) && g_gpu_hw.multisamples > 1)
      qualifier = g_gpu_hw.per_sample_shading ? "sample " : "centroid ";

   if (s_dialect.interface_blocks)
   {
      /* Older versions want the direction with the qualifier even in a block. */
      if (qualifier[0] && !gl_caps.ARB_shading_language_420pack)
      {
         if (g_gpu_hw.per_sample_shading)
            qualifier = is_output ? "sample out " : "sample in ";
         else
            qualifier = is_output ? "centroid out " : "centroid in ";
      }
      add(text, direction);
      ADD_LITERAL(text, "VertexData {\n");
   }
   if (varyings & VARYING_COLOR)
      add_varying(text, qualifier, direction, "float4 v_col0;\n");
   if (varyings & VARYING_TEXCOORD)
      add_varying(text, qualifier, direction, "float2 v_tex0;\n");
   if (varyings & VARYING_TEXTURE)
   {
      add_varying(text, "nointerpolation ", direction, "uint4 v_texpage;\n");
      add_varying(text, "nointerpolation ", direction, "float4 v_uv_limits;\n");
   }
   if (s_dialect.interface_blocks)
      ADD_LITERAL(text, "};\n");
}

/* What a fragment shader reads and writes besides its varyings and o_col0 */
#define FRAGMENT_POSITION (1u << 0) /* v_pos */
#define FRAGMENT_SAMPLE   (1u << 1) /* f_sample_index */
#define FRAGMENT_DEPTH    (1u << 2) /* o_depth */
#define FRAGMENT_NO_COLOR (1u << 3)
#define FRAGMENT_DUAL     (1u << 4) /* o_col1, the second source */

static void begin_fragment_main(gl_shader_text_t *text, uint32_t varyings, uint32_t flags)
{
   add_varyings(text, false, varyings);
   if (flags & FRAGMENT_POSITION)
      ADD_LITERAL(text, "#define v_pos gl_FragCoord\n");
   if (flags & FRAGMENT_SAMPLE)
      ADD_LITERAL(text, "#define f_sample_index uint(gl_SampleID)\n");
   if (flags & FRAGMENT_DEPTH)
      ADD_LITERAL(text, "#define o_depth gl_FragDepth\n");
   if (!(flags & FRAGMENT_NO_COLOR))
   {
      if (!s_dialect.binding_layout)
         ADD_LITERAL(text, "out float4 o_col0;\n");
      else if (g_gpu_hw.supports_dual_source_blend)
         ADD_LITERAL(text, "layout(location = 0, index = 0) out float4 o_col0;\n");
      else
         ADD_LITERAL(text, "layout(location = 0) out float4 o_col0;\n");
   }
   if (flags & FRAGMENT_DUAL)
   {
      if (s_dialect.binding_layout)
         ADD_LITERAL(text, "layout(location = 0, index = 1) out float4 o_col1;\n");
      else
         ADD_LITERAL(text, "out float4 o_col1;\n");
   }
   ADD_LITERAL(text, "void main()\n");
}

/* The dialect */

static unsigned parse_version(const char *string)
{
   char *end;
   long  major, minor;

   /* "OpenGL ES GLSL ES 3.20 ..." or "4.60 ..." */
   while (*string != '\0' && (*string < '0' || *string > '9'))
      string++;
   major = strtol(string, &end, 10);
   if (end == string || *end != '.')
      return 0;
   string = end + 1;
   minor  = strtol(string, &end, 10);
   return (end == string) ? 0 : (unsigned)(major * 100 + minor);
}

bool gl_shaders_have_clip_origin(void)
{
   return ((gl_caps.version_4_5 || gl_caps.ARB_clip_control) && glClipControl)
      || (gl_caps.EXT_clip_control && glClipControlEXT);
}

void gl_shaders_initialize(bool gles)
{
   const char *vendor   = (const char*)glGetString(GL_VENDOR);
   const char *renderer = (const char*)glGetString(GL_RENDERER);
   unsigned    version  = parse_version((const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));
   char       *head     = s_dialect.head;

   s_dialect.binding_layout   = gl_shaders_have_binding_layout();
   s_dialect.interface_blocks = gl_caps.es_version_3_2 || gl_caps.version_3_2;
   if (gles)
   {
      if (version == 0)
         version = 300;
      else if (version > 320)
         version = 320;
      head += sprintf(head, "#version %u%s\n", version, (version >= 300) ? " es" : "");
      if (gl_caps.EXT_blend_func_extended)
         head += sprintf(head, "#extension GL_EXT_blend_func_extended : require\n");
      if (gl_caps.ARB_blend_func_extended)
         head += sprintf(head, "#extension GL_ARB_blend_func_extended : require\n");
      if (strstr(vendor, "Broadcom") && strstr(renderer, "V3D"))
         head += sprintf(head, "#define DRIVER_V3D 1\n");
      else if (strstr(renderer, "PowerVR"))
         head += sprintf(head, "#define DRIVER_POWERVR 1\n");
      head += sprintf(head, "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n");
      if (gl_caps.es_version_3_1)
         head += sprintf(head, "precision highp sampler2DMS;\n");
      if (gl_caps.es_version_3_2)
         head += sprintf(head, "precision highp usamplerBuffer;\n");
      return;
   }

   /* Nothing here is newer than 4.30. */
   if (version == 0)
      version = 130;
   else if (version > 430)
      version = 430;
   head += sprintf(head, "#version %u\n", version);
   if (s_dialect.binding_layout && !gl_caps.version_4_3)
      head += sprintf(head,
            "#extension GL_ARB_explicit_attrib_location : require\n"
            "#extension GL_ARB_explicit_uniform_location : require\n"
            "#extension GL_ARB_shading_language_420pack : require\n");
   if (!gl_caps.version_3_2)
      head += sprintf(head, "#extension GL_ARB_uniform_buffer_object : require\n");
   if (!gl_caps.version_4_3 && gl_caps.ARB_shader_storage_buffer_object)
      head += sprintf(head, "#extension GL_ARB_shader_storage_buffer_object : require\n");
   /* Shading each sample does not work with interface blocks on AMD's driver. */
   if (strcmp(vendor, "ATI Technologies Inc.") == 0)
      s_dialect.interface_blocks = false;
}

/* The shaders */

#define BATCH_UNIFORMS \
   "uint2 u_texture_window_and;\n" \
   "uint2 u_texture_window_or;\n" \
   "float u_src_alpha_factor;\n" \
   "float u_dst_alpha_factor;\n" \
   "uint u_interlaced_displayed_field;\n" \
   "bool u_set_mask_while_drawing;\n" \
   "uint u_resolution_scale;\n" \
   "uint u_true_color;\n" \
   "uint u_scaled_dithering;\n" \
   "uint u_dithering;\n" \
   "uint u_interlacing;\n" \
   "uint u_pgxp_depth;\n" \
   "uint u_uv_limits;\n" \
   "uint u_render_mode;\n"

void gl_shader_batch_vertex(gl_shader_text_t *text, bool textured)
{
   static const char *const attributes[5] =
   {
      "in float4 a_pos;\n", "in float4 a_col0;\n", "in float2 a_texcoord;\n", "in uint a_texpage;\n",
      "in float4 a_uv_limits;\n"
   };
   const unsigned count = textured ? 5 : 2;
   unsigned       i;

   begin(text);
   add_define(text, "TEXTURED", textured);
   add_define(text, "CLIP_ORIGIN", gl_shaders_have_clip_origin());
   add_uniforms(text, BATCH_UNIFORMS);
   add_common(text, true);
   if (!gl_shaders_have_clip_origin())
      ADD_LITERAL(text, s_position_epsilon);
   for (i = 0; i < count; i++)
   {
      if (s_dialect.binding_layout)
         add_number(text, "layout(location = ", i, ") ");
      add(text, attributes[i]);
   }
   add_varyings(text, true, VARYING_INTERPOLATION | VARYING_COLOR | (textured ? VARYING_TEXCOORD | VARYING_TEXTURE : 0));
   ADD_LITERAL(text, "#define v_pos gl_Position\nvoid main()\n");
   ADD_LITERAL(text, s_batch_vertex_main);
}

static void add_filter(gl_shader_text_t *text, GPUTextureFilter filter)
{
   add_define(text, "BINALPHA", !GPU_HW_FILTER_BLENDS(filter));
   switch (filter)
   {
      case GPU_TEXTURE_FILTER_BILINEAR:
      case GPU_TEXTURE_FILTER_BILINEAR_BIN_ALPHA:
         ADD_LITERAL(text, s_filter_bilinear);
         break;
      case GPU_TEXTURE_FILTER_JINC2:
      case GPU_TEXTURE_FILTER_JINC2_BIN_ALPHA:
         ADD_LITERAL(text, s_filter_jinc2);
         break;
      default:
         ADD_LITERAL(text, s_filter_xbr);
         break;
   }
}

void gl_shader_batch_fragment(gl_shader_text_t *text, GPUTextureMode texture_mode, GPUTextureFilter filter,
      bool dual_source)
{
   const bool     textured = texture_mode != GPU_TEXTURE_MODE_DISABLED;
   const bool     filtered = filter != GPU_TEXTURE_FILTER_NEAREST;
   const unsigned size     = texture_mode & ~(unsigned)GPU_TEXTURE_MODE_RAW_BIT;
   const bool     is_4bit  = textured && size == GPU_TEXTURE_MODE_PALETTE_4BIT;
   const bool     is_8bit  = textured && size == GPU_TEXTURE_MODE_PALETTE_8BIT;

   begin(text);
   add_define(text, "TEXTURED", textured);
   add_define(text, "PALETTE", is_4bit || is_8bit);
   add_define(text, "PALETTE_4_BIT", is_4bit);
   add_define(text, "PALETTE_8_BIT", is_8bit);
   add_define(text, "RAW_TEXTURE", (texture_mode & GPU_TEXTURE_MODE_RAW_BIT) != 0);
   add_define(text, "TEXTURE_FILTERING", filtered);
   add_define(text, "USE_DUAL_SOURCE", dual_source);
   add_uniforms(text, BATCH_UNIFORMS);
   add_common(text, true);
   add_texture(text, "sampler2D");
   ADD_LITERAL(text,
      "CONSTANT int[16] s_dither_values = int[16]( "
      "-4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2 );\n");
   ADD_LITERAL(text, s_batch_functions);
   if (textured && filtered)
      add_filter(text, filter);
   begin_fragment_main(text, VARYING_INTERPOLATION | VARYING_COLOR | (textured ? VARYING_TEXCOORD | VARYING_TEXTURE : 0),
         FRAGMENT_POSITION | FRAGMENT_DEPTH | (dual_source ? FRAGMENT_DUAL : 0));
   ADD_LITERAL(text, s_batch_main);
}

void gl_shader_screen_vertex(gl_shader_text_t *text)
{
   begin(text);
   add_varyings(text, true, VARYING_TEXCOORD);
   ADD_LITERAL(text, "#define v_pos gl_Position\n#define v_id uint(gl_VertexID)\nvoid main()\n");
   ADD_LITERAL(text, s_screen_vertex_main);
}

#define VRAM_SAMPLER() ((g_gpu_hw.multisamples > 1) ? "sampler2DMS" : "sampler2D")

void gl_shader_display_fragment(gl_shader_text_t *text, bool is_24bit, gpu_hw_interlaced_mode_t interlaced)
{
   begin(text);
   add_define(text, "DEPTH_24BIT", is_24bit);
   add_define(text, "INTERLACED", interlaced != GPU_HW_INTERLACED_NONE);
   add_define(text, "INTERLEAVED", interlaced == GPU_HW_INTERLACED_INTERLEAVED);
   add_define(text, "SMOOTH_CHROMA", g_gpu_hw.chroma_smoothing);
   add_uniforms(text,
         "uint2 u_vram_offset;\n"
         "uint u_crop_left;\n"
         "uint u_field_offset;\n"
         "uint u_resolution_scale;\n"
         "uint u_pad0;\n");
   add_common(text, true);
   add_texture(text, VRAM_SAMPLER());
   ADD_LITERAL(text, s_display_functions);
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION);
   ADD_LITERAL(text, s_display_main);
}

void gl_shader_vram_read_fragment(gl_shader_text_t *text)
{
   begin(text);
   add_uniforms(text,
         "uint2 u_base_coords;\n"
         "uint2 u_size;\n"
         "uint u_resolution_scale;\n"
         "uint u_average;\n");
   add_common(text, true);
   add_texture(text, VRAM_SAMPLER());
   ADD_LITERAL(text, s_read_functions);
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION);
   ADD_LITERAL(text, s_read_main);
}

void gl_shader_vram_write_fragment(gl_shader_text_t *text, bool storage_buffer)
{
   begin(text);
   add_define(text, "PGXP_DEPTH", g_gpu_hw.pgxp_depth_buffer);
   add_uniforms(text,
         "uint2 u_base_coords;\n"
         "uint2 u_end_coords;\n"
         "uint2 u_size;\n"
         "uint u_buffer_base_offset;\n"
         "uint u_mask_or_bits;\n"
         "float u_depth_value;\n"
         "uint u_resolution_scale;\n"
         "uint u_pad0;\n");
   add_common(text, true);
   if (storage_buffer)
   {
      add(text, s_dialect.binding_layout ? "layout(std430, binding = 0" : "layout(std430");
      ADD_LITERAL(text,
         ") readonly restrict buffer SSBO {\n"
         "  uint ssbo_data[];\n"
         "};\n"
         "#define GET_VALUE(buffer_offset) (ssbo_data[(buffer_offset) / 2u] >> (((buffer_offset) % 2u) * 16u))\n");
   }
   else
   {
      add_texture(text, "usamplerBuffer");
      ADD_LITERAL(text,
         "#define GET_VALUE(buffer_offset) (LOAD_TEXTURE_BUFFER(samp0, int(buffer_offset)).r)\n");
   }
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION | FRAGMENT_DEPTH);
   ADD_LITERAL(text, s_write_main);
}

void gl_shader_vram_copy_fragment(gl_shader_text_t *text)
{
   begin(text);
   add_define(text, "PGXP_DEPTH", g_gpu_hw.pgxp_depth_buffer);
   add_uniforms(text,
         "uint2 u_src_coords;\n"
         "uint2 u_dst_coords;\n"
         "uint2 u_end_coords;\n"
         "uint2 u_size;\n"
         "bool u_set_mask_bit;\n"
         "float u_depth_value;\n"
         "uint u_resolution_scale;\n"
         "uint u_pad0;\n");
   add_common(text, true);
   add_texture(text, "sampler2D");
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION | FRAGMENT_DEPTH);
   ADD_LITERAL(text, s_copy_main);
}

void gl_shader_vram_fill_fragment(gl_shader_text_t *text, bool wrapped, bool interlaced)
{
   begin(text);
   add_common(text, false);
   add_define(text, "PGXP_DEPTH", g_gpu_hw.pgxp_depth_buffer);
   add_define(text, "WRAPPED", wrapped);
   add_define(text, "INTERLACED", interlaced);
   add_uniforms(text,
         "uint2 u_dst_coords;\n"
         "uint2 u_end_coords;\n"
         "float4 u_fill_color;\n"
         "uint u_interlaced_displayed_field;\n");
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION | FRAGMENT_DEPTH);
   ADD_LITERAL(text, s_fill_main);
}

void gl_shader_update_depth_fragment(gl_shader_text_t *text)
{
   const bool multisampled = g_gpu_hw.multisamples > 1;
   begin(text);
   add_common(text, false);
   add_texture(text, VRAM_SAMPLER());
   begin_fragment_main(text, VARYING_TEXCOORD,
         FRAGMENT_POSITION | FRAGMENT_DEPTH | FRAGMENT_NO_COLOR | (multisampled ? FRAGMENT_SAMPLE : 0));
   ADD_LITERAL(text, s_update_depth_main);
}

void gl_shader_box_downsample_fragment(gl_shader_text_t *text)
{
   begin(text);
   add_common(text, false);
   add_texture(text, "sampler2D");
   begin_fragment_main(text, VARYING_TEXCOORD, FRAGMENT_POSITION);
   ADD_LITERAL(text, s_box_downsample_main);
}
