# acemd for Windows x64

[English](#english)

acemd は Mega Drive / Genesis と Mega CD / Sega CD のエミュレーターです。

1. ZIP をすべて書き込み可能なフォルダーに展開し、Windows 11 x64 で `acemd.exe` を起動します。
2. Mega CD を使う場合は **File → Setting… → Mega CD BIOS** でディスクのリージョンに合う BIOS を登録します。
3. **File → Open…** またはドラッグ＆ドロップで BIN・MD・GEN・ZIP カートリッジ、CUE、CHD v5 を開きます。CUE/BIN の場合はファイルの構成を保ち、CUE を開きます。

ROM、BIOS、ディスクイメージは各自で用意してください。**F5** でステートを保存、**F6** で読み込み、**F8** で表示倍率を変更、**Alt+Enter** でフルスクリーンを切り替えます。入力の割り当ては **File → Setting… → Input** で確認できます。

設定とセーブデータは実行ファイルと同じ場所の `acemd.sqlite3` に保存します。更新時は acemd を終了し、このファイルを新しい展開先にコピーしてください。

操作、音声設定、保存、対応形式の詳細は同梱の `docs/USAGE.md` を参照してください。ソースからのビルド手順は `docs/BUILD.md` にあります。

同梱の `acemd_headless.exe ROM MASTER_TICKS --frame-hash` は指定時刻まで実行し、完成フレームのハッシュを出力します。acemd 本体の MIT ライセンスは ZIP 直下の `LICENSE`、第三者ライセンスは `THIRD_PARTY_NOTICES.md` と `licenses/` を参照してください。

Copyright © 2026 ACoward

## English

acemd is a Mega Drive / Genesis and Mega CD / Sega CD emulator.

1. Extract the entire ZIP to a writable folder and run `acemd.exe` on Windows 11 x64.
2. For Mega CD, register a BIOS that matches the disc's region under **File → Setting… → Mega CD BIOS**.
3. Use **File → Open…** or drag and drop to open a BIN, MD, GEN, or ZIP cartridge, a CUE file, or a CHD v5 image. Keep the original folder layout for CUE/BIN images and open the CUE file.

Supply your own ROMs, BIOS files, and disc images. Use **F5** to save a state, **F6** to load, **F8** to change the window scale, and **Alt+Enter** to toggle fullscreen. See **File → Setting… → Input** for input bindings.

Settings and saves are stored in `acemd.sqlite3` alongside the executable. To carry them over to a new version, close acemd and copy this file to the new folder.

See the included `docs/USAGE.md` for controls, audio settings, saves, and supported formats. See `docs/BUILD.md` for building from source.

The included `acemd_headless.exe ROM MASTER_TICKS --frame-hash` runs to the specified time and prints the completed frame's hash. The MIT License for acemd is in `LICENSE` at the root of the ZIP. See `THIRD_PARTY_NOTICES.md` and `licenses/` for third-party licenses.

Copyright © 2026 ACoward
