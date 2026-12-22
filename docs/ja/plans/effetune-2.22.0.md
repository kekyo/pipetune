# EffeTune 2.22.0の取り込みとクロスオーバーの再生・編集計画

PipeTune 2.21.0を基準に、[EffeTune 2.22.0][release]のネイティブDSPを取り込む。
FIR Crossoverでは、短いフィルターを選んだプリセットの音と遅延を再現する。
Channel Dividerでは、再生中に帯域の境界周波数を続けて変えても、過大な音が出ず、ほかのエフェクトの遅延音や残響が途切れないようにする。

## 取り込み範囲

| 項目 | PipeTuneでの扱い |
| --- | --- |
| [DSP本体][core] | 1.21.0から1.22.0へ更新する。[登録済みのDSP][registry]は引き続き118種類。公開C APIと各DSPのパラメーター定義に変更はない。 |
| [FIR Crossover][fir-plugin] | フィルターの長さを表すタップ数に512、1,024、2,048、4,096を追加する。ほかのFIR系エフェクトの選択肢は変えない。 |
| [Channel Divider][divider] | 周波数を切り替えるときの上流の修正を取り込む。リモート操作で周波数だけを変えた場合は、再生中のDSPに直接反映する。 |
| SoundFont Note Player | [SFZのサンプルキャッシュの変更][cache]を取り込む。音源ごとの容量上限は既定の256 MiBを維持する。 |
| [Stereo Meter][meter] | リモート編集画面の更新を取り込む。表示の減衰時間を指定するDecayを含むプリセットを扱えることを確認する。 |
| [Just Intonation][bindings] | 上流でJavaScriptとPythonからの利用に対応した。PipeTuneでは既存のネイティブ処理と、対応条件を外れたときのバイパスを維持する。 |

[Room Tuning][room]は部屋のモデル上でスピーカーや座席、吸音材の配置を比較する機能である。
PipeTuneで再生するRoom EQの処理は変わらない。今回はRoom Tuningの画面や、WindowsのWASAPI排他モード、
音楽ライブラリ、モバイル向け機能を移植しない。Linuxの音声入出力には引き続きPipeWireを使う。

## 予備検証の結果

PipeTuneのタグ`2.21.0`（`df6c1cfe`）を一時ディレクトリに展開した。
[上流のタグ間差分][delta]を調べ、EffeTuneだけを`v2.21.0`（`0f86fb39`）から
`v2.22.0`（`264a6dbdd0dbfe3336b37d85434c22066c74e14e`）に差し替えて検証した。

Debugビルドは成功し、関連試験27件のうち26件が通った。
失敗したのは、組み込んだEffeTuneの版を2.21.0と照合する[統合試験][integration]だけだった。
期待値を更新し、FIR Crossoverの試作を加えると27件すべてが通った。
Channel Dividerのライブ編集は別の試作で確認した。全体試験と配布物の検証は工程5で行う。

### FIR Crossoverのタップ数と遅延

PipeTuneはプリセットの設定と処理時のサンプリング周波数からフィルター係数を生成する。
現行の[フィルター設計処理][fir-host]では、8,192タップ未満の指定はすべて既定の32,768タップに戻る。
DSP本体だけを更新しても、[上流で追加された短いフィルター][fir-design]を再現できない。

96 kHz、4チャンネル、2帯域で、処理対象をAll、位相をLinear Phase、Latencyを128フレームに設定した。
左右にインパルスを入力し、分割した帯域を左右別に足し合わせてピークの位置を測った。
下表の実測値はいずれもPipeTuneが報告した遅延と一致した。

| タップ数 | DSP本体だけを更新した場合 | 上流の設計値と試作の実測値 |
| ---: | ---: | ---: |
| 512 | 16,512フレーム（172.00 ms） | 384フレーム（4.00 ms） |
| 1,024 | 16,512フレーム（172.00 ms） | 640フレーム（6.67 ms） |
| 2,048 | 16,512フレーム（172.00 ms） | 1,152フレーム（12.00 ms） |
| 4,096 | 16,512フレーム（172.00 ms） | 2,176フレーム（22.67 ms） |
| 8,192 | 4,224フレーム（44.00 ms） | 4,224フレーム（44.00 ms） |

