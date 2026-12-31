# model-router

モデル名によってバックエンド（Project Maya / llama.cpp /
OpenVINO）を切り替える、
OpenAI互換API向けのモデルルーターです。切り替えとあわせて、
Addressable Recall Compaction（ARC）とcompactionを、バックエンドに
よらない共通層としてルーター側で通す形を目指しています。

本実装はAddressable Recall Compactionを参考にしていますが、
動作を保証するものではありません。互換性も保証しません。

## 状態

常駐するHTTPサーバーです。核のロジックはC++17・標準ライブラリ
のみで実装し、テストで検証しています。

- OpenAI互換入口（`/v1/chat/completions`、stream対応、
  `/v1/models`、`/health`、`/arc/*`）
- バックエンドプロセスの起動・停止・健康確認
  （WindowsはJob Object、Linuxはプロセスグループで
  プロセスツリーごと止めます）
- 切り替え調停（呼ばれた方を優先、生成中は止めない）
- メモリ予算による入場制限（足りなければOOMさせず理由付き503）
- Addressable Recall Compaction（ARC）の保存・引用・検索・呼び戻し
- compactionと、最終ペイロード全体を見る送信前ガード
- 秘密らしき内容の保存拒否
- 認証（APIキー、任意・標準は無効）
- OpenVINO Model Server（OVMS）をバックエンドにする形
  （`backend = ovms`、`/v3` APIへ転送）
- 予備のOpenVINO用OpenAI互換バックエンド
  （`openvino-backend`。実エンジンは
  `MODEL_ROUTER_OPENVINO=ON` のときだけ）
- 設定ファイルの読み込み

SQLite保存はまだ差し替え口（インターフェース）だけです。
ARCは現在メモリ保存で、ルーターを再起動すると消えます。
OpenVINO側は公式のOpenVINO Model Server（OVMS）を
バックエンドにする形が本命で、自前バックエンドは予備です
（[docs/OPENVINO.md](docs/OPENVINO.md)）。

仕様案は [docs/SPEC.md](docs/SPEC.md)、コーディングスタイルは
[docs/CODING-STYLE.md](docs/CODING-STYLE.md)、設定例は
[config/model-router.example.ini](config/model-router.example.ini)（汎用）、
[config/jetson.example.ini](config/jetson.example.ini)（Jetson用）、
[config/intel-b580.example.ini](config/intel-b580.example.ini)
（Intel B580用、Maya設定入り）を見てください。
設定例のコマンドはプレースホルダで、実コマンド・実パス・鍵は
入れていません。

## 仕様の芯

### モデル名で切り替え

入口はOpenAI互換の `/v1/chat/completions` を想定し、リクエストの
モデル名でMaya側、llama.cpp側、OpenVINO側へ振り分けます。ルーター自体は
推論せず、起動・停止・健康確認・転送だけを担います。

切り替えの考え方は、Jetsonで動いているルーターと同じです。

- 最後に呼ばれた方を優先する
- 生成中の競合は確定仕様として、生成中のモデルは中断しない。
  競合したら待機させず理由付き503（retry_after目安付き、種別は
  server_error、codeはbusy）を返し、切り替え要求はpendingに
  記録する。切り替えは、その呼び出し側の次のリクエスト
  （再試行）が駆動する。生成終了後に先回りして切り替えない:
  pending側のリクエストは既に503で終わっており、使ったばかりの
  モデルを先回りで止めると、排他モデル同士の再試行が
  start/stopを繰り返すためである（2026-12-31実機で発生）。
  載っているモデルへの新しいリクエストはpendingを取り消す
- 退避後もメモリ予算が足りなければ、OOMさせず理由付き503で戻す
- 同時に載せてよい組み合わせは設定で明示する（既定は1つだけ）

### メモリ予算と固定確保

固定確保の狙いはピークを小さくすることではなく、起動時に確定
させて「数時間後のOOM」を「起動直後の明示エラー」に変えることです。

- モデルごとに、文脈満杯時の実測ピーク（VRAMとRAMを分けて）を
  設定に持ち、入場制限は較正済みの実測値で判定します。
  紙の計算は実測を過小評価した前例があるため、未較正のモデルは
  警告を出します。
