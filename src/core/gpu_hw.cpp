#include "gpu_hw.h"
#include "cpu_core.h"
#include "pgxp.h"
#include "settings.h"
#include "host_interface.h"
#ifdef HAVE_METAL
#include "common/log.h"
#include "gpu_metal.h"
#include "texture_replacements.h"
#endif
#include <cmath>
#include <cstring>
#include <sstream>
#include <tuple>
#define IS_POW2(value) (((value) & ((value) - 1)) == 0)

template<typename T>
ALWAYS_INLINE static constexpr std::tuple<T, T> MinMax(T v1, T v2)
{
  if (v1 > v2)
    return std::tie(v2, v1);
  return std::tie(v1, v2);
}


ALWAYS_INLINE static bool ShouldUseUVLimits()
{
  // We only need UV limits if PGXP is enabled, or texture filtering is enabled.
  return g_settings.gpu_pgxp_enable || g_settings.gpu_texture_filter != GPU_TEXTURE_FILTER_NEAREST;
}

ALWAYS_INLINE static bool ShouldDisableColorPerspective()
{
  return g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_texture_correction && !g_settings.gpu_pgxp_color_correction;
}

GPU_HW::GPU_HW() = default;

GPU_HW::~GPU_HW()
{
  if (g_gpu.software_readbacks)
    gpu_backend_stop();
}

