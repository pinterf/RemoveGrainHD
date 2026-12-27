#include "avisynth.h"
#include "planar.h"
#include <cstring>

#if 1
void  debug_printf(const char* format, ...);
#endif

const int   plane[3] = { PLANAR_Y, PLANAR_U, PLANAR_V };
const int   planeRGB[3] = { PLANAR_G, PLANAR_B, PLANAR_R };

int __stdcall PlanarAccess::YUV_GetPitch(VideoFrame* frame, int i)
{
  return  frame->GetPitch(plane[i]);
}

int __stdcall PlanarAccess::RGB_GetPitch(VideoFrame* frame, int i)
{
  return  frame->GetPitch(planeRGB[i]);
}

const BYTE* __stdcall PlanarAccess::YUV_GetReadPtr(VideoFrame* frame, int i)
{
  return  frame->GetReadPtr(plane[i]);
}

const BYTE* __stdcall PlanarAccess::RGB_GetReadPtr(VideoFrame* frame, int i)
{
  return  frame->GetReadPtr(planeRGB[i]);
}

BYTE* __stdcall PlanarAccess::YUV_GetWritePtr(VideoFrame* frame, int i)
{
  return  frame->GetWritePtr(plane[i]);
}

BYTE* __stdcall PlanarAccess::RGB_GetWritePtr(VideoFrame* frame, int i)
{
  return  frame->GetWritePtr(planeRGB[i]);
}

PlanarAccess::PlanarAccess(const VideoInfo& vi, IScriptEnvironment* env)
{
  has_at_least_v8 = true;
  try { env->CheckVersion(8); }
  catch (const AvisynthError&) { has_at_least_v8 = false; }

  // Packed formats (YUY2, RGB24, RGB32...) are rejected by the filters
  width[0] = vi.width;
  height[0] = vi.height;

  // Y or YA (IsY is false for YA)
  const bool grey = vi.IsPlanar() && vi.NumComponents() <= 2;

  if (vi.IsRGB())
  {
    width[2] = width[1] = width[0];
    height[2] = height[1] = height[0];
    _GetPitch = &PlanarAccess::RGB_GetPitch;
    _GetReadPtr = &PlanarAccess::RGB_GetReadPtr;
    _GetWritePtr = &PlanarAccess::RGB_GetWritePtr;
  }
  else
  {
    const bool has_chroma = vi.IsPlanar() && !grey;
    width[2] = width[1] = has_chroma ? vi.width >> vi.GetPlaneWidthSubsampling(PLANAR_U) : 0;
    height[2] = height[1] = has_chroma ? vi.height >> vi.GetPlaneHeightSubsampling(PLANAR_U) : 0;
    _GetPitch = &PlanarAccess::YUV_GetPitch;
    _GetReadPtr = &PlanarAccess::YUV_GetReadPtr;
    _GetWritePtr = &PlanarAccess::YUV_GetWritePtr;
  }

  // number of planes -1
  planes = grey ? 0 : 2;

  has_alpha = vi.IsPlanar() && (vi.IsYUVA() || vi.IsPlanarRGBA() || vi.NumComponents() == 2); // 2: YA
}

PVideoFrame PlanarAccess::NewFrame(const VideoInfo& vi, PVideoFrame& src, IScriptEnvironment* env)
{
  return has_at_least_v8 ? env->NewVideoFrameP(vi, &src) : env->NewVideoFrame(vi);
}

void PlanarAccess::CopyAlpha(PVideoFrame& dst, PVideoFrame& src)
{
  if (has_alpha)
    BitBlt(dst->GetWritePtr(PLANAR_A), dst->GetPitch(PLANAR_A), src->GetReadPtr(PLANAR_A), src->GetPitch(PLANAR_A), src->GetRowSize(PLANAR_A), src->GetHeight(PLANAR_A));
}

void BitBlt(uint8_t* dstp, int dst_pitch, const uint8_t* srcp, int src_pitch, int row_size, int height)
{
  if (!height || !row_size) return;
  if (dst_pitch == src_pitch && src_pitch == row_size)
    memcpy(dstp, srcp, (size_t)row_size * height);
  else
  {
    for (int y = height; y > 0; --y)
    {
      memcpy(dstp, srcp, row_size);
      dstp += dst_pitch;
      srcp += src_pitch;
    }
  }
}
