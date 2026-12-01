# メニューバーアプリ

[English](app.md) · [Deutsch](app.de.md)

アプリ「hn Audio 8 DJ」はメニューバーに常駐し、CoreAudioのプロパティを通じてドライバーと通信します。アプリを終了・再起動しても、オーディオとMIDIは中断されません。スクリーンショットは英語表示です。この文書は英語版からの機械翻訳です。

## メニュー

<img src="assets/app-menu-item.png" width="440" alt="メニュー: 状態行、入力モード、設定、終了">

- **状態:**
  - <img src="assets/dot-gray.svg" width="12" height="12" alt="灰色"> 未接続
  - <img src="assets/dot-green.svg" width="12" height="12" alt="緑"> 接続中
  - <img src="assets/dot-yellow.svg" width="12" height="12" alt="黄"> 直近10秒の音切れ・再同期、または他のプログラムがデバイスを保持
- **状態行:** サンプルレート、レイテンシープロファイル、MIDIの状態、ストリーム開始以降の音切れ回数。
- **入力モード:** Timecode Vinyl、Timecode CD / Line、Phono。ドライバーがデバイスの状態を把握するまでは選択できません。

他のプログラムがデバイスを保持していると、メニューにその名前が表示されます（[詳細・英語](troubleshooting.md#other-programs-holding-the-device)）。

<img src="assets/app-menu-warning.png" width="500" alt="Google Chromeがデバイスにアクセスしているという警告付きのメニュー">

## 設定

### デバイス

<img src="assets/app-device.png" width="560" alt="設定のデバイスタブ: 名前、シリアル番号、グラウンドリフト、ロック">

- **名前:** シリアル番号ごとに保存されるデバイス固有の名前（`/Users/Shared/audio8dj.conf` の `name.<シリアル番号>=`）。空欄は既定の名前です。デバイスを使用するアプリがなくなると反映され、MIDIポート名も追従します。`a8dj-ctl name "…"` と同じです。
- **入力:** 入力モードごとのグラウンドリフトと、本体スイッチのロック。すぐに反映されます。

### レイテンシー

<img src="assets/app-latency.png" width="560" alt="設定のレイテンシータブ: プロファイルと個別の値">

- **プロファイル:** `low`（既定）、`fast`、`mid`、`safe`、またはカスタム値。空欄はドライバーの既定値を使います。
- `/Users/Shared/audio8dj.conf` に保存され、デバイスを使用するアプリがなくなると反映されます。サンプルレートとバッファサイズはDAWで設定します。

### 診断

<img src="assets/app-diagnostics.png" width="560" alt="設定の診断タブ: カウンター、イベントログ、ループバックテスト">

- **カウンター:** 接続、ストリーミング、MIDI、ファームウェア、再同期、音切れ、クロック偏差、MIDIエラー。すべて0が目標です。
- **イベントログを開く:** `/tmp/a8dj-events.log`。再同期ごとに1行、ストリーミング中は1秒ごとの集計が記録されます。

  <img src="assets/log-window.png" width="560" alt="再同期の行が並ぶイベントログ">

  `resync` の行が多い場合はUSBのタイミングが乱れています。[トラブルシューティング（英語）](troubleshooting.md)をご覧ください。
- **ループバックテスト:** 出力7/8から入力7/8へのケーブルで往復時間を測定し、ハードウェア部分を報告レイテンシーとして使えるようにします。オーディオアプリを起動していないときのみ実行できます。テスト信号が聞こえます。

### アプリ

<img src="assets/app-settings.png" width="560" alt="設定のアプリタブ: 言語とログイン時の起動">

- **言語:** システム（既定）、English、Deutsch、日本語。切り替えるとアプリが再起動しますが、オーディオとMIDIは停止しません。
- **ログイン時に起動:** `~/Library/LaunchAgents` にLaunchAgentを追加します。
