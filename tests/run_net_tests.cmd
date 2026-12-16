@echo off
setlocal
pushd "%~dp0..\build" || exit /b 1
set "wolf=wolfssl\x64\Release"
if not exist "%wolf%\wolfssl.lib" (
  echo Run scripts\build-wolfssl.ps1 -Platform x64 first.
  popd
  exit /b 1
)
cl /nologo /MP /std:c++17 /EHsc /MT /O2 /DSNES9XPP_HAVE_WOLFSSL /I.. /I"%wolf%\include" /I..\third_party\wolfssl ..\net\*.cpp ..\tests\net_test.cpp "%wolf%\wolfssl.lib" ws2_32.lib crypt32.lib advapi32.lib /Fe:net_test.exe
if errorlevel 1 (
  popd
  exit /b 1
)
net_test.exe %*
set "result=%errorlevel%"
popd
exit /b %result%