bool GPU_HW::Initialize(HostDisplay* host_display)
{
  m_host_display = host_display;
  m_resolution_scale = CalculateResolutionScale();
  m_multisamples = std::min(g_settings.gpu_multisamples, m_max_multisamples);
  m_render_api = host_display->GetRenderAPI();
  m_per_sample_shading = g_settings.gpu_per_sample_shading && m_supports_per_sample_shading;
  m_true_color = g_settings.gpu_true_color;
  m_scaled_dithering = g_settings.gpu_scaled_dithering;
  m_texture_filtering = g_settings.gpu_texture_filter;
  m_using_uv_limits = ShouldUseUVLimits();
  m_chroma_smoothing = g_settings.gpu_24bit_chroma_smoothing;
  m_downsample_mode = GetDownsampleMode(m_resolution_scale);
  m_disable_color_perspective = m_supports_disable_color_perspective && ShouldDisableColorPerspective();
  m_shader_precompile_mode = g_settings.gpu_shader_precompile_mode;

  if (m_multisamples != g_settings.gpu_multisamples)
  {
    host_osd_message(20.0f, "%ux MSAA is not supported, using %ux instead.",
                     g_settings.gpu_multisamples, m_multisamples);
  }
  if (!m_per_sample_shading && g_settings.gpu_per_sample_shading)
  {
    host_osd_message(20.0f, "SSAA is not supported, using MSAA instead.");
  }
  if (!m_supports_dual_source_blend && TextureFilterRequiresDualSourceBlend(m_texture_filtering))
  {
    m_texture_filtering = GPU_TEXTURE_FILTER_NEAREST;
  }
  if (!m_supports_adaptive_downsampling && g_settings.gpu_resolution_scale > 1 &&
      g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
  {
    host_osd_message(20.0f,
                     "Adaptive downsampling is not supported with the current renderer, using box filter instead.");
  }

  m_pgxp_depth_buffer = SETTINGS_USING_PGXP_DEPTH_BUFFER();

  // Seed the per-session cbuffer fields. m_batch_ubo_dirty defaults
  // to true so the first FlushRender uploads these; subsequent
  // sessions update them in UpdateHWSettings below.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;

  UpdateSoftwareRenderer(false);

  return true;
}

void GPU_HW::Reset(bool clear_vram)
{
  m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;

  if (g_gpu.software_readbacks)
    gpu_backend_reset(clear_vram);

  m_batch = {};
  m_batch_ubo_data = {};

  // Re-seed the per-session cbuffer fields that the line above just
  // zeroed. These three settings live in the batch UBO but are owned
  // by Initialize / UpdateHWSettings, not by the per-draw SetDrawMode
  // path - if they stay at zero, the next FlushRender uploads
  // u_resolution_scale = 0, and every shader expression involving
  // RESOLUTION_SCALE (which the cbuffer-refactor patch macro-aliased
  // to u_resolution_scale) divides by zero. Concretely, RCP_VRAM_SIZE
  // = float2(1.0) / float2(uint2(1024, 512) * 0u) = INF, every
  // textured fragment samples at (INF, INF), every palette lookup
  // hits palette index 0 (transparent), every text glyph is
  // discarded. Untextured polygons render fine because their FS
  // never touches RESOLUTION_SCALE.
  //
  // The original Reset's zero-init was safe pre-refactor because all
  // batch UBO fields were per-draw-owned (texture window, alpha
  // factors, interlace field, mask bit) and got refilled before the
  // next FlushRender. The per-session fields break that invariant,
  // so we restore them explicitly here.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;

  m_batch_ubo_dirty = true;
  m_current_depth = 1;

  SetFullVRAMDirtyRectangle();
}

bool GPU_HW::DoVRAMTexture(bool reading, HostDisplayTexture** host_texture)
{
  return false;
}

void GPU_HW::StateLoaded()
{
  // invalidate the whole VRAM read texture when loading state
  m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;
  SetFullVRAMDirtyRectangle();
  ResetBatchVertexDepth();
}

void GPU_HW::UpdateHWSettings(bool* framebuffer_changed, bool* shaders_changed,
                              bool* only_dim_changed, bool* downsample_changed,
                              bool* shader_source_changed, bool* display_only_source_changed)
{
  const uint32_t resolution_scale = CalculateResolutionScale();
  const uint32_t multisamples = std::min(m_max_multisamples, g_settings.gpu_multisamples);
  const bool per_sample_shading = g_settings.gpu_per_sample_shading && m_supports_per_sample_shading;
  const GPUDownsampleMode downsample_mode = GetDownsampleMode(resolution_scale);
  const bool use_uv_limits = ShouldUseUVLimits();
  const bool disable_color_perspective = m_supports_disable_color_perspective && ShouldDisableColorPerspective();

  *framebuffer_changed =
    (m_resolution_scale != resolution_scale || m_multisamples != multisamples ||
     // Downsample mode only changes framebuffer dimensions when Adaptive is
     // involved (Adaptive uses VRAM_WIDTH * res_scale for the display
     // texture and creates an additional weight texture; Disabled and Box
     // both use GPU_MAX_DISPLAY_WIDTH * res_scale and only differ in
     // whether the downsample texture / framebuffer chain exists at all).
     // The backend's UpdateSettings handler picks up the Disabled <-> Box
     // and other non-Adaptive downsample transitions via the dedicated
     // downsample_changed out-parameter below, which does NOT trigger the
     // full ReadVRAM -> CreateFramebuffer -> UpdateVRAM round-trip.
     (m_downsample_mode != downsample_mode &&
      (m_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE || downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)));

  // Split the shader-affecting setting comparison into "cache-
  // dimensioned settings changed" and "non-dimensioned settings
  // changed". A change confined to dimensioned settings can be
  // served by a backend that keeps a per-(filter, true_color,
  // scaled_dithering) sub-cube of batch pipelines populated across
  // toggles - the previous sub-cube's PSOs are still valid and
  // reachable, so DestroyPipelines can be skipped and
  // CompilePipelines just lazy-populates the new sub-cube on top of
  // whatever was already there. Any non-dimensioned change
  // (resolution scale, MSAA, per-sample shading, UV limits, chroma
  // smoothing, PGXP depth, colour perspective, precompile mode)
  // flips per-session spec constants or structural SPIR-V blob
  // choice applied to EVERY sub-cube and therefore requires a full
  // flush.
  //
  // Downsample mode is intentionally NOT in either diff list - it
  // does not affect the batch matrix at all (no spec const, no
  // structural SPIR-V choice). Downsample mode transitions are
  // surfaced separately via downsample_changed and serviced by the
  // backend without touching the batch pipeline cache.
  //
  // GPUTextureFilter, m_true_color and m_scaled_dithering are the
  // three settings the Vulkan backend currently dimensions over.
  // The set may extend to other 2-value spec consts in the future
  // without changing this API.
  const bool filter_diff           = (m_texture_filtering != g_settings.gpu_texture_filter);
  const bool true_color_diff       = (m_true_color != g_settings.gpu_true_color);
  const bool scaled_dithering_diff = (m_scaled_dithering != g_settings.gpu_scaled_dithering);
  const bool dim_diff              = filter_diff || true_color_diff || scaled_dithering_diff;
  const bool non_dim_diff =
    (m_resolution_scale != resolution_scale || m_multisamples != multisamples ||
     m_per_sample_shading != per_sample_shading ||
     m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing ||
     m_pgxp_depth_buffer != SETTINGS_USING_PGXP_DEPTH_BUFFER() ||
     m_disable_color_perspective != disable_color_perspective ||
     m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
  *shaders_changed = dim_diff || non_dim_diff;
  if (only_dim_changed)
    *only_dim_changed = dim_diff && !non_dim_diff;
  if (downsample_changed)
    *downsample_changed = (m_downsample_mode != downsample_mode);

  // shader_source_changed: the narrower "HLSL / GLSL source string
  // actually changed" signal. Set true only when a setting that the
  // shader generator bakes into the emitted source has flipped.
  // Excludes the three per-session settings routed through the batch
  // UBO by 7b575a3 (resolution_scale, true_color, scaled_dithering) -
  // toggling those is a single 4-byte cbuffer write on the next
  // FlushRender and costs zero shader compilation on D3D11 / D3D12 /
  // OpenGL. Those three backends gate their DestroyShaders /
  // CompileShaders (D3D11) / DestroyPipelines / CompilePipelines
  // (D3D12) / CompilePrograms (OpenGL) round trip on this signal so
  // a cbuffer-only flip becomes a no-op for shader state. Vulkan
  // dimensions its batch pipeline cache over (filter, true_color,
  // scaled_dithering) via spec consts and gates on the broader
  // shaders_changed above instead - those three settings flip
  // shaders_changed without flipping shader_source_changed, and
  // Vulkan's only_dim_changed branch handles them via the dim cache
  // lazy-populate path.
  //
  // Even on D3D11 / D3D12 / OpenGL, where the three cbuffer-routed
  // settings cost zero, only_dim_changed inside shader_source_changed
  // still picks out the filter-only case (the three D3D / GL
  // backends added their own filter dim cache as 00cf11f / 10c53b8 /
  // f8b4a41) so a filter toggle preserves the previous filter's sub-
  // cube of batch shaders / pipelines instead of throwing it away.
  //
  // chroma_smoothing stays in here because it does change the display
  // FS source string on those backends (D3D12 passes it to
  // GenerateDisplayFragmentShader at gpu_hw_d3d12.cpp:~1639, D3D11 at
  // gpu_hw_d3d11.cpp:~1118, OpenGL at gpu_hw_opengl.cpp:~1145).
  // shader_precompile_mode stays in here because flipping from
  // Disabled to Enabled is the request to walk the whole matrix
  // synchronously now - the work is in CompilePipelines, not in
  // shader source, so the existing destroy-and-rebuild path is the
  // right hook even though no source actually changed.
  if (shader_source_changed)
  {
    *shader_source_changed =
      (m_texture_filtering != g_settings.gpu_texture_filter) ||
      (m_multisamples != multisamples) ||
      (m_per_sample_shading != per_sample_shading) ||
      (m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing) ||
      (m_pgxp_depth_buffer != SETTINGS_USING_PGXP_DEPTH_BUFFER()) ||
      (m_disable_color_perspective != disable_color_perspective) ||
      (m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
  }

  // display_only_source_changed: true when shader_source_changed
  // fired SOLELY because chroma_smoothing flipped, and every other
  // shader-source-affecting setting stayed put. chroma_smoothing
  // is the one setting in the shader_source_changed set that
  // never reaches the batch matrix or the VRAM ops PSOs - it's a
  // DefineMacro in GenerateDisplayFragmentShader only, see
  // gpu_hw_shadergen.cpp:1056. Splitting it out lets a backend
  // service a chroma toggle by invalidating just the 6-slot
  // display PSO cache and letting it lazy-fault on the next
  // UpdateDisplay, instead of throwing away the 1164-PSO batch
  // matrix and 12-or-so non-batch VRAM ops PSOs that don't care.
  //
  // The non-batch / batch split here is asymmetric on purpose:
  // multisamples / per_sample_shading also affect non-batch PSOs
  // (VRAM fill / copy / write / update depth - see the
  // gpbuilder.SetMultisamples calls in gpu_hw_d3d12.cpp around
  // line 1439-1627) so a 'non-batch source changed' signal
  // wouldn't carve out a clean partial-rebuild path the way
  // chroma_smoothing does. shader_precompile_mode is similarly
  // excluded here - a precompile mode flip is a request to walk
  // the matrix synchronously NOW, which the full
  // DestroyPipelines + CompilePipelines path handles correctly
  // and a display-only clear obviously does not.
  if (display_only_source_changed)
  {
    const bool chroma_diff = (m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing);
    const bool other_source_diff =
      (m_texture_filtering != g_settings.gpu_texture_filter) ||
      (m_multisamples != multisamples) ||
      (m_per_sample_shading != per_sample_shading) ||
      (m_pgxp_depth_buffer != SETTINGS_USING_PGXP_DEPTH_BUFFER()) ||
      (m_disable_color_perspective != disable_color_perspective) ||
      (m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
    *display_only_source_changed = chroma_diff && !other_source_diff;
  }

  m_resolution_scale = resolution_scale;
  m_multisamples = multisamples;
  m_per_sample_shading = per_sample_shading;
  m_true_color = g_settings.gpu_true_color;
  m_scaled_dithering = g_settings.gpu_scaled_dithering;
  m_texture_filtering = g_settings.gpu_texture_filter;
  m_using_uv_limits = use_uv_limits;
  m_chroma_smoothing = g_settings.gpu_24bit_chroma_smoothing;
  m_downsample_mode = downsample_mode;
  m_disable_color_perspective = disable_color_perspective;
  m_shader_precompile_mode = g_settings.gpu_shader_precompile_mode;

  // Push per-session cbuffer fields into the batch UBO. These three
  // settings used to drive shader recompiles on every flip; they now
  // ride the existing per-session UBO upload that already runs on
  // m_batch_ubo_dirty. Setting the flag here ensures the next
  // FlushRender picks up the new values before any draw uses them.
  // Toggling these settings is effectively free at the shader cache
  // level on D3D11 / D3D12 / OpenGL backends, and on Vulkan it
  // reduces redundant spec const churn.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;
  m_batch_ubo_dirty = true;

  if (!m_supports_dual_source_blend && TextureFilterRequiresDualSourceBlend(m_texture_filtering))
    m_texture_filtering = GPU_TEXTURE_FILTER_NEAREST;

  if (m_pgxp_depth_buffer != SETTINGS_USING_PGXP_DEPTH_BUFFER())
  {
    m_pgxp_depth_buffer = SETTINGS_USING_PGXP_DEPTH_BUFFER();
    m_batch.use_depth_buffer = false;
    if (m_pgxp_depth_buffer)
      ClearDepthBuffer();
    // The VS reads u_pgxp_depth from the batch UBO to select between
    // a_pos.z and a_pos.w as the depth source. The dirty bit is
    // already set in the bulk push above (line 336), so this update
    // rides the existing upload at the next FlushRender. The FS
    // still recompiles on this flip because PGXP_DEPTH gates
    // SV_Depth in the FS entry-point signature - shader_source_changed
    // upstream of this block has already triggered the rebuild path,
    // and the new shadergen state will pick up the fresh
    // m_pgxp_depth value when it generates the new FS source.
    m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  }

  UpdateSoftwareRenderer(true);
}

static uint32_t PreviousPow2(uint32_t value)
{
  value |= (value >> 1);
  value |= (value >> 2);
  value |= (value >> 4);
  value |= (value >> 8);
  value |= (value >> 16);
  return value - (value >> 1);
}

uint32_t GPU_HW::CalculateResolutionScale() const
{
  uint32_t scale;
  if (g_settings.gpu_resolution_scale != 0)
    scale = std::clamp<uint32_t>(g_settings.gpu_resolution_scale, 1, m_max_resolution_scale);
  else
  {
    // Auto scaling. When the system is starting and all borders crop is enabled, the registers are zero, and
    // display_height therefore is also zero. Use the default size from the region in this case.
    const int32_t height = (g_gpu.crtc.display_height != 0) ? static_cast<int32_t>(g_gpu.crtc.display_height) :
                                                              (g_gpu.console_is_pal ? 288 : 240);
    const int32_t preferred_scale =
      static_cast<int32_t>(std::ceil(static_cast<float>(m_host_display->GetWindowHeight()) / height));
    scale = static_cast<uint32_t>(std::clamp<int32_t>(preferred_scale, 1, m_max_resolution_scale));
  }
  if (g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE && m_supports_adaptive_downsampling && scale > 1 &&
      !(IS_POW2(scale)))
    return PreviousPow2(scale);
  return scale;
}

GPUDownsampleMode GPU_HW::GetDownsampleMode(uint32_t resolution_scale) const
{
  if (resolution_scale == 1)
    return GPU_DOWNSAMPLE_MODE_DISABLED;

  if (g_settings.gpu_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE)
    return m_supports_adaptive_downsampling ? GPU_DOWNSAMPLE_MODE_ADAPTIVE : GPU_DOWNSAMPLE_MODE_BOX;

  return g_settings.gpu_downsample_mode;
}

void GPU_HW::UpdateVRAMReadTexture()
{
  ClearVRAMDirtyRectangle();
}

void GPU_HW::HandleFlippedQuadTextureCoordinates(BatchVertex* vertices)
{
  // Taken from beetle-psx gpu_polygon.cpp
  // For X/Y flipped 2D sprites, PSX games rely on a very specific rasterization behavior. If U or V is decreasing in X
  // or Y, and we use the provided U/V as is, we will sample the wrong texel as interpolation covers an entire pixel,
  // while PSX samples its interpolation essentially in the top-left corner and splats that interpolant across the
  // entire pixel. While we could emulate this reasonably well in native resolution by shifting our vertex coords by
  // 0.5, this breaks in upscaling scenarios, because we have several samples per native sample and we need NN rules to
  // hit the same UV every time. One approach here is to use interpolate at offset or similar tricks to generalize the
  // PSX interpolation patterns, but the problem is that vertices sharing an edge will no longer see the same UV (due to
  // different plane derivatives), we end up sampling outside the intended boundary and artifacts are inevitable, so the
  // only case where we can apply this fixup is for "sprites" or similar which should not share edges, which leads to
  // this unfortunate code below.

  // It might be faster to do more direct checking here, but the code below handles primitives in any order and
  // orientation, and is far more SIMD-friendly if needed.
  const float abx = vertices[1].x - vertices[0].x;
  const float aby = vertices[1].y - vertices[0].y;
  const float bcx = vertices[2].x - vertices[1].x;
  const float bcy = vertices[2].y - vertices[1].y;
  const float cax = vertices[0].x - vertices[2].x;
  const float cay = vertices[0].y - vertices[2].y;

  // Compute static derivatives, just assume W is uniform across the primitive and that the plane equation remains the
  // same across the quad. (which it is, there is no Z.. yet).
  const float dudx = -aby * static_cast<float>(vertices[2].u) - bcy * static_cast<float>(vertices[0].u) -
                     cay * static_cast<float>(vertices[1].u);
  const float dvdx = -aby * static_cast<float>(vertices[2].v) - bcy * static_cast<float>(vertices[0].v) -
                     cay * static_cast<float>(vertices[1].v);
  const float dudy = +abx * static_cast<float>(vertices[2].u) + bcx * static_cast<float>(vertices[0].u) +
                     cax * static_cast<float>(vertices[1].u);
  const float dvdy = +abx * static_cast<float>(vertices[2].v) + bcx * static_cast<float>(vertices[0].v) +
                     cax * static_cast<float>(vertices[1].v);
  const float area = bcx * cay - bcy * cax;

  // Detect and reject any triangles with 0 size texture area
  const int32_t texArea = (vertices[1].u - vertices[0].u) * (vertices[2].v - vertices[0].v) -
                      (vertices[2].u - vertices[0].u) * (vertices[1].v - vertices[0].v);

  // Leverage PGXP to further avoid 3D polygons that just happen to align this way after projection
  const bool is_3d = (vertices[0].w != vertices[1].w || vertices[0].w != vertices[2].w);

  // Shouldn't matter as degenerate primitives will be culled anyways.
  if (area == 0.0f || texArea == 0 || is_3d)
    return;

  // Use floats here as it'll be faster than integer divides.
  const float rcp_area = 1.0f / area;
  const float dudx_area = dudx * rcp_area;
  const float dudy_area = dudy * rcp_area;
  const float dvdx_area = dvdx * rcp_area;
  const float dvdy_area = dvdy * rcp_area;
  const bool neg_dudx = dudx_area < 0.0f;
  const bool neg_dudy = dudy_area < 0.0f;
  const bool neg_dvdx = dvdx_area < 0.0f;
  const bool neg_dvdy = dvdy_area < 0.0f;
  const bool zero_dudx = dudx_area == 0.0f;
  const bool zero_dudy = dudy_area == 0.0f;
  const bool zero_dvdx = dvdx_area == 0.0f;
  const bool zero_dvdy = dvdy_area == 0.0f;

  // If we have negative dU or dV in any direction, increment the U or V to work properly with nearest-neighbor in
  // this impl. If we don't have 1:1 pixel correspondence, this creates a slight "shift" in the sprite, but we
  // guarantee that we don't sample garbage at least. Overall, this is kinda hacky because there can be legitimate,
  // rare cases where 3D meshes hit this scenario, and a single texel offset can pop in, but this is way better than
  // having borked 2D overall.
  //
  // TODO: If perf becomes an issue, we can probably SIMD the 8 comparisons above,
  // create an 8-bit code, and use a LUT to get the offsets.
  // Case 1: U is decreasing in X, but no change in Y.
  // Case 2: U is decreasing in Y, but no change in X.
  // Case 3: V is decreasing in X, but no change in Y.
  // Case 4: V is decreasing in Y, but no change in X.
  if ((neg_dudx && zero_dudy) || (neg_dudy && zero_dudx))
  {
    vertices[0].u++;
    vertices[1].u++;
    vertices[2].u++;
    vertices[3].u++;
  }

  if ((neg_dvdx && zero_dvdy) || (neg_dvdy && zero_dvdx))
  {
    vertices[0].v++;
    vertices[1].v++;
    vertices[2].v++;
    vertices[3].v++;
  }
}

void GPU_HW::ComputePolygonUVLimits(BatchVertex* vertices, uint32_t num_vertices)
{
  uint16_t min_u = vertices[0].u, max_u = vertices[0].u, min_v = vertices[0].v, max_v = vertices[0].v;
  for (uint32_t i = 1; i < num_vertices; i++)
  {
    min_u = std::min<uint16_t>(min_u, vertices[i].u);
    max_u = std::max<uint16_t>(max_u, vertices[i].u);
    min_v = std::min<uint16_t>(min_v, vertices[i].v);
    max_v = std::max<uint16_t>(max_v, vertices[i].v);
  }

  if (min_u != max_u)
    max_u--;
  if (min_v != max_v)
    max_v--;

  for (uint32_t i = 0; i < num_vertices; i++)
    vertices[i].uv_limits = BatchVertex::PackUVLimits(min_u, max_u, min_v, max_v);
}

void GPU_HW::SetBatchDepthBuffer(bool enabled)
{
  if (GetBatchVertexCount() > 0)
  {
    FlushRender();
    EnsureVertexBufferSpaceForCurrentCommand();
  }
  m_batch.use_depth_buffer = enabled;
}

void GPU_HW::CheckForDepthClear(const BatchVertex* vertices, uint32_t num_vertices)
{
  float average_z;
  if (num_vertices == 3)
    average_z = std::min((vertices[0].w + vertices[1].w + vertices[2].w) / 3.0f, 1.0f);
  else
    average_z = std::min((vertices[0].w + vertices[1].w + vertices[2].w + vertices[3].w) / 4.0f, 1.0f);

  if ((average_z - m_last_depth_z) >= g_settings.gpu_pgxp_depth_clear_threshold)
  {
    if (GetBatchVertexCount() > 0)
    {
      FlushRender();
      EnsureVertexBufferSpaceForCurrentCommand();
    }

    ClearDepthBuffer();
  }

  m_last_depth_z = average_z;
}

uint32_t GPU_HW::GetAdaptiveDownsamplingMipLevels() const
{
  uint32_t levels = 0;
  uint32_t current_width = VRAM_WIDTH * m_resolution_scale;
  while (current_width >= VRAM_WIDTH)
  {
    levels++;
    current_width /= 2;
  }

  return levels;
}

GPU_HW::SmoothingUBOData GPU_HW::GetSmoothingUBO(uint32_t level, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t tex_width,
                                                 uint32_t tex_height) const
{
  const float rcp_width = 1.0f / static_cast<float>(tex_width >> level);
  const float rcp_height = 1.0f / static_cast<float>(tex_height >> level);

  SmoothingUBOData data;
  data.min_uv[0] = static_cast<float>(left >> level) * rcp_width;
  data.min_uv[1] = static_cast<float>(top >> level) * rcp_height;
  data.max_uv[0] = static_cast<float>((left + width) >> level) * rcp_width;
  data.max_uv[1] = static_cast<float>((top + height) >> level) * rcp_height;
  data.rcp_size[0] = rcp_width;
  data.rcp_size[1] = rcp_height;

  return data;
}

void GPU_HW::DrawLine(float x0, float y0, uint32_t col0, float x1, float y1, uint32_t col1, float depth)
{
  const float dx = x1 - x0;
  const float dy = y1 - y0;
  std::array<BatchVertex, 4> output;
  if (dx == 0.0f && dy == 0.0f)
  {
    // Degenerate, render a point.
    output[0].Set(x0, y0, depth, 1.0f, col0, 0, 0, 0);
    output[1].Set(x0 + 1.0f, y0, depth, 1.0f, col0, 0, 0, 0);
    output[2].Set(x1, y1 + 1.0f, depth, 1.0f, col0, 0, 0, 0);
    output[3].Set(x1 + 1.0f, y1 + 1.0f, depth, 1.0f, col0, 0, 0, 0);
  }
  else
  {
    const float abs_dx = std::fabs(dx);
    const float abs_dy = std::fabs(dy);
    float fill_dx, fill_dy;
    float dxdk, dydk;
    float pad_x0 = 0.0f;
    float pad_x1 = 0.0f;
    float pad_y0 = 0.0f;
    float pad_y1 = 0.0f;

    // Check for vertical or horizontal major lines.
    // When expanding to a rect, do so in the appropriate direction.
    // FIXME: This scheme seems to kinda work, but it seems very hard to find a method
    // that looks perfect on every game.
    // Vagrant Story speech bubbles are a very good test case here!
    if (abs_dx > abs_dy)
    {
      fill_dx = 0.0f;
      fill_dy = 1.0f;
      dxdk = 1.0f;
      dydk = dy / abs_dx;

      if (dx > 0.0f)
      {
        // Right
        pad_x1 = 1.0f;
        pad_y1 = dydk;
      }
      else
      {
        // Left
        pad_x0 = 1.0f;
        pad_y0 = -dydk;
      }
    }
    else
    {
      fill_dx = 1.0f;
      fill_dy = 0.0f;
      dydk = 1.0f;
      dxdk = dx / abs_dy;

      if (dy > 0.0f)
      {
        // Down
        pad_y1 = 1.0f;
        pad_x1 = dxdk;
      }
      else
      {
        // Up
        pad_y0 = 1.0f;
        pad_x0 = -dxdk;
      }
    }

    const float ox0 = x0 + pad_x0;
    const float oy0 = y0 + pad_y0;
    const float ox1 = x1 + pad_x1;
    const float oy1 = y1 + pad_y1;

    output[0].Set(ox0, oy0, depth, 1.0f, col0, 0, 0, 0);
    output[1].Set(ox0 + fill_dx, oy0 + fill_dy, depth, 1.0f, col0, 0, 0, 0);
    output[2].Set(ox1, oy1, depth, 1.0f, col1, 0, 0, 0);
    output[3].Set(ox1 + fill_dx, oy1 + fill_dy, depth, 1.0f, col1, 0, 0, 0);
  }

  AddVertex(output[0]);
  AddVertex(output[1]);
  AddVertex(output[2]);
  AddVertex(output[3]);
  AddVertex(output[2]);
  AddVertex(output[1]);
}

void GPU_HW::LoadVertices()
{
  if (IsCheckingMask())
    m_current_depth++;

  const uint32_t rc = g_gpu.render_command;
  const uint32_t texpage = static_cast<uint32_t>(g_gpu.draw_mode.mode) | (static_cast<uint32_t>(g_gpu.draw_mode.palette) << 16);
  const float depth = GetCurrentNormalizedVertexDepth();

  switch (GPU_RC_PRIMITIVE(rc))
  {
    case GPU_PRIMITIVE_POLYGON:
    {
      uint16_t native_texcoords[4];
      const uint32_t first_color = (rc & GPU_RC_COLOR_MASK);
      const bool shaded = (rc & GPU_RC_SHADED) != 0;
      const bool textured = (rc & GPU_RC_TEXTURED) != 0;
      const bool pgxp = g_settings.gpu_pgxp_enable;

      const uint32_t num_vertices = (rc & GPU_RC_QUAD) ? 4 : 3;
      std::array<BatchVertex, 4> vertices;
      std::array<std::array<int32_t, 2>, 4> native_vertex_positions;
      bool valid_w = g_settings.gpu_pgxp_texture_correction;
      for (uint32_t i = 0; i < num_vertices; i++)
      {
        const uint32_t color = (shaded && i > 0) ? (GPU_FIFO_POP() & UINT32_C(0x00FFFFFF)) : first_color;
        const uint64_t maddr_and_pos = FIFO_POP(g_gpu.fifo);
        const uint32_t position = static_cast<uint32_t>(maddr_and_pos);
        const uint16_t texcoord = textured ? static_cast<uint16_t>(GPU_FIFO_POP()) : 0;
        const int32_t native_x = g_gpu.drawing_offset_x + GPU_VERTEX_X(position);
        const int32_t native_y = g_gpu.drawing_offset_y + GPU_VERTEX_Y(position);
        native_vertex_positions[i][0] = native_x;
        native_vertex_positions[i][1] = native_y;
        native_texcoords[i] = texcoord;
        vertices[i].Set(static_cast<float>(native_x), static_cast<float>(native_y), depth, 1.0f, color, texpage,
                        texcoord, 0xFFFF0000u);

        if (pgxp)
        {
          valid_w &=
            PGXP::GetPreciseVertex(static_cast<uint32_t>(maddr_and_pos >> 32), position, native_x, native_y, g_gpu.drawing_offset_x,
                                   g_gpu.drawing_offset_y, &vertices[i].x, &vertices[i].y, &vertices[i].w);
        }
      }
      if (pgxp)
      {
        if (!valid_w)
        {
          if (m_batch.use_depth_buffer)
            SetBatchDepthBuffer(false);
          for (BatchVertex& v : vertices)
            v.w = 1.0f;
        }
        else if (g_settings.gpu_pgxp_depth_buffer)
        {
          const bool use_depth = (m_batch.transparency_mode == GPU_TRANSPARENCY_MODE_DISABLED);
          if (m_batch.use_depth_buffer != use_depth)
            SetBatchDepthBuffer(use_depth);
          if (use_depth)
            CheckForDepthClear(vertices.data(), num_vertices);
        }
      }

      if ((rc & GPU_RC_QUAD) && m_resolution_scale > 1)
        HandleFlippedQuadTextureCoordinates(vertices.data());

      if (m_using_uv_limits && textured)
        ComputePolygonUVLimits(vertices.data(), num_vertices);

      if (!GPU_IS_DRAWING_AREA_VALID())
        return;

      // Cull polygons which are too large.
      const auto [min_x_12, max_x_12] = MinMax(native_vertex_positions[1][0], native_vertex_positions[2][0]);
      const auto [min_y_12, max_y_12] = MinMax(native_vertex_positions[1][1], native_vertex_positions[2][1]);
      const int32_t min_x = std::min(min_x_12, native_vertex_positions[0][0]);
      const int32_t max_x = std::max(max_x_12, native_vertex_positions[0][0]);
      const int32_t min_y = std::min(min_y_12, native_vertex_positions[0][1]);
      const int32_t max_y = std::max(max_y_12, native_vertex_positions[0][1]);

      if ((max_x - min_x) >= MAX_PRIMITIVE_WIDTH || (max_y - min_y) >= MAX_PRIMITIVE_HEIGHT)
      {
      }
      else
      {
        gpu_rect_t clip;
        gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
        m_vram_dirty_rect.Include(clip.left, clip.right, clip.top, clip.bottom);
        gpu_add_triangle_ticks(GPU_XY(native_vertex_positions[0][0], native_vertex_positions[0][1]),
                                GPU_XY(native_vertex_positions[1][0], native_vertex_positions[1][1]),
                                GPU_XY(native_vertex_positions[2][0], native_vertex_positions[2][1]), rc);

        std::memcpy(m_batch_current_vertex_ptr, vertices.data(), sizeof(BatchVertex) * 3);
        m_batch_current_vertex_ptr += 3;
      }

      // quads
      if ((rc & GPU_RC_QUAD))
      {
        const int32_t min_x_123 = std::min(min_x_12, native_vertex_positions[3][0]);
        const int32_t max_x_123 = std::max(max_x_12, native_vertex_positions[3][0]);
        const int32_t min_y_123 = std::min(min_y_12, native_vertex_positions[3][1]);
        const int32_t max_y_123 = std::max(max_y_12, native_vertex_positions[3][1]);

        // Cull polygons which are too large.
        if ((max_x_123 - min_x_123) >= MAX_PRIMITIVE_WIDTH || (max_y_123 - min_y_123) >= MAX_PRIMITIVE_HEIGHT)
        {
        }
        else
        {
          gpu_rect_t clip;
          gpu_clip_to_drawing_area(&clip, min_x_123, min_y_123, max_x_123, max_y_123);
          m_vram_dirty_rect.Include(clip.left, clip.right, clip.top, clip.bottom);
          gpu_add_triangle_ticks(GPU_XY(native_vertex_positions[2][0], native_vertex_positions[2][1]),
                                  GPU_XY(native_vertex_positions[1][0], native_vertex_positions[1][1]),
                                  GPU_XY(native_vertex_positions[3][0], native_vertex_positions[3][1]), rc);

          AddVertex(vertices[2]);
          AddVertex(vertices[1]);
          AddVertex(vertices[3]);
        }
      }

      if (g_gpu.software_readbacks)
      {
        gpu_polygon_command_t* cmd = gpu_backend_new_polygon(rc);
        for (uint32_t i = 0; i < num_vertices; i++)
        {
          cmd->vertices[i].position = GPU_XY(native_vertex_positions[i][0], native_vertex_positions[i][1]);
          cmd->vertices[i].texcoord = native_texcoords[i];
          cmd->vertices[i].color = vertices[i].color;
        }
        gpu_backend_push(&cmd->draw);
      }
    }
    break;

    case GPU_PRIMITIVE_RECTANGLE:
    {
      const uint32_t color = (rc & GPU_RC_COLOR_MASK);
      const uint32_t position = GPU_FIFO_POP();
      const int32_t pos_x = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_x + GPU_VERTEX_X(position));
      const int32_t pos_y = GPU_TRUNCATE_POSITION(g_gpu.drawing_offset_y + GPU_VERTEX_Y(position));

      const uint32_t texcoord = (rc & GPU_RC_TEXTURED) ? (GPU_FIFO_POP() & 0xFFFFu) : 0;
      const uint16_t orig_tex_left = static_cast<uint16_t>(texcoord & 0xFFu);
      const uint16_t orig_tex_top = static_cast<uint16_t>(texcoord >> 8);
      int32_t rectangle_width;
      int32_t rectangle_height;
      switch (GPU_RC_RECTANGLE_SIZE(rc))
      {
        case GPU_RECTANGLE_SIZE_1X1:
          rectangle_width = 1;
          rectangle_height = 1;
          break;
        case GPU_RECTANGLE_SIZE_8X8:
          rectangle_width = 8;
          rectangle_height = 8;
          break;
        case GPU_RECTANGLE_SIZE_16X16:
          rectangle_width = 16;
          rectangle_height = 16;
          break;
        default:
        {
          const uint32_t width_and_height = GPU_FIFO_POP();
          rectangle_width = static_cast<int32_t>(width_and_height & VRAM_WIDTH_MASK);
          rectangle_height = static_cast<int32_t>((width_and_height >> 16) & VRAM_HEIGHT_MASK);

          if (rectangle_width >= MAX_PRIMITIVE_WIDTH || rectangle_height >= MAX_PRIMITIVE_HEIGHT)
            return;
        }
        break;
      }

      if (!GPU_IS_DRAWING_AREA_VALID())
        return;

      // we can split the rectangle up into potentially 8 quads
      if (m_batch.use_depth_buffer)
        SetBatchDepthBuffer(false);

      // Split the rectangle into multiple quads if it's greater than 256x256, as the texture page should repeat.
      uint16_t tex_top = orig_tex_top;
      for (int32_t y_offset = 0; y_offset < rectangle_height;)
      {
        const int32_t quad_height = std::min<int32_t>(rectangle_height - y_offset, TEXTURE_PAGE_WIDTH - tex_top);
        const float quad_start_y = static_cast<float>(pos_y + y_offset);
        const float quad_end_y = quad_start_y + static_cast<float>(quad_height);
        const uint16_t tex_bottom = tex_top + static_cast<uint16_t>(quad_height);

        uint16_t tex_left = orig_tex_left;
        for (int32_t x_offset = 0; x_offset < rectangle_width;)
        {
          const int32_t quad_width = std::min<int32_t>(rectangle_width - x_offset, TEXTURE_PAGE_HEIGHT - tex_left);
          const float quad_start_x = static_cast<float>(pos_x + x_offset);
          const float quad_end_x = quad_start_x + static_cast<float>(quad_width);
          const uint16_t tex_right = tex_left + static_cast<uint16_t>(quad_width);
          const uint32_t uv_limits = BatchVertex::PackUVLimits(tex_left, tex_right - 1, tex_top, tex_bottom - 1);

          AddNewVertex(quad_start_x, quad_start_y, depth, 1.0f, color, texpage, tex_left, tex_top, uv_limits);
          AddNewVertex(quad_end_x, quad_start_y, depth, 1.0f, color, texpage, tex_right, tex_top, uv_limits);
          AddNewVertex(quad_start_x, quad_end_y, depth, 1.0f, color, texpage, tex_left, tex_bottom, uv_limits);

          AddNewVertex(quad_start_x, quad_end_y, depth, 1.0f, color, texpage, tex_left, tex_bottom, uv_limits);
          AddNewVertex(quad_end_x, quad_start_y, depth, 1.0f, color, texpage, tex_right, tex_top, uv_limits);
          AddNewVertex(quad_end_x, quad_end_y, depth, 1.0f, color, texpage, tex_right, tex_bottom, uv_limits);

          x_offset += quad_width;
          tex_left = 0;
        }

        y_offset += quad_height;
        tex_top = 0;
      }

      gpu_rect_t clip;
      gpu_clip_to_drawing_area(&clip, pos_x, pos_y, pos_x + rectangle_width, pos_y + rectangle_height);
      m_vram_dirty_rect.Include(clip.left, clip.right, clip.top, clip.bottom);
      gpu_add_rectangle_ticks(clip.right - clip.left, clip.bottom - clip.top, rc);

      if (g_gpu.software_readbacks)
      {
        gpu_rectangle_command_t* cmd = gpu_backend_new_rectangle(rc);
        cmd->position = GPU_XY(pos_x, pos_y);
        cmd->size = GPU_XY(rectangle_width, rectangle_height);
        cmd->color = color;
        cmd->texcoord = texcoord;
        gpu_backend_push(&cmd->draw);
      }
    }
    break;

    case GPU_PRIMITIVE_LINE:
    {
      if (m_batch.use_depth_buffer)
        SetBatchDepthBuffer(false);

      if (!(rc & GPU_RC_POLYLINE))
      {
        uint32_t start_color, end_color;
        uint32_t start_pos, end_pos;
        if (rc & GPU_RC_SHADED)
        {
          start_color = (rc & GPU_RC_COLOR_MASK);
          start_pos = GPU_FIFO_POP();
          end_color = GPU_FIFO_POP() & UINT32_C(0x00FFFFFF);
          end_pos = GPU_FIFO_POP();
        }
        else
        {
          start_color = end_color = (rc & GPU_RC_COLOR_MASK);
          start_pos = GPU_FIFO_POP();
          end_pos = GPU_FIFO_POP();
        }

        if (!GPU_IS_DRAWING_AREA_VALID())
          return;

        int32_t start_x = GPU_VERTEX_X(start_pos) + g_gpu.drawing_offset_x;
        int32_t start_y = GPU_VERTEX_Y(start_pos) + g_gpu.drawing_offset_y;
        int32_t end_x = GPU_VERTEX_X(end_pos) + g_gpu.drawing_offset_x;
        int32_t end_y = GPU_VERTEX_Y(end_pos) + g_gpu.drawing_offset_y;
        const auto [min_x, max_x] = MinMax(start_x, end_x);
        const auto [min_y, max_y] = MinMax(start_y, end_y);
        if ((max_x - min_x) >= MAX_PRIMITIVE_WIDTH || (max_y - min_y) >= MAX_PRIMITIVE_HEIGHT)
          return;

        gpu_rect_t clip;
        gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
        m_vram_dirty_rect.Include(clip.left, clip.right, clip.top, clip.bottom);
        gpu_add_line_ticks(clip.right - clip.left, clip.bottom - clip.top);

        // TODO: Should we do a PGXP lookup here? Most lines are 2D.
        DrawLine(static_cast<float>(start_x), static_cast<float>(start_y), start_color, static_cast<float>(end_x),
                 static_cast<float>(end_y), end_color, depth);

        if (g_gpu.software_readbacks)
        {
          gpu_line_command_t* cmd = gpu_backend_new_line(rc, 2);
          cmd->vertices[0].position = GPU_XY(start_x, start_y);
          cmd->vertices[0].color = start_color;
          cmd->vertices[1].position = GPU_XY(end_x, end_y);
          cmd->vertices[1].color = end_color;
          gpu_backend_push(&cmd->draw);
        }
      }
      else
      {
        // Multiply by two because we don't use line strips.
        const uint32_t num_vertices = GPU_POLYLINE_VERTEX_COUNT();

        if (!GPU_IS_DRAWING_AREA_VALID())
          return;

        const bool shaded = (rc & GPU_RC_SHADED) != 0;

        uint32_t buffer_pos = 0;
        const uint32_t start_pos = g_gpu.blit_buffer[buffer_pos++];
        int32_t start_x = GPU_VERTEX_X(start_pos) + g_gpu.drawing_offset_x;
        int32_t start_y = GPU_VERTEX_Y(start_pos) + g_gpu.drawing_offset_y;
        uint32_t start_color = (rc & GPU_RC_COLOR_MASK);

        gpu_line_command_t* cmd = nullptr;
        if (g_gpu.software_readbacks)
        {
          cmd = gpu_backend_new_line(rc, num_vertices);
          cmd->vertices[0].position = GPU_XY(start_x, start_y);
          cmd->vertices[0].color = start_color;
        }

        for (uint32_t i = 1; i < num_vertices; i++)
        {
          const uint32_t end_color = shaded ? (g_gpu.blit_buffer[buffer_pos++] & UINT32_C(0x00FFFFFF)) : start_color;
          const uint32_t end_pos = g_gpu.blit_buffer[buffer_pos++];
          const int32_t end_x = g_gpu.drawing_offset_x + GPU_VERTEX_X(end_pos);
          const int32_t end_y = g_gpu.drawing_offset_y + GPU_VERTEX_Y(end_pos);

          const auto [min_x, max_x] = MinMax(start_x, end_x);
          const auto [min_y, max_y] = MinMax(start_y, end_y);
          if ((max_x - min_x) >= MAX_PRIMITIVE_WIDTH || (max_y - min_y) >= MAX_PRIMITIVE_HEIGHT)
          {
          }
          else
          {
            gpu_rect_t clip;
            gpu_clip_to_drawing_area(&clip, min_x, min_y, max_x, max_y);
            m_vram_dirty_rect.Include(clip.left, clip.right, clip.top, clip.bottom);
            gpu_add_line_ticks(clip.right - clip.left, clip.bottom - clip.top);

            // TODO: Should we do a PGXP lookup here? Most lines are 2D.
            DrawLine(static_cast<float>(start_x), static_cast<float>(start_y), start_color, static_cast<float>(end_x),
                     static_cast<float>(end_y), end_color, depth);
          }

          start_x = end_x;
          start_y = end_y;
          start_color = end_color;

          if (cmd)
          {
            cmd->vertices[i].position = GPU_XY(end_x, end_y);
            cmd->vertices[i].color = end_color;
          }
        }

        if (cmd)
          gpu_backend_push(&cmd->draw);
      }
    }
    break;

    default:
      break;
  }
}

void GPU_HW::CalcScissorRect(int* left, int* top, int* right, int* bottom)
{
  *left = g_gpu.drawing_area.left * m_resolution_scale;
  *right = std::max<uint32_t>((g_gpu.drawing_area.right + 1) * m_resolution_scale, *left + 1);
  *top = g_gpu.drawing_area.top * m_resolution_scale;
  *bottom = std::max<uint32_t>((g_gpu.drawing_area.bottom + 1) * m_resolution_scale, *top + 1);
}

GPU_HW::VRAMFillUBOData GPU_HW::GetVRAMFillUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) const
{
  // drop precision unless true colour is enabled
  if (!m_true_color)
    color = VRAM_RGBA5551_TO_RGBA8888(VRAM_RGBA8888_TO_RGBA5551(color));

  VRAMFillUBOData uniforms;
  uniforms.u_dst_x = (x % VRAM_WIDTH) * m_resolution_scale;
  uniforms.u_dst_y = (y % VRAM_HEIGHT) * m_resolution_scale;
  uniforms.u_end_x = ((x + width) % VRAM_WIDTH) * m_resolution_scale;
  uniforms.u_end_y = ((y + height) % VRAM_HEIGHT) * m_resolution_scale;
  std::tie(uniforms.u_fill_color[0], uniforms.u_fill_color[1], uniforms.u_fill_color[2], uniforms.u_fill_color[3]) =
    RGBA8ToFloat(color);

  uniforms.u_interlaced_displayed_field = g_gpu.crtc.active_line_lsb;
  return uniforms;
}

Common::Rectangle<uint32_t> GPU_HW::GetVRAMTransferBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const
{
  Common::Rectangle<uint32_t> out_rc = Common::Rectangle<uint32_t>::FromExtents(x % VRAM_WIDTH, y % VRAM_HEIGHT, width, height);
  if (out_rc.right > VRAM_WIDTH)
  {
    out_rc.left = 0;
    out_rc.right = VRAM_WIDTH;
  }
  if (out_rc.bottom > VRAM_HEIGHT)
  {
    out_rc.top = 0;
    out_rc.bottom = VRAM_HEIGHT;
  }
  return out_rc;
}

Common::Rectangle<uint32_t> GPU_HW::GetVRAMReadBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const
{
  Common::Rectangle<uint32_t> out_rc = GetVRAMTransferBounds(x, y, width, height);
  out_rc.left &= ~1u;
  out_rc.right = (out_rc.right + 1u) & ~1u;
  return out_rc;
}

GPU_HW::VRAMWriteUBOData GPU_HW::GetVRAMWriteUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t buffer_offset,
                                                     bool set_mask, bool check_mask) const
{
  const VRAMWriteUBOData uniforms = {
    (x % VRAM_WIDTH), (y % VRAM_HEIGHT), ((x + width) % VRAM_WIDTH),  ((y + height) % VRAM_HEIGHT),     width,
    height,           buffer_offset,     (set_mask) ? 0x8000u : 0x00, GetCurrentNormalizedVertexDepth(),
    // Cbuffer-routed RESOLUTION_SCALE - see GenerateVRAMWriteFragmentShader
    // for the alias plumbing. The body uses RESOLUTION_SCALE +
    // VRAM_SIZE which now derive from u_resolution_scale at runtime
    // instead of being baked at shadergen time.
    m_resolution_scale,
    0u /* u_pad0 */};
  return uniforms;
}

bool GPU_HW::UseVRAMCopyShader(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) const
{
  // masking enabled, oversized, or overlapping
  return ((g_gpu.stat & (GPUSTAT_SET_MASK | GPUSTAT_CHECK_MASK)) != 0 || ((src_x % VRAM_WIDTH) + width) > VRAM_WIDTH ||
          ((src_y % VRAM_HEIGHT) + height) > VRAM_HEIGHT || ((dst_x % VRAM_WIDTH) + width) > VRAM_WIDTH ||
          ((dst_y % VRAM_HEIGHT) + height) > VRAM_HEIGHT ||
          Common::Rectangle<uint32_t>::FromExtents(src_x, src_y, width, height)
            .Intersects(Common::Rectangle<uint32_t>::FromExtents(dst_x, dst_y, width, height)));
}

GPU_HW::VRAMCopyUBOData GPU_HW::GetVRAMCopyUBOData(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                                                   uint32_t height) const
{
  const VRAMCopyUBOData uniforms = {(src_x % VRAM_WIDTH) * m_resolution_scale,
                                    (src_y % VRAM_HEIGHT) * m_resolution_scale,
                                    (dst_x % VRAM_WIDTH) * m_resolution_scale,
                                    (dst_y % VRAM_HEIGHT) * m_resolution_scale,
                                    ((dst_x + width) % VRAM_WIDTH) * m_resolution_scale,
                                    ((dst_y + height) % VRAM_HEIGHT) * m_resolution_scale,
                                    width * m_resolution_scale,
                                    height * m_resolution_scale,
                                    (g_gpu.stat & GPUSTAT_SET_MASK) ? 1u : 0u,
                                    GetCurrentNormalizedVertexDepth(),
                                    // Cbuffer-routed RESOLUTION_SCALE - the shader's VRAM_SIZE / RCP_VRAM_SIZE
                                    // aliases now derive from this field instead of having m_resolution_scale
                                    // baked compile-time. See GenerateVRAMCopyFragmentShader.
                                    m_resolution_scale,
                                    0u /* u_pad0 */};

  return uniforms;
}

// Whether the texture page, or the palette if there is one, overlaps with rect.
static bool IsCurrentTextureIn(const Common::Rectangle<uint32_t>& rect)
{
  static constexpr uint32_t page_widths[4] = {TEXTURE_PAGE_WIDTH / 4, TEXTURE_PAGE_WIDTH / 2, TEXTURE_PAGE_WIDTH,
                                              TEXTURE_PAGE_WIDTH};
  static constexpr uint32_t palette_widths[4] = {16, 256, 0, 0};
  const gpu_draw_mode_t& dm = g_gpu.draw_mode;
  const uint32_t texture_mode = GPU_DRAW_MODE_TEXTURE_MODE(dm.mode);

  if (Common::Rectangle<uint32_t>::FromExtents(GPU_DRAW_MODE_PAGE_X(dm.mode), GPU_DRAW_MODE_PAGE_Y(dm.mode),
                                               page_widths[texture_mode], TEXTURE_PAGE_HEIGHT)
        .Intersects(rect))
    return true;

  return GPU_DRAW_MODE_USES_PALETTE(dm.mode) &&
         Common::Rectangle<uint32_t>::FromExtents(dm.texture_palette_x, dm.texture_palette_y,
                                                  palette_widths[texture_mode], 1)
           .Intersects(rect);
}

void GPU_HW::IncludeVRAMDirtyRectangle(const Common::Rectangle<uint32_t>& rect)
{
  m_vram_dirty_rect.Include(rect);

  // the vram area can include the texture page, but the game can leave it as-is. in this case, set it as dirty so the
  // shadow texture is updated
  if (!g_gpu.draw_mode.texture_page_changed && IsCurrentTextureIn(rect))
    g_gpu.draw_mode.texture_page_changed = true;
}

void GPU_HW::EnsureVertexBufferSpaceForCurrentCommand()
{
  uint32_t required_vertices;
  switch (GPU_RC_PRIMITIVE(g_gpu.render_command))
  {
    case GPU_PRIMITIVE_POLYGON:
      required_vertices = (g_gpu.render_command & GPU_RC_QUAD) ? 6 : 3;
      break;
    case GPU_PRIMITIVE_RECTANGLE:
      required_vertices = MAX_VERTICES_FOR_RECTANGLE;
      break;
    case GPU_PRIMITIVE_LINE:
    default:
      required_vertices = (g_gpu.render_command & GPU_RC_POLYLINE) ? (GPU_POLYLINE_VERTEX_COUNT() * 6u) : 6u;
      break;
  }

  // can we fit these vertices in the current depth buffer range?
  if ((m_current_depth + required_vertices) > MAX_BATCH_VERTEX_COUNTER_IDS)
  {
    // implies FlushRender()
    ResetBatchVertexDepth();
  }
  else if (m_batch_current_vertex_ptr)
  {
    if (GetBatchVertexSpace() >= required_vertices)
      return;

    FlushRender();
  }

  MapBatchVertexPointer(required_vertices);
}

void GPU_HW::ResetBatchVertexDepth()
{
  FlushRender();

  // the depth buffer has no mask bits in it with PGXP depth
  if (!m_pgxp_depth_buffer)
    UpdateDepthBufferFromMaskBit();

  m_current_depth = 1;
}

void GPU_HW::NextVertexDepth()
{
  if (m_current_depth >= static_cast<int32_t>(MAX_BATCH_VERTEX_COUNTER_IDS))
    ResetBatchVertexDepth();
  m_current_depth++;
}

void GPU_HW::UpdateSoftwareRenderer(bool copy_vram_from_hw)
{
  const bool enabled = g_settings.gpu_use_software_renderer_for_readbacks;
  if (g_gpu.software_readbacks == enabled)
    return;

  if (!enabled)
  {
    gpu_backend_stop();
    g_gpu.software_readbacks = false;
    return;
  }

  // It goes on from what the hardware has drawn so far.
  if (copy_vram_from_hw)
  {
    FlushRender();
    ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
  }

  if (!gpu_backend_start(true))
    return;

  g_gpu.software_readbacks = true;
  if (copy_vram_from_hw)
    gpu_backend_set_drawing_area();
}

void GPU_HW::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  IncludeVRAMDirtyRectangle(GetVRAMTransferBounds(x, y, width, height));
}

