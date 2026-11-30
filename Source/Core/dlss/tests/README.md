# DLSS object cleanup test

This CPU-only fixture compiles the production `DLSSInstanceData` destructor and
`DLSS::Deinit` bodies with small COM and NGX stand-ins. The Node extractor writes
the generated include into `tmp/dlss-cleanup-tests`; it does not modify production
source. The real SDK is not linked or loaded.

It checks release-build cleanup calls, non-null resource ownership, deduplication,
null/repeated Deinit, device/context lifetime, cleanup error returns, and another
local consumer on the same mock device. It does not establish real SDK Init
reference-counting, shared-device ownership across modules, or driver behavior.

Device-wide `Shutdown1` remains debug-only as before. The release fixture requires
zero shutdown calls; the debug fixture checks that the borrowed device remains
alive through the existing shutdown call. No shared shutdown policy is added.

From an x64 MSVC developer command prompt at the repository root:

```bat
set "TEMP=%CD%\tmp\dlss-cleanup-tests"
if not exist "%TEMP%" mkdir "%TEMP%"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "http_proxy="
set "https_proxy="
set "HTTP_PROXY="
set "HTTPS_PROXY="
node Source\Core\dlss\tests\prepare_cleanup_test.cjs
cl /nologo /std:c++20 /EHsc /W4 /Z7 /MD /DNDEBUG /I"%TEMP%" /Fo"%TEMP%\cleanup-release.obj" /Fe"%TEMP%\cleanup-release.exe" Source\Core\dlss\tests\cleanup.cpp
"%TEMP%\cleanup-release.exe"
cl /nologo /std:c++20 /EHsc /W4 /Z7 /MD /I"%TEMP%" /Fo"%TEMP%\cleanup-debug.obj" /Fe"%TEMP%\cleanup-debug.exe" Source\Core\dlss\tests\cleanup.cpp
"%TEMP%\cleanup-debug.exe"
```

Expected release result: `PASS cleanup_checks=40 feature_calls=3 parameter_calls=6 shutdown_calls=0 GPU_calls=0`.

Expected debug result: `PASS cleanup_checks=16 feature_calls=1 parameter_calls=2 shutdown_calls=1 GPU_calls=0`.
