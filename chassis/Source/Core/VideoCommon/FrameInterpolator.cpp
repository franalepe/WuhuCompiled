// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/FrameInterpolator.h"

#include <algorithm>
#include <array>
#include <sstream>

#include "Common/Logging/Log.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace VideoCommon
{
namespace
{
struct InterpolatorUniforms
{
  // x = inv_width, y = inv_height, z = alpha, w = flow_scale
  std::array<float, 4> params0{};
  // x = step_u, y = step_v, z = static_threshold, w = scene_cut_threshold
  std::array<float, 4> params1{};
};
static_assert(sizeof(InterpolatorUniforms) == 32);

std::string BuildUniformHeader()
{
  return R"(
UBO_BINDING(std140, 1) uniform PSBlock {
  float4 params0;
  float4 params1;
};
)";
}

std::string BuildVertexShaderSource()
{
  std::ostringstream ss;
  ss << BuildUniformHeader();
  if (g_backend_info.bSupportsGeometryShaders)
  {
    ss << "VARYING_LOCATION(0) out VertexData {\n"
       << "  float3 v_tex0;\n"
       << "};\n";
  }
  else
  {
    ss << "VARYING_LOCATION(0) out float3 v_tex0;\n";
  }
  ss << R"(
#define id gl_VertexID
#define opos gl_Position
void main() {
  float2 uv = float2(float((id << 1) & 2), float(id & 2));
  v_tex0 = float3(uv, 0.0f);
  opos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
)";
  if (g_backend_info.api_type == APIType::Vulkan || g_backend_info.api_type == APIType::OpenGL)
  {
    // Both motion_fb and synth_fb are offscreen render targets.
    ss << "  opos.y = -opos.y;\n";
  }
  ss << "}\n";
  return ss.str();
}

std::string BuildMotionPixelShaderSource()
{
  std::ostringstream ss;
  ss << BuildUniformHeader();
  ss << "SAMPLER_BINDING(0) uniform sampler2DArray samp0;\n";
  ss << "SAMPLER_BINDING(1) uniform sampler2DArray samp1;\n";
  if (g_backend_info.bSupportsGeometryShaders)
  {
    ss << "VARYING_LOCATION(0) in VertexData {\n"
       << "  float3 v_tex0;\n"
       << "};\n";
  }
  else
  {
    ss << "VARYING_LOCATION(0) in float3 v_tex0;\n";
  }
  ss << R"(
FRAGMENT_OUTPUT_LOCATION(0) out float4 ocol0;

float Luma(float3 c) {
  return dot(c, float3(0.299f, 0.587f, 0.114f));
}

float PatchSAD(float2 uv_p, float2 uv_c, float2 duv) {
  float err = 0.0f;
  float3 p0 = texture(samp0, float3(uv_p, 0.0f)).rgb;
  float3 c0 = texture(samp1, float3(uv_c, 0.0f)).rgb;
  err += abs(Luma(p0) - Luma(c0));

  float3 px = texture(samp0, float3(uv_p + float2(duv.x, 0.0f), 0.0f)).rgb;
  float3 cx = texture(samp1, float3(uv_c + float2(duv.x, 0.0f), 0.0f)).rgb;
  err += abs(Luma(px) - Luma(cx));

  float3 py = texture(samp0, float3(uv_p + float2(0.0f, duv.y), 0.0f)).rgb;
  float3 cy = texture(samp1, float3(uv_c + float2(0.0f, duv.y), 0.0f)).rgb;
  err += abs(Luma(py) - Luma(cy));

  return err * 0.3333333f;
}

void main() {
  float2 uv = v_tex0.xy;
  float3 c_prev = texture(samp0, float3(uv, 0.0f)).rgb;
  float3 c_curr = texture(samp1, float3(uv, 0.0f)).rgb;
  float3 d_rgb = abs(c_curr - c_prev);
  float max_diff = max(d_rgb.r, max(d_rgb.g, d_rgb.b));
  float l_diff = abs(Luma(c_curr) - Luma(c_prev));

  // Static UI / 2D HUD / text lock: zero motion flow when static
  if (l_diff < 0.022f && max_diff < 0.042f) {
    ocol0 = float4(0.0f, 0.0f, 1.0f, 1.0f);
    return;
  }

  float2 duv = params1.xy;
  float2 best_flow = float2(0.0f, 0.0f);
  float best_sad = PatchSAD(uv, uv, duv);

  // Coarse 3x3 search (+- 12 px at 4x scaled motion grid)
  float2 coarse_step = duv * 3.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0)
        continue;
      float2 off = float2(float(dx), float(dy)) * coarse_step;
      float sad = PatchSAD(uv - off * 0.5f, uv + off * 0.5f, duv) + 0.002f * float(abs(dx) + abs(dy));
      if (sad < best_sad) {
        best_sad = sad;
        best_flow = off;
      }
    }
  }

  // Fine 3x3 refinement (+- 4 px)
  float2 center_flow = best_flow;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0)
        continue;
      float2 off = center_flow + float2(float(dx), float(dy)) * duv;
      float sad = PatchSAD(uv - off * 0.5f, uv + off * 0.5f, duv);
      if (sad < best_sad) {
        best_sad = sad;
        best_flow = off;
      }
    }
  }

  // Clamp flow magnitude to prevent wild edge artifacts & assign occlusion/scene-cut confidence
  best_flow = clamp(best_flow, -duv * 6.0f, duv * 6.0f);
  float conf = clamp(1.0f - best_sad * 5.5f, 0.0f, 1.0f);
  ocol0 = float4(best_flow.x, best_flow.y, conf, 1.0f);
}
)";
  return ss.str();
}