void GPU_HW::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask)
{
  IncludeVRAMDirtyRectangle(Common::Rectangle<uint32_t>::FromExtents(x, y, width, height));

  if (check_mask)
    NextVertexDepth();
}

void GPU_HW::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height)
{
  IncludeVRAMDirtyRectangle(
    Common::Rectangle<uint32_t>::FromExtents(dst_x, dst_y, width, height).Clamped(0, 0, VRAM_WIDTH, VRAM_HEIGHT));
}

void GPU_HW::DispatchRenderCommand()
{
  const uint32_t rc = g_gpu.render_command;

  GPUTextureMode texture_mode;
  if (GPU_RC_IS_TEXTURED(rc))
  {
    // texture page changed - check that the new page doesn't intersect the drawing area
    if (g_gpu.draw_mode.texture_page_changed)
    {
      g_gpu.draw_mode.texture_page_changed = false;
      if (m_vram_dirty_rect.Valid() && IsCurrentTextureIn(m_vram_dirty_rect))
      {
        if (m_batch_current_vertex_ptr != m_batch_start_vertex_ptr)
          FlushRender();

        UpdateVRAMReadTexture();
      }
    }

    texture_mode = static_cast<GPUTextureMode>(GPU_DRAW_MODE_TEXTURE_MODE(g_gpu.draw_mode.mode));
    if (rc & GPU_RC_RAW_TEXTURE)
    {
      texture_mode =
        static_cast<GPUTextureMode>(static_cast<uint8_t>(texture_mode) | GPU_TEXTURE_MODE_RAW_BIT);
    }
  }
  else
  {
    texture_mode = GPU_TEXTURE_MODE_DISABLED;
  }

  // has any state changed which requires a new batch?
  const GPUTransparencyMode transparency_mode =
    (rc & GPU_RC_TRANSPARENT) ? static_cast<GPUTransparencyMode>(GPU_DRAW_MODE_TRANSPARENCY(g_gpu.draw_mode.mode)) :
                                GPU_TRANSPARENCY_MODE_DISABLED;
  const bool dithering_enable = !m_true_color && GPU_RC_CAN_DITHER(rc) && (g_gpu.stat & GPU_DRAW_MODE_DITHER) != 0;
  if (texture_mode != m_batch.texture_mode || transparency_mode != m_batch.transparency_mode ||
      transparency_mode == GPU_TRANSPARENCY_MODE_B_MINUS_F || dithering_enable != m_batch.dithering)
  {
    FlushRender();
  }

  EnsureVertexBufferSpaceForCurrentCommand();

  // transparency mode change
  if (m_batch.transparency_mode != transparency_mode && transparency_mode != GPU_TRANSPARENCY_MODE_DISABLED)
  {
    static constexpr float transparent_alpha[4][2] = {{0.5f, 0.5f}, {1.0f, 1.0f}, {1.0f, 1.0f}, {0.25f, 1.0f}};

    const float src_alpha_factor = transparent_alpha[static_cast<uint32_t>(transparency_mode)][0];
    const float dst_alpha_factor = transparent_alpha[static_cast<uint32_t>(transparency_mode)][1];
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_src_alpha_factor != src_alpha_factor ||
                          m_batch_ubo_data.u_dst_alpha_factor != dst_alpha_factor);
    m_batch_ubo_data.u_src_alpha_factor = src_alpha_factor;
    m_batch_ubo_data.u_dst_alpha_factor = dst_alpha_factor;
  }

  const bool check_mask_before_draw = IsCheckingMask();
  const bool set_mask_while_drawing = (g_gpu.stat & GPUSTAT_SET_MASK) != 0;
  if (m_batch.check_mask_before_draw != check_mask_before_draw ||
      m_batch.set_mask_while_drawing != set_mask_while_drawing)
  {
    m_batch.check_mask_before_draw = check_mask_before_draw;
    m_batch.set_mask_while_drawing = set_mask_while_drawing;
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_set_mask_while_drawing != static_cast<uint32_t>(set_mask_while_drawing));
    m_batch_ubo_data.u_set_mask_while_drawing = static_cast<uint32_t>(set_mask_while_drawing);
  }

  m_batch.interlacing = GPU_IS_INTERLACED_RENDERING_ENABLED();
  // u_interlacing gates the discard in the FS body; the value is
  // updated on every SetDrawMode so a display-mode flip mid-frame
  // is picked up by the next FlushRender. The displayed-field LSB
  // is only meaningful when interlacing is on (the FS discard short-
  // circuits on u_interlacing == 0), but pushing it unconditionally
  // when on keeps the existing per-frame field-flip handling -
  // the C++ alternation cost is one branch + one cbuffer compare,
  // negligible compared to the FlushRender that follows.
  const uint32_t new_interlacing = m_batch.interlacing ? 1u : 0u;
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_interlacing != new_interlacing);
  m_batch_ubo_data.u_interlacing = new_interlacing;
  if (m_batch.interlacing)
  {
    const uint32_t displayed_field = g_gpu.crtc.active_line_lsb;
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_interlaced_displayed_field != displayed_field);
    m_batch_ubo_data.u_interlaced_displayed_field = displayed_field;
  }

  // update state
  m_batch.texture_mode = texture_mode;
  m_batch.transparency_mode = transparency_mode;
  m_batch.dithering = dithering_enable;
  // Push the new dithering bit to the batch UBO so the next
  // FlushRender's shader sees it. Was a compile-time #define
  // baked into the FS source (driving a dim of the batch FS / PSO
  // matrix); now a runtime branch on u_dithering. Toggling this
  // mid-frame - which happens on every PSX GP0(E1).dither_enable
  // write - is a single 4-byte cbuffer write, no shader recompile
  // and no PSO churn.
  const uint32_t new_dithering = dithering_enable ? 1u : 0u;
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_dithering != new_dithering);
  m_batch_ubo_data.u_dithering = new_dithering;

  if (g_gpu.draw_mode.texture_window_changed)
  {
    g_gpu.draw_mode.texture_window_changed = false;

    m_batch_ubo_data.u_texture_window_and[0] = static_cast<uint32_t>(g_gpu.draw_mode.texture_window.and_x);
    m_batch_ubo_data.u_texture_window_and[1] = static_cast<uint32_t>(g_gpu.draw_mode.texture_window.and_y);
    m_batch_ubo_data.u_texture_window_or[0] = static_cast<uint32_t>(g_gpu.draw_mode.texture_window.or_x);
    m_batch_ubo_data.u_texture_window_or[1] = static_cast<uint32_t>(g_gpu.draw_mode.texture_window.or_y);
    m_batch_ubo_dirty = true;
  }

  if (g_gpu.drawing_area_changed)
  {
    g_gpu.drawing_area_changed = false;
    SetScissorFromDrawingArea();

    if (m_pgxp_depth_buffer && m_last_depth_z < 1.0f)
      ClearDepthBuffer();

    if (g_gpu.software_readbacks)
      gpu_backend_set_drawing_area();
  }

  LoadVertices();
}

