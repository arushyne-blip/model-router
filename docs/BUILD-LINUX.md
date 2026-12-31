# Linuxビルド手順（GCC / Clang、Make）

2026-12-31 準備版。対象はC++17・標準ライブラリのみです。
外部ライブラリへの依存はないので、コンパイラとCMakeと
GNU Makeでビルドできます。生成系は環境依存を避けるためMakeに絞っています。Jetson（aarch64）でも
同じ手順です。

## 前提


- C++17対応コンパイラ: GCC 8以降、またはClang 7以降
  （libc++を使う場合はClang 9以降が目安）
- CMake 3.16以降（プリセットを使う場合は3.21以降）
- GNU Make

Debian / Ubuntu:

```
sudo apt install build-essential cmake
# Clangも使う場合
sudo apt install clang
```

Fedora:

```
sudo dnf install gcc-c++ cmake make clang
```

Arch Linux:

```
sudo pacman -S base-devel cmake clang
```

## いちばん簡単な形

リポジトリ直下で:

```
scripts/build-linux.sh
```

GCCとMakeを使って
生成→ビルド→ctestまで一括で実行します。
成果物は `build-linux-gcc/model-router` です。

組み合わせを指定する場合:

```
scripts/build-linux.sh gcc          # GCC + Make
scripts/build-linux.sh clang        # Clang + Make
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
cmake -S . -B build-clang -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang --parallel
ctest --test-dir build-clang --output-on-failure
```

Intel oneAPIのicpx（Linux版）でも通常のC++17コンパイラとして
同じ形で使えます（SYCLは使っていないので `-fsycl` は不要）:

```
source /opt/intel/oneapi/setvars.sh
cmake -S . -B build-icpx -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icpx
cmake --build build-icpx --parallel
```

## 動作確認

```
./build-linux-gcc/model-router config/model-router.example.ini --check
```

設定例のルーティング表が表示されれば設定確認は終わりです。
`--check` を付けなければ常駐し、入口（既定
http://127.0.0.1:8090/v1/chat/completions）で待ち受けます。
実運用では設定例を写して `model-router.ini` として使います。

## つまずきやすい所

- `clang++ not found` で、版付きの `clang++-23` 等しか無い:
  `CXX=clang++-23 scripts/build-linux.sh clang` の形で指定するか、
  clangパッケージ（版なしの名前を提供する方）を入れてください。
- `make not found`: GNU Makeを入れてください。
- コンパイラを変えたいのにCMakeが文句を言う: 生成済みディレクトリの
  コンパイラは変えられません。別のビルドディレクトリを使ってください
  （スクリプトとプリセットは組み合わせごとに分けています）。
- CMakeが古いと言われる（プリセット時）: プリセットは3.21以降が
  必要です。古いCMakeではスクリプトか手打ちの形を使ってください
  （プロジェクト自体は3.16以降でビルドできます）。
