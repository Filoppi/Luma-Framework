# DLSS panel status test

This CPU-only test uses the production `dlss_status.h` and extracts the production
saved-request reader from `main.cpp`. It checks fresh and saved Auto/DLSS requests
after Core clears its live selection, explicit None/other methods, runtime choices,
startup availability, no draw attempt, failed draw, recent success and stale results.
A resolve hook is not evidence of a DLSS call. No graphics device or NGX library is loaded.

From an x64 MSVC developer command prompt at the repository root:

```bat
set "TEMP=%CD%\tmp\dlss-status-tests"
if not exist "%TEMP%" mkdir "%TEMP%"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "http_proxy="
set "https_proxy="
set "HTTP_PROXY="
set "HTTPS_PROXY="
node "Source\Games\Mafia Definitive Edition\tests\prepare_status_test.cjs"
cl /nologo /std:c++20 /EHsc /W4 /Z7 /MD /DNDEBUG /I"%TEMP%" /Fo"%TEMP%\status.obj" /Fe"%TEMP%\status.exe" "Source\Games\Mafia Definitive Edition\tests\dlss_status.cpp"
"%TEMP%\status.exe"
```

Expected: `PASS status_checks=25 GPU_calls=0`.
