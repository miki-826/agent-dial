# 仕様書：Claude Code 常時接続コンパニオン端末（Claude-in-a-Watch）

> 実装メモ（2026-12-05）：ファームウェアは PlatformIO/Arduino ではなく **ESP-IDF v6.0.3** で実装する（Muse Gadget SDK で実機確認済みの StopWatch ドライバを流用するため）。Muse ファームと同じパーティション表を使い、NVS（Wi-Fi・ペアリング）には触れない。

## 1. 概要・目的

* **プロジェクト名（仮）**：`claude-watch-console`
* **コンセプト**：M5Stack StopWatch（ESP32-S3R8）をPCへUSB-Cで常時接続し、Claude Codeの稼働状態・ツール実行ログ・承認操作をリアルタイムに同期するデスク常駐型コンパニオンガジェット。
* **スコープ**：USB有線常時接続によるリアルタイム常駐稼働（Phase 1〜2）。Wi-Fi通信・バッテリー省電力運用・PCオフライン時の自律API巡回は対象外とする。

## 2. ハードウェア・動作環境前提

| 項目 | 仕様・前提 |
| --- | --- |
| 対象デバイス | M5Stack StopWatch（ESP32-S3R8、240MHz Dual-Core、Flash 16MB、PSRAM 8MB） |
| ディスプレイ | 1.75インチ円形AMOLEDタッチパネル（466×466、CO5300 / QSPI、タッチ：CST820） |
| 物理操作・出力 | プログラマブルボタン×2（黄=左上、青=右上）、電源ボタン×1（赤）、振動モーター、スピーカー、RTC |
| 接続方式 | USB Type-C（5V給電＋ESP32-S3ネイティブ USB Serial/JTAG / 115200bps） |
| PC側ランタイム | Node.js（TypeScript）＋ Claude Code（フック機能利用） |
| ファームウェア環境 | ESP-IDF v6.0.3 ＋ LVGL 9（実装メモ参照） |

## 3. システムアーキテクチャ

1. **Claude Code Hooks層**：イベント発火時に stdin の JSON をローカルブリッジへ HTTP POST する。
2. **USB Bridge Daemon層（PC常駐）**：`127.0.0.1:17321` で待機。ツール分類・危険操作判定・承認キュー・30秒タイムアウト・COMポート自動検出と自動再接続。
3. **StopWatch Firmware層**：通信・UI描画・入力監視を分離実行し、NDJSON で状態を反映しつつ入力結果を返す。

| レイヤー | 主な責務 | 異常時の挙動 |
| --- | --- | --- |
| Hooks層 | イベントJSONを `127.0.0.1:17321` へ転送し、応答を標準出力へ返す | ブリッジ未起動・接続拒否時は終了コード `0`（出力空）で即終了 |
| Bridge Daemon | シリアル接続維持、承認フィルタ、FIFOキュー、タイムアウト、定期時刻同期 | 時計未接続・30秒無応答時は `permissionDecision: "ask"` |
| StopWatch FW | キャラ＆時計描画、承認UI、振動、ボタン／タッチ入力送信 | ハートビートが5秒以上途絶えたら `DETACHED` |

## 4. 状態遷移仕様