線形位相（`pm=lin`）ではタップ数の半分にLatency（`lt`）の設定値を加えた分だけ遅れる。
最小位相（`pm=min`）ではLatencyの設定値だけが遅延として報告される。
最小位相でタップ数を取り違えても報告値からは判別できないため、帯域ごとの出力波形も比較した。

比較には上流の`designFIRCrossover`を使った。分割周波数は低い方から3,000、6,000、10,000 Hzとし、
各境界の傾きは−24 dB/octにそろえた。試作では全21条件で遅延が一致し、
各サンプルの絶対誤差は[上流の許容値][fir-schema]の0.0002以内に収まった。

| サンプリング周波数と帯域数 | タップ数と位相 | Latency（フレーム） | 条件数 |
| --- | --- | --- | ---: |
| 96 kHz、2帯域 | 上表の5種類で線形位相と最小位相 | 128 | 10 |
| 48 kHz、4帯域 | 512で線形位相と最小位相 | 0、256、512、1,024 | 8 |
| 96 kHz、3帯域 | 4,096で線形位相 | 128 | 1 |
| 96 kHz、2帯域 | 文字列の`"512"`と選択肢にない`3000`で線形位相 | 128 | 2 |

### Channel Dividerの連続操作と遅延音

[上流の再現試験][divider-test]に合わせ、96 kHz、8チャンネル、4帯域、1ブロック128フレームで測定した。
先頭の左右に振幅0.000001の1 kHzの正弦波を入力し、8,192フレーム目から無音にした。
同じ位置で第1境界を1,000 Hzから50 Hzに変え、さらに128フレーム後に200 Hzへ変えた。
第2境界は4,000 Hz、第3境界は12,000 Hzに固定し、傾きはすべて−24 dB/octにそろえた。
全16,384フレームのうち、最初の変更以降の8,192フレームで全チャンネルのピークを測った。

| ネイティブDSPを直接呼び出した場合 | 変更後の全チャンネルの最大絶対振幅 |
| --- | ---: |
| EffeTune 2.21.0 | 35.19104 |
| EffeTune 2.22.0 | 0.000000587 |

ScalarとSIMDで同じ結果を得た。上流では、周波数の異なるフィルターに変更前の内部状態を引き継ぐ処理を修正した。
ブロックの途中で切り替えが終わった場合も、残りのフレームは切り替え後のフィルターで処理する。

PipeTuneの[リモート編集][remote]を通すと、現行処理では周波数を変えるたびにDSP全体を作り直した。
再構築で音が消えてもピークの検査には通るため、別の試験で前段のDelayに20 msの遅延を設定した。
8,064フレーム目にインパルスを入れ、2回の変更を経た9,984フレーム目付近の出力を調べた。
現行処理では遅延音が消えた。周波数だけを直接更新する試作では、2回とも再構築せずに遅延音が残った。

## SFZの容量上限とメモリ確保

[EffeTuneの容量設定][sfz-limits]では、デスクトップ版の既定値を512 MiBに引き上げた。
Web版は256 MiBのままである。デスクトップ版では大きな音源とデコード済みのサンプルをメモリに保持し、
ディスクからの逐次読み込みを減らす目的がある。

PipeTuneは対応するSFZ音源をまとめてメモリに読み込む。
[音源ごとの上限][budget]は、元データ、展開した音声、バンクと再生準備に必要な容量を検査するために使う。
起動時には上限値をバイト数に換算して保持する。[メモリ使用量の管理処理][reservation]では、
同時に準備・再生できる量をカウンターで管理する。上限と同じ大きさの領域をあらかじめ確保する処理はない。

