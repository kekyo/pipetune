# EffeTune 2.20.0の取り込みと再生中の設定更新計画

PipeTuneではEffeTune 2.20.0のDSP本体を上流のソースのまま使う。PipeWireとの入出力、プリセットの読み込み、CPUに応じた実装の選択は引き続きPipeTuneが担う。

DSP本体の取り込み、公式ホストとの比較、案1「再生中の設定更新の共通化」を完了した。音源や補正データの差し替え、エフェクトの接続変更には上流の更新機能を使う。これにより、変更しないエフェクトの残響や遅延の履歴を保てる。案2の公式ホストの組み込みと案3のアプリ間連携は今回の対象外とする。

2.19.0の時点で、PipeTuneはEffeTuneがWebAssembly版と共有しているC++のエンジンと各エフェクトをLinux用に直接コンパイルしていた。今回、ビルド対象とファイルごとのコンパイル設定も上流の定義から取得するようにした。[従来のビルド定義][before]、[更新後のビルド定義][after]

## そのまま使える範囲

EffeTune 2.20.0のデスクトップ版では、DSPを呼び出し、音声の入出力を管理する部分もネイティブ化された。ここでは、DSPを呼び出す側をホストと呼ぶ。[公式の更新履歴][history]、[ビルド定義][native]

| 上流の構成要素 | 調査結果とPipeTuneでの扱い |
| --- | --- |
| [DSP本体の`effetune_dsp_core`][dsp] | 音声処理、エフェクトの接続、遅延補正を担う。上流の製品用ソースをCPU別の共有ライブラリに組み込む。定義の照合には[公開C API][abi]、再生と更新には[PipeTune用のCインターフェイス][live]を使う。テスト専用のコードは除く。 |
| [ホストライブラリの`audio_engine_host`][session] | デバイスを開かず、チャンネル別に並べた浮動小数点の音声をメモリ上で処理できる。Linuxでも無改変でビルドして出力を比較できた。採用にはエンジンの所有方法とプリセットの受け渡し方を変える必要がある。 |
| [デスクトップ版の別プロセス`effetune_audio_engine`][device] | LinuxではminiaudioからPulseAudioやALSAを使う。PipeTuneの仮想出力、複数機器への配分、機器ごとの音量制御には、引き続きPipeWireとWirePlumberを使う。 |

### 公式ホストを組み込む場合の変更点

公式ホストの`Session`は専用のC++オブジェクト`Engine`を作り、[処理経路を管理する`Pipeline`][pipeline]に渡す。PipeTuneは実行時にCPUを調べて共有ライブラリを選び、その中にエンジンを作る。外から見えるのはエンジンを指すポインターだけである。このポインターや[PipeTuneの関数表][backend]を`Session`に渡す入口はない。ホストを実行ファイルに静的リンクすると、CPU別に選んだDSPとは別にホスト用のDSPも組み込むことになる。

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

比較には同じ音声を公式ホストの`Session::render`とPipeTuneの`DspPipeline::process`に渡す検証用プログラムを使った。公式ホストには上流の`encodeDspPipelineDescriptor`で作った接続情報と各エフェクトの数値列を渡し、PipeTuneには次のプリセットを読み込ませた。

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

## DSP本体の取り込みで確認したこと

| 完了条件 | 確認結果 |
| --- | --- |
| CLIとGTKの両方で使用中のEffeTune DSPのバージョンを確認できる | どちらも`--version`で`EffeTune DSP 2.20.0`と表示した。 |
| 各CPU向けに上流と同じ製品用ソースをビルドできる | x86-64向けの4実装で、製品用の130ファイル、個別のコンパイル設定がある20ファイルのオプション、登録一覧への依存関係が一致した。[構成の試験][architecture] |
| プリセットの設定を上流と同じ値で処理できる | [調律方式と調の組み合わせ36通り][packer]を含む数値変換の試験に合格した。チャンネル指定の省略と`null`について、[1、2、3チャンネルで出力音声][mono]を確認した。 |
| 公式ホストと同じ入力を処理し、出力と遅延を比較できる | 検証機で動作する3実装とも、ホスト単体との比較では15通りすべてで音声と報告遅延が一致した。 |

`2126d7a9`で`make test`を実行し、PipeWireの入出力、GTKの操作、単体構成のReleaseビルドを含む全319件が通過した。DSPの読み込み試験を単独でビルドした場合にも、ABI番号の不一致と関数の欠落を検証するためのライブラリがそろうように[ビルドの依存関係][fixtures]を修正した。

## 案1の実施計画　再生中の設定更新を共通化する

