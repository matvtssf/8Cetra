[English](README.md) | **日本語**

# Akao Sequencer

Final Fantasy VII のオリジナル PlayStation サウンドトラックのための音楽エディタです。

お手持ちの PSF / MiniPSF ファイルとその `.psflib` サンプルライブラリを読み込み、AKAO
シーケンスを編集可能な譜面へデコードし、ツーペインのピアノロールシーケンサとして表示し、
オリジナルのサンプルバンクを使ってエミュレートされた PlayStation SPU で再生し、編集結果を
正しい PSF として、あるいは WAV として書き出します。

最も重要な制約は **忠実性** です。編集は、元のバイト列へ正確に再エンコードできるモデル上で
行われるため、手を加えていない楽曲はバイト単位で完全にラウンドトリップします。

## 動作するもの

これは試作ではなく、実用的なデスクトップアプリケーションです。FF7 の全 90 曲
(96,411 ノート、245,107 イベント、未対応 0 件) に対して検証済みです。

| | |
|---|---|
| **読み込み** | PSF1 コンテナ、`_lib` チェーン、オーバーレイの平坦化、AKAO VERSION_1_0 のデコード、バイト単位で正確なラウンドトリップ |
| **再生** | 実サンプルバンクを用いた SPU エミュレーション、曲ごとのテンポマップ、回数指定ループ、ファイル自身が持つ `length` と `fade` |
| **編集** | ノートをドラッグして音高を変更、端をドラッグして長さを変更、トラックまたは曲単位の移調、ノートの挿入と削除、拍子の変更、テンポの設定、無制限の undo/redo |
| **書き出し** | PSF (オリジナルとバイト比較可能)、WAV (再生と同じ経路を使用) |
| **インターフェース** | ツーペインのアレンジメント / 譜面ビュー、トランスポートリボン、シークルーラー、スクロールバー、フォルダ選択 |
| **言語** | 英語と日本語に対応 (完全)。F2 で切り替え |
| **設定** | ウィンドウ位置、言語、コードページ、最後に開いた曲を `%APPDATA%\AkaoSequencer\settings.txt` に保存 |

## まだ動作しないもの

誇張した README は、存在しないより悪いため、率直に記載します。

- **ビブラートとリバーブはエミュレートされていません。** 90 曲中 88 曲がビブラート
  (`0xB4`、1,463 イベント) を使用し、3 つのリバーブオペコード (`0xC2`、`0xC3`、`0xEA`)
  にまたがる 1,911 イベントが存在しますが、どちらも音声に影響しません。これが最大の
  忠実性の隔たりです。正しく特徴づけるにはオリジナルドライバの挙動が必要で、これは
  リバースエンジニアリングの問題です — `docs/08-playback-fidelity.md` を参照してください。
- **日本語入力 (IME) は未実装です。** 日本語インターフェースは正しく表示されますが、
  テンポ欄に日本語を入力することはできません。
- **FF8 と FF9 の AKAO は対象外です。** SNES (FF4 SPC/ROM) および NES (FF1, FF2, FF3 ROM) のインポートは対応済みです。カスタムサンプルバンクは引き続き対象外です。

## フィクスチャはご自身で用意してください

このリポジトリには音楽・サンプル・PSF のデータは **一切** 含まれていません。FF7 の楽曲と
そのサンプルバンクは Square Enix の財産であり、オリジナルのサンプル素材の多くは市販の
サンプルライブラリに由来します。テスト用フィクスチャとしてさえ、いかなる形でも再配布しません。
代わりにハッシュのマニフェストを同梱しています。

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

フィクスチャを必要とするテストは、それが無いとき **明示的にスキップ** し、スキップされた
テストが合格として報告されることは決してありません。

## ビルド

C++20 コンパイラと CMake 3.20 以上が必要です。zlib は存在すればシステムのものが使われ、
無ければ configure 時に固定バージョンが取得されます。

