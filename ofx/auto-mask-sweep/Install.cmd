@echo off
setlocal
cd /d "%~dp0"
set "name=AutoMaskSweep2.ofx.bundle"
if not exist "%name%\Contents\Win64\AutoMaskSweep2.ofx" (
    echo Extract the entire ZIP before running Install.cmd.
    goto failed
)
set "common=%CommonProgramW6432%"
if not defined common set "common=%CommonProgramFiles%"
robocopy "%name%" "%common%\OFX\Plugins\%name%" /E /R:1 /W:1 /NFL /NDL /NJH /NJS
if errorlevel 8 (
    echo Close Resolve and run Install.cmd as administrator.
    goto failed
)
echo Installed Auto Mask Sweep. Restart Resolve to load the effect.
pause
exit /b 0
:failed
pause
exit /b 1
