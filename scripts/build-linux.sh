#!/bin/sh
# Build on Linux with GCC or Clang, via Ninja or Unix Makefiles.
#
# Usage:
#   scripts/build-linux.sh [gcc|clang|ninja|ninja-clang|make] [Release|Debug]
#
#   (no args)    GCC; Ninja if available, otherwise Unix Makefiles
#   gcc          GCC + Unix Makefiles
#   clang        Clang + Unix Makefiles
#   ninja        GCC + Ninja
#   ninja-clang  Clang + Ninja
#   make         default compiler (CXX if set) + Unix Makefiles
#
# CXX overrides the compiler executable, e.g. CXX=clang++-23
# for distributions that only install a versioned Clang name.
set -eu

cd "$(dirname "$0")/.."

variant="${1:-auto}"
build_type="${2:-Release}"

case "$build_type" in
  Release|Debug|RelWithDebInfo|MinSizeRel) ;;
  *)
    echo "error: build type must be Release, Debug, RelWithDebInfo or MinSizeRel (got: $build_type)" >&2
    exit 2
    ;;
esac

compiler=""
generator=""
case "$variant" in
  auto)
    compiler="g++"
    if command -v ninja >/dev/null 2>&1; then
      generator="Ninja"
      build_dir="build-linux-ninja"
    else
      generator="Unix Makefiles"
      build_dir="build-linux-gcc"
    fi
    ;;
  gcc)
    compiler="g++"; generator="Unix Makefiles"; build_dir="build-linux-gcc" ;;
  clang)
    compiler="clang++"; generator="Unix Makefiles"; build_dir="build-linux-clang" ;;
  ninja)
    compiler="g++"; generator="Ninja"; build_dir="build-linux-ninja" ;;
  ninja-clang)
    compiler="clang++"; generator="Ninja"; build_dir="build-linux-ninja-clang" ;;
  make)
    compiler="${CXX:-c++}"; generator="Unix Makefiles"; build_dir="build-linux-make" ;;
  *)
    echo "usage: $0 [gcc|clang|ninja|ninja-clang|make] [Release|Debug]" >&2
    exit 2
    ;;
esac

# CXX wins over the variant default (except for "make", handled above).
if [ -n "${CXX:-}" ] && [ "$variant" != "make" ]; then
  compiler="$CXX"
fi

if [ "$build_type" != "Release" ]; then
  build_dir="${build_dir}-$(printf '%s' "$build_type" | tr '[:upper:]' '[:lower:]')"
fi

command -v cmake >/dev/null 2>&1 || {
  echo "error: cmake not found. Install CMake 3.16+ (3.21+ for presets)." >&2
  exit 1
}
command -v "$compiler" >/dev/null 2>&1 || {
  echo "error: compiler '$compiler' not found." >&2
  echo "       Install GCC/Clang, or point CXX at an installed compiler," >&2
  echo "       e.g. CXX=clang++-23 $0 clang" >&2
  exit 1
}
if [ "$generator" = "Ninja" ]; then
  command -v ninja >/dev/null 2>&1 || {
    echo "error: ninja not found. Install ninja-build, or use: $0 gcc" >&2
    exit 1
  }
else
  command -v make >/dev/null 2>&1 || {
    echo "error: make not found. Install make, or use: $0 ninja" >&2
    exit 1
  }
fi

echo "compiler:  $compiler ($("$compiler" --version | head -n 1))"
echo "generator: $generator"
echo "build:     $build_type -> $build_dir/"

cmake -S . -B "$build_dir" -G "$generator" \
  -DCMAKE_BUILD_TYPE="$build_type" \
  -DCMAKE_CXX_COMPILER="$compiler"
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure

echo "OK: $build_dir/model-router"
