# hn Audio 8 DJ

[English](README.md) · [Deutsch](README.de.md) · [アプリ](docs/app.ja.md) · [コマンドライン](docs/cli.md) · [インストール](docs/installation.md) · [困ったとき](docs/troubleshooting.md)

Native Instruments **Audio 8 DJ** 用の非公式オーディオ・MIDIドライバーです。macOS 11 Big Surから最新のmacOSまで、IntelとApple Siliconに対応します。Traktorでのタイムコード（DVS）DJと、Traktor・Bitwig・Abletonなどでの制作を想定しています。Native Instrumentsの公式製品ではありません。

この文書は英語版からの機械翻訳の要約です。詳細と最新の情報は [英語版README](README.md) をご覧ください。翻訳の改善のご提案を歓迎します。

[sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) のフォークで、次の機能を追加しています。

- **オーディオから独立したMIDI:** 接続するとすぐにMIDI IN / OUTが使えます。オーディオストリームは不要です。
- **ソフトウェアでの入力切り替え:** タイムコードVinyl、タイムコードCD/Line、Phono、モードごとのグラウンドリフト、本体スイッチのロック。最後の状態は次の接続時に復元されます。
- **既定で低レイテンシー:** `low` プロファイル（1 ms × 4転送）。64フレームのバッファで往復9.6 ms、5分間音切れなし（M3 Pro、macOS 15で測定）。`fast`（1 ms × 3）も選べますが、この環境では安定しませんでした。
- **メニューバーアプリ** 「hn Audio 8 DJ」: メニューで状態と入力モード、設定ウィンドウで個々の値（デバイス名、グラウンドリフト、ロック、レイテンシー、診断、ループバック測定）。
- **デバイス名の変更:** シリアル番号ごとに名前を付けられます。MIDIポート名も追従します。
- **Universalバイナリ**（arm64 + x86_64）、macOS 11以降。

## オリジナル版との違い

| | [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) | hn Audio 8 DJ（このフォーク） |
|---|---|---|
| macOS | 12 Monterey以降 | 11 Big Sur以降 |
| アーキテクチャ | Universal（arm64 + x86_64）、Apple Silicon優先 | Universal（arm64 + x86_64）、IntelとApple Silicon |
| MIDI | アプリがオーディオをストリーミング中のみ | 接続直後から、オーディオと独立 |
| 入力モード（TC Vinyl / CD-Line / Phono） | 本体スイッチのみ | ソフトウェアからも（アプリ、`a8dj-ctl`）、再接続時に復元 |
| グラウンドリフト、本体スイッチのロック | – | 設定可能 |
| 本体スイッチ | ファームウェアが接点のチャタリングを複数回の押下として数える | ドライバーでチャタリング除去（400 ms） |
| メニューバーアプリ | – | メニューで状態と入力モード、設定でデバイス名・グラウンドリフト・ロック・レイテンシー・ループバック測定付きの診断。日本語・英語・ドイツ語（[詳細](docs/app.ja.md)） |
| コマンドライン | `set-latency.sh`、`a8dj-watch.sh`、`a8dj-loopback`（ソース / ZIP内） | 加えて `a8dj-ctl`（状態、入力設定、MIDIループテスト、デバイス名）。`a8dj-ctl` と `a8dj-loopback` は `/usr/local/bin` にインストール（[詳細・英語](docs/cli.md)） |
| 既定のレイテンシープロファイル | `safe`（2 ms × 4、往復15.5 ms*） | `low`（1 ms × 4、往復9.6 ms*） |
| 診断 | ステータスファイル、イベントログ | 加えて `a8dj-ctl status`、デバイスを保持する他のプログラム（Chrome、UA Connect）の警告、`make hwtest` |
| インストーラー | – | 他のAudio 8 DJドライバー（sawada256、OpenA8DJ）をバックアップして削除 |
| デバイス名 | `Audio 8 DJ` | `hn Audio 8 DJ`（既存の設定とMIDIマッピングは一度割り当て直し）。シリアル番号ごとに変更可能 |
| ツールとインストーラーの言語 | 日本語 / 英語 | 英語（メニューバーアプリは日本語・英語・ドイツ語） |

\* M3 Pro、macOS 15、48 kHz、バッファ64、出力Aから入力Cで測定。オーディオエンジンとファームウェア転送はsawada256由来です。Chrome起動中は両ドライバーで同じ音切れが発生しました。

## インストール

1. DAWとTraktorを終了します。
2. `hnAudio8DJ-<バージョン>-unsigned.pkg` を開きます。ZIPの場合は展開して `install.command` を実行します。
3. **他のAudio 8 DJドライバー**（sawada256、OpenA8DJ）は、デバイスを扱えるドライバーが1つだけのため、バックアップして削除されます。`install.command` は事前に確認し、pkgは最初のページで案内します。
4. Audio 8 DJを接続し、DAWまたはTraktorで **hn Audio 8 DJ** を選択します。
5. 既存のTraktor・DAWの設定とMIDIマッピングを、新しいデバイス名に一度割り当て直します。

