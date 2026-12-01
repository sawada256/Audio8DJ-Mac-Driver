# Audio 8 DJ Mac Driver

[English](README.md) · [Deutsch](README.de.md) · [インストール](docs/installation.md) · [困ったとき](docs/troubleshooting.md)

Native Instruments **Audio 8 DJ** をApple Silicon Macで使うための非公式オーディオ・MIDIドライバーです。メーカーの公式製品ではありません。

## ダウンロードと導入

GitHubのこのリポジトリの **Releases** から `Audio8DJ-Mac-Driver-0.1.0-unsigned.pkg` または `Audio8DJ-Mac-Driver-0.1.0.zip` を取得してください。公開者はこれらのファイルをReleaseに添付します。

1. DAWを終了し、音声を使う作業を保存します。
2. `.pkg` を開いてインストールします。ZIPの場合は全体を展開して `install.command` を実行します。
3. Audio 8 DJを接続し、数秒待ちます。「システム設定 → サウンド → 出力」またはDAWで **Audio 8 DJ** を選択します。
4. MIDIを使う場合は、[MIDIとmacOSの許可設定](docs/permissions.md)を確認します。

**配布物からの導入に再ビルド・Xcode・Pythonは不要です。** GitHubの「Code → Download ZIP」はソース用で、ビルド済みインストーラーとは異なります。

Developer ID署名・Apple公証はありません。ダウンロード後のmacOSの確認操作が必要になる場合があります。[詳しい手順](docs/installation.md)をご覧ください。

## 対応機能

- 8入力・8出力、44.1 / 48 / 88.2 / 96 kHz。
- CoreAudio向けFloat32ストリーム、USB側24bit音声。
- USB接続に応じたオーディオ装置の追加・除去。
- MIDI IN / OUT（ログインユーザーの常駐エージェントを使用）。
- 必要な機器ファームウェアを内蔵。接続時に機器のRAMへ転送します。

## 使い方

Google ChromeとUA Connectは、インターフェイスの使用中は終了してください。デバイスを保持し、音声を遅らせます。発生するとメニューバーアプリが警告します（[詳細・英語](docs/troubleshooting.md#other-programs-holding-the-device)）。

### アプリ

<img src="docs/assets/app-menu-item.png" width="360" alt="Menu bar menu"> <img src="docs/assets/app-device.png" width="420" alt="Settings window, Device tab">

- **メニューバー:** 灰色 = 未接続、緑 = 接続中、黄 = 直近10秒の音切れ・再同期、または他のプログラムがデバイスを保持。メニューで入力モードを選びます。
- **設定:** デバイス名、グラウンドリフト、スイッチのロック、レイテンシー、ループバック測定付きの診断。レイテンシーと名前は、デバイスを使用するアプリがなくなると反映されます。
- **言語:** 日本語・英語・ドイツ語（設定 → アプリ → 言語、既定はmacOSの言語）。切り替えるとアプリが再起動しますが、オーディオとMIDIは停止しません。日本語訳は機械翻訳のため、改善のご提案を歓迎します。

アプリの全画面（英語）: [docs/app.md](docs/app.md)

### コマンドライン

| コマンド | 内容 |
|---|---|
| `a8dj-ctl status` | ドライバーの状態とカウンター、デバイスを保持する他のプログラム |
| `a8dj-ctl get` / `set mode=phono` | 入力モード・グラウンドリフト・ロックの取得 / 変更 |
| `a8dj-ctl watch` | 本体スイッチなどの変更をリアルタイム表示 |
| `a8dj-ctl midiloop` | MIDIループバックテスト（MIDI OUTからINへケーブル接続） |
| `a8dj-ctl name ["名前"]` | デバイス名の表示・設定（シリアル番号ごと、`--default` で全デバイス） |
| `a8dj-loopback --out 1 --in 5` | ケーブル経由でレイテンシーと音切れを測定 |
| `bash scripts/set-latency.sh low\|fast\|mid\|safe\|show` | レイテンシープロファイル（`/Users/Shared/audio8dj.conf`） |

```sh
a8dj-ctl set mode=phono lock=1   # 両デッキをPhonoにし、本体スイッチをロック
a8dj-ctl name "A8 Live"          # デバイス名を設定。MIDIポートは "A8 Live MIDI In/Out" になります
```

全コマンドとオプション（英語）: [docs/cli.md](docs/cli.md)

## 動作条件と制約

macOS 12以降をビルド対象とし、arm64 / x86_64のUniversalバイナリを生成します。主対象はApple Siliconです。全Mac・全macOS・全DAWでの互換性を保証するものではありません。Intel実機、別Macへのダウンロード経由の導入、スリープ復帰などの検証範囲は [互換性](docs/compatibility.md) に記載しています。

メニューバーのサウンド一覧に出ない場合でも、システム設定のサウンド画面で選択して再生できる場合があります。MIDIの実際のUSB送受信には音声ストリームの稼働が必要です。MIDI仮想ポートは未接続でも表示されます。

## ソースからビルド

Xcode Command Line Tools、Python 3、macOSが必要です。

```sh
make build    # build/ にドライバーと実行ファイル
make test     # USB実機を操作しないテスト
make release  # dist/ にZIP・pkg・チェックサムを生成し検査
```

このリポジトリ内のファイルだけでビルドできます。通常のソース取得にはGitサブモジュール・Git LFSは不要です。

## 文書

- [導入・更新・削除 / Installation](docs/installation.md)
- [MIDI常駐・バックグラウンド・録音許可 / Permissions](docs/permissions.md)
- [メニューバーアプリ / Menu bar app](docs/app.md)
- [コマンドライン / Command line](docs/cli.md)
- [トラブルシューティング / Troubleshooting](docs/troubleshooting.md)
- [動作条件・既知の制約 / Compatibility](docs/compatibility.md)
- [構成・開発 / Development](docs/development.md)
- [リリース作成 / Releasing](docs/releasing.md)
- [変更履歴 / Changelog](CHANGELOG.md)

## ライセンス

独自コードと文書は [MIT](LICENSE)。同梱ファームウェアはMITの対象外で、権利は各権利者に帰属します。[第三者に関する表示](THIRD_PARTY_NOTICES.md)と[ファームウェア説明](firmware/README.md)をご確認ください。