void GPU_HW::FlushRender()
{
  if (!m_batch_current_vertex_ptr)
    return;

  const uint32_t vertex_count = GetBatchVertexCount();
  UnmapBatchVertexPointer(vertex_count);

  if (vertex_count == 0)
    return;

  // Single-pass: stamp u_render_mode with the per-batch enum value
  // before the (possibly cached) UBO upload below.
  // Two-pass: leave m_batch_ubo_data untouched here - the per-draw
  // re-upload happens between the OnlyOpaque and OnlyTransparent
  // DrawBatchVertices calls.
  if (!NeedsTwoPassRendering())
  {
    const uint32_t new_render_mode = static_cast<uint32_t>(m_batch.GetRenderMode());
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_render_mode != new_render_mode);
    m_batch_ubo_data.u_render_mode = new_render_mode;
  }

  if (m_batch_ubo_dirty)
  {
    UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
    m_batch_ubo_dirty = false;
  }

  if (NeedsTwoPassRendering())
  {
    // Two-pass: re-upload the UBO between the OnlyOpaque and
    // OnlyTransparent draws so the FS sees the matching
    // u_render_mode value. Was a no-op pre-routing - both passes
    // shared one UBO upload because the per-pass discard logic was
    // baked into the FS bytecode via TRANSPARENCY_ONLY_OPAQUE /
    // TRANSPARENCY_ONLY_TRANSPARENT macros that produced 2 DIFFERENT
    // FS variants. Post-routing the FS bytecode is invariant across
    // the flip; the cost is +1 ~64-byte cbuffer write per
    // NeedsTwoPassRendering() FlushRender. Worth it: routing
    // collapses the FS variant matrix by 4x on the D3D12 pre-bake
    // side and matches the prior cbuffer-routing arc's shape.
    m_batch_ubo_data.u_render_mode = static_cast<uint32_t>(BatchRenderMode::OnlyOpaque);
    UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
    DrawBatchVertices(BatchRenderMode::OnlyOpaque, m_batch_base_vertex, vertex_count);
    m_batch_ubo_data.u_render_mode = static_cast<uint32_t>(BatchRenderMode::OnlyTransparent);
    UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
    DrawBatchVertices(BatchRenderMode::OnlyTransparent, m_batch_base_vertex, vertex_count);
  }
  else
    DrawBatchVertices(m_batch.GetRenderMode(), m_batch_base_vertex, vertex_count);
}

