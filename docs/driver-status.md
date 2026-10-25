# 8Cetra driver status

This file is the **editable source of truth** for the list the app shows in **Help ▸ Driver Status**
(the Song Info modal's "i" button). Edit it and restart 8Cetra — no rebuild is needed. The packaged app
ships this same file beside `8Cetra.exe`; a development run reads it from this path.

How to edit:

* `## Name` starts a group (the music-system family).
* `### Game — ゲーム名` starts one entry. The game title may be written once (English only) or with
  ` — ` between the English and Japanese forms.
* `en: ...` is the English status sentence and `ja: ...` the Japanese one. Either may be omitted; the
  other language is then used for both.
* Keep one `en:`/`ja:` line per entry. Long sentences wrap fine in the app.

## Akao

### Final Fantasy 1/2/3 FC/NES — ファイナルファンタジー 1/2/3 FC/NES
en: mid to near completion, still issues / volume issues / sfx extraction issues
ja: ほぼ完成に近づいていますが、音量と効果音の抽出に問題が残っています

### Final Fantasy 4/5/6 SFC/SNES — ファイナルファンタジー 4/5/6 SFC/SNES
en: mid to near completion, still issues / sfx extraction issues
ja: ほぼ完成に近づいていますが、効果音の抽出に問題が残っています

### Chrono Trigger SNES — クロノ・トリガー SNES
en: mid to near completion, noise issues / sfx not perfect yet
ja: ほぼ完成に近づいていますが、ノイズと効果音に問題が残っています

### Final Fantasy 7 — ファイナルファンタジー VII
en: near completion, needs deep audit
ja: 完成に近づいています。詳細な監査が必要です

### Final Fantasy 8 — ファイナルファンタジー VIII
en: near completion, needs deep audit
ja: 完成に近づいています。詳細な監査が必要です

### Final Fantasy 9 — ファイナルファンタジー IX
en: mid to near completion, needs deep audit to find issues
ja: ほぼ完成に近づいています。問題を見つけるための詳細な監査が必要です

## Suzuki SNES

### Seiken Densetsu 2 SNES — 聖剣伝説2 SNES
en: mid to near completion, still issues with echo and some songs have corrupted pitches and sequences or using wrong samples
ja: ほぼ完成に近づいていますが、エコーに問題があり、一部の曲では音程やシーケンスが壊れていたり、間違ったサンプルが使われていたりします

### Seiken Densetsu 3 SNES — 聖剣伝説3 SNES
en: mid to near completion, still issues with echo and some songs have corrupted pitches and sequences or using wrong samples
ja: ほぼ完成に近づいていますが、エコーに問題があり、一部の曲では音程やシーケンスが壊れていたり、間違ったサンプルが使われていたりします

### Super Mario RPG — スーパーマリオRPG
en: mid to near completion, still issues with echo and some songs have corrupted pitches and sequences or using wrong samples. Missing pitch slides
ja: ほぼ完成に近づいていますが、エコーに問題があり、一部の曲では音程やシーケンスが壊れていたり、間違ったサンプルが使われていたりします。ピッチスライドが未対応です

## N-SPC

### Super Mario World SNES — スーパーマリオワールド SNES
en: very beta and not working fully yet, bad sequences
ja: かなりベータ版で、まだ完全には動作しません。シーケンスに問題があります

### Super Mario All-Stars SNES — スーパーマリオコレクション SNES
en: very beta and not working fully yet, bad sequences
ja: かなりベータ版で、まだ完全には動作しません。シーケンスに問題があります

### ActRaiser 1 and 2 — アクトレイザー 1・2
en: very beta and not working fully yet, bad sequences and tuning
ja: かなりベータ版で、まだ完全には動作しません。シーケンスとチューニングに問題があります

## Sony SEQ/VAB

### Final Fantasy 1/2 PS1 — ファイナルファンタジー 1/2 PS1
en: mid to near completion, needs deep audit to find issues
ja: ほぼ完成に近づいています。問題を見つけるための詳細な監査が必要です

## TOSE SNTp

### Chrono Trigger PSX — クロノ・トリガー PSX
en: near completion. No output driver, mapped to FF9
ja: 完成に近づいています。出力ドライバーはなく、FF9 にマッピングされています

## Nintendo DS (SDAT)

### Final Fantasy 3/4 DS — ファイナルファンタジー III/IV DS
en: mid to near completion, needs deep audit to find issues. Maps to FF9 driver
ja: ほぼ完成に近づいています。問題を見つけるための詳細な監査が必要です。FF9 ドライバーにマッピングされています

### Chrono Trigger DS — クロノ・トリガー DS
en: mid to near completion. Needs deep audit. Maps to FF9 driver
ja: ほぼ完成に近づいています。詳細な監査が必要です。FF9 ドライバーにマッピングされています
