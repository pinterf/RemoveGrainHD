# Test of an installed wheel (scripts/make_wheels.py): VapourSynth has to find the plugin by itself, all filters have to run.
#
#   python -m venv t
#   t/bin/python -m pip install <wheel>        (Windows: t\\Scripts\\python)
#   t/bin/python tests/wheel_test.py
#
# The exit code has to be 0: a plugin can also crash when VapourSynth unloads it, after the last line of the output.
# vs_test and plugin_test do not see that, they leave with _Exit. The output of the filters is their business.
import sys

import vapoursynth as vs

core = vs.core
plugin = core.removegrainhd
print("Python %d.%d, VapourSynth R%d," % (*sys.version_info[:2], vs.__version__[0]), plugin.plugin_path)

for fmt in (vs.YUV420P8, vs.YUV444P16, vs.RGBS, vs.GRAYH):
    clip = core.std.BlankClip(format=fmt, width=640, height=480, length=5)
    calls = 0
    for function in plugin.functions():
        second = {"clip2": clip} if "clip2:vnode;" in function.signature else {}
        getattr(plugin, function.name)(clip, **second).get_frame(2)
        calls += 1
    assert calls == 7, "%d filters instead of 7" % calls
print("OK")