| プリセット読み込み時の状態 | SFZ用のメモリの扱い |
| --- | --- |
| SoundFont Note Playerがない、または無効 | 音源の読み込みとプレーヤーの準備を省く。 |
| 有効だが音源が未指定 | 音源データは読み込まない。プレーヤー自体の処理に必要な領域は確保する。 |
| 有効で音源を指定済み | [音源の読み込み][sfz-loader]と再生の準備に必要な領域を確保する。上限を超えた音源は読み込みエラーとする。 |

既定値を512 MiBに変えても、SFZを使わないときのメモリ消費は増えない。
差が出るのは、より大きな音源を読み込めるようになる点である。
特に32ビット環境では、プロセス全体で音源や補正データなどに使える予算が1 GiBに限られる。
今回は従来どおり256 MiBを既定とする。大きな音源には、既存の設定で512 MiBや1,024 MiBを選べる。

## 実施手順

各工程で、利用者が観測できる動作を試験にする。修正が必要な箇所は先に試験の失敗を確認し、
修正後に同じ試験と関連する既存試験を実行する。工程ごとにビルドして動作を確認し、変更をコミットする。
既存の実装で条件を満たす項目は確認結果を記録する。上流のソースに独自の変更は加えない。

### 工程1　DSP本体を更新して既存のプリセットを再生する

`deps/effetune`の取り込み先をアプリケーションのタグ`v2.22.0`に更新する。
[統合試験][integration]の期待値と[共有ライブラリの試験][artifact]の診断を新しい版に合わせる。
既存の[CPU別ビルド][backends]で、生成したDSPの一覧と各共有ライブラリの登録内容を照合する。
パラメーターの変換とネイティブDSPの出力を上流と比較し、従来のプリセットを再生する。

完了条件は、CLIとGTKの両方が組み込んだEffeTuneの版を2.22.0と表示すること。
Scalarと検証機で実行できるSIMD実装で、118種類の登録内容、パラメーター定義、受け取れるデータの容量が一致し、
既存のプリセットを読み込んで再生できること。

### 工程2　FIR Crossoverの短いフィルターで音と遅延を再現する

[プリセットの再生試験][presets]でFIR Crossoverの予備検証と同じ21条件を再現する。
まず96 kHz、512タップ、線形位相、Latency 128の条件で、遅延の期待値が384フレームのところ、
実際には16,512フレーム遅れる現象を確認する。
最小位相では帯域ごとのインパルス応答を[上流の設計処理][fir-design]と比較する。

[フィルター設計処理][fir-host]の`designFirCrossover`で、従来の8,192、16,384、32,768、65,536、131,072に
新しい4種類を加える。タップ数を指定する`tp`には、数値と十進数字の文字列の両方を使えるようにする。
省略時や選択肢にない値には32,768を使う。5Band FIR PEQ、Group Delay EQ、Group Delay PEQ、
Headphone EQのタップ数の扱いは変えない。

[プリセットの読み込み処理][pipeline]では、フィルターを設計した結果から遅延と帯域数を求める。
プリセットに以前の遅延値が残っていても、実際の処理に合わせる。
4〜16の偶数チャンネルでAllを選んだ場合は帯域を分割し、ステレオペアを選んだ場合は追加遅延なしで通過させる。
[再生中にフィルターを交換する試験][lifecycle]では短いタップ数と従来のタップ数を切り替え、
出力と報告する遅延が更新されることを確かめる。

完了条件は、全21条件で各帯域の出力が上流の許容誤差に収まり、遅延がフレーム単位で一致すること。
線形位相では帯域を足し合わせたピークの位置も一致し、ステレオの通過動作や他のFIR系エフェクトに影響がないこと。

### 工程3　Channel Dividerの周波数だけを再生中に更新する

[再生中の編集試験][slot]で、リモート操作から予備検証と同じ変更を送る。
変更後の最大振幅とDelayの遅延音は別々に検査する。周波数を変更した後も信号を入力し、
新しい境界周波数に応じて各出力の帯域が変わることも確認する。
これにより、変更を無視して古い設定のまま再生する場合も検出できる。