従来のリモート編集では音量などの数値だけを変えた場合に[既存のDSPに設定を渡していた][preset]。音源や接続順を変えた場合は[経路全体を切り替えていた][slot]。変更していないエフェクトも作り直すため、再生中の残響が途切れていた。

案1では[リモート編集と使用中のプリセット・依存ファイルの再読み込み][activation]で、同じDSPを使い続けられる変更を見分ける。設定ファイルの内容が同じでも、参照先の測定値や音源が変わっていれば更新する。上流の[音源・補正データの更新機能][update]と[接続変更の機能][engine]を使い、変更した部分だけを準備する。

| 変更内容 | 適用方法 |
| --- | --- |
| 現行の`updateParameters`で扱える数値の変更 | 既存の方法を維持し、連続した編集では最後の値を反映する。 |
| 同じエフェクトに割り当てた音源・補正データの変更や解除 | 変更分を準備し、該当するエフェクトのデータを差し替える。 |
| 既存のエフェクトの順序や入出力バスの変更 | 変更前後で同じエフェクトを一意に対応付け、接続と遅延補正を更新する。 |
| CPU向け実装、サンプリング周波数、処理・出力チャンネル数の変更 | 従来どおり経路全体を準備する。機器の再設定が必要な場合は、失敗時に元の構成へ戻せる既存の手順を使う。 |

同じ種類のエフェクトが複数あり対応を特定できない場合や、複数の変更をまとめて確定できない場合も、適用前に全体の切り替えを選ぶ。入力が不正な場合は従来の警告・拒否の扱いに従う。失敗した更新の一部だけが有効になることを防ぐ。

### 工程1　選択した共有ライブラリで同じエンジンを使い続ける

上流のC APIが返す`et_engine`は整数で、対応する`Engine`を取得する関数は[`abi.cpp`の内部][abi-source]に限られる。そこで、各CPU向け共有ライブラリ内にPipeTune用のCインターフェイスを設ける。共有ライブラリが[上流のC++ API][engine]で`Engine`を所有し、生成から初期設定、通常の再生、差分更新、破棄まで同じ実体を使う。C++オブジェクトの構造は共有ライブラリの外に公開しない。

上流へのC API追加の提案は将来の選択肢として残す。今回の実装は2.20.0のソースを変更せずに進める。既存の[関数表][backend]と[読み込み時の検査][loader]に必要な操作を加え、CPU別の選択と117種類の定義の照合を維持する。

完了条件は検証用プログラムから同じエンジンで音声を処理しながら、IR Reverbの残響を決めるインパルス応答を差し替えられること。実行できる各CPU向け実装で、通常再生の出力と遅延が従来の参照値に合い、必要な関数を欠くライブラリは読み込み時に検出できることも確認する。

### 工程2　IR Reverbの差し替えを実際の再生に適用する

リモート編集とファイルの再読み込みの両方からインパルス応答を変更する。工程2と3では遅延の変わらない更新から始め、遅延が変わる場合は工程4で扱う。

音声処理の担当スレッドはブロック間で`captureInstanceAssetSnapshot`を呼び、更新に必要な状態を取得する。制御側はその写しと変換済みのデータを使って`prepareInstanceAssetUpdate`で差し替えを準備する。割り当てを解除するときは`prepareInstanceAssetClear`を使う。準備中は元の音声処理を続ける。音声処理中のメモリ確保・解放、ロック待ち、ファイル入出力は行わない。

[更新要求の世代][generation]と適用先を照合し、新しい編集で取り消された結果は破棄する。次のブロックの直前に[`applyInstanceAssetUpdate`][engine]を呼び、準備に失敗した場合に元のデータを保持する指定を使う。上流が準備中を示す`PREPARING`を返した場合は、有効化を確認してから成功を通知する。適用を拒否された候補や、差し替えで不要になったデータは制御側で解放する。回収が終わるまで共有ライブラリを保持する。

完了条件は[残響を比較する試験][slot-test]で、IR Reverbの応答だけが変わり、別のFDN Reverbの残響が続くこと。破損データを指定した場合は以前の音と設定を保ち、ファイルを直すと自動で反映されることも確認する。

### 工程3　補正フィルターと登録済みSFZ音源に広げる

まずRoom EQ、Headphone EQ、Crosstalk Cancellation、Distortion Correctionで、測定値や目標カーブの変更を確かめる。次に5Band FIR PEQ、FIR Crossover、Group Delay EQ、Group Delay PEQ、Bass ManagementのLinearモードに広げる。最後にSoundFont Note Playerで、登録済みSFZ音源を別の音源に切り替える。上流が対応する12種類のうち、MIDI専用のSoundFont Playerを除く11種類が工程2と3の対象になる。

