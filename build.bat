@echo off
rem Double-click to build the mod. The first run downloads the SWML SDK, so it needs internet.
cd /d "%~dp0"
where cmake >nul 2>nul || (echo CMake wasn't found. Install it, then restart your PC. & pause & exit /b 1)
where git >nul 2>nul || (echo Git wasn't found. Install it, then restart your PC. & pause & exit /b 1)
cmake -B build -G "Visual Studio 17 2022" -A x64 || (echo. & echo SETUP FAILED. See the text above. & pause & exit /b 1)
cmake --build build --config Release || (echo. & echo BUILD FAILED. See the text above. & pause & exit /b 1)
echo.
echo DONE. In the SWML window click "Add Mods..." and pick this file:
echo   %~dp0build\mod\underwater_revamp.zip
pause
