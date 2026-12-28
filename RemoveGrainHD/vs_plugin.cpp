// RemoveGrainHD: VapourSynth front end (API 4). The filters are in rghd_filter.cpp.
//
// By Rainer Wittmann <gorw@gmx.de>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// To get a copy of the GNU General Public License write to the Free Software
// Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA, or visit
// http://www.gnu.org/copyleft/gpl.html .

// VS_USE_API_41 and higher are not defined: the plugin asks for API 4.0, which every VapourSynth from R55 on has.
// VapourSynth rejects a plugin with a higher minor version than its own.
#include "vapoursynth/VapourSynth4.h"
#include "rghd_cpu.h"
#include "rghd_filter.h"

#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int PLUGIN_VERSION = VS_MAKE_VERSION(0, 9);

struct FreeNode {
  const VSAPI* vsapi;
  void operator()(VSNode* node) const { vsapi->freeNode(node); }
};
struct FreeFrame {
  const VSAPI* vsapi;
  void operator()(const VSFrame* frame) const { vsapi->freeFrame(frame); }
};
using NodePtr = std::unique_ptr<VSNode, FreeNode>;
using FramePtr = std::unique_ptr<const VSFrame, FreeFrame>;

struct Instance {
  std::unique_ptr<rghd::Filter> filter;
  std::vector<NodePtr> nodes; // the sources
};

// VapourSynth has R, G, B, the filters G, B, R
int vs_plane(const rghd::ClipInfo& info, int plane) { return info.is_rgb ? (plane + 1) % 3 : plane; }

rghd::ClipInfo clip_info(const VSVideoInfo* vi) {
  const VSVideoFormat& format = vi->format;
  rghd::ClipInfo info{};
  info.width = vi->width;
  info.height = vi->height;
  info.num_frames = vi->numFrames;
  info.is_planar = true;
  info.plane_count = format.numPlanes;
  info.bits = format.bitsPerSample;
  info.is_float = format.sampleType == stFloat;
  info.is_rgb = format.colorFamily == cfRGB;
  info.subsampling_w = format.subSamplingW;
  info.subsampling_h = format.subSamplingH;
  return info;
}

const VSFrame* process_frame(const Instance& instance, int n, VSFrameContext* context, VSCore* core, const VSAPI* vsapi) {
  const rghd::Filter& filter = *instance.filter;
  const rghd::FrameRequests requests = filter.requests(n);

  std::vector<FramePtr> frames; // the owners
  const VSFrame* src[rghd::SLOT_COUNT] = {};
  for (const rghd::FrameRequest& request : requests) {
    frames.emplace_back(vsapi->getFrameFilter(request.n, instance.nodes[request.clip].get(), context), FreeFrame{ vsapi });
    src[request.slot] = frames.back().get();
  }
  if (requests.unchanged)
    return frames.front().release();

  // Copied planes: newVideoFrame2 only refers to the plane of the source, nothing is copied.
  // Planes without a source are not initialized.
  const rghd::ClipInfo& info = filter.output();
  const VSFrame* plane_src[3] = {};
  const int plane_numbers[3] = { 0, 1, 2 };
  for (int i = 0; i < info.plane_count; ++i)
    if (filter.action(i) == rghd::PlaneAction::Copy)
      plane_src[vs_plane(info, i)] = src[filter.copy_slot(i)];

  const VSFrame* const base = src[filter.base_slot()];
  VSFrame* const dst = vsapi->newVideoFrame2(vsapi->getVideoFrameFormat(base), info.width, info.height, plane_src, plane_numbers, base, core);
  const FramePtr dst_owner(dst, FreeFrame{ vsapi }); // if there is an exception

  for (int i = 0; i < info.plane_count; ++i) {
    if (filter.action(i) != rghd::PlaneAction::Process)
      continue;
    const int plane = vs_plane(info, i);
    rghd::SourcePlanes planes{};
    for (const rghd::FrameRequest& request : requests)
      planes[request.slot] = { vsapi->getReadPtr(src[request.slot], plane), vsapi->getStride(src[request.slot], plane) };
    filter.process(i, { vsapi->getWritePtr(dst, plane), vsapi->getStride(dst, plane) }, planes,
      vsapi->getFrameWidth(dst, plane), vsapi->getFrameHeight(dst, plane));
  }
  return vsapi->addFrameRef(dst);
}

