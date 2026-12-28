[English](README.md) | **日本語**

# 8Cetra

ゲーム音楽のためのシーケンサー & サウンドドライバツールです。対象は、このツリーが対応する
コンソール系譜 — NES/2A03、スーパーファミコン AKAO と N-SPC、Nintendo 64 Audioseq、
メガドライブ / 32X / セガCD、GameCube/Wii JAudio (現時点では GameCube ディスク)、
PlayStation AKAO/PSF (FF7–FF9) と PS2/SPU2、
NDS/Nitro 2SF、そして Impulse Tracker モジュールです。**8 はオクターブ記号**であり、
バージョンではありません。FF7 は最初の形式であって定義ではありません: AKAO は読み込む形式の
ひとつであり、**再生は選択中の出力ドライバに従います** — PlayStation SPU は複数あるエンジンの
ひとつです。

お手持ちのファイル — PSF / MiniPSF セットとその `.psflib` サンプルライブラリ、SNES ROM や
`.spc` スナップショット、NES ROM、N64 ROM や `.miniusf`/USF セット、メガドライブ/32X ROM
(`.md`/`.32x`)、Sonic CD の `.iso` や `.vgm`/`.vgz`、GameCube/Wii の展開済み
ツリーや `.gcset`、ISO/GCM/RVZ ディスクイメージ、NDS 2SF、IT モジュール — を読み込み、
楽曲を単一の正規化された編集可能モデルへデコードし、ツーペインのピアノロールシーケンサとして
表示し、選択中の出力ドライバ自身のエンジンでオリジナルのサンプルを使って再生し、編集結果を
そのドライバのライタで、あるいは WAV として書き出します。

最も重要な制約は **忠実性** です。編集は、元のバイト列へ正確に再エンコードできるモデル上で
行われるため、手を加えていない楽曲はバイト単位で完全にラウンドトリップします。

## ダウンロード

**8Cetra 0.8.25** (2026-12-28 リリース)。リリースページから取得し、隣の `.sha256` で検証してください:

- **Windows:** `8Cetra-0.8.25-win64.zip` (または `dist/8Cetra` のポータブルフォルダ) — 解凍して `8Cetra.exe` を実行してください (署名なしのため SmartScreen の警告が 1 回表示されます)。
- **macOS (x86_64):** `8Cetra-0.8.25-macos-x86_64.zip` — 解凍して `8Cetra.app` を開いてください (未署名バンドルのため、初回は右クリック ▸ 開く)。

リリースノート: [docs/releases/0.8.25.md](docs/releases/0.8.25.md)、自動更新 (Windows): ヘルプ ▸ Check for Updates (docs/146)。macOS 版には自動インストーラーがないため、更新は手動ダウンロードになります。

## バグ報告と機能リクエスト