アドホック署名のみで公証はありません。初回起動時にmacOSが確認する場合があります（右クリック →「開く」）。[詳しい手順（英語）](docs/installation.md)

アンインストール: `sudo bash '/Library/Application Support/hnAudio8DJ/manage.sh' uninstall`

## 使い方

Google ChromeとUA Connectは、インターフェイスの使用中は終了してください。デバイスを保持し、音声を遅らせます。発生するとメニューバーアプリが警告します（[詳細・英語](docs/troubleshooting.md#other-programs-holding-the-device)）。

### アプリ

<img src="docs/assets/app-menu-item.png" width="360" alt="Menu bar menu"> <img src="docs/assets/app-device.png" width="420" alt="Settings window, Device tab">

- **メニューバー**
  - **状態:**
    - <img src="docs/assets/dot-gray.svg" width="12" height="12" alt="灰色"> 未接続
    - <img src="docs/assets/dot-green.svg" width="12" height="12" alt="緑"> 接続中
    - <img src="docs/assets/dot-yellow.svg" width="12" height="12" alt="黄"> 直近10秒の音切れ・再同期、または他のプログラムがデバイスを保持
  - **入力モード:** メニューで選びます。
- **設定:** デバイス名、グラウンドリフト、スイッチのロック、レイテンシー、ループバック測定付きの診断。レイテンシーと名前は、デバイスを使用するアプリがなくなると反映されます。
- **言語:** 日本語・英語・ドイツ語（設定 → アプリ → 言語、既定はmacOSの言語）。切り替えるとアプリが再起動しますが、オーディオとMIDIは停止しません。日本語訳は機械翻訳のため、改善のご提案を歓迎します。

アプリの全画面: [docs/app.ja.md](docs/app.ja.md)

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

### DAW

スクリーンショット付きの設定方法（英語）: [Logic Pro](docs/logic-pro.md)。検証済みの環境（英語）: [互換性](docs/compatibility.md)

## 動作条件と制約

Universalバイナリ（arm64 + x86_64）、macOS 11以降。すべてのMac・macOS・DAWでの動作を保証するものではありません。検証範囲は [互換性（英語）](docs/compatibility.md) に記載しています。

メニューバーのサウンド一覧に出ない場合でも、「システム設定 → サウンド → 出力」で選択できます。

## ソースからビルド

Xcode Command Line ToolsとPython 3が必要です。

| コマンド | 内容 |
|---|---|
| `make build` | ドライバー・ツール・アプリを `build/` にビルドし、pkgを `dist/` に作成 |
| `make install` | 最後にビルドしたpkgを `sudo installer` でインストール（ビルドはしません） |
| `make test` | テストのみ、USB実機は不要 |
| `make release` | テスト、ビルド、パッケージ検査（ZIP、pkg、チェックサム） |
| `make hwtest` | ループバックケーブルによる実機テスト: MIDI OUT→IN、出力A 1/2→入力C 5/6、B 3/4→D 7/8 |

通常の手順:

```sh
make build && make install
```

インストール後はデバイスを接続し直してください。

## 文書

- [導入・更新・削除 / Installation](docs/installation.md)
- [MIDI常駐・バックグラウンド・録音許可 / Permissions](docs/permissions.md)
- [メニューバーアプリ / Menu bar app](docs/app.ja.md)
- [コマンドライン / Command line](docs/cli.md)
- [Logic Proでの使用 / Using with Logic Pro](docs/logic-pro.md)
- [トラブルシューティング / Troubleshooting](docs/troubleshooting.md)
- [動作条件・既知の制約 / Compatibility](docs/compatibility.md)
- [構成・開発 / Development](docs/development.md)
- [リリース作成 / Releasing](docs/releasing.md)
- [変更履歴 / Changelog](CHANGELOG.md)

## ライセンス

独自コードと文書（sawada256とこのフォークの追加分）は [MIT](LICENSE) です。同梱ファームウェアはMITの対象外です。[第三者に関する表示](THIRD_PARTY_NOTICES.md)と[ファームウェア説明](firmware/README.md)をご確認ください。制御バイトの構成は、Linuxの `snd-usb-caiaq` とOpenA8DJからプロトコル知識として得たもので、コードは使用していません。

このフォークの土台となったドライバーを公開した [sawada256](https://github.com/sawada256/Audio8DJ-Mac-Driver) と、Audio 8 DJの制御を解明した [OpenA8DJ](https://github.com/fersantxez/OpenA8DJ) に感謝します。
