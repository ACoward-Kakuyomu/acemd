# ビルドとテスト

[English](#english)

Windows x64、Visual Studio 2026 の「C++ によるデスクトップ開発」、x64 用 C++ ATL、Windows SDK、CMake 4.2 以上を用意します。ソースに同梱した依存ライブラリを使用します。

リポジトリのルートで PowerShell から実行します。

```powershell
cmake -S . -B build -G 'Visual Studio 18 2026' -A x64
cmake --build build --config Release -- /nr:false
ctest --test-dir build -C Release --output-on-failure
.\out\Release\acemd.exe
```

Release の Windows 版とコマンドライン版は `out/Release` に出力します。標準テストでは合成 ROM・BIOS・ディスクを生成します。コマンドライン版だけを使う場合は、構成時に `-DACEMD_BUILD_GUI=OFF` を指定します。この場合は x64 用 C++ ATL が不要で、Release の実行ファイルは `build/Release` に出力します。テストをビルドする必要がない場合は `-DBUILD_TESTING=OFF` を指定します。

## 配布 ZIP

Windows 版の Release ビルド後に実行します。

```powershell
cpack --config build/CPackConfig.cmake -C Release -B out
```

`out/acemd-windows-x64.zip` に両方の実行ファイル、起動案内 `README.md`、使い方 `docs/USAGE.md`、ビルド手順 `docs/BUILD.md`、acemd 本体の MIT ライセンス、第三者通知とライセンス本文が入ります。[使い方](USAGE.md) · [MIT ライセンス](../LICENSE) · [第三者ソフトウェア](../THIRD_PARTY_NOTICES.md)

## GitHub Actions とリリース

**Windows x64** はブランチへの push、プルリクエスト、手動実行で起動します。Release ビルドと CTest の成功後、`acemd-X.Y.Z-windows-x64.zip` と `.zip.sha256` を Actions の `acemd-windows-x64` アーティファクトに保存します。

ホストランナー上のテストでは、既定の WASAPI 出力デバイスを必要とする実再生テスト 2 件を除外します。音源処理と WAV 出力のテストは CI でも実行し、実再生テストは音声出力のある Windows で通常の CTest コマンドから実行できます。

1. 公開する版を `CMakeLists.txt` の `project()` に設定し、そのコミットをブランチに push します。
2. 同じコミットの **Windows x64** が成功し、`acemd-windows-x64` の成果物が取得できることを確認します。
3. そのコミットに `vX.Y.Z` タグを付けて push します。たとえば 1.0.0 なら `v1.0.0` です。

タグの push で **Publish Windows release** が起動し、タグと同じコミットの成功済みブランチビルドから ZIP とチェックサムを取得します。SHA-256 と実行ファイルの製品バージョン（例 `1.0.0.0`）の照合に成功すると、両ファイルを GitHub Releases に公開します。成果物が期限切れの場合は、同じコミットのブランチビルドを再実行してから公開ワークフローを再実行します。リリース本文は `.github/release-notes/vX.Y.Z.md` を使い、該当ファイルがなければ `default.md` を使います。

## English

Install Visual Studio 2026 with Desktop development with C++, the x64 C++ ATL component, a Windows SDK, and CMake 4.2 or later on Windows x64. The source tree includes the required third-party libraries.

Run these commands from the repository root in PowerShell.

```powershell
cmake -S . -B build -G 'Visual Studio 18 2026' -A x64
cmake --build build --config Release -- /nr:false
ctest --test-dir build -C Release --output-on-failure
.\out\Release\acemd.exe
```

The Windows and command-line Release executables go to `out/Release`. The standard test suite generates its own ROM, BIOS, and disc fixtures. For a headless build, configure with `-DACEMD_BUILD_GUI=OFF`. This configuration needs no x64 C++ ATL component and puts the Release executable in `build/Release`. To skip building the tests, configure with `-DBUILD_TESTING=OFF`.

### Distribution ZIP

Run this command after building the Windows Release configuration.

```powershell
cpack --config build/CPackConfig.cmake -C Release -B out
```

`out/acemd-windows-x64.zip` contains both executables, a getting-started guide in `README.md`, the user guide in `docs/USAGE.md`, the build guide in `docs/BUILD.md`, the MIT License for acemd, and third-party notices and license texts. [Usage](USAGE.md#english) · [MIT License](../LICENSE) · [Third-party software](../THIRD_PARTY_NOTICES.md#english)

### GitHub Actions and releases

**Windows x64** runs on branch pushes, pull requests, and manual runs. After the Release build and CTest pass, it uploads `acemd-X.Y.Z-windows-x64.zip` and its `.zip.sha256` checksum as the `acemd-windows-x64` Actions artifact.

Hosted CI excludes the two playback checks that require a default WASAPI output device. Audio synthesis and WAV output tests still run in CI. The standard CTest command runs the playback checks on a Windows machine with audio output.

1. Set the release version in `project()` in `CMakeLists.txt` and push the commit to a branch.
2. Wait for **Windows x64** to succeed on that commit and confirm that the `acemd-windows-x64` artifact is available.
3. Tag that commit as `vX.Y.Z` and push the tag. For example, use `v1.0.0` for version 1.0.0.

The tag push starts **Publish Windows release**, which retrieves the ZIP and checksum from a successful branch build of the tagged commit. After checking the SHA-256 and Windows product version (for example, `1.0.0.0`), it publishes both files to GitHub Releases. If the artifact has expired, rerun the branch build for the same commit before rerunning the release workflow. Release notes come from `.github/release-notes/vX.Y.Z.md`, with `default.md` as the fallback.
