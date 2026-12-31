# Windowsビルド手順（Visual Studio 2019 / Intelコンパイラ）

2026-12-31 準備版。対象はC++17・標準ライブラリのみです。
SYCLは使っていないので、Intelコンパイラでも `-fsycl` は不要で、
通常のC++17ホストコンパイラとして使います。

**未確認事項**: この手順は手元（Linux、GCC）でビルド・テストを
確認した上で、VS2019／Intel向けに調整したものです。実物の
Visual Studio 2019とIntel oneAPIコンパイラでのビルドは未確認です。
B580機で最初に試すときは、下のどちらか1つだけを試してください。

## 共通の前提

- 生成系は環境依存を避けるため、VS2019生成系とNMakeに絞ります。

- CMake: MSVCビルドはVS2019同梱のCMakeで足ります。
  Intelコンパイラ（icx）を使う場合はCMake 3.21以降が必要です
  （Intelの案内ではVS2019利用者は3.21.5か3.22.2が推奨）。
  CMakeプリセット（`CMakePresets.json`）も3.21以降で使えます。
- ソースはUTF-8です。MSVC/icx-clでは `/utf-8` を付けています。
- 既定は動的ランタイム（/MD）です。単体配布したい場合は
  `-DMODEL_ROUTER_STATIC_RUNTIME=ON` で静的ランタイム（/MT）に
  できます。

## A. Visual Studio 2019（MSVC v142）

前提: VS2019に「C++によるデスクトップ開発」ワークロード。

いちばん簡単な形（リポジトリ直下で）:

```
scripts\build-vs2019.bat
```

手で打つ場合:

```
cmake -S . -B build-vs2019 -G "Visual Studio 16 2019" -A x64 -T v142
cmake --build build-vs2019 --config Release
ctest --test-dir build-vs2019 -C Release --output-on-failure
```

成果物は `build-vs2019\Release\model-router.exe` です。
`build-vs2019\model-router.sln` をVS2019で開いてもビルドできます。
CMake 3.21以降がある場合はプリセットでも同じことができます:

```
cmake --preset vs2019-x64
cmake --build --preset vs2019-release
ctest --preset vs2019-release
```

## B. Intelコンパイラ（oneAPI DPC++/C++、icx-cl）

前提: Intel oneAPI Base Toolkit（DPC++/C++ Compiler）。
コンパイラはVS2019／2022へ統合されます。

いちばん簡単な形: 「Intel oneAPI command prompt for Intel 64 for
Visual Studio」を開いて（icx-clがPATHに入った状態で）:

```
scripts\build-intel.bat
```

手で打つ場合（NMake）:

```
cmake -S . -B build-intel -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icx-cl
cmake --build build-intel
ctest --test-dir build-intel --output-on-failure
```

プリセット版（CMake 3.21以降）:

```
cmake --preset intel-nmake
cmake --build --preset intel-release
ctest --preset intel-release
```

通常のコマンドプロンプトから使う場合は、先に環境設定を読みます:

```
call "C:\Program Files (x86)\Intel\oneAPI\setvars.bat"
```

### VS2019のソリューションでIntelコンパイラを使う場合

VSジェネレータ＋Intelツールセットでも生成できます。ツールセット名は
oneAPIの版で変わるので、VS2019のプロジェクトプロパティで
「プラットフォーム ツールセット」の一覧に出る名前を確認してから
指定してください（例: `Intel C++ Compiler 2025` のような形）。

```
cmake -S . -B build-vs2019-intel -G "Visual Studio 16 2019" -A x64 -T "Intel C++ Compiler <版>"
cmake --build build-vs2019-intel --config Release
```

名前が合わない場合は、上のicx-cl＋NMakeの形が版に依存せず確実です。

## C. OpenVINO GenAI実エンジン付き

追加でOpenVINO GenAIのC++パッケージ（アーカイブ版）が
要ります。pip版だけではC++ビルドには使えません。配置は
`C:\ai` を基準に次の形です。アーカイブを展開し、余分な
入れ子フォルダを作らず、`setupvars.bat` が直下に来るように
してください。

```
C:\ai\openvino_genai\setupvars.bat
C:\ai\openvino_genai\runtime\cmake\OpenVINOGenAIConfig.cmake
C:\ai\openvino_genai\runtime\bin\intel64\Release\*.dll
```

その後は専用バッチを実行します。バッチが `setupvars.bat` を
読み込み、`-DMODEL_ROUTER_OPENVINO=ON` と
`-DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake`
をCMakeへ渡します。配置が違う場合はフォルダを引数で渡します。

```
scripts\build-vs2019-openvino.bat
scripts\build-vs2019-openvino.bat D:\path\to\openvino_genai
rem Intelコンパイラ（oneAPIコマンドプロンプトから）:
scripts\build-intel-openvino.bat
```

成果物は `build-vs2019-openvino\Release\`（Intel版は
`build-intel-openvino\`）の `model-router.exe` と
`openvino-backend.exe` で、`C:\ai` へ写して使います。
実行時はDLLが要るため、起動するコマンドプロンプトで先に
`call C:\ai\openvino_genai\setupvars.bat` を実行するか、
`C:\ai\openvino_genai\runtime\bin\intel64\Release` を
PATHへ追加してください。詳しくは [OPENVINO.md](OPENVINO.md)
を見てください。

## 動作確認

```
build-vs2019\Release\model-router.exe config\model-router.example.ini --check
```

設定例のルーティング表が表示されれば設定確認は終わりです。
`--check` を付けなければ常駐し、入口（既定
http://127.0.0.1:8090/v1/chat/completions）で待ち受けます。
実運用では設定例を写して `model-router.ini` として使います。

## つまずきやすい所

- `icx-cl not found`: oneAPIのコマンドプロンプトで開いていないか、
  setvars.batを読んでいません。
- CMakeが古いと言われる（Intel時）: CMake 3.21以降を入れてください。
  VS2019同梱CMakeはMSVCビルド用に残して構いません。
- 文字化け: ソースはUTF-8で、`/utf-8` 付きです。コンソール表示が
  化ける場合は `chcp 65001` を先に実行してください。
- 「built without OpenVINO GenAI; rebuild with -DMODEL_ROUTER_OPENVINO=ON」と出る: スタブ版をビルドして
  います。上のCの専用バッチでビルドし直してください。
- `OpenVINOGenAI` が見つからない: 配置が入れ子になっていないか
  （`C:\ai\openvino_genai\setupvars.bat` が直下にあるか）と、
  `CMAKE_PREFIX_PATH` が渡っているかを確認してください。
