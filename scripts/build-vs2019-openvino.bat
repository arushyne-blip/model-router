@echo off
rem Build with Visual Studio 2019 (MSVC v142), x64, Release,
rem with the real OpenVINO GenAI engine enabled.
rem
rem Usage:
rem   scripts\build-vs2019-openvino.bat [OpenVINO GenAI folder]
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
rem separate build folder (build-vs2019-openvino) is used so a
rem previous stub build in build-vs2019 is not mixed in.
setlocal
cd /d %~dp0..
set "OV_ROOT=%~1"
if "%OV_ROOT%"=="" set "OV_ROOT=%OPENVINO_GENAI_DIR%"
if "%OV_ROOT%"=="" set "OV_ROOT=C:\ai\openvino_genai"
if not exist "%OV_ROOT%\setupvars.bat" (
  echo OpenVINO GenAI not found: "%OV_ROOT%\setupvars.bat" does not exist.
  echo Extract the OpenVINO GenAI archive so that setupvars.bat is
  echo directly inside the folder, for example:
  echo   C:\ai\openvino_genai\setupvars.bat
  echo If it is somewhere else, pass that folder as the argument:
  echo   scripts\build-vs2019-openvino.bat D:\path\to\openvino_genai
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
cmake -S . -B build-vs2019-openvino -G "Visual Studio 16 2019" -A x64 -T v142 -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH="%OV_ROOT%\runtime\cmake" -DOpenVINOGenAI_DIR="%OV_ROOT%\runtime\cmake" || exit /b 1
cmake --build build-vs2019-openvino --config Release || exit /b 1
ctest --test-dir build-vs2019-openvino -C Release --output-on-failure || exit /b 1
echo OK: build-vs2019-openvino\Release\model-router.exe
echo OK: build-vs2019-openvino\Release\openvino-backend.exe
echo Copy both .exe files to C:\ai to run them there.
echo At run time the OpenVINO DLLs must be findable: call
echo   "%OV_ROOT%\setupvars.bat"
echo in the same command prompt before starting model-router.exe,
echo or add "%OV_ROOT%\runtime\bin\intel64\Release" to PATH.
endlocal
