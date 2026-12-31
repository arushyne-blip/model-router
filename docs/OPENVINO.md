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
`openvino-backend` はスタブエンジンになり、起動時に理由を出して
止まります。OpenAI互換の変換とテストはこの形でも確認できます。

実エンジンを使う場合は、OpenVINO GenAI C++パッケージを入れ、
同梱のsetupvarsを読み込むか、`CMAKE_PREFIX_PATH` で場所を示して
から有効化します。

Windows（コマンドプロンプト）:

```
call <OpenVINO GenAIの場所>\setupvars.bat
cmake -S . -B build-vs2019 -G "Visual Studio 16 2019" -A x64 -T v142 -DMODEL_ROUTER_OPENVINO=ON
cmake --build build-vs2019 --config Release
ctest --test-dir build-vs2019 -C Release --output-on-failure
```

Linux:

```
source <OpenVINO GenAIの場所>/setupvars.sh
cmake -S . -B build -DMODEL_ROUTER_OPENVINO=ON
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
