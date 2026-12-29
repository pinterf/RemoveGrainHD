# Test on GitHub's macOS and Windows ARM64 machines

The macOS and Windows ARM64 plugins are cross-compiled on x64 Windows and cannot run there. Before a release they
are run once on real machines: GitHub Actions, in a throwaway branch `ci-test` of `pinterf/RemoveGrainHD`. The same
approach as in AVSMeter (`tests/macos`) and AviSynth+ (`helper/macos_pkg_test`).

The branch has one commit without a common history with `main`. GitHub runs the workflow which is on the pushed
branch, so `main` is not touched.

1. Build the release: `build_release.bat`
2. Make the branch (Git Bash): `sh tests/ci/make_test_branch.sh build/release/0.8`. It creates a separate repository in
   the temporary folder and prints the commands of the next steps.
3. Push it. The token needs the `workflow` scope (`gh auth refresh -h github.com -s workflow`).
4. Look at the Actions tab, or `gh run list -R pinterf/RemoveGrainHD -b ci-test`, `gh run view --log`.
5. Remove the branch and the folder.

The wait for a macOS machine can be long, and on busy weekdays the jobs may get none at all: push at a quiet time. A job cancelled after 15 minutes without any step
had no machine, it is not a failed test: `gh run rerun <run id>`.

AviSynth+ on Apple silicon: the test packages r5164 to r5193, cross-built on Windows, abort at any script error. They were
linked by lld without `-Wl,-dead_strip`, which leaves empty unwind entries in the core (see `CMakeLists.txt`). Official
releases and native builds are not affected. `plugin_test` fails there at the error messages, after the filters. The cross
build has the option since AviSynth+ a7687ac1 (r5194): until there is a newer package, `ci-test.yml` builds AviSynth+ from its
source (`AVS_SOURCE`), natively, for the tests on Apple silicon.

## What is checked

`macos-15` (Apple silicon), `macos-15-intel`, and `macos-15` again with the x86_64 code under Rosetta 2:

* the dylib of the release: architectures, signature, imports, minimum macOS version
* a native build of the source with Apple clang
* `tests/core_test.cpp`: the filter cores against a simple reference, SIMD against C
* `tests/plugin_test.cpp`: the release dylib and the native one in AviSynth+ (the universal package of the release given
  in `ci-test.yml`): all filters with random formats and parameters, `opt`, `Prefetch`, error messages
* `tests/vs_test.cpp`: the release dylib in VapourSynth (Python package) and AviSynth+, the output must be the same, 16 bit
  float included (not under Rosetta)
* `tests/wheel_test.py`: the Python wheel, installed with pip together with VapourSynth

`windows-11-arm`: `core_test` and `plugin_test` with the DLL of the release. There is no VapourSynth for it.

The output must be the same on every platform: the hashes are compared to `expected_core.txt` and
`expected_plugin.txt`, which come from x64 Windows. When the output of a filter or a test program changes, update them:

    core_test | grep hash
    plugin_test RemoveGrainHD.dll 500 | grep hash
