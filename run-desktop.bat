@echo off
setlocal
echo ===================================================
echo   LTM FLIGHT DESKTOP (GTK4 + C + GStreamer)
echo ===================================================

REM Tim MSYS2 UCRT64 de nap DLL GTK4 va GStreamer
if exist "C:\msys64\ucrt64\bin\libgtk-4-1.dll" (
    set "PATH=C:\msys64\ucrt64\bin;%PATH%"
) else if exist "E:\msys2\ucrt64\bin\libgtk-4-1.dll" (
    set "PATH=E:\msys2\ucrt64\bin;%PATH%"
) else (
    echo [LOI] Khong tim thay MSYS2 UCRT64. Hay cai MSYS2 hoac them ucrt64\bin vao PATH.
    pause
    exit /b 1
)

REM Video nen cua trang chu nam trong app\assets
set "LTM_VIDEO=%~dp0app\assets\video.mp4"

cd /d "%~dp0app\build"
if not exist "ltm-flight.exe" (
    echo [LOI] Khong tim thay app\build\ltm-flight.exe. Hay build truoc:
    echo        cd app ^&^& meson setup build ^&^& meson compile -C build
    pause
    exit /b 1
)

echo Dang mo ung dung Desktop (LTM Flight)...
start "" "%~dp0app\build\ltm-flight.exe"
endlocal
