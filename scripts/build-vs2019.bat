@echo off
rem Build with Visual Studio 2019 (MSVC v142), x64, Release.
rem Requires: VS2019 with "Desktop development with C++" and CMake
rem (the CMake bundled with VS2019 is enough for the MSVC build).
setlocal
cd /d %~dp0..
rem Extra arguments are passed to CMake configure, e.g.
rem   scripts\build-vs2019.bat -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake
rem For OpenVINO, the dedicated *-openvino.bat is easier.
cmake -S . -B build-vs2019 -G "Visual Studio 16 2019" -A x64 -T v142 %* || exit /b 1
cmake --build build-vs2019 --config Release || exit /b 1
ctest --test-dir build-vs2019 -C Release --output-on-failure || exit /b 1
echo OK: build-vs2019\Release\model-router.exe
endlocal
