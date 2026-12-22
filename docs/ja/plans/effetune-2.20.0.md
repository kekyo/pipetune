# EffeTune 2.20.0のネイティブエンジンとPipeTuneへの取り込み

PipeTuneでは、EffeTune 2.20.0のDSP本体を上流のソースのまま使う。PipeWireとの入出力、プリセットの読み込み、CPUに応じた実装の選択は引き続きPipeTuneが担う。

2.19.0の時点で、PipeTuneはEffeTuneがWebAssembly版と共有しているC++のエンジンと各エフェクトをLinux用に直接コンパイルしていた。今回、ビルド対象とファイルごとのコンパイル設定も上流の定義から取得するようにした。[従来のビルド定義][before]、[更新後のビルド定義][after]

## そのまま使える範囲

EffeTune 2.20.0のデスクトップ版では、DSPを呼び出し、音声の入出力を管理する部分もネイティブ化された。ここでは、DSPを呼び出す側をホストと呼ぶ。[公式の更新履歴][history]、[ビルド定義][native]

| 上流の構成要素 | 調査結果とPipeTuneでの扱い |
| --- | --- |
| [DSP本体の`effetune_dsp_core`][dsp] | 音声処理、エフェクトの接続、遅延補正を担う。上流の製品用ソースをCPU別の共有ライブラリに組み込み、[公開C API][abi]を通して呼び出す。テスト専用のコードは除く。 |
| [ホストライブラリの`audio_engine_host`][session] | デバイスを開かず、チャンネル別に並べた浮動小数点の音声をメモリ上で処理できる。Linuxでも無改変でビルドして出力を比較できた。採用にはエンジンの所有方法とプリセットの受け渡し方を変える必要がある。 |
| [デスクトップ版の別プロセス`effetune_audio_engine`][device] | LinuxではminiaudioからPulseAudioやALSAを使う。PipeTuneの仮想出力、複数機器への配分、機器ごとの音量制御には、引き続きPipeWireとWirePlumberを使う。 |

### 公式ホストを組み込む場合の変更点

公式ホストの`Session`は専用のC++オブジェクト`Engine`を作り、[処理経路を管理する`Pipeline`][pipeline]に渡す。一方、PipeTuneは実行時にCPUを調べて共有ライブラリを選び、C APIでエンジンを作る。ライブラリの外からは識別子だけが見える。この識別子や[PipeTuneの関数表][backend]を`Session`に渡す入口はない。ホストを実行ファイルに静的リンクすると、CPU別に選んだDSPとは別にホスト用のDSPも組み込むことになる。

また、公式ホストに渡すのは、エフェクトごとの数値列と、接続順やチャンネルを表すバイナリデータである。EffeTuneでは[JavaScript側][endpoint]がこれらを組み立てる。[ホストの音源・補正データ処理][assets]も変換済みのデータを受け取る。公式ホストを使う場合でも、`.effetune_preset`の解釈、Room EQの測定値からのフィルター設計、SFZ音源の登録先の検索や読み込みは必要になる。

## 2.19.0から反映した変更

[アプリのタグ間差分][delta]に合わせて`deps/effetune`の参照を`v2.19.0`から[`v2.20.0`][release]（`06e29d842006db071fe6f13bca7a6138737b0921`）に進めた。DSP用のタグ`dsp-v0.20.0`とはコミットが異なるが、`dsp/`以下の内容は一致する。上流のファイルには変更を加えていない。

- 登録されているDSPは両版とも117種類で、C APIのバイナリ互換性を示すABI番号も1のままである。15Band PEQ、Tone Control、Tube Simulatorなど27個の`kernel.cpp`の変更と、[チャンネルを対にして処理する共通コード][lanes]などを取り込んだ。
- 手書きのビルド対象から漏れていたスピーカー歪みの測定用コード`speaker_distortion_fit.cpp`も上流の定義に従ってビルドする。PipeTuneで使えるのは、引き続き保存済みの測定による再生時の補正である。
- [対象チャンネルを省略したときの扱い][channel]を上流に合わせた。`--channels 1`でモノラル処理を指定した場合は先頭の1チャンネルに、2チャンネル以上では先頭の2チャンネルにエフェクトがかかる。チャンネルを明示した場合の扱いは従来どおりである。
- [パラメーターの定義][metadata]が変わったのはMIDI専用のSoundFont Playerだけである。調律方式`tu`と調`tk`が加わり、値の数は13から15へ、配置を表すハッシュは`0x25427170`から`0x98b0761b`へ変わった。両方を省略すると平均律とハ長調になる。登録数とABI番号が同じでも、2.19.0の共有ライブラリを選ぶと定義の照合で不一致を検出できる。

117種類のうち、表示専用の解析機能9種類は実行しない。SoundFont PlayerとLive Audio Send／Receiveは有効なときに警告して除外し、前後のエフェクトを処理する。入力音から音符を検出するSoundFont Note Playerでは、引き続き登録済みのSFZ音源を使える。[プリセットの処理][preset]、[上流の音源の説明][players]