- 起動直後のウォームアップでKVキャッシュと計算バッファを
  実体化させ、足りなければその場で503にします。
- llama.cpp側は文脈長、KV量子化、並列数、バッチサイズで
  予算を固定します。

### Addressable Recall Compaction（ARC）/ compaction共通層

長いツール出力や履歴を外部に保管し、会話の中には短い引用だけを
残して、必要な時に番号や検索で呼び戻す形です。バックエンドが
Mayaでもllama.cppでも、ルーター層で共通に通します。

- 引用は短くし、呼び戻し方法の説明は冒頭に1回だけ書く。
  引用より短い結果はそのまま残し、置換が短くならない場合は
  置換しない
- 小さいメッセージが多数ある場合は、束ねて1件の引用にする
- ツール定義やtool_callsまで含めた最終ペイロード全体を送信境界で
  数える。`arc_budget`（既定40,960）はcompactionの目標であり、
  拒否の線ではない。ツール定義と先頭のsystem/developerプロンプトは
  固定費として落とさず束ねもしないため、固定費だけで予算を超える
  場合（VS Codeからの一言でも起こります）は、物理文脈`ctx`から
  生成の余地を引いた上限までは通し、`max_tokens`を残りの部屋へ
  丸めます。上限を超えるものだけ送信前に明示エラー（内訳付き）で
  止めます
- 注意: Intel ArcではKVバッファのサイズは変えられません。`ctx`で
  決まる固定サイズで確保されるため、`ctx`を上げると固定バッファが
  大きくなり、再起動とVRAM確認が要ります。逆に`arc_budget`を
  下げてもKVバッファは小さくなりません。プロンプト＋生成は
  その固定バッファの中に収める形です
- grep行・チャンク・範囲の呼び戻しとハッシュ検証。
  上限を超える全文呼び戻しは拒否して、grepや範囲を案内する
- 秘密らしき内容（秘密鍵、api_key= など）は保存を拒否する
- 推定128Kトークン超で全面compactionを行い、`arc_budget`へ
  圧縮する。直近の履歴自体が大きければ、残す件数を減らしてでも
  収める形にし、tool結果だけが残ってtool_callsと離れる切り方は
  しない。トークン推定はASCII約3バイト/トークン、日本語約
  1.2トークン/文字の保守側の見積もりです
- 監査ログには本文・クエリ・秘密を残さない

保存先はSQLite（1ファイル）を想定しています。現在は保存層を
インターフェースにし、メモリ実装で動いています
（再起動で消えます）。

SQLiteソースは `third_party/sqlite3/` に置きます。公式配布の
amalgamation（`sqlite3.c` と `sqlite3.h`）が両方あれば、CMakeが
自動で一緒にビルドし、FTS5を有効にします。無ければSQLiteなしで
ビルドされ、検索は走査へ自動退避します。ソース自体は
リポジトリに含めていません。詳しくは
[third_party/sqlite3/README.md](third_party/sqlite3/README.md) を
見てください。

FTS5 trigramは、SQLiteの全文検索で本文を3文字ずつ重ねて
索引化する方式です。日本語のように単語の区切りが無い文章でも、
3文字以上の検索語で部分一致を高速に引けます。3文字未満は
引けないため走査へ退避し、候補は最後に本文で正確に照合します。

### 画像解析のオミット

設定で `vision = false` を既定にし、画像解析用の部品を渡さない
ことで、メモリとロード時間を減らします。画像を含むリクエストが
来たら、黙って落とさず明示エラーにするか、画像部分だけ外して
本文で続けるかを設定で選べる形にします。必要なモデルだけ
`vision = true` で個別に有効化できます。

### OpenVINOバックエンド（小さいモデル用）

