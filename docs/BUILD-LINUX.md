# Linuxビルド手順（GCC / Clang、Ninja / Make）

2026-12-31 準備版。対象はC++骨格（標準ライブラリのみ、C++17）。
外部ライブラリへの依存はないので、コンパイラとCMakeと
NinjaまたはMakeがあればビルドできます。Jetson（aarch64）でも
同じ手順です。

## 前提

- C++17対応コンパイラ: GCC 8以降、またはClang 7以降
  （libc++を使う場合はClang 9以降が目安）
- CMake 3.16以降（プリセットを使う場合は3.21以降）
- Ninja、またはGNU Makeのどちらか

Debian / Ubuntu:

```
sudo apt install build-essential cmake ninja-build
# Clangも使う場合
sudo apt install clang
```

Fedora:

```
sudo dnf install gcc-c++ cmake ninja-build clang
```

Arch Linux:

```
sudo pacman -S base-devel cmake ninja clang
```

## いちばん簡単な形

リポジトリ直下で:

```
scripts/build-linux.sh
```

GCCで、NinjaがあればNinja、無ければMakeを使って
生成→ビルド→ctestまで一括で実行します。
成果物は `build-linux-ninja/model-router` または
`build-linux-gcc/model-router` です。

組み合わせを指定する場合:

```
scripts/build-linux.sh gcc          # GCC + Make
scripts/build-linux.sh clang        # Clang + Make
scripts/build-linux.sh ninja        # GCC + Ninja
scripts/build-linux.sh ninja-clang  # Clang + Ninja
scripts/build-linux.sh gcc Debug    # デバッグビルド
```

コンパイラの実行ファイル名が版付きしか無い環境では
`CXX` で指定できます:

```
CXX=clang++-23 scripts/build-linux.sh clang
```

## プリセット（CMake 3.21以降）

`CMakePresets.json` にLinux用プリセットがあります。
configure / build / testで同じ名前を使います:

```
cmake --preset linux-gcc
cmake --build --preset linux-gcc
ctest --preset linux-gcc
```

| プリセット | コンパイラ | 生成系 | ビルド種別 | 出力先 |
|---|---|---|---|---|
| `linux-gcc` | g++ | Make | Release | `build-linux-gcc/` |
| `linux-gcc-debug` | g++ | Make | Debug | `build-linux-gcc-debug/` |
| `linux-clang` | clang++ | Make | Release | `build-linux-clang/` |
| `linux-ninja` | g++ | Ninja | Release | `build-linux-ninja/` |
| `linux-ninja-clang` | clang++ | Ninja | Release | `build-linux-ninja-clang/` |

## 手で打つ場合

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Clangでビルドする場合は生成時にコンパイラを指定します
（ビルドディレクトリごとにコンパイラは固定されるので、
GCCとClangは別のディレクトリに分けてください）:

```
cmake -S . -B build-clang -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang --parallel
ctest --test-dir build-clang --output-on-failure
```

Intel oneAPIのicpx（Linux版）でも通常のC++17コンパイラとして
同じ形で使えます（SYCLは使っていないので `-fsycl` は不要）:

```
source /opt/intel/oneapi/setvars.sh
cmake -S . -B build-icpx -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icpx
cmake --build build-icpx --parallel
```

## 動作確認

```
./build-linux-gcc/model-router config/router.example.ini
```

設定例のルーティング表が表示されれば起動確認は終わりです
（HTTPサーバーとバックエンド起動は骨格の範囲外で、まだ入りません）。

## つまずきやすい所

- `clang++ not found` で、版付きの `clang++-23` 等しか無い:
  `CXX=clang++-23 scripts/build-linux.sh clang` の形で指定するか、
  clangパッケージ（版なしの名前を提供する方）を入れてください。
- `ninja not found`: ninja-buildを入れるか、`scripts/build-linux.sh gcc`
  でMakeの形を使ってください。
- コンパイラを変えたいのにCMakeが文句を言う: 生成済みディレクトリの
  コンパイラは変えられません。別のビルドディレクトリを使ってください
  （スクリプトとプリセットは組み合わせごとに分けています）。
- CMakeが古いと言われる（プリセット時）: プリセットは3.21以降が
  必要です。古いCMakeではスクリプトか手打ちの形を使ってください
  （プロジェクト自体は3.16以降でビルドできます）。
