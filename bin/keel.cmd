@echo off
rem The Keel command line (docs/TOOLING.md): runs tools\keel\keel.py with the Python on PATH (or the py launcher).
setlocal
set "KEEL_PY=python"
where python >nul 2>nul || set "KEEL_PY=py -3"
%KEEL_PY% "%~dp0..\tools\keel\keel.py" %*
endlocal & exit /b %ERRORLEVEL%
