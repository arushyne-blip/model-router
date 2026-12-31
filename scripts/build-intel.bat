@echo off
rem Build with the Intel oneAPI DPC++/C++ compiler (icx-cl), NMake.
rem Run this from the "Intel oneAPI command prompt for Intel 64 for
rem Visual Studio" so icx-cl and nmake are on PATH, or call setvars.bat first:
rem   call "C:\Program Files (x86)\Intel\oneAPI\setvars.bat"
rem Requires CMake 3.21+. No SYCL is used, so -fsycl is not needed;
rem this is a plain C++17 host build.
setlocal
cd /d %~dp0..
where icx-cl >nul 2>nul || (echo icx-cl not found. Open the Intel oneAPI command prompt first. & exit /b 1)
where nmake >nul 2>nul || (echo nmake not found. Open the Visual Studio / oneAPI command prompt first. & exit /b 1)
rem Extra arguments are passed to CMake configure, e.g.
rem   scripts\build-intel.bat -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake
rem For OpenVINO, the dedicated *-openvino.bat is easier.
cmake -S . -B build-intel -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icx-cl %* || exit /b 1
cmake --build build-intel || exit /b 1
ctest --test-dir build-intel --output-on-failure || exit /b 1
echo OK: build-intel\model-router.exe
endlocal