std::string BuildSynthPixelShaderSource()
{
  std::ostringstream ss;
  ss << BuildUniformHeader();
  ss << "SAMPLER_BINDING(0) uniform sampler2DArray samp0;\n";
  ss << "SAMPLER_BINDING(1) uniform sampler2DArray samp1;\n";
  ss << "SAMPLER_BINDING(2) uniform sampler2DArray samp2;\n";
  if (g_backend_info.bSupportsGeometryShaders)
  {
    ss << "VARYING_LOCATION(0) in VertexData {\n"
       << "  float3 v_tex0;\n"
       << "};\n";
  }
  else
  {
    ss << "VARYING_LOCATION(0) in float3 v_tex0;\n";
  }
  ss << R"(
FRAGMENT_OUTPUT_LOCATION(0) out float4 ocol0;

void main() {
  float2 uv = v_tex0.xy;
  float alpha = params0.z;

  float4 mv0 = texture(samp2, float3(uv, 0.0f));
  float2 shifted_uv = clamp(uv - mv0.xy * (alpha - 0.5f), float2(0.0f, 0.0f), float2(1.0f, 1.0f));
  float4 mv = texture(samp2, float3(shifted_uv, 0.0f));
  if (mv0.z > mv.z)
    mv = mv0;
  float2 flow = mv.xy;
  float conf = mv.z;

  float4 orig_prev = texture(samp0, float3(uv, 0.0f));
  float4 orig_curr = texture(samp1, float3(uv, 0.0f));
  float4 snap = (alpha < 0.5f) ? orig_prev : orig_curr;

  // Lock static / slightly pulsing HUD, menu text, and UI borders with zero spatial warp
  // so a nearby fast-moving Wiimote pointer never drags or ghosts adjacent letters.
  float3 diff = abs(orig_curr.rgb - orig_prev.rgb);
  float max_diff = max(diff.r, max(diff.g, diff.b));
  if (max_diff < 0.040f) {
    ocol0 = snap;
    return;
  }

  float2 uv_prev = clamp(uv - flow * alpha, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
  float2 uv_curr = clamp(uv + flow * (1.0f - alpha), float2(0.0f, 0.0f), float2(1.0f, 1.0f));

  float4 warped_prev = texture(samp0, float3(uv_prev, 0.0f));
  float4 warped_curr = texture(samp1, float3(uv_curr, 0.0f));

  float static_err = length(orig_curr.rgb - orig_prev.rgb);
  float warp_err = length(warped_prev.rgb - warped_curr.rgb);

  // Reject warp completely if motion vector fails to match cleanly (e.g. fast Wiimote cursor
  // jumping beyond search range, or UI text adjacent to cursor) — avoids translucent ghosts.
  if (warp_err > static_err * 0.65f || warp_err > 0.11f || conf < 0.45f) {
    ocol0 = snap;
    return;
  }

  float match_q = smoothstep(0.11f, 0.035f, warp_err) * smoothstep(0.45f, 0.75f, conf);
  float4 interp = mix(warped_prev, warped_curr, alpha);
  ocol0 = (match_q > 0.5f) ? mix(snap, interp, match_q) : snap;
}
)";
  return ss.str();
}
}  // namespace

FrameInterpolator::FrameInterpolator() = default;
FrameInterpolator::~FrameInterpolator() { Shutdown(); }

