# claude-watch-bridge

Claude Code のフックイベント（`hooks/relay.mjs`）を `http://127.0.0.1:17321` で受け取り、USB シリアル接続された M5Stack StopWatch と NDJSON で同期する PC 常駐ブリッジです。

## セットアップ

```bash
cd bridge
npm install
npm run build
```

## 起動方法

### 実機（USB シリアル自動検出）で起動

```bash
npm start
```

デフォルトでは VID `303a` / PID `1001`（ESP32-S3 ネイティブ USB Serial/JTAG）のポートを自動検出し、抜線時は 2 秒間隔で自動再接続します。COM ポートを明示指定する場合は以下のように起動します。

```bash
node dist/index.js --port COM5
```

### モックモードで起動（実機なしでの疎通確認）

```bash
npm run mock
```

シリアルポートを開かずに常時接続状態として動作します。時計へ送られるメッセージは `→ watch: <json>` として標準出力に表示され、標準入力から以下を入力できます。

- `a` : 現在の承認待ちリクエスト（先頭）を `allow` で許可
- `d` : 現在の承認待ちリクエスト（先頭）を `deny` で却下
- `m` : 一時スルー（`toggle_mute`）を切り替え
- `{...}` : StopWatch からの生 NDJSON メッセージとしてそのまま処理

## ステータス確認

起動中は以下で接続状態・ミュート状態・承認キュー数を確認できます。

```bash
curl http://127.0.0.1:17321/status
```

## 設定（`config.json`）

- `port`: `"auto"` または `"COMx"`
- `baudRate`: ボーレート（既定 `115200`）
- `dtr` / `rts`: ポートオープン後に明示設定する制御線（既定 `false`、ボードリセット防止）
- `dangerMode`: `"A"`（既定：危険操作は時計へ警告表示しつつ即 PC 確認 `ask`）または `"B"`（時計側で `danger: true` として長押し承認）
- `approvalTimeoutSec`: 承認タイムアウト秒数（既定 `30`）
- `autoTools` / `approveTools` / `approveMcpPrefix` / `dangerPatterns` / `dangerPaths`: ツール 3 段階分類ルール

## テスト

```bash
npm test
```

## 時計の設定メニュー

時計の設定メニュー（右スワイプ）で変えた値は `watch-settings.json`（このフォルダ、git 管理外）に保存され、2 秒ごとの `tick` で時計に送り返されます。

## 自動起動（Windows）

`start-hidden.vbs` はウィンドウを出さずにブリッジを起動し、ログを `bridge.log` に書きます。ログイン時に起動するには、リポジトリのルートで `node hooks/install.mjs --autostart` を実行します。
