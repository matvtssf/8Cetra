// GENERATED FILE - do not edit.
//
// Produced by `tools/locgen` from locales/en.txt and locales/ja.txt, which are the source of
// truth. Edit those and regenerate; `tests/loc_catalog.cpp` fails when this table and the
// catalogs disagree, so a stale copy cannot ship.
#pragma once

#include "akseq/loc/loc.h"

#include <array>

namespace akseq::loc {

inline constexpr std::array<Entry, 51> kCatalog = {{
    {"action.export", "Export PSF", "PSF書き出し"},
    {"action.folder", "Folder...", "フォルダ..."},
    {"action.redo", "Redo", "やり直す"},
    {"action.undo", "Undo", "元に戻す"},
    {"app.songs", "SONGS", "曲一覧"},
    {"app.title", "Akao Sequencer", "Akao Sequencer"},
    {"error.load.failed", "load failed: {detail}", "読み込みに失敗しました: {detail}"},
    {"pane.channel", "{number}", "チャンネル{number}"},
    {"pane.measures", "MEASURES", "小節"},
    {"status.channel.selected", "channel {channel} selected - {count} channels shown", "チャンネル {channel} を選択 - {count} チャンネル表示"},
    {"status.channel.selected.one", "channel {channel} selected - {count} channel shown", "チャンネル {channel} を選択 - {count} チャンネル表示"},
    {"status.channel.toggled", "channel {channel} toggled - {count} channels shown", "チャンネル {channel} を切り替え - {count} チャンネル表示"},
    {"status.channel.toggled.one", "channel {channel} toggled - {count} channel shown", "チャンネル {channel} を切り替え - {count} チャンネル表示"},
    {"status.export.failed", "export failed: {detail}", "書き出しに失敗しました: {detail}"},
    {"status.export.nothing", "nothing to export: no edits yet", "書き出す編集がありません"},
    {"status.export.wrote", "wrote {file} ({bytes} bytes)", "{file} を書き出しました（{bytes} バイト）"},
    {"status.looping.none", "this song has no counted loop", "この曲にはループがありません"},
    {"status.looping.off", "looping off", "ループを無効にしました"},
    {"status.looping.on", "looping on", "ループを有効にしました"},
    {"status.meter.changed", "meter {before} -> {after} (ticksPerBeat {beforeTicks} -> {afterTicks})", "拍子 {before} → {after}（ticksPerBeat {beforeTicks} → {afterTicks}）"},
    {"status.redid", "redid {label}", "{label} をやり直しました"},
    {"status.redo.none", "nothing to redo", "やり直す操作はありません"},
    {"status.selected", "selected track {track}, note {note} (key {key}, tick {tick})", "トラック {track}、音符 {note}（キー {key}、ティック {tick}）"},
    {"status.selected.none", "no note near there", "近くに音符がありません"},
    {"status.selected.snapped", "selected track {track}, note {note} (key {key}, tick {tick}) [snapped]", "トラック {track}、音符 {note}（キー {key}、ティック {tick}）［スナップ］"},
    {"status.snap", "snap: {mode}", "スナップ: {mode}"},
    {"status.stopped", "stopped", "停止しました"},
    {"status.transpose.clickfirst", "click a note first, or use shift+[ and shift+] for the whole song", "先に音符をクリックしてください。曲全体は shift+[ と shift+] です"},
    {"status.transpose.note", "note {note}: key {before} -> {after}", "音符 {note}: キー {before} → {after}"},
    {"status.transpose.nothing", "nothing could move", "移動できる音符がありません"},
    {"status.transpose.refused", "cannot move: {detail}", "移動できません: {detail}"},
    {"status.transpose.song", "song {semitones}: {moved} notes moved, {skipped} skipped", "曲を {semitones} 移調: {moved} 音符を移動、{skipped} はスキップ"},
    {"status.transpose.song.one", "song {semitones}: {moved} note moved, {skipped} skipped", "曲を {semitones} 移調: {moved} 音符を移動、{skipped} はスキップ"},
    {"status.undid", "undid {label}", "{label} を元に戻しました"},
    {"status.undo.none", "nothing left to undo", "元に戻す操作はありません"},
    {"status.zoom.arrangement", "arrangement zoom: {percent}%", "配列ズーム: {percent}%"},
    {"status.zoom.fit", "notation zoom: fit to pane", "譜面ズーム: 画面に合わせる"},
    {"status.zoom.notation", "notation zoom: {percent}%", "譜面ズーム: {percent}%"},
    {"transport.bpm", "{value} bpm", "{value} BPM"},
    {"transport.loop.none", "no loop", "ループなし"},
    {"transport.loop.off", "loop off", "ループ無効"},
    {"transport.loop.on", "loop on", "ループ有効"},
    {"transport.meter.none", "meter n/a", "拍子なし"},
    {"transport.pause", "Pause", "一時停止"},
    {"transport.play", "Play", "再生"},
    {"transport.position", "{elapsed} / {total}", "{elapsed} / {total}"},
    {"transport.snap.beat", "snap beat", "スナップ:拍"},
    {"transport.snap.measure", "snap measure", "スナップ:小節"},
    {"transport.snap.off", "snap off", "スナップなし"},
    {"transport.stop", "Stop", "停止"},
    {"transport.tick", "tick {tick} / {last}", "ティック {tick} / {last}"},
}};

}  // namespace akseq::loc
