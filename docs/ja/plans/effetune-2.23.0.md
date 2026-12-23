# EffeTune 2.23.0の取り込みと新しい4種類のエフェクトの再生・編集計画

PipeTune 2.22.0を基準に、[EffeTune 2.23.0][release]で追加された4種類のエフェクトを取り込む。
EffeTuneで保存したプリセットをPipeTuneで再生し、リモート編集後に保存し直せるようにする。
対応外のサンプリング周波数やチャンネルを選んだときは、該当するエフェクトだけをバイパスする。
その理由を利用者に知らせ、ほかのエフェクトの再生を続ける。

## 取り込み範囲

| 新規エフェクト | 再生する内容 | PipeTuneでの主な作業 | 実装規模 |
| --- | --- | --- | --- |
| [Mode Swap][mode] | 主音を保ったまま長調と短調を切り替える。 | 周波数と対象チャンネルを判定し、遅延を補正する。 | 小 |
| [Swing][swing] | 拍の位置と音程を保ち、拍の間で音が鳴るタイミングを変える。 | DSP自身のビート検出を使い、周波数の制約と固定遅延に対応する。 | 小〜中 |
| [Room Tuning Reverb][room] | EffeTuneで設計した部屋の主な聴取位置での反射音と残響を再現する。 | 登録済みの音声ファイルから音量と到達時刻を保ってフィルターを作る。 | 中 |
| [Speaker Virtualizer][speaker] | 左右のスピーカーから両耳に届く音をヘッドホンで再現する。 | 頭部の測定データと設定から4経路のフィルターを生成する処理をC++に移植する。 | 大 |

[タグ間の差分][delta]では、[登録済みのDSP][registry]が118種類から122種類に増えた。
[公開C API][abi]に変更はない。上流のアプリケーションの版は2.23.0で、
[DSP本体のCMakeプロジェクト][core]の版は1.22.0のままである。

| 既存エフェクト | 取り込む変更 |
| --- | --- |
| [MultiChannel Panel][panel] | 最大16チャンネルで個別に極性を反転できる。 |
| [Just Intonation][just] | 長調と短調を自動で判定するAutoが加わり、Modeの既定値がMajorからAutoに変わる。 |
| [Cassette Artifacts][cassette] | 回転むらを表すWow/Flutterの上限が1%から3%に広がる。 |
| [Tube Simulator][tube] | 再生前にリセットしても、設定済みのパラメーターを最初の音声ブロックから反映する。 |

部屋の設計や残響データの生成にはEffeTuneを使う。PipeTuneでは保存済みのデータを再生する。
Room Tuningの編集画面、Live Staffの楽譜表示、マルチチャンネルの自動測定とモバイル向け機能は移植しない。
自動測定の結果を含むMultiChannel Panelの設定は再生対象に含める。
SwingとMIDIの同期、Rhythm Analyzerとのビート検出結果の共有は別途検討する。

## 予備検証の結果

PipeTuneのタグ`2.22.0`（`a92be66d`）を一時ディレクトリに展開した。
`deps/effetune`だけを`v2.22.0`（`264a6dbd`）から`v2.23.0`（`491e9007`）へ差し替えた。
以下はx86-64環境での結果である。試作用の変更は一時ディレクトリ内に限った。

| 検証内容 | 結果 |
| --- | --- |
| 依存先だけを更新したDebugビルドと全体試験 | ビルド成功。323件中320件が成功し、3件が失敗した。 |
| 期待値を更新し、失敗した3件を個別に再実行 | Release版の共有ライブラリの検査を含めて3件とも成功した。 |
| 上流の関連試験 | 80件すべて成功した。 |
| 6種類のDSPと上流の基準波形との比較 | 27条件を3種類のCPU実装で比較し、81件すべてが許容誤差に収まった。 |
| 対応外の設定の判定と、上流で用意したフィルターを使う再生の試作 | ScalarとSIMDで計34件すべて成功した。 |

[統合試験][integration]では、組み込む版、DSPの登録数、Just Intonationの既定値が旧版のままだった。
[共有ライブラリの試験][artifact]では登録数に加え、Just IntonationとMultiChannel Panelのパラメーター定義が変わった。
[単独ビルドの試験][component]でもRelease版に対して同じ検査を実行するため、同じ原因で失敗した。
期待値を更新した後の全体試験と配布物の検証は工程6で行う。