#ifdef HAVE_METAL
Log_SetChannel(GPU_HW_Metal);

/* The glue to the Metal renderer in gpu_metal.c, which holds everything
 * that talks to the GPU. */
class GPU_HW_Metal final : public GPU_HW
{
public:
  GPU_HW_Metal() = default;
  ~GPU_HW_Metal() override
  {
    if (m_host_display)
      m_host_display->ClearDisplayTexture();
    mtl_gpu_destroy(m_gpu);
  }

  bool Initialize(HostDisplay* host_display) override;
  void Reset(bool clear_vram) override;
  bool DoVRAMTexture(bool reading, HostDisplayTexture** host_texture) override;

  // The renderer binds what it needs for each draw.
  void RestoreGraphicsAPIState() override {}
  void UpdateSettings() override;

protected:
  void ClearDisplay() override;
  void UpdateDisplay() override;
  void ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
  void FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) override;
  void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                  bool check_mask) override;
  void CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                uint32_t height) override;
  void UpdateVRAMReadTexture() override;
  void UpdateDepthBufferFromMaskBit() override;
  void ClearDepthBuffer() override;
  void SetScissorFromDrawingArea() override;
  void MapBatchVertexPointer(uint32_t required_vertices) override;
  void UnmapBatchVertexPointer(uint32_t used_vertices) override;
  void UploadUniformBuffer(const void* data, uint32_t data_size) override;
  void DrawBatchVertices(BatchRenderMode render_mode, uint32_t base_vertex, uint32_t num_vertices) override;