bool FrameInterpolator::Initialize()
{
  if (m_initialized)
    return true;
  if (!g_gfx || g_gfx->IsHeadless())
    return false;

  if (!CompilePipelines())
  {
    WARN_LOG_FMT(VIDEO, "FrameInterpolator: Failed to compile pipelines; falling back to native 60 FPS.");
    Shutdown();
    return false;
  }

  m_initialized = true;
  return true;
}

void FrameInterpolator::Shutdown()
{
  m_initialized = false;
  m_valid_frames = 0;
  m_width = 0;
  m_height = 0;
  m_motion_width = 0;
  m_motion_height = 0;

  m_motion_pipeline.reset();
  m_synth_pipeline.reset();
  m_vertex_shader.reset();
  m_motion_pixel_shader.reset();
  m_synth_pixel_shader.reset();

  m_prev_fb.reset();
  m_prev_tex.reset();
  m_curr_fb.reset();
  m_curr_tex.reset();
  m_motion_fb.reset();
  m_motion_tex.reset();
  m_synth_fb.reset();
  m_synth_tex.reset();
}

bool FrameInterpolator::CompilePipelines()
{
  m_vertex_shader = g_gfx->CreateShaderFromSource(
      ShaderStage::Vertex, BuildVertexShaderSource(), nullptr, "FrameInterpolator VS");
  m_motion_pixel_shader = g_gfx->CreateShaderFromSource(
      ShaderStage::Pixel, BuildMotionPixelShaderSource(), nullptr, "FrameInterpolator Motion PS");
  m_synth_pixel_shader = g_gfx->CreateShaderFromSource(
      ShaderStage::Pixel, BuildSynthPixelShaderSource(), nullptr, "FrameInterpolator Synth PS");

  if (!m_vertex_shader || !m_motion_pixel_shader || !m_synth_pixel_shader)
    return false;

  AbstractPipelineConfig cfg{};
  cfg.vertex_shader = m_vertex_shader.get();
  cfg.geometry_shader = nullptr;
  cfg.rasterization_state = RenderState::GetNoCullRasterizationState(PrimitiveType::Triangles);
  cfg.depth_state = RenderState::GetNoDepthTestingDepthState();
  cfg.blending_state = RenderState::GetNoBlendingBlendState();
  cfg.usage = AbstractPipelineUsage::Utility;

  cfg.pixel_shader = m_motion_pixel_shader.get();
  cfg.framebuffer_state = RenderState::GetColorFramebufferState(AbstractTextureFormat::RGBA16F);
  m_motion_pipeline = g_gfx->CreatePipeline(cfg);

  cfg.pixel_shader = m_synth_pixel_shader.get();
  cfg.framebuffer_state = RenderState::GetColorFramebufferState(AbstractTextureFormat::RGBA8);
  m_synth_pipeline = g_gfx->CreatePipeline(cfg);

  return m_motion_pipeline && m_synth_pipeline;
}

bool FrameInterpolator::EnsureTextures(int width, int height)
{
  width = std::max(width, 1);
  height = std::max(height, 1);
  if (m_width == width && m_height == height && m_prev_tex && m_curr_tex && m_motion_tex &&
      m_synth_tex)
    return true;

  g_gfx->WaitForGPUIdle();

  const int mw = std::clamp(width / 3, 160, 480);
  const int mh = std::clamp(height / 3, 90, 270);

  const TextureConfig rgba8_cfg(static_cast<u32>(width), static_cast<u32>(height), 1, 1, 1,
                                AbstractTextureFormat::RGBA8, AbstractTextureFlag_RenderTarget,
                                AbstractTextureType::Texture_2DArray);
  const TextureConfig motion_cfg(static_cast<u32>(mw), static_cast<u32>(mh), 1, 1, 1,
                                 AbstractTextureFormat::RGBA16F, AbstractTextureFlag_RenderTarget,
                                 AbstractTextureType::Texture_2DArray);

  m_prev_tex = g_gfx->CreateTexture(rgba8_cfg, "Interp Prev XFB");
  m_curr_tex = g_gfx->CreateTexture(rgba8_cfg, "Interp Curr XFB");
  m_synth_tex = g_gfx->CreateTexture(rgba8_cfg, "Interp Synth XFB");
  m_motion_tex = g_gfx->CreateTexture(motion_cfg, "Interp Motion Vectors");

  if (!m_prev_tex || !m_curr_tex || !m_synth_tex || !m_motion_tex)
    return false;

  m_prev_fb = g_gfx->CreateFramebuffer(m_prev_tex.get(), nullptr);
  m_curr_fb = g_gfx->CreateFramebuffer(m_curr_tex.get(), nullptr);
  m_synth_fb = g_gfx->CreateFramebuffer(m_synth_tex.get(), nullptr);
  m_motion_fb = g_gfx->CreateFramebuffer(m_motion_tex.get(), nullptr);

  if (!m_prev_fb || !m_curr_fb || !m_synth_fb || !m_motion_fb)
    return false;

  m_width = width;
  m_height = height;
  m_motion_width = mw;
  m_motion_height = mh;
  m_valid_frames = 0;
  return true;
}