| 状態 | 遷移トリガー | 画面 | 振動・復帰 |
| --- | --- | --- | --- |
| `IDLE` | 起動完了 / 最終イベントから10秒 | オレンジのキャラが家でクッションに座って休む（Zzz）＋現在時刻、下部にプロジェクト名 | 一定時間無操作で輝度低減 |
| `THINKING` | `UserPromptSubmit` | 野原をゆっくり歩く＋考え中の吹き出し、外周オレンジバー（進捗）、経過秒数 | なし |
| `WORKING` | `PreToolUse` / `PostToolUse` | 横スクロールの野原を走る、外周オレンジバー＝TODOリストの進捗（リストが無ければ回転表示）＋ツール名と対象 | なし |
| `APPROVAL` | `PermissionRequest`（Claude Code が確認ダイアログを出す場面だけ） | 立ち止まって「?」、枠点滅（危険時は赤）、コマンド要約、[却下]/[許可]、外周30秒カウントダウン | 短い2回（危険時は連続）。操作かタイムアウトで解除 |
| `DONE` | `Stop` | 家に帰って喜ぶ＋要約 | 軽い1回。タップか5秒で `IDLE` |
| `ALERT` | `Notification` | 呼びかけ＋通知テキスト | 短い1回。タップで `IDLE` |
| `DETACHED` | ハートビート途絶（5秒以上） | 部屋の明かりを落として眠る＋時計 | `tick` 受信で `IDLE` へ |

## 5. ツール承認フィルタ＆フェイルセーフ

### 5.1 ツール3段階分類（Bridge側）

1. **自動通過**：`Read`, `Glob`, `Grep`, `LS`, `TodoRead`, `WebSearch`, `WebFetch` 等。時計へ `state: "WORKING"` を送り、フックへは空出力（終了コード0）。
2. **時計で承認**：`Bash`, `Edit`, `Write`, `MultiEdit`, `mcp__*` 等。`PreToolUse` では何もせず（Claude Code 自身の許可ルール・自動許可をそのまま使う）、確認ダイアログが出る場面の `PermissionRequest` でだけ `approval_req` を送って待つ。一時スルー中・未接続・タイムアウト時は空出力（＝PCのダイアログ）。
3. **危険操作ガード（`danger: true`）**：`rm -rf`, `git push --force`, `git reset --hard`, `chmod 777`, `.env`・OS設定領域への書き込み, `curl ... | sh` 等。
   * モードA（既定・強制PC戻し）：時計には警告ログのみ、フックへ即 `ask`。
   * モードB（長押し承認）：赤枠UI、許可1.5秒長押しでのみ `allow`。

### 5.2 フェイルセーフ

* ブリッジ未起動：フックの接続タイムアウト300ms、失敗時は無出力で終了コード0。
* 時計未接続・抜線：承認待機中に切断を検知したら保留中の全キューへ即 `ask`。
* 30秒タイムアウト：`approval_cancel` を送り、フックへ `ask`。フックの `timeout` は45秒。
* マルチセッション：FIFOキューで1件ずつ時計へ送出。
* USB詰まり防止：ファームの送信は非ブロッキング。ブリッジはDTR/RTSを明示（設定で切替）。

## 6. インターフェース仕様

### 6.1 Claude Code Hooks（`~/.claude/settings.json`）

`node <ABS>/hooks/relay.mjs <EventName>` を `UserPromptSubmit`(timeout 5), `PreToolUse`(timeout 5), `PermissionRequest`(timeout 60), `PostToolUse`(timeout 5), `Stop`(5), `Notification`(5), `SessionEnd`(5) に登録する。

終了判定：`Stop` で DONE。Esc 中断では `Stop` が来ないため、`Notification` の `idle_prompt`（入力待ち）と `SessionEnd` でも IDLE に戻す。承認カードは回答後、承認前の状態（待機中なら IDLE）へ戻る。THINKING の上限は5分。

PreToolUse は危険操作（モードA）のときだけ `permissionDecision: "ask"` を返し、自動許可設定があってもPCで確認させる。それ以外は空出力。

PermissionRequest の返却（終了コード0で stdout。空出力ならPCの通常ダイアログ）：

```json
{"hookSpecificOutput":{"hookEventName":"PermissionRequest","decision":{"behavior":"allow"}}}
{"hookSpecificOutput":{"hookEventName":"PermissionRequest","decision":{"behavior":"deny","message":"Denied via StopWatch"}}}
```

終了コード2とJSONは混在させない。

### 6.2 シリアルプロトコル（NDJSON）