private:
  mtl_context_t* GetContext() const { return static_cast<mtl_context_t*>(m_host_display->GetRenderDevice()); }
  // What a native pixel covers in the frame. Only the box filter goes down to native resolution.
  uint32_t GetFrameScale() const { return (m_downsample_mode == GPU_DOWNSAMPLE_MODE_BOX) ? 1 : m_resolution_scale; }
  bool Configure(bool* new_framebuffer);
  void PreparePicture();

  mtl_gpu_t* m_gpu = nullptr;
};

bool GPU_HW_Metal::Initialize(HostDisplay* host_display)
{
  if (host_display->GetRenderAPI() != HostDisplay::RenderAPI::Metal)
  {
    Log_ErrorPrint("Host render API is incompatible");
    return false;
  }

  const mtl_context_t* ctx = static_cast<const mtl_context_t*>(host_display->GetRenderDevice());
  m_max_resolution_scale = mtl_context_max_texture_size(ctx) / VRAM_WIDTH;
  m_max_multisamples = mtl_context_max_samples(ctx);
  m_supports_dual_source_blend = true;
  m_supports_per_sample_shading = true;
  m_supports_adaptive_downsampling = true;
  m_supports_disable_color_perspective = true;

  if (!GPU_HW::Initialize(host_display))
    return false;

  bool new_framebuffer;
  m_gpu = mtl_gpu_create(GetContext());
  if (!m_gpu || !Configure(&new_framebuffer))
  {
    Log_ErrorPrint("Metal refused the shaders, the pipeline states or the framebuffer");
    return false;
  }

  SetFullVRAMDirtyRectangle();
  UpdateDepthBufferFromMaskBit();
  return true;
}