[DSPの更新処理][pipeline]で、変更前後の[Channel Dividerの設定][divider-params]を比較する。
変更が境界周波数の`f1`、`f2`、`f3`に限られる場合は、動作中の同じDSPへ設定を渡す。
一度に複数の周波数を変更してもよい。リモート操作とプリセットの再読み込みで、同じ条件を使って判定する。

帯域数`bc`を変えると、必要な出力チャンネル数が変わり得る。
帯域数、傾き`s1`〜`s3`、有効・無効、対象チャンネル、入出力バスを変更する場合は、
従来どおり構成を検査して必要に応じて再構築する。周波数と帯域数を同時に変えた場合もこの扱いとする。

完了条件は、上流の微小信号の試験で変更後の最大絶対振幅が0.00001未満になること。
周波数を続けて変えても、前段の遅延音や残響が途切れず、最後の設定どおりに帯域が分かれること。
帯域数を変えた場合は出力チャンネル数が新しい構成に合い、不正な設定を拒否しても再生中の音が保たれること。

### 工程4　リモート操作とSFZの設定を確かめ、利用者向けの説明を更新する

[リモート編集画面の取り込み処理][copy-remote]で上流の配布対象を更新する。
[リモート操作試験][remote-test]では、Stereo MeterのDecayを含むプリセットで他のエフェクトを編集する。
設定が保持され、Stereo Meterが音声を変えないことを確かめる。GTKに専用のメーターは追加しない。
Just Intonationは48 kHzと96 kHzでの再生、対応条件を外れた場合のバイパスと遅延を再確認する。

SFZは設定を省略した場合と明示した場合を分けて確認する。
設定画面、CLIの`--sfz-max-size`、デーモンの`PIPETUNE_SFZ_MAX_SIZE_MIB`で、
64、128、256、512、1,024 MiBの選択肢と保存済みの値を維持する。
SFZを含まない場合、無効な場合、音源未指定の場合を区別し、容量上限を変えても未使用の音源用に領域を確保しないことを確認する。
音源を指定した場合は、[音源の再生試験][sfz-test]と[読み込み・交換の試験][lifecycle]で、
上限内の音源が再生でき、上限を超える音源への切り替えに失敗しても元の音源で再生が続くことを確かめる。
SF2、SF3の読み込みやMIDI演奏は今回の対象に含めない。

[日本語README][readme-ja]と[詳細情報][details-ja]に対応版、タップ数と遅延の関係、
再生中に変更できる周波数、SFZの容量上限を記載し、日本語を原本として英語版にも反映する。
開発者向けの[DSP本体][backend-doc]と[音源の準備処理][asset-doc]の説明も更新する。
[設定のコメント][context]では、PipeTuneとEffeTuneデスクトップ版の既定値を区別する。

完了条件は、リモート編集後も設定と再生音が意図したとおりに保たれ、SFZの既定値と明示した設定が反映されること。
日本語版と英語版の説明が実際の動作と一致すること。

### 工程5　全体試験と配布パッケージの検証を行う

実装を終えた同一のコミットで、[Debugの全体試験][make]、Releaseの全体試験、
[音源やフィルターの準備処理の単体試験][assets]を実行する。
[配布パッケージ][packages]は、手元にある2.21.0の配布物を上書きしないよう別の作業ディレクトリで作成する。
長時間かかる処理はログを保存し、タイマーで完了を確認する。

```sh
GDK_BACKEND=x11 make test TEST_BUILD_DIR=build/effetune-2220-debug
cmake -S . -B build/effetune-2220-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/effetune-2220-release --parallel
GDK_BACKEND=x11 ctest --test-dir build/effetune-2220-release --output-on-failure
make -C pipetune/asset-preparation test BUILD_DIR=../../build/effetune-2220-assets
./build_package_all.sh
```