基準波形との比較にはMode Swapの7条件、Swingの3条件、Room Tuning Reverbの2条件、
Speaker Virtualizerの5条件、Just Intonationの3条件、MultiChannel Panelの7条件を使った。
Scalar、標準のSIMD、x86-64-v3で測った最大絶対誤差は約0.000000477だった。
この比較で確認したのはDSPに必要なデータを渡した後の出力である。

### Mode SwapとSwingの遅延

48 kHzのステレオ入力に短いパルスを入れ、出力のピーク位置とPipeTuneが報告する遅延を比べた。
既定のチャンネル選択では両者が一致した。

| エフェクト | 対応するサンプリング周波数（kHz） | 48 kHzでの実測遅延 |
| --- | --- | ---: |
| [Mode Swap][mode-limits] | 44.1、48、88.2、96、176.4、192、352.8、384 | 11,264フレーム（約235 ms） |
| [Swing][swing-limits] | 44.1、48、88.2、96、176.4、192 | 13,440フレーム（280 ms） |

Swingの3つの調整値をすべて0%にしても、オンの間は280 ms遅れる。
384 kHzでVolumeを−6 dBにして後段にSwingを置くと、プリセット全体の読み込みに失敗した。
32 kHzではMode Swapでも同じ失敗を確認した。
また、48 kHzの4チャンネル入力でMode Swapの対象をAllにすると、入力音がそのまま出力された。
ピークは0フレーム目にあったが、PipeTuneは11,264フレームの遅延を報告した。

### Room Tuning Reverbの音量と到達時刻

部屋に短いパルスを入れたときに聴取位置に届く音を、インパルス応答（IR）という。
EffeTuneは[部屋のIR][room-ir]を48 kHzのステレオWAVとしてIRライブラリに登録する。
現行のPipeTuneは、参照先のファイルがあってもRoom Tuning Reverbを外部データが必要なエフェクトとして除外した。

試作では左の480フレーム目に振幅0.8、右の486フレーム目に振幅0.4の応答を入れた。
通常のIR Reverbの前処理を使うと、先頭の無音を取り除き、ピークを1にそろえるため、音量も到達時刻も変わった。
部屋のIR用にこの2つの処理を省くと、処理遅延128フレームを含めて左の608フレーム目と右の614フレーム目に元の振幅で出力された。

32、44.1、48、88.2、96、176.4、192、352.8、384 kHzで上流と係数を比較した。
44.1 kHzと88.2 kHzでは周波数変換時の計算順により最大約5.6×10⁻¹⁷の差が出たが、出力波形は一致した。
上流と演算順をそろえると9種類すべてで係数のバイト列も一致した。

さらにEffeTuneのRoom Engineで部屋のIRを生成し、試作した読み込み処理に渡した。
44.1、48、96、192、384 kHzで左右に別々にパルスを入力し、ScalarとSIMDで先頭8,192フレームを比較した。
計20条件で、上流が用意したフィルターを使う場合と同じ出力を得た。

### Speaker Virtualizerのフィルター

依存先を差し替えただけの状態では、Speaker Virtualizerも再生対象から外れた。
[上流のJavaScriptによる設計処理][speaker-design]で生成したフィルターをPipeTuneに渡す試作では、
44.1、48、96、192 kHzでRoomを0%と100%に変えて再生できた。
既定の設定で報告された遅延は48 kHzで288フレーム、96 kHzで448フレームだった。

192 kHzでRoomを100%、Room Decayを500 msにしたときは、各経路の長さが131,072サンプルになった。
DSPに渡すデータは約12 MiBで、[畳み込み用データの上限][speaker-params]の32 MiBに収まった。
この値には生成中の作業領域を含まない。C++でのフィルター生成とその検証は工程4で行う。

## 実施手順

各工程では、プリセットを再生したときの出力や利用者が確認できる動作を試験にする。
修正が必要な箇所は先に失敗を再現し、修正後に同じ試験と関連する既存試験を実行する。
工程ごとにビルドして結果を確認し、変更をコミットする。上流のソースには独自の変更を加えない。

### 工程1　EffeTuneを更新して既存のプリセットを再生する