bool GPU_HW_Metal::Configure(bool* new_framebuffer)
{
  // A GPU may have 4 samples and not 2.
  m_multisamples = mtl_context_fit_samples(GetContext(), m_multisamples);

  mtl_gpu_config_t config;
  config.samples = m_multisamples;
  config.filter = static_cast<uint32_t>(m_texture_filtering);
  config.sample_shading = m_per_sample_shading ? 1 : 0;
  config.no_perspective = m_disable_color_perspective ? 1 : 0;

  if (!mtl_gpu_set_pipelines(m_gpu, &config))
    return false;

  // Where the memory does not go round, the largest scale it does for.
  const uint32_t wanted_scale = m_resolution_scale;
  for (;;)
  {
    config.resolution_scale = m_resolution_scale;
    config.adaptive = (m_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE) ? 1 : 0;
    if (mtl_gpu_set_framebuffer(m_gpu, &config, new_framebuffer))
      break;
    if (m_resolution_scale == 1)
      return false;

    m_resolution_scale = config.adaptive ? (m_resolution_scale / 2) : (m_resolution_scale - 1);
    m_downsample_mode = GetDownsampleMode(m_resolution_scale);
  }

  if (m_resolution_scale != wanted_scale)
  {
    Log_ErrorPrintf("No %ux framebuffer to be had, using %ux", wanted_scale, m_resolution_scale);
    m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
    m_batch_ubo_dirty = true;
  }
  return true;
}

void GPU_HW_Metal::Reset(bool clear_vram)
{
  GPU_HW::Reset(clear_vram);

  if (clear_vram)
  {
    mtl_gpu_clear_framebuffer(m_gpu, m_pgxp_depth_buffer ? 1.0f : 0.0f);
    m_last_depth_z = 1.0f;
    SetFullVRAMDirtyRectangle();
  }
}

bool GPU_HW_Metal::DoVRAMTexture(bool reading, HostDisplayTexture** host_texture)
{
  if (reading)
    return mtl_gpu_load_vram(m_gpu, static_cast<const mtl_texture_t*>((*host_texture)->GetHandle()));

  const uint32_t width = VRAM_WIDTH * m_resolution_scale;
  const uint32_t height = VRAM_HEIGHT * m_resolution_scale;
  HostDisplayTexture* htex = *host_texture;
  if (!htex || htex->GetWidth() != width || htex->GetHeight() != height || htex->GetSamples() != m_multisamples)
  {
    delete htex;

    htex = m_host_display
             ->CreateTexture(width, height, 1, 1, m_multisamples, HostDisplayPixelFormat::RGBA8, nullptr, 0, false)
             .release();
    *host_texture = htex;
    if (!htex)
      return false;
  }
  return mtl_gpu_save_vram(m_gpu, static_cast<mtl_texture_t*>(htex->GetHandle()));
}

void GPU_HW_Metal::UpdateSettings()
{
  // What the shaders take from the uniform block is in it by now. The pipeline states are made anew
  // where they are for something else, and the VRAM is kept where its image is replaced.
  PreparePicture();
  const uint32_t old_scale = m_resolution_scale;
  const uint32_t old_samples = m_multisamples;
  const bool old_adaptive = (m_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE);
  bool framebuffer_changed, shaders_changed;
  UpdateHWSettings(&framebuffer_changed, &shaders_changed);
  if (m_resolution_scale != old_scale || m_multisamples != old_samples ||
      (m_downsample_mode == GPU_DOWNSAMPLE_MODE_ADAPTIVE) != old_adaptive)
  {
    ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
  }

  m_host_display->ClearDisplayTexture();
  if (!Configure(&framebuffer_changed))
  {
    Log_ErrorPrint("Metal refused the pipeline states or the framebuffer of the new settings");
    return;
  }

  if (framebuffer_changed)
  {
    UpdateVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT, g_vram, false, false);
    UpdateDepthBufferFromMaskBit();
  }
  UpdateDisplay();
}

void GPU_HW_Metal::MapBatchVertexPointer(uint32_t required_vertices)
{
  static_assert(sizeof(BatchVertex) == MTL_VERTEX_SIZE, "the vertex attributes describe a BatchVertex");
  uint32_t space, base_vertex;
  m_batch_start_vertex_ptr =
    static_cast<BatchVertex*>(mtl_gpu_map_vertices(m_gpu, required_vertices, &space, &base_vertex));
  m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;
  m_batch_end_vertex_ptr = m_batch_start_vertex_ptr + space;
  m_batch_base_vertex = base_vertex;
}

void GPU_HW_Metal::UnmapBatchVertexPointer(uint32_t used_vertices)
{
  mtl_gpu_unmap_vertices(m_gpu, used_vertices);

  m_batch_start_vertex_ptr = nullptr;
  m_batch_end_vertex_ptr = nullptr;
  m_batch_current_vertex_ptr = nullptr;
}

void GPU_HW_Metal::UploadUniformBuffer(const void* data, uint32_t data_size)
{
  static_assert(sizeof(BatchUBOData) == 64, "the batch shaders declare these 64 bytes");
  mtl_gpu_set_batch_uniforms(m_gpu, data);
}

void GPU_HW_Metal::DrawBatchVertices(BatchRenderMode render_mode, uint32_t base_vertex, uint32_t num_vertices)
{
  const uint32_t depth_test = m_batch.use_depth_buffer ?
                                MTL_DEPTH_LEQUAL :
                                (m_batch.check_mask_before_draw ? MTL_DEPTH_GEQUAL : MTL_DEPTH_ALWAYS);
  mtl_gpu_draw_batch(m_gpu, MTL_BATCH_KEY(m_batch.texture_mode, render_mode, m_batch.transparency_mode, depth_test),
                     base_vertex, num_vertices);
}

void GPU_HW_Metal::SetScissorFromDrawingArea()
{
  int left, top, right, bottom;
  CalcScissorRect(&left, &top, &right, &bottom);
  mtl_gpu_set_scissor(m_gpu, MTL_PAIR(left, top), MTL_PAIR(right - left, bottom - top));
}

void GPU_HW_Metal::ClearDisplay()
{
  m_host_display->ClearDisplayTexture();
  mtl_gpu_clear_display(m_gpu);
}

// With several samples a pixel, what is shown or read back comes from the image that batches sample.
void GPU_HW_Metal::PreparePicture()
{
  if (IsUsingMultisampling() && m_vram_dirty_rect.Valid())
    UpdateVRAMReadTexture();
}

void GPU_HW_Metal::UpdateDisplay()
{
  m_host_display->SetDisplayParameters(g_gpu.crtc.display_width, g_gpu.crtc.display_height,
                                       g_gpu.crtc.display_origin_left, g_gpu.crtc.display_origin_top,
                                       g_gpu.crtc.display_vram_width, g_gpu.crtc.display_vram_height,
                                       gpu_display_aspect_ratio());

  // The frame is the whole display at the scale the frontend was told, with the active area drawn into it.
  const bool depth_24 = IsDisplay24Bit();
  const uint32_t resolution_scale = depth_24 ? 1 : m_resolution_scale;
  const uint32_t frame_scale = GetFrameScale();
  const uint32_t frame_width = g_gpu.crtc.display_width * frame_scale;
  const uint32_t frame_height = g_gpu.crtc.display_height * frame_scale;
  const uint32_t origin_left = std::min<uint32_t>(g_gpu.crtc.display_origin_left, g_gpu.crtc.display_width);
  const uint32_t origin_top = std::min<uint32_t>(g_gpu.crtc.display_origin_top, g_gpu.crtc.display_height);
  const uint32_t width = std::min<uint32_t>(g_gpu.crtc.display_vram_width, g_gpu.crtc.display_width - origin_left);
  const uint32_t height = std::min<uint32_t>(g_gpu.crtc.display_vram_height, g_gpu.crtc.display_height - origin_top);
  const InterlacedRenderMode interlaced = GetInterlacedRenderMode();
  const uint32_t field_offset = (interlaced != InterlacedRenderMode::None) ? g_gpu.crtc.interlaced_field : 0;

  if (GPU_IS_DISPLAY_DISABLED() || width == 0 || height == 0)
  {
    m_host_display->ClearDisplayTexture();
    return;
  }
  PreparePicture();

  mtl_display_params_t params;
  params.frame_dims = MTL_PAIR(frame_width, frame_height);
  params.draw_pos = MTL_PAIR(origin_left * frame_scale, origin_top * frame_scale);
  params.draw_dims = MTL_PAIR(width * frame_scale, height * frame_scale);
  params.vram_offset[0] = GPU_DISPLAY_START_X() * resolution_scale;
  params.vram_offset[1] = g_gpu.crtc.display_vram_top * resolution_scale + field_offset;
  params.crop_left = GPU_DISPLAY_CROP_LEFT() * resolution_scale;
  params.field_offset = field_offset;
  params.output_scale = frame_scale;
  params.source_dims = params.draw_dims;
  params.flags = 0;
  if (depth_24)
    params.flags |= m_chroma_smoothing ? (MTL_DISPLAY_24BIT | MTL_DISPLAY_SMOOTH_CHROMA) : MTL_DISPLAY_24BIT;
  if (interlaced != InterlacedRenderMode::None)
    params.flags |= MTL_DISPLAY_INTERLACED;
  if (interlaced == InterlacedRenderMode::InterleavedFields)
    params.flags |= MTL_DISPLAY_INTERLEAVED;
  if (IsUsingDownsampling())
  {
    params.flags |= MTL_DISPLAY_DOWNSAMPLE;
    params.source_dims = MTL_PAIR(width * m_resolution_scale, height * m_resolution_scale);
  }

  mtl_gpu_update_display(m_gpu, &params);
  m_host_display->SetDisplayTexture(m_gpu, HostDisplayPixelFormat::RGBA8, frame_width, frame_height, 0, 0, frame_width,
                                    frame_height);
}

