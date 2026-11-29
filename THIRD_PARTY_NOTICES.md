# 第三者に関する表示 / Third-party notices

Audio 8 DJおよびNative Instrumentsの名称は各権利者に帰属します。本プロジェクトは独立した非公式互換ドライバーであり、メーカーの公式製品・推奨製品ではありません。

`firmware/audio8dj_firmware.h` は機器用ファームウェアデータです。メーカー由来であり、本プロジェクトが独自に作成したコードではありません。権利は各権利者に帰属し、本プロジェクトのMITライセンスは適用しません。ビルド済み `Audio8DJ.driver` に埋め込まれた同じデータにもこの扱いを適用します。メーカーによる別途の再配布許諾やライセンス文面は本リポジトリに付属していません。

Audio 8 DJ and Native Instruments names belong to their respective owners. This is an independent, unofficial compatibility driver, not an official or endorsed manufacturer release.

`firmware/audio8dj_firmware.h` contains manufacturer-derived device firmware, not original code authored by this project. Its rights remain with the respective rights holders. This project's MIT license does not cover it, including the same bytes embedded in compiled `Audio8DJ.driver` binaries. No separate manufacturer redistribution permission or firmware license text is supplied in this repository.

## hn Audio 8 DJ (this fork)

This fork is based on [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) (MIT, Copyright (c) 2026 sawada256); the original copyright and license remain in `LICENSE`.

The layout of the six Audio 8 DJ control bytes (input mode, ground lift, software lock) and the EP1 READ_IO / WRITE_IO command numbers were taken as protocol facts from:

- Linux `snd-usb-caiaq` (`sound/usb/caiaq/control.c`, `device.c`, GPL-2.0). No code was copied; only the documented byte layout and default values.
- [OpenA8DJ](https://github.com/fersantxez/OpenA8DJ) (MIT, Copyright (c) 2026 OpenA8DJ contributors). No code was copied; the same byte layout and the ground-lift-per-mode preset were used as a reference.
