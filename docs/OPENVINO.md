# OpenVINOバックエンド（OpenAI互換）

2026-12-31 準備版。Intel Arc B580用です。大きなモデルはMayaが
本命で、OpenVINOはVRAMに載る小さいモデル用の補助です。

## 形

```
ルーター（モデル名で振り分け）
   |
   +-- Maya（大きなMoE、RAM/SSDへ逃がす）
   +-- llama.cpp（SYCL等）
   +-- openvino-backend（この文書。小さいモデル）
          GET  /health
          GET  /v1/models
          POST /v1/chat/completions（stream=true でSSE）
```

- `openvino-backend` は単一モデル専用の小さなプロセスです。
  ルーターが起動・停止し、健康確認は `/health` です。
- 生成は直列化します（1モデル、同時に1生成）。
- 画像解析はオミットします（`vision = false`）。画像を含む
  リクエストは、黙って落とさず明示エラー（400、
  `vision_omitted`）にします。
- 認証は付けていません。`127.0.0.1` にだけbindし、LANへ開く
  場合はルーター側の認証を通してください。個人利用を想定して
  いるため、外部公開での検証は試していません。

## モデル

Gemma 4そのものはOpenVINO専用モデルではありません。OpenVINO IR
形式（INT4等）に変換したフォルダ（モデルxml/bin、トークナイザ、
生成設定）を使います。変換済みモデルの入手と対応版の確認は
対象機で行ってください。ここでは大きなモデルを落としません。

モデルフォルダは設定例の `<model-dir>` を置き換えます。

## ビルド

既定はOpenVINO GenAIなしでビルドされます。その場合
`openvino-backend` はスタブエンジンになり、起動時に
「built without OpenVINO GenAI; rebuild with -DMODEL_ROUTER_OPENVINO=ON」と理由を出して止まります。
OpenAI互換の変換とテストはこの形でも確認できます。

実エンジンには追加インストールが要ります。OpenVINO GenAIの
C++パッケージ（アーカイブ版。OpenVINO RuntimeとTokenizersを
含みます）を入手してください。pip版はPython用なので、
このC++ビルドの代わりにはなりません。

### 配置（Windows、`C:\ai` の例）

アーカイブを展開し、余分な入れ子フォルダを作らず、
`setupvars.bat` が直下に来る形にします。展開ツールによっては
`openvino_genai_windows_<版>_x86_64` のようなフォルダが
もう一段できるので、その中身を `C:\ai\openvino_genai` へ
移してください。

```
C:\ai\openvino_genai\setupvars.bat
C:\ai\openvino_genai\runtime\cmake\OpenVINOGenAIConfig.cmake
C:\ai\openvino_genai\runtime\bin\intel64\Release\*.dll
C:\ai\model-router.exe
C:\ai\openvino-backend.exe
C:\ai\model-router.ini
C:\ai\models\gemma-4-e4b-int4-ov\   （モデルファイル一式）
C:\ai\models\gemma-4-12b-int4-ov\   （モデルファイル一式）
```

### その後（Windows）

専用バッチを実行します。バッチが `setupvars.bat` を
読み込み、`-DMODEL_ROUTER_OPENVINO=ON` と
`-DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake`
（あわせて `OpenVINOGenAI_DIR` も同じ場所）をCMakeへ渡します。
パスを渡さないと、CMakeは `find_package(OpenVINOGenAI)` で
パッケージを見つけられません。配置が違う場合はフォルダを
引数で渡します（環境変数 `OPENVINO_GENAI_DIR` でも可）。

```
scripts\build-vs2019-openvino.bat
rem 別の場所に置いた場合:
scripts\build-vs2019-openvino.bat D:\path\to\openvino_genai
rem Intelコンパイラ（oneAPIコマンドプロンプトから）:
scripts\build-intel-openvino.bat
```

成果物は `build-vs2019-openvino\Release\model-router.exe` と
`build-vs2019-openvino\Release\openvino-backend.exe` です
（Intel版は `build-intel-openvino\`）。両方を `C:\ai` へ
写して使います。スタブ版のビルドフォルダとは分けてあるので、
古いスタブが混ざることはありません。

手で打つ場合は次の形です。既存バッチへ引数を渡す形も使えます。

```
call C:\ai\openvino_genai\setupvars.bat
cmake -S . -B build-vs2019-openvino -G "Visual Studio 16 2019" -A x64 -T v142 -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake
cmake --build build-vs2019-openvino --config Release
ctest --test-dir build-vs2019-openvino -C Release --output-on-failure
rem または:
scripts\build-vs2019.bat -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake
```

CMakeプリセット `vs2019-openvino` / `intel-openvino`
（CMake 3.21以降）も同じ配置を前提にしています。

### 実行時のDLL

ビルドできても、実行時にOpenVINOのDLLが見つからないと
`openvino-backend.exe` は起動できません。`C:\ai` で
ルーターを起動するコマンドプロンプトで先に次を実行するか、
`C:\ai\openvino_genai\runtime\bin\intel64\Release` を
PATHへ追加してください（`setupvars.bat` はTBB等の場所も
あわせて通します）。

```
call C:\ai\openvino_genai\setupvars.bat
C:\ai\model-router.exe C:\ai\model-router.ini
```

Linux:

```
source <OpenVINO GenAIの場所>/setupvars.sh
cmake -S . -B build -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=<OpenVINO GenAIの場所>/runtime/cmake
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMakeは `find_package(OpenVINOGenAI)` で探し、
`openvino::genai` をリンクします。見つからない場合は
`MODEL_ROUTER_OPENVINO=ON` の時点でエラーになり、黙って
スタブへ落ちることはありません。

## 起動

```
openvino-backend --model-id gemma-4-e4b-ov --model-dir <model-dir> --device GPU --host 127.0.0.1 --port 8084
```

- `--device` はOpenVINOのデバイス名です。B580は `GPU` を想定
  していますが、表示用GPUと取り違えないよう対象機で確認して
  ください（必要なら `GPU.0` / `GPU.1` の形）。
- 起動直後にモデルを読み込みます。読み込めなければ理由を出して
  終了します（数時間後のOOMではなく、起動直後の明示エラー）。
- 停止はプロセス終了です。
- ログは毎行flushします。ルーター経由では
  `logs\<モデル名>.log`（例: `C:\ai\logs\gemma-4-12b-ov.log`）に
  起動・読み込み・生成開始/完了/失敗（文字数と所要時間のみ、
  本文は記録しません）が残ります。生成が空の場合は
  `generation_empty`、生成中に落ちた場合はルーターが
  `backend_unreachable` のエラーchunkを返します。入口への
  `ERR_CONNECTION_REFUSED` はルーター（8090番）が待っていない
  状態で、`logs\router.log` の末尾が理由です。

設定例は
[config/intel-b580.example.ini](../config/intel-b580.example.ini)
の `gemma-4-e4b-ov` です。ピーク値は未較正の目安なので、文脈
満杯時の実測で置き換えてください。

## 未確認事項

- B580実機でのビルド（VS2019／Intelコンパイラ）と実行。
- 対象機に入っているOpenVINO GenAIの版と、このコードが使う
  C++ API（`LLMPipeline`、`ChatHistory`、`GenerationConfig`）の
  一致。版が古い場合は `src/openvino_engine.cpp` の調整が
  要ります。
- Gemma 4変換済みモデルの対応状況と、文脈長・速度・メモリ
  ピークの実測。
- `--device GPU` がB580を指すかどうか。