// ------------------------------------------------------------
// Called by VapourSynth: no exception may leave these functions
// ------------------------------------------------------------

const VSFrame* VS_CC get_frame(int n, int activation, void* data, void**, VSFrameContext* context, VSCore* core, const VSAPI* vsapi) {
  const Instance& instance = *static_cast<const Instance*>(data);
  if (activation == arInitial) {
    for (const rghd::FrameRequest& request : instance.filter->requests(n))
      vsapi->requestFrameFilter(request.n, instance.nodes[request.clip].get(), context);
  }
  else if (activation == arAllFramesReady) {
    try {
      return process_frame(instance, n, context, core, vsapi);
    }
    catch (const std::exception& e) {
      vsapi->setFilterError((std::string("RemoveGrainHD: ") + e.what()).c_str(), context);
    }
  }
  return nullptr;
}

void VS_CC free_filter(void* data, VSCore*, const VSAPI*) {
  delete static_cast<Instance*>(data);
}

// user_data: the FilterDefinition
void VS_CC create_filter(const VSMap* in, VSMap* out, void* user_data, VSCore* core, const VSAPI* vsapi) {
  const rghd::FilterDefinition& definition = *static_cast<const rghd::FilterDefinition*>(user_data);
  try {
    auto instance = std::make_unique<Instance>();
    rghd::Arguments arguments;
    arguments.cpu = rghd::detect_cpu();
    for (const rghd::Parameter& parameter : rghd::parse_parameters(definition)) {
      const char* const name = parameter.name.c_str();
      if (vsapi->mapNumElements(in, name) <= 0) // not given
        continue;
      if (parameter.type != 'c') {
        arguments.values.emplace_back(parameter.name, vsapi->mapGetIntSaturated(in, name, 0, nullptr));
        continue;
      }
      instance->nodes.emplace_back(vsapi->mapGetNode(in, name, 0, nullptr), FreeNode{ vsapi });
      const VSVideoInfo* const vi = vsapi->getVideoInfo(instance->nodes.back().get());
      if (vi->format.colorFamily == cfUndefined || vi->width == 0 || vi->height == 0)
        throw std::runtime_error(std::string(definition.name) + ": clips must have a constant format and size");
      arguments.clips.push_back(clip_info(vi));
    }
    instance->filter = definition.create(arguments);

    const rghd::Filter& filter = *instance->filter;
    VSVideoInfo vi = *vsapi->getVideoInfo(instance->nodes[0].get());
    vi.numFrames = filter.output().num_frames;

    std::vector<VSFilterDependency> dependencies;
    for (const NodePtr& node : instance->nodes) // the temporal filters need the neighbours of the first clip only
      dependencies.push_back({ node.get(), filter.is_temporal() && dependencies.empty() ? rpGeneral : rpStrictSpatial });
    vsapi->createVideoFilter(out, definition.name, &vi, get_frame, free_filter, fmParallel,
      dependencies.data(), (int)dependencies.size(), instance.get(), core);
    instance.release(); // belongs to the node, free_filter deletes it
  }
  catch (const std::exception& e) {
    vsapi->mapSetError(out, e.what());
  }
}

// clip:vnode;radius:int:opt;...
std::string vs_parameters(const rghd::FilterDefinition& definition) {
  std::string text;
  for (const rghd::Parameter& parameter : rghd::parse_parameters(definition))
    if (parameter.name != "planar") // only for old AviSynth scripts
      text += parameter.name + (parameter.type == 'c' ? ":vnode" : ":int") + (parameter.optional ? ":opt;" : ";");
  return text;
}

} // namespace

VS_EXTERNAL_API(void) VapourSynthPluginInit2(VSPlugin* plugin, const VSPLUGINAPI* vspapi) {
  vspapi->configPlugin("info.avisynth.removegrainhd", "removegrainhd", "RemoveGrainHD: denoisers for boxes of any size",
    PLUGIN_VERSION, VAPOURSYNTH_API_VERSION, 0, plugin);
  for (const rghd::FilterDefinition& definition : rghd::filter_definitions)
    vspapi->registerFunction(definition.name, vs_parameters(definition).c_str(), "clip:vnode;", create_filter,
      const_cast<rghd::FilterDefinition*>(&definition), plugin);
}
