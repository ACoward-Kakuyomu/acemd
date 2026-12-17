# acemd

[English](#english)

acemd は Windows 11 x64 向けの Mega Drive / Genesis と Mega CD / Sega CD のエミュレーターです。

- カートリッジは BIN・MD・GEN と ZIP、ディスクは CUE/BIN と CHD v5 に対応
- キーボードと XInput、3・6 ボタンパッド、整数倍表示とボーダーレス全画面
- SRAM・BRAM、10 個のセーブステート、メモリ検索・チート、機種別のアナログ音声プロファイル

配布 ZIP を書き込み可能なフォルダーに展開して `acemd.exe` を起動するか、[ビルド手順](docs/BUILD.md)に従って実行ファイルを作成します。**File → Open…** でゲームを開きます。Mega CD は先に **File → Setting… → Mega CD BIOS** で対応リージョンの BIOS を登録してください。ROM、BIOS、ディスクイメージは各自で用意してください。

- [使い方・操作・保存データ](docs/USAGE.md)
- [ビルド・テスト・配布 ZIP](docs/BUILD.md)
- [acemd 本体の MIT ライセンス](LICENSE)
- [第三者ソフトウェアとライセンス](THIRD_PARTY_NOTICES.md)

Copyright © 2026 ACoward

## English

acemd is a Mega Drive / Genesis and Mega CD / Sega CD emulator for Windows 11 x64.

- BIN, MD, GEN, and ZIP cartridges, plus CUE/BIN and CHD v5 disc images
- Keyboard and XInput, 3- and 6-button controllers, integer scaling, and borderless fullscreen
- SRAM and BRAM, ten save states, memory search and cheats, and hardware-specific analog audio profiles

Extract the distribution ZIP to a writable folder and run `acemd.exe`, or [build it from source](docs/BUILD.md#english). Open a game with **File → Open…**. Before opening a Mega CD disc, register a BIOS for its region under **File → Setting… → Mega CD BIOS**. Supply your own ROMs, BIOS files, and disc images.

- [Usage, controls, and save data](docs/USAGE.md#english)
- [Build, test, and package](docs/BUILD.md#english)
- [MIT License for acemd](LICENSE)
- [Third-party software and licenses](THIRD_PARTY_NOTICES.md#english)

Copyright © 2026 ACoward