`deps/effetune`の参照先を`v2.23.0`に更新する。
[カタログの生成処理][catalog]で得た一覧を、CPU別の各共有ライブラリの登録内容と照合する。
統合試験と共有ライブラリの試験では、版、登録数、パラメーターの並びと外部データの容量を検査する。
予備検証で比較した27条件を波形試験に加え、Swingには[上流の試験用入力][stimuli]の`swingBeat`を使う。

MultiChannel Panelでは極性反転の設定`p`が16個加わり、パラメーター数が79から95に増える。
左だけを反転したステレオ出力と、設定を省略したときの出力を比べる。
Just IntonationではModeを省略するとAutoになり、明示したMajorとMinorが保たれることを確認する。
48 kHzと96 kHzでの再生と、対応条件を外れた場合のバイパスも検査する。

Cassette ArtifactsではWow/Flutterを従来の上限の1%から3%に変え、音の変化を確かめる。
Tube Simulatorでは設定を反映した直後にリセットし、最初のブロックから指定した設定の音が出るかを調べる。

完了条件は、CLIとGTKが組み込んだEffeTuneの版を2.23.0と表示すること。
実行可能な各CPU実装で122種類の登録内容が一致し、既存の試験と上流の基準波形との比較がすべて通ること。

### 工程2　Mode SwapとSwingの再生と遅延補正に対応する

[プリセットの再生試験][presets]で、予備検証で見つかった読み込み失敗と遅延の食い違いを再現する。
[再生処理][pipeline]では、必要なチャンネル数を決めるときとDSPを作るときに同じ対応条件を使う。
対応外の設定では該当するエフェクトだけをバイパスし、警告を出す。バイパス中は遅延を加えない。

Mode Swapでチャンネル指定を省略した場合、モノラル入力はそのまま1チャンネルで処理する。
複数チャンネルの入力では先頭のステレオペアを使う。
明示したステレオペアが使える場合はそのペアを処理し、単独チャンネル指定やAllはバイパスする。
Swingでは4分音符、8分音符、16分音符の設定を個別に変え、リズムの変化と固定遅延を別々に調べる。

[再生中の編集試験][slot]で有効・無効と対象チャンネルを切り替える。
対応外の設定も編集できるように保持し、周波数やチャンネルが対応条件に戻ったら処理を再開する。

完了条件は、対応する周波数で上流の基準波形との差が許容範囲に収まり、報告する遅延が実測値と一致すること。
384 kHzのSwingと4チャンネルのAllを選んだMode Swapでは追加遅延が0になり、
前段のVolumeの−6 dBが出力に反映されること。

### 工程3　Room Tuning Reverbで保存済みの部屋の残響を再現する

[部屋の設定][room-plugin]の`ir`を使って登録済みのIRを探し、`roomName`と`roomLayout`を保持する。
[IRの読み込み処理][ir-loader]から登録情報の照合、ファイルの検証、音声のデコードを再利用する。
48 kHzのステレオ原音から左右を独立して処理し、処理遅延の指定は128、畳み込みの周波数は自動選択とする。

[上流の変換処理][room-ir]に合わせ、[測定データの周波数変換][resample]を使う。
畳み込みの周波数を`f` Hz、再生周波数を`f`で割った値を`d`とし、振幅に`48000 / f / √d`を掛ける。
[畳み込み用データの生成処理][convolution]へ渡すまで、先頭の無音と左右の音量差を保つ。
同じ原音を指定したIR Reverbと前処理が異なるため、キャッシュを区別する。

[上流の再生試験][room-test]を参照し、原音と残響の音量、原音のオン・オフ、残響が始まるまでの時間を変える。
[再読み込みの試験][lifecycle]では、IRの欠落、形式違い、差し替えとキャッシュの再利用を検査する。
再読み込みに失敗したときは原因を表示し、直前の有効な設定で再生を続ける。

完了条件は、予備検証の9種類の周波数で左右の音量、到達時刻、処理遅延を再現できること。
Room Engineで生成したIRでも、上流のフィルターを使った場合との差が[サンプルごとの許容絶対誤差][room-params]0.0002以内に収まること。

### 工程4　Speaker VirtualizerのフィルターをC++で生成する