既存のフィルター設計、音源変換、キャッシュ、容量検査を使う。更新中は使用中のデータ、準備中の候補、回収待ちのデータを合わせてメモリ使用量を管理する。設定、監視対象のファイル、キャッシュの保持先は適用結果に合わせて更新する。

完了条件は各グループで変更後のインパルス応答や発音が新規読み込み時と合い、無関係なエフェクトの履歴が保たれること。[音源・補正データの試験][lifecycle]で、容量不足や取り消し時にも再生が続き、候補の保持分が解放されることを確認する。

### 工程4　エフェクトの接続変更と遅延補正を適用する

既存のエフェクトを並べ替えたりバスを変更したりするときは、上流の`capturePipelineTopology`で接続情報を取得する。制御側で`preparePipelineTopology`を使って遅延補正を計算し、ブロック間で`publishPipelineTopology`を呼ぶ。適用前に別の編集や遅延の変化があれば、古い計算結果を使わず最新の状態から準備し直す。[上流の接続変更試験][topology-test]

データの有効化後に遅延が変わる場合にも、[上流の遅延補正の手順][latency]に従う。補正を適用してから実際の遅延を読み、PipeWireと`--status`に反映する。`topologyNeedsGate`が出力の一時抑制を求める場合は、切り替え前後の音を滑らかにつなぐ。安全に一括適用できない変更は現在の経路を書き換える前に全体の切り替えを選ぶ。

完了条件はVolumeとHard Clippingの順序を入れ替えると新しい順序の出力になり、変更していないDelayに残っていた音が正しい位置で一度だけ出ること。左右の経路に異なる遅延を与え、合流後の音の位置と`--status`のDSP遅延を照合する。PipeWireへの通知には[サンプリング周波数の換算と変換処理の遅延][activation]も反映されることを確認する。

### 工程5　連続編集、休止、機器切り替えを含めて検証する

[リモート操作の試験][remote-test]と[PipeWireの試験][pipewire-test]で、準備中の再編集、無音休止、バイパス、機器やサンプリング周波数の変更、CPU向け実装の切り替え、終了を組み合わせる。音声処理が停止しているときは、コールバックが終了したことを確認して制御側が更新を引き継ぐ。有効化に音声処理が必要な場合は、既存の事前処理を使って経路全体を準備できるようにする。停止中も次のコールバックを待たずに要求を完了できることを確かめる。

案1の完了条件は、変更のないDSPを作り直さずに更新でき、最後に受理した設定と出力音声が一致すること。準備中の遅延や失敗を再現し、意図しない無音、音の欠落・重複、古い設定への巻き戻りがないことを確かめる。同じプリセットを全体で切り替えた場合と比べ、準備時間とメモリ使用量の最大値も記録する。

各工程では先に期待する音声や状態を検証する試験を追加し、失敗を確認してから実装する。試験が通った段階で工程ごとにコミットする。最後に作業ツリーを固定して`make test`を実行し、追加した試験を含む全体の通過を確認する。

## 案1の実装結果

[CPU別の共有ライブラリ][live]がエンジンを所有し、[PipeTuneの更新処理][preset]が音源、補正データ、接続を差し替える。ファイルの変換や遅延補正の計算、古いデータの解放は制御側で行う。[PipeWireの入力ストリーム][pw-stream]が使う[処理ループ][pw-loop]に、状態の取得と変更の適用を依頼する。

音源や補正データを適用した直後に上流が準備中と報告した場合は、そのエフェクトだけに無音を1ブロックずつ渡して準備を進める。有効になったことを確認し、必要な遅延補正を適用してから成功を通知する。無音休止中やバイパス中でも、次の入力を待たずに完了できる。

1回に差し替える音源や補正データは1つに限る。複数の音源が同時に変わる場合や、並べ替えで元のエフェクトを一意に特定できない場合は、[経路全体を準備してから切り替える][slot]。測定ファイルがなかったために読み飛ばしたエフェクトを有効にする場合も、新しい処理経路を作る。

| 工程 | 完了条件に対する確認結果 |
| --- | --- |
| 1 | [共有ライブラリの試験][live-test]で古い更新の拒否、IRの差し替えと解除、必須関数の欠落を確認した。変更後も検証機で動く3実装すべてで公式ホストとの比較結果は上記と同じだった。 |
| 2 | [IRの試験][lifecycle]で、左のIRを変更しても右のFDN Reverbの残響が全サンプルで基準と一致した。破損した音源の拒否、修復後の再読み込み、解除後の監視対象も確認した。 |
| 3 | [補正・フィルター9種類の応答][lifecycle]と[登録済みSFZを切り替えた後の発音][sfz-test]を、新規に読み込んだ場合と照合した。容量不足や取り消しの後は候補が使っていたメモリの予約が解除された。 |
| 4 | [並べ替えとバスの変更][slot-test]で、Delayの信号は48サンプル目に1回だけ出た。左右の合流位置は遅延が0、128、256フレームのいずれでも報告値と一致し、[PipeWireの試験][pipewire-test]でもIRの遅延変更がステータスに反映された。 |
| 5 | [連続したリモート編集][remote-test]、無音休止、バイパス、機器変更の取り消し、適用直前の終了要求を試した。古い候補は反映されず、再開時の出力は最後に受理した設定と一致した。 |

