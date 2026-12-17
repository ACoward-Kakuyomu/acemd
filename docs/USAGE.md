# acemd の使い方

[English](#english)

## ゲームを開く

**File → Open…** で対応ファイルを選ぶか、ウィンドウの描画領域にファイルを一つドロップします。ZIP は格納順で最初の対応カートリッジ ROM を開きます。ZIP のファイル名と読み込んだエントリ名は **Help → Game info** で確認できます。CUE/BIN と CHD v5 は直接開きます。CUE/BIN の場合は参照先の BIN とフォルダー構成を保ち、CUE を選びます。

Mega CD の BIOS は **File → Setting… → Mega CD BIOS** で登録します。同じリージョンの BIOS が複数あるときはリストの上から選びます。初回起動時には 1P・2P の 3／6 ボタンを選択します。**File → Edit Button Setting** で変更したパッド種別は次回の **Emulation → Reset** または再読み込みで適用します。

## 操作

| 操作 | キー |
| --- | --- |
| 1P の方向、A／B／C、X／Y／Z、Start／Mode | 矢印、Z／X／C、Q／W／E、Enter／Shift |
| 全力駆動 | F2 |
| ステートスロット選択 | キーボード上段の 1〜9、0（スロット 10） |
| ステート保存／読み込み | F5／F6 |
| FPS 表示／表示倍率 1〜5 倍 | F7／F8 |
| ボーダーレス全画面 | Alt+Enter |
| メモリ検索／チート編集 | F9／Alt+F9 |

**File → Setting… → Input** で 1P・2P のキーボードと XInput の割り当てを変更できます。MD の A／B／C に対応する XInput の既定値は X／A／B です。1P のスティック押し込みは左が全力駆動、右が全画面です。右スティックを倒した状態で、既定では Left Shoulder がセーブ、Right Shoulder がロード、Left Trigger／Right Trigger が前／次のスロットです。

**View** で 4:3 表示とピクセルアスペクト 1:1 を選びます。**File → Setting… → Audio** では MD 本体と Mega CD の音声プロファイルを個別に選び、組み合わせに応じて出力経路を選べます。両方の既定値は **Filter off** です。実験プロファイルは基板回路の近似です。

## 設定とセーブデータ

Windows 版は `acemd.exe` と同じ書き込み可能なフォルダーに `acemd.sqlite3` を作ります。**File → Close Game**、別のゲームへの切り替え、またはアプリ終了時に SRAM・BRAM、パッド種別、チートの変更を保存します。アプリ設定は終了時、ステートとステートタイトルの変更は操作時に書き込みます。**File → State → Manage State** で全 10 スロットの記録日時を確認し、保存済みスロットのタイトルを編集できます。

## コマンドラインと対応範囲

```powershell
.\acemd.exe --bios '.\bios.bin' --disc '.\game.cue'
.\acemd_headless.exe '.\game.md' 26846587 --frame-hash --wav '.\audio.wav'
```

コマンドライン版の数値引数は起動からのマスタークロックの tick 数で、WAV は 48 kHz ステレオ PCM です。Mega CD のディスクは Mode 1 と音声トラックを扱います。Mode 2、親イメージを必要とする CHD、32X、特殊カートリッジの一部は未対応です。

## English

### Open a game

Choose **File → Open…** or drop one supported file onto the game display. For ZIP archives, acemd opens the first supported cartridge ROM in archive order. **Help → Game info** shows the archive and entry names. Open CUE/BIN and CHD v5 images directly. For CUE/BIN, preserve the folder layout and referenced BIN files, then select the CUE file.

Register each Mega CD BIOS under **File → Setting… → Mega CD BIOS**. acemd tries BIOS files of the matching region in list order. Choose a 3- or 6-button controller for each player when opening a game for the first time. Changes made under **File → Edit Button Setting** take effect on the next **Emulation → Reset** or when you reopen the game.

### Controls

| Action | Key |
| --- | --- |
| Player 1 directions, A/B/C, X/Y/Z, Start/Mode | Arrow keys, Z/X/C, Q/W/E, Enter/Shift |
| Fast forward | F2 |
| Select save slot | Top-row 1–9, 0 for slot 10 |
| Save/load state | F5/F6 |
| Show FPS/cycle window scale from 1× to 5× | F7/F8 |
| Borderless fullscreen | Alt+Enter |
| Memory search/cheat editor | F9/Alt+F9 |

Change keyboard and XInput bindings for both players under **File → Setting… → Input**. Mega Drive A/B/C default to XInput X/A/B. Player 1 can press the left stick to toggle fast forward and the right stick to toggle fullscreen. With the right stick tilted, the default state shortcuts are Left Shoulder to save, Right Shoulder to load, and Left Trigger/Right Trigger for the previous/next slot.

Under **View**, choose either the 4:3 screen aspect or the 1:1 pixel aspect. In **File → Setting… → Audio**, select separate MD and Mega CD audio profiles and choose from the output routes supported by that combination. Both profiles default to **Filter off**. The experimental profiles approximate the board circuits.

### Settings and save data

The Windows app creates `acemd.sqlite3` in the writable folder containing `acemd.exe`. **File → Close Game**, opening a different game, or exiting the app writes changes to SRAM, BRAM, controller types, and cheats. The app writes preferences on exit and writes save states and state title changes immediately. **File → State → Manage State** shows timestamps for all ten slots and lets you edit titles for occupied slots.

### Command line and compatibility

```powershell
.\acemd.exe --bios '.\bios.bin' --disc '.\game.cue'
.\acemd_headless.exe '.\game.md' 26846587 --frame-hash --wav '.\audio.wav'
```

The numeric argument to the headless executable is the number of master-clock ticks since startup. WAV output is 48 kHz stereo PCM. Mega CD support covers Mode 1 and audio tracks. Mode 2, CHDs that require a parent image, 32X, and some special cartridges are unsupported.