## 公式ホストとの比較

[上流のビルド手順][build]でAndroid版にも使われている`ET_AUDIO_ENGINE_HOST_ONLY`を有効にし、Linux x86-64、GCC 13.3でホストだけをビルドした。デバイスもElectronも起動しない。

```sh
cmake -S deps/effetune/native/audio-engine -B build/et220-host-only \
  -DCMAKE_BUILD_TYPE=Release -DET_AUDIO_ENGINE_HOST_ONLY=ON -DBUILD_TESTING=OFF
cmake --build build/et220-host-only --target audio_engine_host
```

比較には、同じ音声を公式ホストの`Session::render`とPipeTuneの`DspPipeline::process`に渡す検証用プログラムを使った。公式ホストには上流の`encodeDspPipelineDescriptor`で作った接続情報と各エフェクトの数値列を渡し、PipeTuneには次のプリセットを読み込ませた。

```json
{
  "pipeline": [
    {"name": "Volume", "parameters": {"vl": -6}},
    {"name": "Tone Control", "channel": "A", "parameters": {"bs": 3, "md": -2, "tr": 5}},
    {"name": "Hard Clipping", "channel": "A", "parameters": {"th": -16, "md": "both", "os": 4}}
  ]
}
```

サンプリング周波数は44.1、48、96 kHz、チャンネル数は1、2、3、6、16の計15通りとした。各条件で257、128、63、1フレームの順に6回繰り返し、ブロック長が変わるときの出力も比べた。ブロック番号を`b`、チャンネル順に並べたバッファ内の添字を`i`とし、どちらも0から数えて`0.48f * sin(0.13 * (i + b * 211))`を入力した。

| PipeTuneで実行した実装 | 比較サンプル数 | 出力の最大絶対差 | 報告遅延（公式／PipeTune） |
| --- | ---: | ---: | ---: |
| Scalar | 226,296 | 0 | 64／64フレーム |
| SIMD baseline | 226,296 | 0 | 64／64フレーム |
| x86-64-v3 | 226,296 | 0 | 64／64フレーム |

公式ホストは`ET_SIMD=OFF`のReleaseビルド、PipeTuneはDebugビルドを使った。x86-64-v4はビルドのみで、検証機のCPUでは実行できない。

### デスクトップ版の最適化による差

デスクトップ版のビルドでは[浮動小数点演算の順序変更を許す最適化][native]も有効になる。そこで、別のビルド先で`ET_AUDIO_ENGINE_HOST_ONLY=OFF`、`ET_AUDIO_ENGINE_X64_V3=ON`を指定し、AVX2とFMAを使う`audio_engine_host`を作った。最適化の設定だけを変えて同じ比較を繰り返すと、PipeTuneの3実装でそれぞれ次の結果が得られた。

| 公式ホストの`ET_AUDIO_ENGINE_OPTIMIZE_FP` | 226,296サンプル中で値が異なった数 | 最大絶対差 | 報告遅延（公式／PipeTune） |
| --- | ---: | ---: | ---: |
| ON（既定） | 1 | 7.28 × 10⁻¹² | 64／64フレーム |
| OFF | 6 | 9.31 × 10⁻¹⁰ | 64／64フレーム |

このプリセットでは差は小さいが、最適化を無効にしても完全には一致しなかった。PipeTuneでは今回も、各エフェクトが定める許容誤差内で[上流の参照音声と照合する試験][golden]を使う。上流がLinuxの配布用に指定するコンパイラは[Clang][build]で、今回の比較にはGCCを使った。配布版の全エフェクトでの一致や処理速度、実機での入出力遅延は評価していない。

## 今後の選択肢

### 1. 再生中の設定更新だけを共通化する

プリセットを切り替えるとき、PipeTuneは[新しい処理経路を準備してから切り替える][slot]。測定値や接続順だけを頻繁に変える用途で、準備時間やメモリ使用量が問題になる場合に検討したい。

上流のC++には[12種類の音源・補正データを個別に更新する手段][update]があり、今回[接続の変更を事前に準備する手段][engine]も加わった。公開C APIからは呼べないため、上流へのAPI追加の提案が第一候補になる。音声処理中のメモリ確保を避け、ブロック間で切り替え、古いデータを音声処理の外で解放する。更新が失敗した場合に再生を保てるか、遅延が変わった場合に音が途切れないかも確認する。

### 2. 公式ホストをCPU別の共有ライブラリに組み込む

MIDIイベントの処理や再生位置の管理まで共通化するなら、各共有ライブラリの中で`Session`を生成し、PipeTuneから必要な機能だけをC APIで呼び出す方法がある。PipeWire側には音声の受け渡しと機器の管理を残す。バイパス、無音時の休止、遅延補正をどちらが担うか決め、二重に処理しないようにする。MIDI入力の時刻を音声フレームに対応付ける処理やSF2／SF3音源の読み込みも別途必要になる。

