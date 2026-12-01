// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <memory>

#include "Common/MathUtil.h"

class AbstractFramebuffer;
class AbstractPipeline;
class AbstractShader;
class AbstractTexture;

namespace VideoCommon
{
class FrameInterpolator final
{
public:
  FrameInterpolator();
  ~FrameInterpolator();

  FrameInterpolator(const FrameInterpolator&) = delete;
  FrameInterpolator& operator=(const FrameInterpolator&) = delete;

  bool Initialize();
  void Shutdown();

  // Captures a genuine 59.94 Hz XFB frame and updates quarter-res motion vectors.
  bool PushRealFrame(const AbstractTexture* xfb_tex, const MathUtil::Rectangle<int>& xfb_rect);

  // Synthesizes a motion-compensated intermediate frame at alpha in [0, 1].
  // Must be called inside utility drawing before BindBackbuffer().
  const AbstractTexture* SynthesizeFrame(float alpha);

  bool HasPair() const { return m_valid_frames >= 2 && m_prev_tex && m_curr_tex; }
  bool IsInitialized() const { return m_initialized; }

  const AbstractTexture* GetPrevTexture() const { return m_prev_tex.get(); }
  const AbstractTexture* GetCurrTexture() const { return m_curr_tex.get(); }

private:
  bool CompilePipelines();
  bool EnsureTextures(int width, int height);

  bool m_initialized = false;
  int m_width = 0;
  int m_height = 0;
  int m_motion_width = 0;
  int m_motion_height = 0;
  std::uint64_t m_valid_frames = 0;

  std::unique_ptr<AbstractTexture> m_prev_tex;
  std::unique_ptr<AbstractFramebuffer> m_prev_fb;
  std::unique_ptr<AbstractTexture> m_curr_tex;
  std::unique_ptr<AbstractFramebuffer> m_curr_fb;
  std::unique_ptr<AbstractTexture> m_motion_tex;
  std::unique_ptr<AbstractFramebuffer> m_motion_fb;
  std::unique_ptr<AbstractTexture> m_synth_tex;
  std::unique_ptr<AbstractFramebuffer> m_synth_fb;

  std::unique_ptr<AbstractShader> m_vertex_shader;
  std::unique_ptr<AbstractShader> m_motion_pixel_shader;
  std::unique_ptr<AbstractShader> m_synth_pixel_shader;
  std::unique_ptr<AbstractPipeline> m_motion_pipeline;
  std::unique_ptr<AbstractPipeline> m_synth_pipeline;
};
}  // namespace VideoCommon
