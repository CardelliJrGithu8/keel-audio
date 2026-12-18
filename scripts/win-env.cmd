@echo off
rem Runs a command inside the Visual Studio 2022 x64 developer environment with the bundled
rem CMake and Ninja (and LLVM, when installed under %ProgramFiles%\LLVM) on PATH.
rem Usage: scripts\win-env.cmd cmake --preset win-msvc
rem Set KEEL_VSDIR to the Visual Studio installation directory to override the search below.
setlocal
set "VSDIR=%KEEL_VSDIR%"
if not defined VSDIR (
  for %%d in ("%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools" "%ProgramFiles%\Microsoft Visual Studio\2022\Community" "%ProgramFiles%\Microsoft Visual Studio\2022\Professional" "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise" "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Community" "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Professional" "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Enterprise") do (
    if not defined VSDIR if exist "%%~d\VC\Auxiliary\Build\vcvars64.bat" set "VSDIR=%%~d"
  )
)
if not defined VSDIR (
  echo win-env: Visual Studio 2022 with the C++ x64 toolset not found; set KEEL_VSDIR
  exit /b 1
)
rem vcvars64 prints spurious stderr noise under Git Bash (it calls vswhere.exe by bare name while
rem NoDefaultCurrentDirectoryInExePath is set); silence it and verify the result explicitly.
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 <nul
if not defined VCToolsInstallDir (
  echo win-env: vcvars64.bat did not initialise the MSVC toolset
  exit /b 1
)
set "PATH=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
if exist "%ProgramFiles%\LLVM\bin\clang-cl.exe" set "PATH=%ProgramFiles%\LLVM\bin;%PATH%"
%*
exit /b %ERRORLEVEL%