大きなモデルはMayaが本命で、OpenVINOはVRAMに載る小さい
モデル用の補助です。本命は公式のOpenVINO Model Server
（OVMS、GitHub `openvinotoolkit/model_server` のWindows
バイナリパッケージ）をバックエンドにする形です。
Gemma 4のchat templateは隣接文字列リテラル
（`raise_exception("..." "...")`）を含み、GenAIのC++
Jinjaパーサが259行目付近で拒否しますが、OVMSは
埋め込みPythonのJinja2で描画します。OVMSのAPIは
`/v3/chat/completions`・`/v3/models` なので、設定で
`forward_path` / `models_path` を `/v3` にします
（ルーター入口は `/v1` のまま）。E4Bと12Bは同じ
8084番で排他に入れ、切り替えはルーターが担います。
配置は `C:\ai\ovms\ovms.exe` と
`C:\ai\models\gemma-4-*-int4-ov\` です。詳しくは
[docs/OPENVINO.md](docs/OPENVINO.md) を見てください。

以下は予備の自前 `openvino-backend` の説明です。
Gemma 4をOpenVINO IR形式に変換したフォルダを使い、
OpenAI互換の `/v1/chat/completions`（stream対応）、
`/v1/models`、`/health` を出します。画像解析は
オミットし、画像入りは明示エラーにします。

既定はOpenVINO GenAIなしでビルドされ、スタブエンジンが
理由を出して止まります（「built without OpenVINO GenAI; rebuild with -DMODEL_ROUTER_OPENVINO=ON」と
出るのはこの形です）。実エンジンには追加でOpenVINO GenAIの
C++パッケージ（アーカイブ版。OpenVINO RuntimeとTokenizersを
含みます）が要ります。pip版だけではC++ビルドには使えません。

配置は `C:\ai` を基準に次の形です。アーカイブを展開し、
余分な入れ子フォルダを作らず、`setupvars.bat` が直下に
来るようにしてください。

```
C:\ai\openvino_genai\setupvars.bat
C:\ai\openvino_genai\runtime\cmake\OpenVINOGenAIConfig.cmake
C:\ai\openvino_genai\runtime\bin\intel64\Release\*.dll
C:\ai\model-router.exe
C:\ai\openvino-backend.exe
C:\ai\model-router.ini
C:\ai\models\gemma-4-12b-int4-ov\   （モデルファイル一式）
```

その後は専用バッチを実行するだけです。バッチが
`setupvars.bat` を読み込み、`-DMODEL_ROUTER_OPENVINO=ON` と
`-DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake` を
CMakeへ渡します（パスを渡さないとCMakeはパッケージを
見つけられません）。

```
scripts\build-vs2019-openvino.bat
rem 別の場所に置いた場合:
scripts\build-vs2019-openvino.bat D:\path\to\openvino_genai
```

成果物は `build-vs2019-openvino\Release\model-router.exe` と
`build-vs2019-openvino\Release\openvino-backend.exe` で、
`C:\ai` へ写して使います。実行時もDLLが要るため、
`C:\ai\model-router.exe` を起動するコマンドプロンプトで先に
`call C:\ai\openvino_genai\setupvars.bat` を実行するか、
`C:\ai\openvino_genai\runtime\bin\intel64\Release` をPATHへ
追加してください。詳しくは
[docs/OPENVINO.md](docs/OPENVINO.md) を見てください。

### 認証（任意・標準は無効）

認証は一応付けられる形にしますが、標準は無効です
（`[auth] enabled = false`）。有効化する場合は
`enabled = true` とし、鍵は `api_key_env` で指定した環境変数
（既定 `MODEL_ROUTER_API_KEY`）から読みます。鍵そのものは
設定ファイルに書きません。有効時に鍵が未設定なら、通さず
拒否します。無効のまま使う場合は、LAN内・個人利用の範囲に
留めてください。

## 実行

設定例を写して `model-router.ini` として使います。
Windowsで `C:\ai` に置く場合の配置は次の形です。

```
C:\ai\model-router.exe
C:\ai\model-router.ini
C:\ai\ovms\ovms.exe               （OVMS一式、pythonも残す）
C:\ai\models\gemma-4-e4b-int4-ov\   （モデルファイル一式）
C:\ai\models\gemma-4-12b-int4-ov\   （モデルファイル一式）
C:\ai\logs\                        （バックエンドのログ）
```

`C:\ai` で次を実行すると常駐します（Ctrl+Cで、ルーターが
起動したバックエンドも一緒に止まります）。

```
C:\ai\model-router.exe C:\ai\model-router.ini
```

クライアント（VS Code等）は入口
`http://127.0.0.1:8090/v1/chat/completions` へつなぎ、
モデル名で切り替えます。設定だけ確認する場合は
`model-router.exe model-router.ini --check` です。