bool FrameInterpolator::PushRealFrame(const AbstractTexture* xfb_tex,
                                      const MathUtil::Rectangle<int>& xfb_rect)
{
  if (!m_initialized || !xfb_tex || xfb_rect.GetWidth() <= 0 || xfb_rect.GetHeight() <= 0)
    return false;

  if (!EnsureTextures(xfb_rect.GetWidth(), xfb_rect.GetHeight()))
    return false;

  std::swap(m_prev_tex, m_curr_tex);
  std::swap(m_prev_fb, m_curr_fb);

  g_gfx->ScaleTexture(m_curr_fb.get(), m_curr_tex->GetRect(), xfb_tex, xfb_rect);
  ++m_valid_frames;

  if (m_valid_frames >= 2 && m_motion_pipeline)
  {
    g_gfx->BeginUtilityDrawing();

    InterpolatorUniforms ubo{};
    ubo.params0 = {1.0f / m_motion_width, 1.0f / m_motion_height, 0.0f, 1.0f};
    ubo.params1 = {1.0f / m_motion_width, 1.0f / m_motion_height, 0.012f, 0.18f};
    g_vertex_manager->UploadUtilityUniforms(&ubo, sizeof(ubo));

    g_gfx->SetAndDiscardFramebuffer(m_motion_fb.get());
    g_gfx->SetViewportAndScissor(
        g_gfx->ConvertFramebufferRectangle(m_motion_tex->GetRect(), m_motion_fb.get()));
    g_gfx->SetPipeline(m_motion_pipeline.get());
    g_gfx->SetSamplerState(0, RenderState::GetLinearSamplerState());
    g_gfx->SetSamplerState(1, RenderState::GetLinearSamplerState());
    g_gfx->SetTexture(0, m_prev_tex.get());
    g_gfx->SetTexture(1, m_curr_tex.get());
    g_gfx->Draw(0, 3);

    g_gfx->EndUtilityDrawing();
    m_motion_tex->FinishedRendering();
  }

  return true;
}

const AbstractTexture* FrameInterpolator::SynthesizeFrame(float alpha)
{
  if (!HasPair())
    return m_curr_tex.get();

  alpha = std::clamp(alpha, 0.0f, 1.0f);
  if (alpha <= 0.005f)
    return m_prev_tex.get();
  if (alpha >= 0.995f)
    return m_curr_tex.get();
  if (!m_synth_pipeline || !m_synth_fb || !m_motion_tex)
    return m_curr_tex.get();

  InterpolatorUniforms ubo{};
  ubo.params0 = {1.0f / m_width, 1.0f / m_height, alpha, 1.0f};
  ubo.params1 = {1.0f / m_motion_width, 1.0f / m_motion_height, 0.012f, 0.18f};
  g_vertex_manager->UploadUtilityUniforms(&ubo, sizeof(ubo));

  g_gfx->SetAndDiscardFramebuffer(m_synth_fb.get());
  g_gfx->SetViewportAndScissor(
      g_gfx->ConvertFramebufferRectangle(m_synth_tex->GetRect(), m_synth_fb.get()));
  g_gfx->SetPipeline(m_synth_pipeline.get());
  g_gfx->SetSamplerState(0, RenderState::GetLinearSamplerState());
  g_gfx->SetSamplerState(1, RenderState::GetLinearSamplerState());
  g_gfx->SetSamplerState(2, RenderState::GetPointSamplerState());
  g_gfx->SetTexture(0, m_prev_tex.get());
  g_gfx->SetTexture(1, m_curr_tex.get());
  g_gfx->SetTexture(2, m_motion_tex.get());
  g_gfx->Draw(0, 3);

  g_gfx->EndUtilityDrawing();
  m_synth_tex->FinishedRendering();
  g_gfx->BeginUtilityDrawing();
  return m_synth_tex.get();
}
}  // namespace VideoCommon
