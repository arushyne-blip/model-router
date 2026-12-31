@echo off
rem Build with the Intel oneAPI DPC++/C++ compiler (icx-cl), NMake,
rem with the real OpenVINO GenAI engine enabled.
rem Run this from the "Intel oneAPI command prompt for Intel 64 for
rem Visual Studio" so icx-cl and nmake are on PATH, or call
rem setvars.bat first:
rem   call "C:\Program Files (x86)\Intel\oneAPI\setvars.bat"
rem
rem Usage:
rem   scripts\build-intel-openvino.bat [OpenVINO GenAI folder]
rem
rem The folder defaults to C:\ai\openvino_genai, or the
rem OPENVINO_GENAI_DIR environment variable if set. Extract the
rem OpenVINO GenAI archive so setupvars.bat sits directly in
rem that folder (no extra nested folder):
rem   C:\ai\openvino_genai\setupvars.bat
rem   C:\ai\openvino_genai\runtime\cmake\OpenVINOGenAIConfig.cmake
rem   C:\ai\openvino_genai\runtime\bin\intel64\Release\*.dll
rem
rem This script calls setupvars.bat (which puts the runtime DLLs
rem on PATH) and passes both -DMODEL_ROUTER_OPENVINO=ON and
rem -DCMAKE_PREFIX_PATH=<folder>\runtime\cmake to CMake, so
rem find_package(OpenVINOGenAI) can locate the package. A
rem separate build folder (build-intel-openvino) is used so a
rem previous stub build in build-intel is not mixed in.
rem Requires CMake 3.21+. No SYCL is used, so -fsycl is not
rem needed; this is a plain C++17 host build.
setlocal
cd /d %~dp0..
where icx-cl >nul 2>nul || (echo icx-cl not found. Open the Intel oneAPI command prompt first. & exit /b 1)
where nmake >nul 2>nul || (echo nmake not found. Open the Visual Studio / oneAPI command prompt first. & exit /b 1)
set "OV_ROOT=%~1"
if "%OV_ROOT%"=="" set "OV_ROOT=%OPENVINO_GENAI_DIR%"
if "%OV_ROOT%"=="" set "OV_ROOT=C:\ai\openvino_genai"
if not exist "%OV_ROOT%\setupvars.bat" (
  echo OpenVINO GenAI not found: "%OV_ROOT%\setupvars.bat" does not exist.
  echo Extract the OpenVINO GenAI archive so that setupvars.bat is
  echo directly inside the folder, for example:
  echo   C:\ai\openvino_genai\setupvars.bat
  echo If it is somewhere else, pass that folder as the argument:
  echo   scripts\build-intel-openvino.bat D:\path\to\openvino_genai
  exit /b 1
)
if not exist "%OV_ROOT%\runtime\cmake\OpenVINOGenAIConfig.cmake" (
  echo OpenVINOGenAIConfig.cmake not found under "%OV_ROOT%\runtime\cmake".
  echo This looks like the wrong package or an extra nested folder.
  echo Use the OpenVINO GenAI archive, extracted so setupvars.bat
  echo and the runtime folder sit directly in "%OV_ROOT%".
  exit /b 1
)
call "%OV_ROOT%\setupvars.bat" || exit /b 1
cmake -S . -B build-intel-openvino -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icx-cl -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH="%OV_ROOT%\runtime\cmake" -DOpenVINOGenAI_DIR="%OV_ROOT%\runtime\cmake" || exit /b 1
cmake --build build-intel-openvino || exit /b 1
ctest --test-dir build-intel-openvino --output-on-failure || exit /b 1
echo OK: build-intel-openvino\model-router.exe
echo OK: build-intel-openvino\openvino-backend.exe
echo Copy both .exe files to C:\ai to run them there.
echo At run time the OpenVINO DLLs must be findable: call
echo   "%OV_ROOT%\setupvars.bat"
echo in the same command prompt before starting model-router.exe,
echo or add "%OV_ROOT%\runtime\bin\intel64\Release" to PATH.
endlocal