[上流の設計処理][speaker-design]と[設計試験][speaker-test]を基準にする。
まず部屋の反射を加えない設定で、左右それぞれのスピーカーから両耳に届く4経路の音を再生する。
次に初期反射と残響を加え、音量を補正して再生周波数に変換する。
[既存のフィルター生成処理][fir]と[左右4経路の処理][crosstalk]を再利用し、再生時にNode.jsを必要としない構成にする。

[SADIE IIの測定データ][sadie]には20種類の頭部と5種類のスピーカー角度がある。
頭部、角度、頭の大きさ、音色補正、部屋の反射量と残響時間を変え、左右それぞれからパルスを入力する。
音声処理のスレッドを止めずにフィルターを準備し、同じ設定と周波数ではキャッシュを再利用する。
連続して設定を変えた場合は古い準備を中止し、最後に選んだ設定を反映する。

対応する周波数はSwingと同じ6種類で、ステレオペアを使う。
[固定遅延][speaker-config]の`fd`は再生周波数をHzで表した値に160を掛け、48,000で割って四捨五入する。
周波数を変更したら`fd`を計算し直し、畳み込みの遅延`lt`を加えて報告する。
`lt`を0にしたときも固定遅延は残る。

完了条件は、6種類の周波数でC++版と上流の4経路の出力を比較し、各サンプルの絶対誤差が0.0002以内に収まること。
既定の遅延が48 kHzで288フレーム、96 kHzで448フレームになり、再設定後も音と報告値が一致すること。
192 kHzで残響を最大にした場合も、畳み込み用データが32 MiB以内に収まること。

### 工程5　リモート編集と再保存を確認し、説明と著作権表示を更新する

[リモート編集画面の取り込み処理][copy-remote]と[編集できるエフェクトの判定][remote]を確認する。
[リモート操作試験][remote-test]で新しい4種類を含むプリセットを開き、設定を変更して再保存する。
保存したプリセットを読み直し、各設定と再生音、遅延を確かめる。
Room Tuning ReverbではIRの識別子、部屋の名前、現在の配置と計画中の配置の区別を保つ。
Speaker Virtualizerでは設定を続けて変更した後の音を、最後の設定から直接生成した音と比較する。

[日本語README][readme-ja]と[詳細情報][details-ja]に対応版、周波数、チャンネル、遅延を記載する。
部屋の残響を別の環境で再生するにはプリセットと対応するIRの両方が必要であることを説明する。
日本語を原本に英語版も更新し、[フィルターの準備処理][asset-doc]に生成と再利用の条件を記す。

SADIE IIの測定データはヨーク大学がApache License 2.0で公開している。
[上流の著作権表示とライセンス全文][notice]を確認し、[配布物の著作権情報][copyright]に反映する。
リモート編集画面のファイルとネイティブ処理で使う測定データの双方を確認する。

完了条件は、4種類すべてをリモートで編集でき、再保存後に同じ音と遅延を再現できること。
日本語版と英語版の説明が実際の動作に合い、配布物でデータの出典とライセンスを確認できること。

### 工程6　全体試験、静的解析、配布パッケージの検証を行う

実装を終えた同じコミットで、[Debugの全体試験][make]、Releaseの全体試験、
[音源とフィルターの準備処理の単体試験][assets]を実行する。
cppcheckは手元でも実行する。長時間かかる処理はログを保存し、タイマーで完了を確認する。

```sh
GDK_BACKEND=x11 make test TEST_BUILD_DIR=build/effetune-2230-debug
cmake -S . -B build/effetune-2230-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/effetune-2230-release --parallel
GDK_BACKEND=x11 ctest --test-dir build/effetune-2230-release --output-on-failure
make -C pipetune/asset-preparation test BUILD_DIR=../../build/effetune-2230-assets
make cppcheck
```

[GitHub ActionsのStatic analysis][ci]でcppcheckとCodeQLの結果を確認する。
CodeQLは検査の成否に加えて、対象コミットで新たに報告された項目を確認する。
問題があれば修正し、誤検出と判断した場合は根拠を記録して対応する。

2.22.0の配布物を上書きしないよう、別の作業ディレクトリで`./build_package_all.sh`を実行する。
[配布対象][packages]はDebian trixieのamd64、i386、arm64、armhf、riscv64と、
Ubuntu 24.04、26.04の各amd64、arm64の計9構成である。
各配布物でCLIとGTKの起動と版表示を確認し、実行可能なDSP共有ライブラリを読み込む。
新規4種類を含むプリセットを再生し、IRの参照、仮想スピーカーの音、遅延、著作権表示を確かめる。

