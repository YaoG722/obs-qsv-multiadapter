# OBS raw video delivery diagnostic

This module is for isolated OBS 33.0.3 Portable experiments. It registers one
main-canvas native-format raw video callback when QSV_MA_RAW_PROBE=raw, and
does not register it when the value is capture. The callback only validates
NV12 planes, stride, and increasing timestamps. It does not retain frame memory,
copy pixels, encode, or log per frame.

## Build

Use the repository's pinned OBS 33.0.3 references and isolated x64 Release
dependencies from the [build guide](../../docs/guides/build-and-test.md). Use an x64 Visual Studio Developer Command Prompt. Keep the output and Portable OBS under _sandbox/.

    mkdir _sandbox\raw-pair
    git -C _refs\obs-studio show HEAD:frontend/api/obs-frontend-api.h > _sandbox\raw-pair\obs-frontend-api.h
    lib /nologo /machine:x64 /def:experiments\raw-delivery\frontend.def /out:_sandbox\raw-pair\frontend.lib
    cl /nologo /std:c++17 /EHsc /utf-8 /O2 /LD /I_refs\obs-studio\libobs /I_sandbox\raw-pair /I_sandbox\build-release\generated experiments\raw-delivery\raw-delivery.cpp /Fo:_sandbox\raw-pair\raw-delivery.obj _sandbox\imports\obs.lib _sandbox\raw-pair\frontend.lib /link /IMPLIB:_sandbox\raw-pair\raw-delivery-import.lib /OUT:_sandbox\raw-pair\raw-delivery.dll

Deploy the resulting DLL only to an isolated Portable OBS plugin directory.
Launch the two conditions in separate OBS processes with the same capture scene
and environment except QSV_MA_RAW_PROBE=capture versus raw. Verify the
logged module path and SHA-256 for each process. Keep recording, replay buffer,
streaming, and virtual camera disabled. The probe refuses a mismatched main
canvas format or another active video output.

A useful workload must confirm the capture source is active and showing, the
target game's capture hook succeeds, the raw callback receives frames, and the
OBS process exits normally so its profiler report is saved. Compare game
workload metrics separately from OBS render and raw-delivery counters.
