#!/bin/sh
# Build on Linux with GCC or Clang, via Unix Makefiles.
#
# Usage:
#   scripts/build-linux.sh [gcc|clang|make] [Release|Debug]
#
#   (no args)    GCC + Unix Makefiles
#   gcc          GCC + Unix Makefiles
#   clang        Clang + Unix Makefiles
#   make         default compiler (CXX if set) + Unix Makefiles
#
# CXX overrides the compiler executable, e.g. CXX=clang++-23
# for distributions that only install a versioned Clang name.
set -eu

cd "$(dirname "$0")/.."

variant="${1:-gcc}"
build_type="${2:-Release}"

case "$build_type" in
  Release|Debug|RelWithDebInfo|MinSizeRel) ;;
  *)
    echo "error: build type must be Release, Debug, RelWithDebInfo or MinSizeRel (got: $build_type)" >&2
    exit 2
    ;;
esac

compiler=""
case "$variant" in
  gcc)
    compiler="g++"; build_dir="build-linux-gcc" ;;
  clang)
    compiler="clang++"; build_dir="build-linux-clang" ;;
  make)
    compiler="${CXX:-c++}"; build_dir="build-linux-make" ;;
  *)
    echo "usage: $0 [gcc|clang|make] [Release|Debug]" >&2
    exit 2
    ;;
esac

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
command -v make >/dev/null 2>&1 || {
  echo "error: make not found. Install GNU Make." >&2
  exit 1
}

echo "compiler:  $compiler ($("$compiler" --version | head -n 1))"
echo "generator: Unix Makefiles"
echo "build:     $build_type -> $build_dir/"

cmake -S . -B "$build_dir" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE="$build_type" \
  -DCMAKE_CXX_COMPILER="$compiler"
cmake --build "$build_dir" --parallel
ctest --test-dir "$build_dir" --output-on-failure

echo "OK: $build_dir/model-router"