完了条件は、全体試験と単体試験がすべて通り、手元のcppcheckとGitHub Actionsの両ジョブが成功すること。
新たな指摘への対応を終え、9構成の配布物で起動と再生を確認できること。
ビルドや試験の警告を調べて対処し、検証したコミットと結果を記録する。

## 計画全体の完了条件

既存のプリセットと新規4種類のエフェクトを再生でき、リモート編集後の再読み込みでも音と設定を再現できること。
出力波形が上流の許容誤差に収まり、対応外の設定ではほかのエフェクトの音や遅延に影響を与えないこと。
全6工程の完了条件を満たし、全体試験、cppcheck、CodeQL、配布物の検証結果をこの計画に追記する。

[release]: https://github.com/Frieve-A/effetune/releases/tag/v2.23.0
[delta]: https://github.com/Frieve-A/effetune/compare/v2.22.0...v2.23.0
[registry]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/registry.inc
[abi]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/include/effetune/abi.h
[core]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/CMakeLists.txt
[mode]: https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/modulation.md#mode-swap
[swing]: https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/modulation.md#swing
[room]: https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/reverb.md#room-tuning-reverb
[speaker]: https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/plugins/spatial.md#speaker-virtualizer
[panel]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/basics/multi_channel_panel/params.json
[just]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/modulation/just_intonation/params.json
[cassette]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/lofi/cassette_artifacts/params.json
[tube]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/saturation/tube_simulator/kernel.cpp#L1215-L1225
[mode-limits]: https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/mode_swap.js
[swing-limits]: https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/swing.js
[stimuli]: https://github.com/Frieve-A/effetune/blob/v2.23.0/tools/dsp-parity/stimuli.mjs
[room-plugin]: https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/reverb/room_tuning_reverb.js
[room-ir]: https://github.com/Frieve-A/effetune/blob/v2.23.0/js/ir-library/room-tuning-ir.js
[room-params]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/reverb/room_tuning_reverb/params.json
[room-test]: https://github.com/Frieve-A/effetune/blob/v2.23.0/tests/esm/room-tuning-reverb-kernel.test.mjs
[speaker-config]: https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/config.js
[speaker-design]: https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/design-core.js
[speaker-params]: https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/spatial/speaker_virtualizer/params.json
[speaker-test]: https://github.com/Frieve-A/effetune/blob/v2.23.0/tests/esm/speaker-virtualizer-design.test.mjs
[sadie]: https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/hrir-data.provenance.json
[notice]: https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/SADIE-II.NOTICE.txt
[integration]: ../../../pipetune/test/effetune_integration_test.cpp
[artifact]: ../../../pipetune/test/effetune_backend_artifact_test.cpp
[component]: ../../../pipetune/test/component-build.mjs
[catalog]: ../../../pipetune/tools/generate-dsp-catalog.mjs
[presets]: ../../../pipetune/test/preset_pipeline_test.cpp
[pipeline]: ../../../pipetune/src/dsp_pipeline.cpp
[slot]: ../../../pipetune/test/dsp_pipeline_slot_test.cpp
[ir-loader]: ../../../pipetune/src/ir_asset_loader.cpp
[resample]: ../../../pipetune/asset-preparation/common/resample.cpp
[convolution]: ../../../pipetune/asset-preparation/common/convolution.cpp
[lifecycle]: ../../../pipetune/test/asset_lifecycle_test.cpp
[fir]: ../../../pipetune/src/generated_fir_asset.cpp
[crosstalk]: ../../../pipetune/src/crosstalk_fir.cpp
[copy-remote]: ../../../pipetune/tools/copy-remote-editor.mjs
[remote]: ../../../pipetune/src/remote_editor.cpp
[remote-test]: ../../../pipetune/test/remote-control.mjs
[readme-ja]: ../../../README_ja.md
[details-ja]: ../details.md
[asset-doc]: ../../../pipetune/docs/asset-preparation.md
[copyright]: ../../../packaging/copyright
[make]: ../../../Makefile
[assets]: ../../../pipetune/asset-preparation/Makefile
[ci]: ../../../.github/workflows/static-analysis.yml
[packages]: ../../../build_package.sh
