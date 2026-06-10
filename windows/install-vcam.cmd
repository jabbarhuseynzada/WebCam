@echo off
rem One-time registration of the PhoneCam virtual camera media source.
rem Must run as administrator (the Frame Server service loads the DLL system-wide).
cd /d "%~dp0"
regsvr32 /s "bin\Release\PhoneCamSource.dll"
if %errorlevel%==0 (
    echo PhoneCam virtual camera registered successfully.
) else (
    echo Registration FAILED - run this script as administrator.
)
pause
