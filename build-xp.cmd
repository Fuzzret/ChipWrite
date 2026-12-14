@echo off
rem 32-bit Windows XP build. Needs a 32-bit MinGW-w64 (msvcrt) and CMake.
rem Usage: build-xp.cmd [path to the mingw32 folder]
setlocal
set MINGW=%~1
if "%MINGW%"=="" set MINGW=%~dp0..\tools\mingw32
set PATH=%MINGW%\bin;%PATH%
cd /d "%~dp0"
cmake -S . -B build-xp -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DCHIPWRITE_XP=ON -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ || exit /b 1
cmake --build build-xp --parallel 8 || exit /b 1
ctest --test-dir build-xp --output-on-failure