UTF-8、1行1メッセージ（LF）、最大1024バイト。`{` で始まらない行は無視する（ブート時のROMログ等）。

PC → StopWatch：

| type | 例 |
| --- | --- |
| `tick` | `{"type":"tick","ts":1764918000,"tz":32400,"project":"claude-watch","muted":false,"cfg":{"bright":3,"vib":true,"snd":3,"dim":5,"timeout":30}}`（2秒間隔。`cfg` は時計メニューの設定：明るさ1-4、振動、承認音0-3（オフ/小/中/大）、自動で暗くするまでの分数（0=しない/5/15/30）、自動で暗くするまでの分数（0=しない/5/15/30）、承認待ち秒15/30/60。PC側 `bridge/watch-settings.json` に保存） |
| `state` | `{"type":"state","state":"WORKING","tool":"Edit","detail":"src/bridge.ts","progress":40}`（`progress` は WORKING/THINKING のみ・任意。Claude の TODO リスト（TodoWrite / TaskCreate・TaskUpdate）の完了率 0-100） |
| `approval_req` | `{"type":"approval_req","id":"req_01","tool":"Bash","detail":"npm run build","danger":false,"timeout":30}` |
| `approval_cancel` | `{"type":"approval_cancel","id":"req_01","reason":"timeout"}` |

StopWatch → PC：

| type | 例 |
| --- | --- |
| `ready` | `{"type":"ready","fw":"0.1.0","device":"m5-stopwatch"}` |
| `approval_res` | `{"type":"approval_res","id":"req_01","decision":"allow"}` |
| `action` | `{"type":"action","cmd":"toggle_mute"}` / `{"type":"action","cmd":"set","key":"bright","value":4}`（メニューの設定変更。key は bright/vib/snd/timeout） |
| `log` | `{"type":"log","msg":"..."}`（デバッグ用、ブリッジは表示のみ） |

## 7. UI・操作

* 主要テキストとボタンは中心から半径195px以内。外周リングは APPROVAL のカウントダウン、THINKING のスピナー、ポモドーロの残り時間に共用。
* 焼付き対策：IDLE が5分続いたら輝度を段階的に下げ、1分ごとに描画位置を±3pxシフト。

| 状態 | タッチ | ボタン1（黄・左上） | ボタン2（青・右上） |
| --- | --- | --- | --- |
| APPROVAL | 左下[却下] / 右下[許可]（危険時は1.5秒長押し） | 却下 | 許可 |
| IDLE / WORKING | タップで輝度復帰 | 一時スルー切替（`toggle_mute`） | ポモドーロ25分 開始／停止 |
| DONE / ALERT | タップで既読化 | 既読化 | 既読化 |

※実装メモ：ボタン割り当ては画面の左右配置（左=却下・右=許可）に合わせた。WORKING は最後のイベントから10秒で THINKING 表示に移り、THINKING は最大10分で IDLE に戻る（Claude が考え中に IDLE へ戻らないようにするため）。

## 8. リポジトリ構成

```text
claude-watch-console/
├── SPEC.md
├── hooks/relay.mjs
├── bridge/            # Node.js / TypeScript
│   ├── package.json, tsconfig.json, config.json
│   └── src/ index.ts, httpServer.ts, policy.ts, approvalQueue.ts, serialManager.ts
└── firmware/          # ESP-IDF プロジェクト
```

## 9. マイルストーン

* Step 1：ブリッジ＋フック疎通（モックシリアル＝コンソール標準入力）。Bash で allow/deny/ask が効くこと。ブリッジ停止時も Claude Code が止まらないこと。
* Step 2：USBシリアル双方向＋最小承認UI。実機で承認・却下、30秒放置で解除、抜き差しで自動復帰。
* Step 3：全イベント接続、表情差分、一時スルー、ポモドーロ、焼付き防止。読み取り系は止めない。危険パターンが設定通り。長時間でも詰まらない。