void GPU_HW_Metal::ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  if (g_gpu.software_readbacks)
  {
    gpu_backend_sync(false);
    return;
  }

  PreparePicture();

  // Get bounds with wrap-around handled.
  const Common::Rectangle<uint32_t> copy_rect = GetVRAMTransferBounds(x, y, width, height);
  mtl_gpu_read_vram(m_gpu, MTL_PAIR(copy_rect.left, copy_rect.top),
                    MTL_PAIR(copy_rect.GetWidth(), copy_rect.GetHeight()),
                    &g_vram[copy_rect.top * VRAM_WIDTH + copy_rect.left], VRAM_WIDTH);
}

void GPU_HW_Metal::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  if (g_gpu.software_readbacks)
    gpu_backend_fill_vram(GPU_XY(x, y), GPU_XY(width, height), color);

  GPU_HW::FillVRAM(x, y, width, height, color);

  static_assert(sizeof(VRAMFillUBOData) == 36, "the renderer takes it as the head of its uniform block");
  const VRAMFillUBOData uniforms = GetVRAMFillUBOData(x, y, width, height, color);
  const Common::Rectangle<uint32_t> bounds(GetVRAMTransferBounds(x, y, width, height) * m_resolution_scale);
  uint32_t flags = 0;
  if (GPU_IS_INTERLACED_RENDERING_ENABLED())
    flags |= MTL_FILL_INTERLACED;
  if (IsVRAMFillOversized(x, y, width, height))
    flags |= MTL_FILL_WRAPPED;
  if (m_pgxp_depth_buffer)
    flags |= MTL_FILL_PGXP_DEPTH;

  mtl_gpu_fill_vram(m_gpu, &uniforms, flags, MTL_PAIR(bounds.left, bounds.top),
                    MTL_PAIR(bounds.GetWidth(), bounds.GetHeight()));
}

void GPU_HW_Metal::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                              bool check_mask)
{
  if (g_gpu.software_readbacks)
    gpu_backend_update_vram(GPU_XY(x, y), GPU_XY(width, height), data, set_mask, check_mask);

  const Common::Rectangle<uint32_t> bounds = GetVRAMTransferBounds(x, y, width, height);
  GPU_HW::UpdateVRAM(bounds.left, bounds.top, bounds.GetWidth(), bounds.GetHeight(), data, set_mask, check_mask);

  const Common::Rectangle<uint32_t> scaled_bounds = bounds * m_resolution_scale;
  const uint32_t pos = MTL_PAIR(scaled_bounds.left, scaled_bounds.top);
  const uint32_t dims = MTL_PAIR(scaled_bounds.GetWidth(), scaled_bounds.GetHeight());
  if (!check_mask && bounds.GetWidth() == width && bounds.GetHeight() == height)
  {
    const TextureReplacementTexture* rtex = g_texture_replacements.GetVRAMWriteReplacement(width, height, data);
    if (rtex && mtl_gpu_draw_image(m_gpu, rtex->GetPixels(), MTL_PAIR(rtex->GetWidth(), rtex->GetHeight()),
                                   rtex->GetWidth() * sizeof(uint32_t), pos, dims))
    {
      return;
    }
  }

  // The pixels start at the beginning of the buffer the shader is given.
  static_assert(sizeof(VRAMWriteUBOData) == 44, "the renderer takes it as its uniform block");
  const VRAMWriteUBOData uniforms = GetVRAMWriteUBOData(x, y, width, height, 0, set_mask, check_mask);
  uint32_t flags = 0;
  if (check_mask && !m_pgxp_depth_buffer)
    flags |= MTL_OP_DEPTH_TEST;
  if (m_pgxp_depth_buffer)
    flags |= MTL_OP_PGXP_DEPTH;

  mtl_gpu_write_vram(m_gpu, data, width * height, &uniforms, flags, pos, dims);
}

void GPU_HW_Metal::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                            uint32_t height)
{
  if (g_gpu.software_readbacks)
    gpu_backend_copy_vram(GPU_XY(src_x, src_y), GPU_XY(dst_x, dst_y), GPU_XY(width, height));

  // Always drawn, from the image that batches sample: an image cannot be copied to itself.
  const Common::Rectangle<uint32_t> src_bounds = GetVRAMTransferBounds(src_x, src_y, width, height);
  const Common::Rectangle<uint32_t> dst_bounds = GetVRAMTransferBounds(dst_x, dst_y, width, height);
  if (m_vram_dirty_rect.Intersects(src_bounds))
    UpdateVRAMReadTexture();
  IncludeVRAMDirtyRectangle(dst_bounds);

  static_assert(sizeof(VRAMCopyUBOData) == 48, "the renderer takes it as its uniform block");
  const VRAMCopyUBOData uniforms(GetVRAMCopyUBOData(src_x, src_y, dst_x, dst_y, width, height));
  const Common::Rectangle<uint32_t> dst_bounds_scaled(dst_bounds * m_resolution_scale);
  uint32_t flags = 0;
  if (IsCheckingMask() && !m_pgxp_depth_buffer)
    flags |= MTL_OP_DEPTH_TEST;
  if (m_pgxp_depth_buffer)
    flags |= MTL_OP_PGXP_DEPTH;

  mtl_gpu_copy_vram(m_gpu, &uniforms, flags, MTL_PAIR(dst_bounds_scaled.left, dst_bounds_scaled.top),
                    MTL_PAIR(dst_bounds_scaled.GetWidth(), dst_bounds_scaled.GetHeight()));

  if (IsCheckingMask())
    m_current_depth++;
}

void GPU_HW_Metal::UpdateVRAMReadTexture()
{
  const Common::Rectangle<uint32_t> scaled_rect = m_vram_dirty_rect * m_resolution_scale;
  mtl_gpu_update_read_texture(m_gpu, MTL_PAIR(scaled_rect.left, scaled_rect.top),
                              MTL_PAIR(scaled_rect.GetWidth(), scaled_rect.GetHeight()));
  GPU_HW::UpdateVRAMReadTexture();
}

void GPU_HW_Metal::UpdateDepthBufferFromMaskBit()
{
  if (!m_pgxp_depth_buffer)
    mtl_gpu_update_depth_from_mask(m_gpu);
}

void GPU_HW_Metal::ClearDepthBuffer()
{
  mtl_gpu_clear_depth(m_gpu);
  m_last_depth_z = 1.0f;
}

std::unique_ptr<GPU_HW> GPU_HW::CreateMetalRenderer()
{
  return std::make_unique<GPU_HW_Metal>();
}
#endif

/* The table through which gpu.c uses the one there is. */
static std::unique_ptr<GPU_HW> s_renderer;

static bool Initialize()
{
  return s_renderer->Initialize(reinterpret_cast<HostDisplay*>(g_gpu.display));
}

static void Destroy()
{
  s_renderer.reset();
}

static void Reset(bool clear_vram)
{
  s_renderer->Reset(clear_vram);
}

static void UpdateSettings()
{
  s_renderer->UpdateSettings();
}

static bool DoVRAMTexture(bool reading, host_display_texture_t** texture)
{
  return s_renderer->DoVRAMTexture(reading, reinterpret_cast<HostDisplayTexture**>(texture));
}

static void StateLoaded()
{
  s_renderer->StateLoaded();
}

static void ResetAPIState()
{
  s_renderer->ResetGraphicsAPIState();
}

static void RestoreAPIState()
{
  s_renderer->RestoreGraphicsAPIState();
}

static void ReadVRAM(uint32_t position, uint32_t size)
{
  s_renderer->ReadVRAM(GPU_XY_W(position), GPU_XY_H(position), GPU_XY_W(size), GPU_XY_H(size));
}

static void FillVRAM(uint32_t position, uint32_t size, uint32_t color)
{
  s_renderer->FillVRAM(GPU_XY_W(position), GPU_XY_H(position), GPU_XY_W(size), GPU_XY_H(size), color);
}

static void UpdateVRAM(uint32_t position, uint32_t size, const void* data, bool set_mask, bool check_mask)
{
  s_renderer->UpdateVRAM(GPU_XY_W(position), GPU_XY_H(position), GPU_XY_W(size), GPU_XY_H(size), data, set_mask,
                         check_mask);
}

static void CopyVRAM(uint32_t source, uint32_t destination, uint32_t size)
{
  s_renderer->CopyVRAM(GPU_XY_W(source), GPU_XY_H(source), GPU_XY_W(destination), GPU_XY_H(destination),
                       GPU_XY_W(size), GPU_XY_H(size));
}

static void Draw()
{
  s_renderer->DispatchRenderCommand();
}

static void Flush()
{
  s_renderer->FlushRender();
}

static void ClearDisplay()
{
  s_renderer->ClearDisplay();
}

static void UpdateDisplay()
{
  s_renderer->UpdateDisplay();
}

#define HARDWARE_RENDERER(do_vram_texture)                                                                             \
  {                                                                                                                    \
    Initialize, Destroy, Reset, UpdateSettings, do_vram_texture, StateLoaded, ResetAPIState, RestoreAPIState,          \
      ReadVRAM, FillVRAM, UpdateVRAM, CopyVRAM, Draw, Flush, ClearDisplay, UpdateDisplay                               \
  }

static const gpu_renderer_t s_table = HARDWARE_RENDERER(DoVRAMTexture);

const gpu_renderer_t* gpu_hw_renderer(GPURenderer renderer)
{
  switch (renderer)
  {
    case GPU_RENDERER_HARDWARE_OPENGL:
      s_renderer = GPU_HW::CreateOpenGLRenderer();
      return &s_table;

    case GPU_RENDERER_HARDWARE_VULKAN:
      s_renderer = GPU_HW::CreateVulkanRenderer();
      return &s_table;

#ifdef __SWITCH__
    case GPU_RENDERER_HARDWARE_DEKO3D:
      s_renderer = GPU_HW::CreateDeko3DRenderer();
      return &s_table;
#endif

#ifdef HAVE_METAL
    case GPU_RENDERER_HARDWARE_METAL:
      s_renderer = GPU_HW::CreateMetalRenderer();
      return &s_table;
#endif

#ifdef _WIN32
    case GPU_RENDERER_HARDWARE_D3D11:
      s_renderer = GPU_HW::CreateD3D11Renderer();
      return &s_table;

#ifdef USE_D3D12
    case GPU_RENDERER_HARDWARE_D3D12:
    {
      // This one does not keep VRAM in textures of its own; it goes to the state.
      static const gpu_renderer_t table = HARDWARE_RENDERER(nullptr);
      s_renderer = GPU_HW::CreateD3D12Renderer();
      return &table;
    }
#endif
#endif

    default:
      return &g_gpu_sw_renderer;
  }
}
