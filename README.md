# agent-dial

**M5Stack StopWatch** を Claude Code の相棒にするプロジェクトです。USB でつないだ丸い時計に Claude の作業状況が表示され、PC に出る「許可しますか？」を手元のボタンで答えられます。

- 作業中は、オレンジのキャラが横スクロールの野原を走ります。外周のオレンジのバーは、Claude の TODO リストの進み具合です。
- 終わるとキャラは家に帰って休みます。PC とつながっていないときは、部屋を暗くして眠っています。
- 承認が必要なときはチャイムと振動で知らせます。**青（右上）＝許可、黄（左上）＝却下**で、画面のボタンでも答えられます。30 秒答えなければ、いつもどおり PC で確認します。
- Claude Code が自動で許可している操作は止めません。`rm -rf` や `git push --force` などの危険な操作は、必ず PC で確認します。
- ブリッジや時計が止まっていても、Claude Code はこれがない状態とまったく同じように動きます。

```
Claude Code のフック ─► hooks/relay.mjs ─HTTP 127.0.0.1:17321─► ブリッジ (Node.js) ─USB シリアル (NDJSON)─► 時計のファーム (ESP-IDF + LVGL)
```

## 必要なもの

| もの | 備考 |
| --- | --- |
| M5Stack StopWatch | ESP32-S3、466×466 の丸型 AMOLED |
| データ通信できる USB-C ケーブル | 充電専用ケーブルでは認識しません |
| Node.js 20 以上 | ブリッジとフックで使います |
| ESP-IDF v6.0.x | ファームのビルド用（[公式の手順](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/)で入れてください） |
| Claude Code | フックの `PermissionRequest` に対応した版 |

Windows 11 で動作を確認しています。ブリッジとフックは macOS・Linux でも動く作りです（ログイン時の自動起動は Windows 用だけ同梱しています）。

## セットアップ

### 1. 今のファームを丸ごとバックアップする（必須）

元に戻せるように、書き込む前に必ずフラッシュ全体（16MB）を保存してください。`COM5` は自分のポートに置き換えます（macOS・Linux では `/dev/tty.usbmodem…` や `/dev/ttyACM0`）。

```bash
python -m esptool --chip esp32s3 -p COM5 -b 460800 read-flash 0 0x1000000 stopwatch-backup.bin
```

### 2. ファームをビルドして書き込む

ESP-IDF の環境（`export.ps1` / `export.sh`）を読み込んでから実行します。

```bash
cd firmware
idf.py set-target esp32s3
idf.py build
cd build
python -m esptool --chip esp32s3 -p COM5 -b 460800 --before default-reset --after hard-reset write-flash "@flash_args"
```

時計の画面に、暗い部屋で眠るキャラが出れば成功です（まだ PC とつながっていない表示）。

### 3. ブリッジを用意する

```bash
cd bridge
npm install
npm test      # ビルドとテスト
npm start     # 起動。時計（USB の VID 303a / PID 1001）を自動で見つけます
```

起動すると時計に時刻が表示され、キャラは家で休む画面になります。状態は `http://127.0.0.1:17321/status` で確認できます。ポートを指定する場合は `node dist/index.js --port COM5`、実機なしで試す場合は `npm run mock` を使います。

### 4. Claude Code にフックを登録する

```bash
node hooks/install.mjs              # フックだけ登録
node hooks/install.mjs --autostart  # さらに Windows ログイン時にブリッジを自動起動
```

`~/.claude/settings.json` に 7 つのフックを追加します。元のファイルは `settings.json.bak-agent-dial` として残り、ほかのフックや設定はそのまま保たれます。何度実行しても重複しません。**登録後に Claude Code を開き直すと有効になります。**

## 使い方

### 画面

| 状態 | 画面 |
| --- | --- |
| 待機 | 家のクッションで休む（Zzz） |
| 考え中 | 野原をゆっくり歩き、吹き出しが出る |
| 作業中 | 野原を走る。外周のバーが TODO の進み具合（TODO がなければ回転表示） |
| 承認待ち | 立ち止まって「?」。Allow / Deny ボタンと残り時間のバー |
| 完了 | 家に帰って跳ねて喜ぶ |
| 通知 | 立ち止まって「!」 |
| 未接続 | 部屋を暗くして眠る |

### ボタン

| 場面 | 黄（左上） | 青（右上） |
| --- | --- | --- |
| 承認待ち | 却下 | 許可（危険な操作の場合は長押し） |
| 待機・作業中 | 承認先を「PC のみ」と切り替え | ポモドーロ 25 分の開始／停止 |
| 完了・通知 | 既読にする | 既読にする |

### 設定メニュー

画面を**右へスワイプ**すると開き、左へスワイプするかボタンを押すと閉じます。行をタップするたびに値が切り替わります。

| 項目 | 選べる値 |
| --- | --- |
| 明るさ | 1〜4 |
| 自動で暗く | 5 分後 / 15 分後 / 30 分後 / しない |
| 振動 | オン / オフ |
| 承認の音 | オフ / 小 / 中 / 大 |
| 承認先 | 時計 / PC のみ |
| 待ち時間 | 15 / 30 / 60 秒 |
| ポモドーロ | 25 分の開始 / 停止 |

設定は PC 側の `bridge/watch-settings.json` に保存され、時計を再起動しても残ります。時計のフラッシュには書き込みません。

## 承認の仕組み

- 時計に来るのは、Claude Code が PC で「許可しますか？」と聞く場面（`PermissionRequest`）だけです。そのため、自動許可（auto モードや allow ルール）の操作が時計で止まることはありません。
- `bridge/config.json` の `dangerPatterns` / `dangerPaths` に当てはまる操作（`rm -rf`、`git push --force`、`git reset --hard`、`.env` への書き込みなど）は、自動許可の設定があっても PC で確認します。時計には警告だけが出ます。
- 30 秒（設定で変更可）答えないとき、時計の接続が切れたとき、「PC のみ」にしているときは、PC の通常の確認画面に戻ります。

細かい仕様は [SPEC.md](SPEC.md) を参照してください。

## うまく動かないとき

| 症状 | 確認すること |
| --- | --- |
| 時計がずっと眠っている（未接続） | ブリッジが動いているか（`/status` の `connected`）。ケーブルがデータ通信対応か。書き込み中などでポートがほかに使われていないか |
| 状態は変わるのに承認が出ない | Claude Code を開き直したか。auto モードでは確認自体が出ないので、時計にも来ません |
| フックが届いていない | `node hooks/install.mjs` をもう一度実行し、`bridge/bridge.log`（自動起動時）に `[hook]` の行が出るかを見る |
| 書き込み時に COM ポートが開けない | ブリッジを止めてから書き込む（ブリッジがポートを使っています） |

## アンインストール・元に戻す

```bash
node hooks/install.mjs --uninstall   # フックと自動起動を削除
python -m esptool --chip esp32s3 -p COM5 -b 460800 write-flash 0 stopwatch-backup.bin   # 元のファームに戻す
```

## ライセンス

[Apache License 2.0](LICENSE)。ハードウェア制御の一部は Meta の [Muse Gadget SDK](https://github.com/facebookincubator/muse-gadget-sdk)（Apache-2.0）をもとにしています。同梱フォントなど、第三者の素材については [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。
