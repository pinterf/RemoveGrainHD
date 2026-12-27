#ifndef PLANAR_H
#define PLANAR_H

extern const int plane[];

class PlanarAccess
{
private:
  int(__stdcall PlanarAccess::* _GetPitch)(VideoFrame* frame, int i);
  const BYTE* (__stdcall PlanarAccess::* _GetReadPtr)(VideoFrame* frame, int i);
  BYTE* (__stdcall PlanarAccess::* _GetWritePtr)(VideoFrame* frame, int i);

  int __stdcall YUV_GetPitch(VideoFrame* frame, int i);
  int __stdcall RGB_GetPitch(VideoFrame* frame, int i);
  const BYTE* __stdcall YUV_GetReadPtr(VideoFrame* frame, int i);
  const BYTE* __stdcall RGB_GetReadPtr(VideoFrame* frame, int i);
  BYTE* __stdcall YUV_GetWritePtr(VideoFrame* frame, int i);
  BYTE* __stdcall RGB_GetWritePtr(VideoFrame* frame, int i);

public:
  int width[3];
  int height[3];
  int planes;
  bool has_alpha;
  bool has_at_least_v8; // frame property support

  inline int GetPitch(PVideoFrame& frame, int i)
  {
    return  (this->*_GetPitch)(frame.operator ->(), i);
  }

  inline const BYTE* GetReadPtr(PVideoFrame& frame, int i)
  {
    return  (this->*_GetReadPtr)(frame.operator ->(), i);
  }

  inline BYTE* GetWritePtr(PVideoFrame& frame, int i)
  {
    return  (this->*_GetWritePtr)(frame.operator ->(), i);
  }

  // copies the alpha plane, if there is any
  void CopyAlpha(PVideoFrame& dst, PVideoFrame& src);

  // new frame with the frame properties of src
  PVideoFrame NewFrame(const VideoInfo& vi, PVideoFrame& src, IScriptEnvironment* env);

  PlanarAccess(const VideoInfo& vi, IScriptEnvironment* env);
};

void BitBlt(uint8_t* dstp, int dst_pitch, const uint8_t* srcp, int src_pitch, int row_size, int height);

#endif // PLANAR_H