Gemma 4 E4Bと12Bのような排他モデルは、同じポート
（設定例ではどちらも8084番）のままで変更は要りません。
`coexist` を書かないことが排他の指定です。切り替え時は
載っている方を止め、ポートが解放されたことを確認してから
次を起動します。生成中は止めず、競合したリクエストは
理由付き503（pending、server_error/busy）になります。
切り替えは競合した側の再試行が駆動し、生成終了後に
先回りしては切り替えません（排他モデル同士でstart/stopを
繰り返さないため）。VS Code等でチャット用と補助用
（タイトル生成等）に違う排他モデルを指定すると、往復の
たびに切り替えが起きるので、補助用も同じモデルに
そろえるのが無難です。条件は、`[model:...]` の名前、commandの
`--model-id`、`port` とcommandの `--port` をそろえることです。
同じポートで別のモデルが既に動いている場合は、黙って
転送せず明示エラーにします。

### ログと、出力が出ない・接続拒否のとき

ログは `log_dir`（既定 `logs`、起動したフォルダからの相対。
`C:\ai` で起動すれば `C:\ai\logs`）に残ります。毎行
flushするので、プロセスが落ちても直前まで残ります。
本文（プロンプト・応答）は記録しません。

- `logs\router.log`: ルーター自身のログ。起動、転送、
  停止理由、異常終了の記録
- `logs\<モデル名>.log`: バックエンドのログ。ルーターが
  起動前に見出しを書くので、DLL不足などで `main` の前に
  落ちても0バイトにはなりません

見分け方は次の通りです。

- `ERR_CONNECTION_REFUSED`: 入口（8090番）で誰も待って
  いません。ルーターが止まっている・落ちた・起動して
  いない状態です（バックエンドだけが落ちてもルーターは
  残り、502/503を返します）。`logs\router.log` の末尾で
  停止理由を確認し、`call C:\ai\openvino_genai\setupvars.bat`
  の後にルーターを起動し直してください
- GPUは動いたのに出力が出ない: 生成が空、ストリームが
  `[DONE]` なしで終わった、バックエンドが生成中に落ちた、
  のいずれも黙って空にはせず、エラーchunk
  （`generation_empty` / `backend_unreachable`）を返します。
  `logs\<モデル名>.log` の `generate start` の後に
  `generate done` / `generate failed` があるか、終了コードの
  記録があるかを見てください

## 設定

INI風の単純な形式で、外部ライブラリは不要です。モデルごとに
id、backend（maya / llama / openvino / external）、command、port、
model_dirとov_device（openvino用）、
health_path、ctx、arc_budget、arc_threshold、peak_vram_gb、
peak_ram_gb、vision、warmup_tokens、coexist（同居可モデル）を
書きます。入口は `[router]` に host、port（既定8090）、
startup_timeout_sec、stop_timeout_sec、log_dirを書きます。
認証は `[auth]` に `enabled`（標準 `false`）と
`api_key_env` を書きます。例は [config/model-router.example.ini](config/model-router.example.ini)、
[config/jetson.example.ini](config/jetson.example.ini)、
[config/intel-b580.example.ini](config/intel-b580.example.ini)
です。ピーク値は実測で較正してください。

Jetson用は統合メモリ32GBに一本化し、大きなLLM（Qwen / Muse）は
Forgeと同居せず、小さいモデル（gemma等）はForgeと同居する形です。
Intel B580用は、Mayaを `START-MAYA.bat --backend intel
--host 127.0.0.1 --port 8080` で起動し、初回セットアップで
`--context 65536 --no-vision` を保存する形を記載しています。
Mayaの健康確認パスと停止方法は未確認のため、設定例に明記しています。
OpenVINO用はOVMSをバックエンドにし、
`gemma-4-e4b-ov` と `gemma-4-12b-ov` が同じ8084番で
排他に入っています（ポート変更は不要です）。

## ビルド

