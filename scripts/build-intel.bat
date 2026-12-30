@echo off
rem Build with the Intel oneAPI DPC++/C++ compiler (icx-cl), Ninja.
rem Run this from the "Intel oneAPI command prompt for Intel 64 for
rem Visual Studio" so icx-cl is on PATH, or call setvars.bat first:
rem   call "C:\Program Files (x86)\Intel\oneAPI\setvars.bat"
rem Requires CMake 3.21+ and Ninja on PATH. No SYCL is used, so
rem -fsycl is not needed; this is a plain C++17 host build.
setlocal
cd /d %~dp0..
where icx-cl >nul 2>nul || (echo icx-cl not found. Open the Intel oneAPI command prompt first. & exit /b 1)
where ninja >nul 2>nul || (echo ninja not found on PATH. & exit /b 1)
cmake -S . -B build-intel -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icx-cl || exit /b 1
cmake --build build-intel || exit /b 1
ctest --test-dir build-intel --output-on-failure || exit /b 1
echo OK: build-intel\model-router.exe
endlocal
