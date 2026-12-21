@echo off
setlocal
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
rem Visual Studio's own CMake is tried first: it is known to work with its Ninja.
set CMAKE=cmake.exe
set BUNDLED=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
if exist "%BUNDLED%" set CMAKE=%BUNDLED%
rem A cache made by a Visual Studio that has since been removed cannot be used again.
set FRESH=
if exist build\CMakeCache.txt (
  for /f "tokens=1,* delims==" %%a in ('findstr /b "CMAKE_CXX_COMPILER:" build\CMakeCache.txt') do if not exist "%%b" set FRESH=--fresh
)
"%CMAKE%" %FRESH% -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release %* || exit /b 1
"%CMAKE%" --build build || exit /b 1
"%CMAKE:cmake.exe=ctest.exe%" --test-dir build --output-on-failure -j 6
