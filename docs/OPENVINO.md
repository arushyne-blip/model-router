# OpenVINOバックエンド（OVMS / OpenAI互換）

2026-12-31 方向転換。Intel Arc B580用です。大きなモデルは
Mayaが本命で、OpenVINOはVRAMに載る小さいモデル用の補助です。

## 本命: OpenVINO Model Server（OVMS）

自前の `openvino-backend` ではなく、公式のOpenVINO Model
Server（GitHub `openvinotoolkit/model_server`、Releasesの
Windowsバイナリパッケージ）をバックエンドにします。

理由はchat templateです。Gemma 4の公式テンプレートは
`raise_exception("..." "...")` のように隣接した文字列
リテラル（Python式の暗黙連結、259行目付近）を使います。
Jinja2では正しい構文ですが、OpenVINO GenAIのC++ Jinja
パーサ（minja）は
`expected closing parenthesis in call args at row 259`
でテンプレート全体の解析を拒否するため、自前バックエンド
では「hello」でも生成前に失敗します。テンプレート側を
直し続けるのは切りがないので、描画をOVMSに任せます。
OVMSのWindowsパッケージ（2026.5以降はOSごとに
1パッケージ）は埋め込みPythonとJinja2を含み、
chat templateをJinja2で描画します。`ovms\python`
サブフォルダは消さないでください（消すと描画が
簡易版に落ちます）。

形は今までと同じで、ルーターがモデル名で切り替えます。

```
VS Code等
   |  http://127.0.0.1:8090/v1/chat/completions
model-router（ARC/compaction、切り替え調停）
   |  同じ8084番で排他（coexistなし）
   +-- ovms.exe（gemma-4-e4b-ov）  /v3/chat/completions
   +-- ovms.exe（gemma-4-12b-ov）  /v3/chat/completions
   +-- Maya / llama.cpp（別ポート）
```

- E4Bと12Bはどちらも8084番で、ポート変更は要りません。
  切り替え時は載っているOVMSを止め、ポート解放を確認
  してから次を起動します。生成中は止めず503（busy）です。
- OVMSのOpenAI互換APIは `/v3` 配下です。設定で
  `forward_path = /v3/chat/completions`、
  `models_path = /v3/models`、`health_path = /v3/models`
  と書きます。ルーター入口は `/v1` のままなので、
  VS Code側の設定は変えません。
- 健康確認は `/v3/models` で、載っているモデル名
  （`--model_name`）が要求と一致するかも見ます。
  同じポートに別モデルが残っていたら黙って転送せず
  明示エラーにします。

配置は `C:\ai` 基準です。

```
C:\ai\model-router.exe
C:\ai\model-router.ini
C:\ai\ovms\ovms.exe
C:\ai\ovms\python\              （埋め込みPython、残す）
C:\ai\models\gemma-4-e4b-int4-ov\   （取得済みモデル）
C:\ai\models\gemma-4-12b-int4-ov\   （取得済みモデル）
C:\ai\logs\
```

取得はGitHub ReleasesのWindowsパッケージを
`C:\ai\ovms` へ展開し、`.\ovms\ovms.exe --version` で
確認します。モデルは取得済みフォルダを `--model_path`
で指すので再ダウンロードしません。起動コマンドは
設定例（[config/intel-b580.example.ini](../config/intel-b580.example.ini)）
の通りで、要点は次の形です。

```
call .\ovms\setupvars.bat && .\ovms\ovms.exe ^
  --rest_port 8084 --rest_bind_address 127.0.0.1 ^
  --model_path models\gemma-4-12b-int4-ov ^
  --model_name gemma-4-12b-ov ^
  --task text_generation --target_device GPU ^
  --pipeline_type VLM ^
  --tool_parser gemma4 --reasoning_parser gemma4 ^
  --cache_dir .ovcache
```

- `--pipeline_type VLM` はGemma 4向けの明示です。
  連続バッチの `VLM_CB` で出力が壊れる・KVバッファが
  膨らむ報告があるため旧来のVLMに寄せています。
  新しい版で直っていれば `AUTO` でも構いません。
- `--target_device GPU` がB580を指すかは対象機で
  確認してください（表示用GPUと取り違える場合は
  `GPU.0` / `GPU.1`）。
- 認証は付けていません。`127.0.0.1` にだけbindし、
  LANへ開く場合はルーター側の認証を通してください。
- 画像解析はオミットします（`vision = false`）。
  画像を含むリクエストはルーターで明示エラー
  （400、`vision_omitted`）にします。

未確認事項（B580実機）:

- OVMSのWindowsパッケージでの起動と、E4B/12Bの
  `--model_path`（取得済みフォルダ）での読み込み。
  読み込めない場合は `--source_model
  OpenVINO/gemma-4-12B-it-int4-ov
  --model_repository_path models` の形（初回に
  `models\OpenVINO\...` へ取得）も候補です。
- Gemma 4テンプレートがJinja2描画で通り、
  「hello」に答えること。ツール呼び出しの往復。
- `--pipeline_type VLM` と `VLM_CB` / `AUTO` の
  速度・メモリ・出力の正しさ。文脈長とKVバッファ
  （Intel Arcでは固定サイズ）の上限の指定方法。
- 切り替え（E4B→12B、同じ8084番）の所要時間と、
  停止でGPUメモリが解放されること。

## 予備: 自前openvino-backend

以下は従来の自前バックエンドです。OVMSで足りる間は
使いませんが、単一モデル専用の小さなプロセスとして
残しています。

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