生成系は環境依存を避けるため、WindowsはVisual Studio 2019、
IntelコンパイラはNMake、LinuxはGNU Makeに絞っています。

C++17、標準ライブラリのみです。SYCLは使っていないため、
Intelコンパイラでも通常のC++17ホストコンパイラとして使います
（`-fsycl` は不要です）。

### Windows: Visual Studio 2019

前提は、Visual Studio 2019に「C++によるデスクトップ開発」
ワークロードが入っていることです。リポジトリ直下で:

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
OpenVINO実エンジン付きでビルドする場合は、上の配置の上で
`scripts\build-vs2019-openvino.bat` を使います（成果物は
`build-vs2019-openvino\Release\`）。既存バッチへ直接
`scripts\build-vs2019.bat -DMODEL_ROUTER_OPENVINO=ON -DCMAKE_PREFIX_PATH=C:\ai\openvino_genai\runtime\cmake`
と渡す形も使えます。詳しくは
[docs/BUILD-WINDOWS.md](docs/BUILD-WINDOWS.md) を見てください。

### Windows: Intelコンパイラ（oneAPI DPC++/C++、icx-cl）

「Intel oneAPI command prompt for Intel 64 for Visual Studio」を
開いて（icx-clがPATHに入った状態で）:

```
scripts\build-intel.bat
```

手で打つ場合（NMake）:

```
cmake -S . -B build-intel -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=icx-cl
cmake --build build-intel
ctest --test-dir build-intel --output-on-failure
```

IntelコンパイラでOpenVINO実エンジン付きにする場合は
`scripts\build-intel-openvino.bat` を使います。
CMakeプリセット `vs2019-x64`、`intel-nmake`、
`vs2019-openvino`、`intel-openvino` もあります
（CMake 3.21以降。OpenVINO用プリセットは
`C:\ai\openvino_genai` 配置を前提にしています）。

なお、実物のVisual Studio 2019とIntelコンパイラでのビルドは
まだ未確認です。対象機で最初に試すときは、どちらか1つだけを
試してください。

### Linux: GCC / Clang

前提は、C++17対応コンパイラ（GCC 8以降、またはClang 7以降）と
CMake 3.16以降、GNU Makeです。リポジトリ直下で:

```
scripts/build-linux.sh          # GCC + Make
scripts/build-linux.sh clang    # Clang + Make
```

手で打つ場合:

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMakeプリセット `linux-gcc`、`linux-gcc-debug`、`linux-clang` もあります（CMake 3.21以降）。
詳しくは [docs/BUILD-LINUX.md](docs/BUILD-LINUX.md) を見てください。

### 動作確認

```
./build/model-router config/model-router.example.ini --check
```

設定例のルーティング表が表示されれば設定確認は終わりです。
`--check` を付けなければ常駐し、入口で待ち受けます。

## 未決事項

- Mayaの健康確認の方法と、プロセス終了での停止可否（実機で確認。
  起動コマンド自体は設定例に記載済みです）
- 状態画面（どれが動いているか見られる表示）を付けるか


## 制限事項

個人利用を想定しているため、次は試していません。

- 複数人での同時利用、外部公開（インターネット越し）の運用
- 認証を有効化した場合の、外部公開に耐えるかどうかの検証
  （認証は一応付けられる形で、標準は無効です）
- 実物のVisual Studio 2019とIntelコンパイラでのビルド
- Mayaの健康確認パスと停止方法（実機確認が要ります）
- OVMS（Windowsパッケージ）のB580実機での起動、
  Gemma 4 E4B/12Bの読み込みと「hello」応答、
  pipeline_type（VLM / VLM_CB / AUTO）の実測
- 予備のOpenVINO GenAI実エンジンのB580実機ビルドと実行
- ARCのSQLite保存（現在はメモリ保存で、再起動で消えます）

個人利用・LAN内の範囲で使う前提です。その範囲を超える場合は、
認証の有効化だけでなく、公開方法そのものを別途検証してください。

## ライセンス

MITライセンスです。著作権表記は `t.mizukami` です。
詳しくは [LICENSE](LICENSE) を見てください。

コード・設定例・README・ライセンスのみを上げています。
鍵、個人情報、モデルファイルは含めません。