### 全体切り替えとの比較

FDN Reverb、Headphone EQ、5Band FIR PEQ、IR Reverbの順に接続し、IR Reverbの遅延だけを128から256フレームに変更した。検証機はCore i9-12900KSで、PipeTuneのDebugビルドとスカラー実装を使用した。音声は48 kHz、2チャンネル、1ブロック128フレームとした。

[検証用プログラム][lifecycle]を方式ごとに11回、交互に別プロセスで実行した。時間はプリセットの再読み込み開始から適用と不要なデータの解放までを測った。メモリは起動時と初回の読み込みを含むプロセス全体の最大常駐メモリ（RSS）で、11回の最大値を示す。

| 更新方法 | 時間の中央値 | 最短〜最長 | 最大RSS |
| --- | ---: | ---: | ---: |
| 経路全体を切り替える | 4.89 ms | 4.54〜5.50 ms | 27,224 KiB |
| IR Reverbだけを差し替える | 1.56 ms | 1.36〜2.49 ms | 23,632 KiB |

この測定では検証用プログラムが音声処理と更新を順番に行う。PipeWireの処理待ちや実機の入出力遅延は含まない。次のコマンドで各方式を1回ずつ測定できる。

```sh
/usr/bin/time -f '%M KiB' build/test/pipetune-build/pipetune_asset_lifecycle_tests --measure-full
/usr/bin/time -f '%M KiB' build/test/pipetune-build/pipetune_asset_lifecycle_tests --measure-live
```

## 今回は実施しない案

### 案2　公式ホストをCPU別の共有ライブラリに組み込む

MIDIイベントの処理や再生位置の管理まで共通化するなら、各共有ライブラリの中で`Session`を生成し、PipeTuneから必要な機能だけをC APIで呼び出す方法がある。PipeWire側には音声の受け渡しと機器の管理を残す。バイパス、無音時の休止、遅延補正をどちらが担うか決め、二重に処理しないようにする。MIDI入力の時刻を音声フレームに対応付ける処理やSF2／SF3音源の読み込みも別途必要になる。

### 案3　曲や機器に依存する機能はEffeTune側で使う

楽曲ごとのラウドネス解析、ReplayGainタグの書き込み、圧縮ファイル内のMIDIやMusicXMLの再生には、元の楽曲ファイルやライブラリの情報が必要になる。これらはEffeTuneで行い、PipeTuneには再生した音声を送る。エフェクトはどちらか一方で有効にして二重適用を避ける。スピーカー測定もEffeTuneで行い、保存した結果をPipeTuneで使える。

Live Audio Send／Receiveでプリセットの途中から送受信するには、音声を送る位置や受け取る位置に加えて、通信と再生時刻の同期も必要になる。その位置を保ちたい場合は、送受信を含む一連の処理をEffeTuneで行う。[上流の送受信機能][network]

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
[activation]: ../../../pipetune/src/pipewire_pipeline.cpp
[abi-source]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/core/abi.cpp
[loader]: ../../../pipetune/src/dsp_backend.cpp
[generation]: ../../../pipetune/src/preparation_generation.h
[slot-test]: ../../../pipetune/test/dsp_pipeline_slot_test.cpp
[lifecycle]: ../../../pipetune/test/asset_lifecycle_test.cpp
[topology-test]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/test/pipeline_topology_test.cpp
[latency]: https://github.com/Frieve-A/effetune/blob/v2.20.0/dsp/README.md#native-pipeline-latency-updates
[remote-test]: ../../../pipetune/test/remote-control.mjs
[pipewire-test]: ../../../pipetune/test/pipewire_pipeline_test.cpp
[live]: ../../../pipetune/src/effetune_live.cpp
[live-test]: ../../../pipetune/test/effetune_integration_test.cpp
[sfz-test]: ../../../pipetune/test/sfz_runtime_test.cpp
[pw-stream]: https://docs.pipewire.org/group__pw__stream.html
[pw-loop]: https://docs.pipewire.org/group__pw__data__loop.html