### 3. 曲や機器に依存する機能はEffeTune側で使う

楽曲ごとのラウドネス解析、ReplayGainタグの書き込み、圧縮ファイル内のMIDIやMusicXMLの再生には、元の楽曲ファイルやライブラリの情報が必要になる。これらはEffeTuneで行い、PipeTuneには再生した音声を送る。エフェクトはどちらか一方で有効にして二重適用を避ける。スピーカー測定もEffeTuneで行い、保存した結果をPipeTuneで使える。

Live Audio Send／Receiveでプリセットの途中から送受信するには、音声を送る位置や受け取る位置に加えて、通信と再生時刻の同期も必要になる。その位置を保ちたい場合は、送受信を含む一連の処理をEffeTuneで行う。[上流の送受信機能][network]

## 取り込みの完了条件と確認結果

| 完了条件 | 確認結果 |
| --- | --- |
| CLIとGTKの両方で上流の版を確認できる | どちらも`--version`で`EffeTune DSP 2.20.0`と表示した。 |
| 各CPU向けに上流と同じ製品用ソースをビルドできる | x86-64向けの4実装で、製品用の130ファイル、個別のコンパイル設定がある20ファイルのオプション、登録一覧への依存関係が一致した。[構成の試験][architecture] |
| プリセットの設定を上流と同じ値で処理できる | [調律方式と調の組み合わせ36通り][packer]を含む数値変換の試験に合格した。チャンネル指定の省略と`null`について、[1、2、3チャンネルで出力音声][mono]を確認した。 |
| 公式ホストと同じ入力を処理し、出力と遅延を比較できる | 検証機で動作する3実装とも、ホスト単体との比較では15通りすべてで音声と報告遅延が一致した。 |

最後の完了条件は、`make test`でPipeWireの入出力、GTKの操作、単体構成のReleaseビルドを含む全体テストが通ることである。ビルド時とテスト時の版をそろえるため、実行中は作業ツリーを変更しない。DSPの読み込み試験を単独でビルドした場合にも、ABI番号の不一致と関数の欠落を検証するためのライブラリがそろうように[ビルドの依存関係][fixtures]を修正した。

[before]: https://github.com/kekyo/pipetune/blob/5550f8eccf5a74e5f7194f15036332b0fd4c960a/pipetune/cmake/EffeTuneNativeBackends.cmake
[after]: ../../../pipetune/cmake/EffeTuneNativeBackends.cmake
[history]: https://github.com/Frieve-A/effetune/blob/v2.20.0/docs/version-history.md
[native]: https://github.com/Frieve-A/effetune/blob/v2.20.0/native/audio-engine/CMakeLists.txt
[dsp]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/CMakeLists.txt
[abi]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/include/effetune/abi.h
[session]: https://github.com/Frieve-A/effetune/blob/v2.20.0/native/audio-engine/host/session.cpp
[device]: https://github.com/Frieve-A/effetune/blob/v2.20.0/native/audio-engine/device/miniaudio/miniaudio_device.cpp
[pipeline]: https://github.com/Frieve-A/effetune/blob/v2.20.0/native/audio-engine/host/pipeline.h
[backend]: ../../../pipetune/src/dsp_backend_loader.h
[endpoint]: https://github.com/Frieve-A/effetune/blob/v2.20.0/js/native/engine-endpoint.js
[assets]: https://github.com/Frieve-A/effetune/blob/v2.20.0/native/audio-engine/host/assets.cpp
[delta]: https://github.com/Frieve-A/effetune/compare/v2.19.0...v2.20.0
[release]: https://github.com/Frieve-A/effetune/releases/tag/v2.20.0
[lanes]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/include/effetune/dsp/channel_lanes.h
[channel]: https://github.com/Frieve-A/effetune/blob/v2.20.0/js/audio/dsp-pipeline-descriptor.js
[metadata]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/bindings/generated/effects-v1.private.json
[preset]: ../../../pipetune/src/dsp_pipeline.cpp
[players]: https://github.com/Frieve-A/effetune/blob/v2.20.0/docs/i18n/ja/plugins/others.md
[build]: https://github.com/Frieve-A/effetune/blob/v2.20.0/BUILD.md
[golden]: ../../../pipetune/test/effetune_backend_artifact_test.cpp
[slot]: ../../../pipetune/src/dsp_pipeline_slot.cpp
[update]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/README.md#native-asset-updates
[engine]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/core/engine.h
[network]: https://github.com/Frieve-A/effetune/blob/v2.20.0/docs/i18n/ja/plugins/control.md
[architecture]: ../../../pipetune/test/native_dsp_architecture_test.cmake
[packer]: ../../../pipetune/test/parameter-packer-parity.mjs
[mono]: ../../../pipetune/test/preset_pipeline_test.cpp
[fixtures]: ../../../pipetune/CMakeLists.txt