配布対象はDebian trixieのamd64、i386、arm64、armhf、riscv64と、
Ubuntu 24.04、26.04の各amd64、arm64の計9構成である。
各配布物でCLIとGTKの起動と版表示を確認し、実行可能なDSP共有ライブラリを読み込む。
FIR Crossoverの短いフィルターでの再生とChannel Dividerの連続操作を確認する。

完了条件は、全体試験と単体試験がすべて通り、9構成のパッケージを作成して検証できること。
ビルドや試験で警告が出た場合は原因を調べて対処し、結果を記録する。

## 計画全体の完了条件

工程1〜5の完了条件を実測結果と照合する。検証したコミット、試験結果、配布物ごとの確認内容、
警告への対処をこの計画書に追記する。CPU別のDSP実装については、実行して出力を確認したものと、
ビルドのみ確認したものを区別して記録する。

[release]: https://github.com/Frieve-A/effetune/releases/tag/v2.22.0
[delta]: https://github.com/Frieve-A/effetune/compare/v2.21.0...v2.22.0
[core]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/CMakeLists.txt
[registry]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/registry.inc
[fir-plugin]: https://github.com/Frieve-A/effetune/blob/v2.22.0/plugins/basics/fir_crossover.js
[fir-design]: https://github.com/Frieve-A/effetune/blob/v2.22.0/js/fir-crossover/design-core.js
[fir-schema]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/plugins/basics/fir_crossover/params.json
[divider]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/plugins/basics/channel_divider/kernel.cpp
[divider-test]: https://github.com/Frieve-A/effetune/blob/v2.22.0/tests/esm/channel-divider-transition.test.mjs
[divider-params]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/plugins/basics/channel_divider/params.json
[cache]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/plugins/others/sfz/sample_cache.h#L114-L123
[sfz-limits]: https://github.com/Frieve-A/effetune/blob/v2.22.0/js/sfz/limits.js#L1-L22
[meter]: https://github.com/Frieve-A/effetune/blob/v2.22.0/js/remote/parameter-hints.js#L231-L235
[bindings]: https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/bindings/common/effects-v1.overlay.json#L919
[room]: https://github.com/Frieve-A/effetune/blob/v2.22.0/docs/i18n/ja/room-tuning.md
[backends]: ../../../pipetune/cmake/EffeTuneNativeBackends.cmake
[integration]: ../../../pipetune/test/effetune_integration_test.cpp
[artifact]: ../../../pipetune/test/effetune_backend_artifact_test.cpp
[fir-host]: ../../../pipetune/src/generated_fir_asset.cpp
[pipeline]: ../../../pipetune/src/dsp_pipeline.cpp
[presets]: ../../../pipetune/test/preset_pipeline_test.cpp
[lifecycle]: ../../../pipetune/test/asset_lifecycle_test.cpp
[slot]: ../../../pipetune/test/dsp_pipeline_slot_test.cpp
[remote]: ../../../pipetune/src/remote_editor.cpp
[copy-remote]: ../../../pipetune/tools/copy-remote-editor.mjs
[remote-test]: ../../../pipetune/test/remote-control.mjs
[budget]: ../../../pipetune/include/pipetune/asset_memory.h
[context]: ../../../pipetune/include/pipetune/dsp_pipeline.h
[reservation]: ../../../pipetune/src/asset_preparation_resources.cpp
[sfz-loader]: ../../../pipetune/src/sfz_asset_loader.cpp
[sfz-test]: ../../../pipetune/test/sfz_runtime_test.cpp
[readme-ja]: ../../../README_ja.md
[details-ja]: ../details.md
[backend-doc]: ../../../pipetune/docs/dsp-backends.md
[asset-doc]: ../../../pipetune/docs/asset-preparation.md
[make]: ../../../Makefile
[assets]: ../../../pipetune/asset-preparation/Makefile
[packages]: ../../../build_package.sh
