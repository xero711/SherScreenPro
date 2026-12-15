# Visual Studio 2022 でビルドする

アプリを編集する場合は、リポジトリ直下の **[SherScreenPro.sln](../SherScreenPro.sln)** を開きます。
このソリューションは x64 専用です。コンパイル、リンク、依存 DLL の配置は [CMakeLists.txt](../CMakeLists.txt) に一本化しています。
ソリューションをビルドしても、アプリやテストは起動しません。

## 初回の準備

Windows x64 上で Visual Studio 2022 の「C++ によるデスクトップ開発」をインストールしてください。
MSVC v143、Windows SDK（10.0.26100.0 推奨）、「Windows 用 C++ CMake ツール」（CMake 3.24 以上）が必要です。
SDK の復元には Git、`tar.exe`（zstd 対応）、インターネット接続も必要です。

**検証済みの開発キットがすでにある場合**は、下の「アプリを実行する」へ進めます。
既存のキットを上書きするために復元スクリプトを使わないでください。

**新しくクローン／展開した場合**、GitHub のソースに通信 SDK の実行ファイル、ライブラリ、ヘッダーは含まれません。
書き込み可能な短めのパスを選び、VS 2022 の Developer PowerShell でリポジトリ直下から実行します。
復元スクリプトはバージョンを固定した依存ソースと OpenSSL パッケージを取得します。VS のビルド中に自動ダウンロードはしません。
公開版と同じ「インターネットで招待テキスト」も使う場合は、最初の CMake 構成前にオプションのヘルパーを \`pwsh -File .\installer\Restore-Cloudflared.ps1\` で準備します。LAN の4桁接続だけなら不要です。

```powershell
Get-Command cmake, git, tar, msbuild
.\tools\restore.ps1
Get-Content .\third_party\rtc-lts\*PROVENANCE.txt
Get-FileHash .\third_party\rtc-lts\bin\*.dll -Algorithm SHA256
```

独自にビルドした `datachannel.dll` はツールの版やビルドパスによって配布元のハッシュと異なる場合があります。
ソースのコミット、サブモジュール、ビルドログ、生成物を確認し、自分が検証したビルドの SHA-256 だけを登録します。
既知の値と一致するキットでは不要です。出所の分からない DLL でエラーを消すためにハッシュを登録しないでください。

```powershell
$pin = (Read-Host 'Verified SHA-256 for your datachannel.dll').Trim().ToLowerInvariant()
if ($pin -notmatch '^[0-9a-f]{64}$') { throw 'Invalid SHA-256' }
if ((Get-FileHash .\third_party\rtc-lts\bin\datachannel.dll).Hash -ne $pin) { throw 'Hash mismatch' }
cmake --preset vs2022-x64 "-DSHER_RTC_SHA:STRING=$pin"
```

この値は `build\vs2022\CMakeCache.txt` のみに保存され、次のビルドでも使われます。OpenSSL のハッシュ検証は変更しません。

## アプリを実行する

1. ルートの `SherScreenPro.sln` を開き、`Debug | x64` または `Release | x64` を選びます。
2. **Ctrl+Shift+B** でビルドします。初回は CMake がプロジェクトを生成します。
3. デバッグは **F5**、デバッグなしの起動は **Ctrl+F5**。実行先は `build\vs2022\<構成>\SherScreenPro.exe` です。DLL は同じフォルダーに置きます。

`SHER1001` は通信 SDK が見つからない場合のエラーです。上記の初回の準備を確認してください。
別の PC やディレクトリに移すときはソースだけをコピーし、`build` や `.vs` はコピーしません。
ソースを追加したら `CMakeLists.txt` の対象と、ルートのプロジェクトおよびフィルターの表示項目を更新してください。
ルートのプロジェクトは Visual C++ の Makefile 形式のため、プロパティの IntelliSense 設定は実際のコンパイル設定を変更しません。

## ライブラリやテストも個別に開く

```powershell
cmake --preset vs2022-x64
cmake --build --preset vs2022-Debug
cmake --build --preset vs2022-Release
```

上記の構成処理で生成する `build\vs2022\SherScreenPro.sln` は、ライブラリとテストを含む開発用のソリューションです。
2 つのビルドプリセットは **アプリとその依存先のみ** をビルドします。テストのバイナリも必要な場合は次のコマンドを使います。

```powershell
cmake --build build\vs2022 --config Release --parallel 4
```

両方のソリューションは同じ出力先を使うので同時にビルドしないでください。
生成されたプロジェクトは直接編集せず、Git にも追加しません。