デスクトップアプリケーションは `ui/` にある **Qt 6 シェル** です。Qt 6 キットが必要で、
CMake にその場所を指定します。

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/gcc_64
cmake --build build
```

`ui/CMakeLists.txt` は Qt 6 キットが見つからない場合、configure を失敗させずに自身を
スキップします。そのため、コアとゲートだけをビルドして実行したいマシンでも問題ありません。
`app/audio/` のオーディオバックエンドは両者から独立しており、存在すれば常にビルドされます。

アプリケーションは Windows では `build/ui/akseq-qt.exe`、その他の環境では
`build/ui/akseq-qt` です。引数なしで起動すると、最後に使用したフォルダ (初回は `FF7PSF/`)
を開きます。楽曲ファイルを渡すことも、`--folder` でフォルダを渡すこともできます。

```sh
build/ui/akseq-qt.exe "D:/games/ff7-psf/101 The Prelude.minipsf"
build/ui/akseq-qt.exe --folder "D:/games/ff7-psf"
```

Windows では、configure・差分ビルド・起動を 1 ステップで行う `run-cetra.cmd` があります。
ビルドに失敗した場合は何も起動しません。`build*/` のバイナリを直接叩くよりもこちらを
推奨します。このワークスペースには複数のビルドディレクトリが溜まっており、古い実行
ファイルが修正済みと誤認された事例が既に一度あります。

Windows では `cl.exe` を `PATH` に通すため、Visual Studio の開発者シェルから configure
してください。CMake も `PATH` に無い場合は Visual Studio に同梱されています —
`Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe` にあり、
`vcvars64.bat` は開発者シェル無しでも動作します。

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64
cmake --build build
```

### 引退した Win32 シェル

`app/` にはオリジナルの生 Win32/GDI シェル (単一の約 10,000 行の `app/main.cpp`) が
入っています。**既定ではビルドされません**。Qt シェルがこれを置き換えました。移植の
監査可能性を保つために残してあり、要求に応じてビルドできます。

```sh
cmake -S . -B build -DAKSEQ_BUILD_WIN32_SHELL=ON
```

### テストの実行

```sh
cmake --build build --target test
```

この形式は `PATH` に `cmake` があれば十分です。`ctest` が利用できる場合、
`ctest --test-dir build --output-on-failure` はテストごとの出力が得られる同じものです。
なお CMake は `ctest` を `cmake` の *隣* にインストールするため、CMake をフルパスで
呼んでいる場合、`ctest` は同じディレクトリにあり `PATH` には通っていない可能性があります。

`tools/verify_both.ps1` は Release と Debug の **両方** を別々のディレクトリにビルドして
テストします。両方の構成が合格する必要があります。片方でしか成り立たない検査は検査では
ありません。

アプリケーション自体のスモークテストもあります。ゲートはどれもアプリを実行しないためです。
ゲートはコアを対象にしており、`app/` に潜むバグはゲートからは見えません。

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
| `Ctrl+S` | 編集した曲を PSF として書き出し |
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

`psfinfo --help` がすべてのモードを列挙します。ツールとアプリケーションは同じコアを
共有しているため、片方の修正は両方の修正になります。

## 構成

```
core/       エンジン: UI もツールキット型も含まない
  include/akseq/psf/     PSF1 コンテナ (読み書き)
  include/akseq/codec/   AKAO のデコードと再エンコード
  include/akseq/play/    Player、SPU、サンプルバンク
  include/akseq/edit/    編集操作と undo スタック
  include/akseq/view/    ピアノロールと曲配置のジオメトリ
  include/akseq/loc/     ローカライズ
ui/         8Cetra デスクトップアプリケーション (Qt 6 シェル)
app/        旧 Win32 シェルおよびオーディオサブシステム
tools/      コマンドラインフロントエンド
tests/      ゲート
locales/    en.txt と ja.txt。ユーザに見えるすべての文字列の唯一の出典
docs/       設計ドシエ — まず docs/README.md を読んでください
```

## ドキュメント

[docs/README.md](docs/README.md) から始めてください。その決定ログは拘束力のある設計判断を
すべて記録しており、検証ログは一次資料に対して確認した主張と、単に記憶しているだけの主張を
区別しています。

何かを変更する前に読む価値のある文書が 2 つあります。`docs/03-architecture.md` は、これが
エミュレータではなく再合成器である理由を説明し、`docs/04-verification-and-testing.md` は
スキップされたテストが決して合格にならないという規則を説明しています。

## ライセンス

未選択です — [docs/06-risks-legal-and-open-questions.md](docs/06-risks-legal-and-open-questions.md)
の `OQ-3` を参照してください。候補となる依存はすべて寛容なライセンス (zlib、MIT、ISC) です。
`LICENSE` ファイルは最初の公開リリース前に追加されます。

## 謝辞

PSF フォーマットは Neill Corlett によって文書化されました。AKAO のデコード知識は
[VGMTrans](https://github.com/vgmtrans/vgmtrans) (zlib) に由来します。`_lib` チェーンの
アルゴリズムは PSF 仕様に従っており、[psflib](https://github.com/kode54/psflib) (MIT) が
その有用な独立した参照実装です。完全な一覧とライセンス状況は
`docs/02-formats-psf-akao.md` §2.7 を参照してください。