**ヘルプ ▸ バグを報告** を選ぶと、ビルド情報がクリップボードにコピーされ、GitHub の
[不具合報告フォーム](https://github.com/matvtssf/8Cetra/issues/new?template=bug_report.yml)が開きます。
バージョン (ヘルプ ▸ 8Cetra について)、形式ドライバ、タブ、行った操作、期待した結果を添えてください。
曲名だけでも調査を始められます。**ROM、PSF/MiniPSF セット、`.psflib`、その他のゲームデータは
添付しないでください。**

機能の要望は **ヘルプ ▸ 機能をリクエスト** から
[機能リクエストフォーム](https://github.com/matvtssf/8Cetra/issues/new?template=feature_request.yml)
を開けます。

## スクリーンショット

| 背景 (曲未読込) | シーケンサ / ピアノロール | インストゥルメント / エンベロープ | 曲情報 (Wii -> FF7 変換) |
|---|---|---|---|
| ![8Cetra Background](docs/images/8cetra-background.png) | ![8Cetra Sequencer](docs/images/8cetra-sequencer.png) | ![8Cetra Instruments](docs/images/8cetra-instruments.png) | ![8Cetra Song Info](docs/images/8cetra-song-info.png) |

## 動作するもの

これは試作ではなく、実用的なデスクトップアプリケーションです。以下に挙げる全形式を読み込め、この
ツリー同梱のゲートスイートで検証されています (`docs/STATE.md` 参照): FF7 の全 90 曲に加え、
SNES・NES・N64・メガドライブ/32X/セガCD・GameCube/Wii・PS1・PS2・NDS・トラッカー形式。各ファミリの資料は
[docs/README.md](docs/README.md) に索引されています。

| | |
|---|---|
| **読み込み** | PSF1 コンテナ、`_lib` チェーン、オーバーレイの平坦化、AKAO のデコード (PSX VERSION_1_0/2/3_1/3_2、SNES V1/V3/V4、NES FF1–FF3)、PlayStation ディスクイメージ (ISO9660 `.iso`/`.bin`/`.cue`/`.img`)、N64 Audioseq/MML (`.n64` ROM、`.miniusf`/USF セット)、メガドライブ / 32X ROM (`.md`/`.32x`: ゲーム自身の SMPS・MUCOM・Mucom-MD・Ancient 68k/Z80 ドライバー — ソニック 1/2/3 & ナックルズ、カオティクス、ベア・ナックル 1–3 — 曲＋効果音カタログ、実 DAC サンプル)、Sonic CD `.iso` (SNCBNK バンク、元の SMPS-PCM ドライバーと PCM 効果音)、明示的な VGM/VGZ 取り込み、GameCube/Wii JAudio (GameCube ディスク: `.gcset`、展開済みツリー、ISO/GCM/RVZ)、PSF2/SPU2 (FFX)、2SF/SDAT (NDS)、SMD/WDS (Xenogears、Final Fantasy Tactics)、MIDI、Impulse Tracker、RSN/RAR/ZIP 形式 SPC アーカイブ、バイト単位で正確なラウンドトリップ |
| **インポート** | FF4–FF6 は SNES ROM または `.spc` から、FF1–FF3 は NES ROM から、FF8/FF9 は各 PSF セットから、N64 は ROM または USF セットから、GameCube/Wii は展開済みツリー・`.gcset`・ディスクイメージから。さらに上記 **読み込み** の形式 |
| **再生** | 選択中の出力ドライバ自身のエンジン — PS1 SPU、SNES S-DSP、NES 2A03、N64 RSP、GameCube DSP、PS2 SPU2、メガドライブ YM2612/PSG、セガCD RF5C164、32X PWM、あるいは NDS/IT のソフトウェアミキサ — と実サンプルバンク、曲ごとのテンポマップ、回数指定ループ、ビブラート、トレモロ、トラックごとのエコーとシーケンス自身のリバーブプリセット、ファイル自身が持つ `length` と `fade` |
| **編集** | ノートをドラッグして音高を変更、端をドラッグして長さを変更、トラックまたは曲単位の移調、ノートの挿入と削除、拍子の変更、テンポの設定、無制限の undo/redo |
| **書き出し** | PSF (オリジナルとバイト比較可能)、SPC (FF4/5/6、RD、N-SPC、CT)、PSF2 (FFX)、N64 シーケンスファイル、VGM (Genesis/32X: YM2612 FM/DAC、PSG、RF5C164、PWM)、IT モジュール、WAV (24チャンネル超の書き出し対応) — いずれも選択中のターゲット自身のライタが再生と同じ経路で書き出します (GameCube セットはライタが未実装で、名前付きの拒否になります) |
| **インターフェース** | ツーペインのアレンジメント / 譜面ビュー、再生ヘッド同期のポップアウト Piano Roll / Effect Rack ウィンドウ、トランスポートリボン、シークルーラー、スクロールバー、サイドレールタブ (曲未読込時は非表示)、ハイライト再生対応の Song List モーダルとサイドバーペイン、環境設定 (オーディオデバイス/バックエンド、MCP サーバ、VST) |
| **言語** | 英語と日本語に対応 (完全)。F2 で切り替え |
| **設定** | ウィンドウ位置、言語、コードページ、オーディオデバイス、最後に開いた曲を `%APPDATA%\8Cetra\settings.txt` (Windows) または `~/Library/Application Support/8Cetra/settings.txt` (macOS) に保存 |

## まだ動作しないもの

誇張した README は、存在しないより悪いため、率直に記載します。

- **GameCube/Wii JAudio の書き出しライタは未実装です。** GameCube/Wii の曲は読み込み・再生・
  編集・他ターゲットや WAV への変換は可能ですが、`.gcset`/JAudio イメージへの書き戻しは名前付きで拒否されます。
- **日本語入力 (IME) は未実装です。** 日本語インターフェースは正しく表示されますが、
  テキスト欄に日本語を入力することはできません。

## フィクスチャはご自身で用意してください

このリポジトリには音楽・サンプル・ゲームデータは **一切** 含まれていません — PSF セット、ROM、
`.spc`、`.gcset`、2SF、モジュールのいずれも。FF7 の楽曲とそのサンプルバンクは Square Enix の
財産であり、オリジナルのサンプル素材の多くは市販のサンプルライブラリに由来します。テスト用
フィクスチャとしてさえ、いかなる形でも再配布しません。代わりにハッシュのマニフェストを同梱しています。

FF7 の PSF セットとその `.psflib` を `FF7PSF/` に置いてください (git の管理外です)。

```
FF7PSF/
  Final Fantasy 7.psflib
  101 The Prelude.minipsf
  102a Opening ~ Bombing Mission.minipsf
  ...
```

ディレクトリ名はテストにとって重要です。テストは `FF7PSF/` を参照し、フィクスチャを
見つけられないテストは合格せず **明示的にスキップ** します。アプリケーションも
`FF7PSF/` で起動し、その後は最後に開いたフォルダを記憶します。ファイルが別の場所にある
場合は、アプリを起動してサイドバーの **Folder...** を使うか、コマンドラインでフォルダを
渡してください。

他のゲームのファイルも同じ方法で、**Folder...** またはコマンドラインから開けます: SNES ROM
(`.smc`) と `.spc` スナップショット、NES ROM、FF8/FF9 の PSF セット、N64 ROM と
`.miniusf`/USF セット、GameCube/Wii の展開済みツリー、`.gcset` または ISO/GCM/RVZ イメージ、
NDS 2SF セット、IT モジュール。このデータもここでは一切配布しません。

フィクスチャを必要とするテストは、それが無いとき **明示的にスキップ** し、スキップされた
テストが合格として報告されることは決してありません。

## ビルド

C++20 コンパイラと CMake 3.20 以上が必要です。zlib は存在すればシステムのものが使われ、
無ければ configure 時に固定バージョンが取得されます。

デスクトップアプリケーションは `ui/` にある **Qt 6 シェル** です。Qt 6 キットが必要です。PowerShell から
正規のツリー (`build-ui`) でビルドしてください。このマシンでは `tools/devshell.ps1` が
`cl`/`cmake`/`ninja` を `PATH` に通します (`vcvars*.bat` や `.cmd` は使わない — AGENTS.md §7):

```powershell
. .\tools\devshell.ps1
cmake -S . -B build-ui -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64
cmake --build build-ui --parallel
```

`ui/CMakeLists.txt` は Qt 6 キットが見つからない場合、configure を失敗させずに自身を
スキップします。そのため、コアとゲートだけをビルドして実行したいマシンでも問題ありません。
`app/audio/` のオーディオバックエンドは両者から独立しており、存在すれば常にビルドされます。

アプリケーションは Windows では `build-ui/ui/akseq-qt.exe` (Qt はビルド時に隣へ配置されます)、
リリース版は `dist/8Cetra/8Cetra.exe` です。引数なしで起動すると、最後に使用したフォルダ
(初回は `FF7PSF/`) を開きます。楽曲ファイルを渡すことも、`--folder` でフォルダを渡すこともできます。

```powershell
build-ui/ui/akseq-qt.exe "D:/games/ff7-psf/101 The Prelude.minipsf"
build-ui/ui/akseq-qt.exe --folder "D:/games/ff7-psf"
```

Windows では PowerShell を使ってください。`run-cetra.cmd` と `vcvars64.bat` は使いません
(AGENTS.md §7): `. .\tools\devshell.ps1` でツールチェーンを `PATH` に通し、
`cmake --build build-ui --parallel` が唯一のビルド手順です。リリースは同じツリーから
`tools/package_dist.ps1 -BuildDir build-ui` で作成します。

### 引退した Win32 シェル

`legacy/win32-shell/main.cpp` (521,910 B) がオリジナルの生 Win32/GDI シェルです (監査 UI-26 で `app/` から
移動)。`app/` には WASAPI オーディオバックエンドのみが残っています。**既定ではビルドされません**。
Qt シェルがこれを置き換えました。移植の監査可能性を保つために残してあり、要求に応じてビルドできます。

```powershell
cmake -S . -B build-legacy -DAKSEQ_BUILD_WIN32_SHELL=ON
```

### テストの実行

```powershell
ctest --test-dir build-ui --output-on-failure
```

`tools/devshell.ps1` でツールチェーンを `PATH` に通してから実行します。`ctest` が利用できる場合、
`ctest --test-dir build-ui --output-on-failure` はテストごとの出力が得られる同じものです。
なお CMake は `ctest` を `cmake` の *隣* にインストールするため、CMake をフルパスで
呼んでいる場合、`ctest` は同じディレクトリにあり `PATH` には通っていない可能性があります。

`tools/verify_both.ps1` は Release と Debug の **両方** を別々のディレクトリにビルドして
テストします。両方の構成が合格する必要があります。片方でしか成り立たない検査は検査では
ありません。

アプリケーション自体のスモークテストもあります。ゲートはどれもアプリを実行しないためです。
ゲートはコアを対象にしており、`ui/` に潜むバグはゲートからは見えません。

```sh
pwsh -File tools/smoke_app.ps1
```

これは **Debug** ビルドを、ユーザが通りうるあらゆる経路 — 編集、移調、ミュートとソロ、
ミキサー、2 つのズーム操作、言語とコードページのキー、曲の切り替え、スクロール — を通して
駆動し、アプリケーションが落ちるかアサーションを報告したら失敗します。あえて Debug を
使うのは、イテレータ検査が有効なのがこのビルドであり、同じ手順を Release で流しても何も
証明できないからです。これにより、Release が隠していた実際の範囲外読み取り (ノートを削除
してから移調した際の `events[-1]`) が発見されました。

## 使い方

すべてクリックできます。右ペイン上部のトランスポートリボンには、再生/停止、undo、redo、
**Export WAV**、**Export PSF** のボタンがあります。サイドバーの **Folder...** で別の楽曲
ディレクトリを選択できます。

**Export PSF は PS1 時代の名前を残していますが、PSF 専用ではありません:** 選択中の出力
ドライバ自身のライタを実行するため、書き出されるのはそのドライバの形式です — PS1 系なら
MiniPSF、SNES ライタなら `.spc`、PS2 なら PSF2、N64 ならシーケンスファイル、IT ならモジュール。
ライタがまだ無いターゲットは、PSF を書かずに名前付きで拒否します。

出力ドライバは曲ごとのターゲットです: **Song Info ▸ Current Driver System ▸ Change** で選び
(New Song ダイアログや MIDI/マッピングのターゲットも同じ一覧を使います)、どの一覧も
NES → SFC/SNES → PSX → PS2 → NDS → PC のリリース順に並び、PlayStation 優先ではありません (docs/164)。

**一部のコントロールは表示自体が操作対象であり、これは自明ではありません。アプリ内で
`F1` を押すと**、以下と同じ一覧がピアノロール上に表示されます。

| クリック対象 | 動作 |
|---|---|
| **BPM** の数値 | テンポを入力し Enter (Escape で取り消し) |
| **拍子** (`4/4`) | 対応する拍子を順に切り替え |
| ピアノロール上の **ルーラー** | その位置へシーク。ドラッグでスクラブ |
| アレンジメントの **トラック行** | 譜面ペインで編集するトラックを選択 |

### キーボード

| キー | 動作 |
|---|---|
| `Space` | 再生 / 停止 |
| `Insert` | 選択位置の前にノートを挿入 (長さは前のノートから取る) |
| `Delete` | 選択したノートを削除 (長さは前のノートに戻す) |
| `[` / `]` | 選択範囲を半音下げる / 上げる。`Shift` 併用で曲全体 |
| `Ctrl+Z` | undo (`Ctrl+Shift+Z` と `Ctrl+Y` は redo) |
| `Ctrl+S` | 編集した曲を書き出し (**Export PSF** の経路 — 選択中ドライバ自身の形式) |
| `N` | 再生ヘッドのスナップを切り替え: オフ → 拍 → 小節 |
| `L` | この曲のループを切り替え |
| `M` | 選択トラックのミュート / 解除 |
| `S` | 選択トラックをソロ (またはソロ解除)。`Ctrl+S` は書き出しのまま |
| `F1` | コントロール一覧を表示 (`F1` または `Escape` で閉じる) |
| `F2` | 言語を切り替え: 英語 ↔ 日本語 |
| `F3` | タグのコードページを切り替え: システム → Shift-JIS → UTF-8 |
| `Ctrl` `+` / `-` | 譜面ペインをズーム。`Ctrl+Shift` はアレンジメントをズーム |
| `Ctrl` `0` | 譜面をペインに合わせる |
| 矢印、`PgUp`/`PgDn` | スクロール |
| `Home` | 曲の先頭へ戻る |

## コマンドラインツール

```sh
# 1 つのファイルを検査: ヘッダ、PS-X EXE フィールド、タグ、`_lib` チェーン、平坦化後の配置
build/tools/psfinfo.exe "FF7PSF/101 The Prelude.minipsf"

# ディレクトリ内の全 MiniPSF に対してコンテナを検証
build/tools/psfinfo.exe --verify FF7PSF

# デコード診断、テンポマップ、カバレッジ、レンダリング、編集操作
build/tools/psfinfo.exe --coverage FF7PSF
build/tools/psfinfo.exe --tempo "FF7PSF/101 The Prelude.minipsf"
build/tools/psfinfo.exe --render "FF7PSF/101 The Prelude.minipsf" 0
```

`psfinfo --help` がすべてのモードを列挙します。名前は出発点になった PSF コンテナに由来しますが、
N64 と NDS のインポート/レンダリング用シーム (`--n64-*`、`--nds-*`) も備えています。ツールと
アプリケーションは同じコアを共有しているため、片方の修正は両方の修正になります。

## 構成

```
core/       エンジン: UI もツールキット型も含まない
  include/akseq/psf/     PSF1 コンテナ (読み書き)
  include/akseq/codec/   ファミリごとのデコーダとエンコーダ (AKAO、PSX、SMD、N-SPC、S-DSP、
                         2A03、N64、GC JAudio、SPU2、NDS、Impulse Tracker)
  include/akseq/play/    Player とドライバごとの再生エンジン (SPU、S-DSP、2A03、RSP、GC DSP、
                         SPU2) および各サンプルバンク
  include/akseq/edit/    編集操作と undo スタック
  include/akseq/view/    ピアノロールと曲配置のジオメトリ
  include/akseq/loc/     ローカライズ
ui/         8Cetra デスクトップアプリケーション (Qt 6 シェル)
app/audio/  WASAPI/ASIO (Windows) および CoreAudio (macOS) オーディオバックエンド
legacy/     引退した Win32 シェル (既定ではビルドされません)
tools/      コマンドラインフロントエンド
tests/      ゲート
locales/    en.txt と ja.txt。ユーザに見えるすべての文字列の唯一の出典
docs/       設計ドシエ — まず docs/README.md を読んでください
```

## ドキュメント

[docs/README.md](docs/README.md) から始めてください — すべての文書を一度だけ、形式ファミリ別に
状態スタンプ付きで列挙し、一次資料に対して確認した主張と記憶だけの主張を区別した索引です。
以前この索引が持っていた決定ログと検証ログは `docs/archive/` に移りました
([archive/README-pre-taxonomy-2026-11-07.md](docs/archive/README-pre-taxonomy-2026-11-07.md))。

何かを変更する前に読む価値のある文書が 2 つあります。`docs/03-architecture.md` は、これが
エミュレータではなく再合成器である理由を説明し、`docs/04-verification-and-testing.md` は
スキップされたテストが決して合格にならないという規則を説明しています。

各ドライバーが実際に何をできるか — どの出力ライターがあるか、どれが再生専用か、再生エンジンと
ボイス数、マルチサンプル対応、そしてエフェクトの格納先表があらゆる事実をどこから得ているか — は
[docs/247-effects-destination-capability-audit.md](docs/247-effects-destination-capability-audit.md)
で監査しています。

## ライセンス

8Cetra は [MIT ライセンス](LICENSE) で公開されています。

アプリケーションは **Qt 6** をリンクします。The Qt Company は Qt を GNU LGPL v3 などの
条件で提供しています。ここでは修正なしの動的リンクライブラリとして使用しており — Qt の
DLL は実行ファイルの隣に置かれ、互換性のあるビルドに差し替え可能です — Qt のソースは
<https://download.qt.io/> から入手できます。PSF の圧縮には **zlib** (Jean-loup Gailly と
Mark Adler) を、それ自身の寛容なライセンスの下で使用しています。サードパーティの通知は
パッケージの `third-party/` フォルダに同梱されます。

## 謝辞

**フォーマットとハードウェア。** PSF フォーマットは
[Neill Corlett](https://github.com/neillcorlett) によって作成・文書化されました。
PlayStation ハードウェアの資料は nocash の [psx-spx](https://problemkaputt.de/psx-spx.htm)、
NES ハードウェアの資料は [NESdev wiki](https://www.nesdev.org/wiki/APU) です。
**メガドライブ / セガCD / 32X** の知識は、[Sonic Retro の逆アセンブリ](https://github.com/sonicretro)
（s1disasm、s2disasm、skdisasm、scddisasm、smps-rips）、mstan 氏の Sonic 再コンパイルプロジェクト
（[SonicTheHedgehogRecomp](https://github.com/mstan/SonicTheHedgehogRecomp)、
[SonicTheHedgehog2Recomp](https://github.com/mstan/SonicTheHedgehog2Recomp)、
[sonic3andknucklesrecomp](https://github.com/mstan/sonic3andknucklesrecomp)、
[SonicCDRecomp](https://github.com/mstan/SonicCDRecomp)、
[segagenesisrecomp](https://github.com/mstan/segagenesisrecomp)）、YuutaTsubasa 氏の
[ChaotixRecompiled](https://github.com/YuutaTsubasa/ChaotixRecompiled)、ValleyBell 氏の SMPSPlay、
[VGMPlay](https://github.com/vgmrips/vgmplay) に由来します。vgmrips.net の VGM/VGZ キャプチャは
ノートとレジスタタイミングのテスト用オラクルとしてのみ使用し、ゲーム再生は ROM/ISO 自身の
ドライバー・シーケンス・サンプルテーブルを読み込みます。

**AKAO。** デコードの知識は、第一の機械可読参照である
[VGMTrans](https://github.com/vgmtrans/vgmtrans) (zlib) と、Qhimm コミュニティの FF7 サウンド
ドキュメントに由来します。`_lib` チェーンのアルゴリズムは PSF 仕様に従っており、
Christopher Snowhill による [psflib](https://github.com/kode54/psflib) (MIT) がその有用な
独立した参照実装です。完全な一覧とライセンス状況は `docs/02-formats-psf-akao.md` §2.7 を
参照してください。

**他人の成果から導いたコード。** これらは読んだだけではなく、移植あるいは転記として今も
ソースに残っているため、上記の参照資料とは別に挙げます:

- SPU の**リバーブ DSP** は Neill Corlett 氏の PeOPS リバーブの移植で、その8つのダウンサンプリング
  係数も同氏のものです。そのプレイヤーのライセンスは確認できていないため、これは満たされた義務
  ではなく**未解決**の義務として扱ってください;
- リバーブのディレイ演算の参照実装は Michael Panzlaff 氏の
  [lv2-psx-reverb](https://github.com/ipatix/lv2-psx-reverb) (ISC) です;
- **ノイズ生成器**の LFSR と波形テーブルは pcsx-r が導出し DuckStation が搭載しているものです;
- VGMTrans の AKAO ソースは zlib のもとで `tools/vgmref/` に転記しています;
- **NES デコーダ**は、[Disch 氏の FF1 逆アセンブリ](https://github.com/Entroper/FF1Disassembly)と
  [Quantam 氏の FF2/FF3 仕様](https://github.com/TheRealQuantam/RetroDocs)から、ドライバ自身の
  ルックアップテーブルをそのままコピーして含んでいます;
- **メガドライブ / セガCD の 68000 と Z80 インタプリタ**は、
  [ChaotixRecompiled](https://github.com/YuutaTsubasa/ChaotixRecompiled)（Copyright (c) 2026
  YuutaTsubasa）の MIT ライセンスコードで、ゲーム自身のサウンドドライバーを実行するために使います;
  ライセンス全文は該当ソースの隣とパッケージの `third-party/` 通知に同梱しています。

「8Cetra について」の謝辞も同じ内容を述べています。両者が食い違った場合、正しいのは
`core/` のファイル先頭のコメントであり、両方とも誤りです。

**検証。** 再生は BRR890 氏の [PSF SPU Player](https://github.com/brr890/PSF-SPU-Player)
(GPL-2.0-or-later) との比較で測定しました。MML の方言を確定させた AKAO MML コンパイラも
同氏の提供によるものです。SNES と NES の挙動は [Mesen 2](https://github.com/SourMesen/Mesen2)
エミュレータ (GPLv3) で測定し、PSX のチップ挙動は DuckStation と vgmstream と突き合わせました。
NES の研究は
[Disch 氏の FF1 逆アセンブリ](https://github.com/Entroper/FF1Disassembly)、GilGalad75 氏の
ドライバ再構築、そして [Quantam 氏の FF2/FF3 仕様](https://github.com/TheRealQuantam/RetroDocs)
に基づいています。
メガドライブ・セガCD・32X のタイミングは、VGM/VGZ キャプチャをオラクルとして比較し、
VGMPlay のデコードとも照合しました。

**依存。** [Qt 6](https://www.qt.io/) (LGPLv3) と [zlib](https://zlib.net/)。UI の滑らかな
操作の手法は [SoundCraft](https://github.com/storytold/soundcraft) (MIT/Apache-2.0) を
参考にしました。

8Cetra はファンメイドのツールであり、スクウェア・エニックスと提携または承認の関係は
ありません。Final Fantasy は株式会社スクウェア・エニックス・ホールディングスの商標です。
ゲームの楽曲・サンプル等の著作物はここには一切含まれていません。ご自身のファイルを
ご用意ください。
