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

## 実装後の検証結果

### DSP本体とリモート編集画面（工程1）

EffeTuneの版を2.22.0と照合する試験は、更新前の2.21.0で失敗した。
`4d30580`で`deps/effetune`をタグ`v2.22.0`に更新した。既存の取り込み処理でリモート編集画面も更新できた。
上流のソースには手を加えていない。

関連試験6件がすべて通った。Scalar、SIMD、x86-64-v3で、118種類のDSPの登録内容、
パラメーター定義、受け取れるデータの容量が一致した。プリセットの再生と、上流とのパラメーター変換・出力の比較にも成功した。

### FIR Crossoverの出力波形と遅延（工程2）

DSP本体を更新した直後は、予備検証と同じ21条件のうち12条件で失敗した。
96 kHz、512タップ、線形位相、Latency 128での遅延は16,512フレームだった。
同じ設定で最小位相を選ぶと、遅延は期待どおりでも出力波形の誤差が許容値の0.0002を超えた。

`5e07ec5`で短いタップ数と十進数字の文字列に対応した。
[再生試験](../../../pipetune/asset-preparation/test/tests/fir-crossover.test.ts)では、
古い遅延値を含むプリセットを読み込み、左右のインパルスに対する各帯域の出力を上流と比較した。
全21条件で各サンプルの絶対誤差は0.0002以内に収まり、報告した遅延も一致した。

96 kHz、線形位相、Latency 128で、512、1,024、2,048、4,096タップのピークは
それぞれ384、640、1,152、2,176フレーム目に現れた。
再生中に8,192タップと512タップを双方向に切り替えると、出力と遅延がともに切り替わった。
ステレオペアを指定した場合は、遅延を加えずに入力が通過した。ほかのFIR系エフェクトの試験も通った。

### Channel Dividerの連続操作（工程3）

EffeTuneの更新だけでは、周波数を2回変更すると前段のDelayに残っていた音が消えた。
`6795a54`で、境界周波数だけを変更したときは動作中のDSPをそのまま使うようにした。
リモートから第1境界を1,000、50、200 Hzの順に変えると、微小信号の試験で変更後の最大絶対振幅は0.00001未満に収まった。
別の試験では、20 msの遅延音が9,984フレーム目から始まるブロックに届いた。FDN Reverbの残響も続いた。

不正な周波数を指定すると、変更を拒否して元の設定で再生が続いた。
プリセットを再読み込みして第1境界を200 Hzから1,500 Hzに変えると、500 Hzの信号が第2帯域から第1帯域に移った。
第2、第3境界を同時に変更してもDSPを再構築せず、傾きを変えると処理を入れ替えた。
周波数と帯域数を同時に変えた場合は、3帯域に合わせて出力が8チャンネルから6チャンネルに変わった。

### Stereo Meter、SFZ、Just Intonationと文書（工程4）

`8e75416`で回帰試験と日本語・英語の説明を更新した。関連試験14件がすべて通った。
リモートでほかのエフェクトを編集しても、Stereo MeterのDecay（`dc=250`）は残り、メーターは音声を変えなかった。
Just Intonationは48 kHzと96 kHzで再生できた。対応条件を外れた場合のバイパスと遅延も確認した。

SFZ音源ごとの上限は既定の256 MiBを維持した。設定画面、CLI、デーモンで扱う5種類の上限も変えていない。
音源ごとの上限を1,024 MiB、準備に使える容量をプロセス全体で1 MiBに設定しても、
SoundFont Note Playerがない場合と無効な場合は、どちらも警告なくプリセットを読み込めた。
プレーヤーが有効なら、音源が未指定でも処理用の領域が必要だった。

DebugとReleaseの両方で、64 MiBの上限を超える音源への切り替えを試した。
切り替えを拒否した後の16,384フレームは、同じ音源をそのまま鳴らし続けた場合と全サンプルが一致した。
上限を256 MiBに戻すと、その音源を読み込めた。

### 全体試験（工程5）

検証対象は`8e75416789f22e2171d3f28a88ebff874482c52d`。CLIとGTKの版表示は、
どちらもPipeTune 2.21.5、EffeTune DSP 2.22.0だった。PipeTuneの番号は検証したコミットから`screw-up`が算出した。

| 試験 | 結果 |
| --- | --- |
| Debug | 320件すべて成功。うち12件は個別に再実行した。 |
| Release | 319件すべて成功。うち2件は個別に再実行した。[メモリ割り当ての検査](https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/CMakeLists.txt#L807-L818)はDebugだけで実行する。 |
| アセット準備の単体試験 | 3件すべて成功。 |

DebugとReleaseのそれぞれで、CTestに登録した試験名と成功記録を照合した。
どちらも、アセット準備の結合試験349件にFIR Crossoverの21条件を含む。GTKの操作試験は61件すべて通った。
上流の[GSM Full Rate Simulatorの試験](https://github.com/Frieve-A/effetune/blob/v2.22.0/dsp/plugins/lofi/gsm_full_rate_simulator/native_test.cpp#L307-L311)は固定小数点演算の検査が通った。
別途データを要するETSIの適合性検査は、検証環境にデータの指定がなく実行していない。

Debugでは、パッケージをビルドしながら試験を4件ずつ実行したところ、音声の欠落や出力切り替えのタイムアウトが発生した。
ビルドと試験で使うCPUを分け、失敗した12件を順に再実行すると11件が通った。
残る1件は仮想出力の異常終了後に直接再生へ戻す試験で、単独では3回連続で通った。

Releaseでは、仮想出力の再選択とビルド時の版番号照合で失敗した。
再選択の試験では、CLIの操作は成功したが期限までに出力を受信できなかった。
同じ試験にUbuntu 24.04向けの2.21.0の配布物を使っても再現した。
版番号の照合は、試験中にこの計画書を編集したため、算出値が2.21.5から2.21.6に変わったことが原因だった。
追記を退避してビルド時と同じ状態に戻し、失敗した2件を順に実行すると両方とも通った。

パッケージのビルド終了後に、仮想出力の異常終了と再選択の2件を再度検証した。
DebugとReleaseの両方で各3回連続して通った。タイムアウトの原因は特定できていない。
試験の待ち時間や合格条件は変更していない。

### 配布物ごとの確認（工程5）

2.21.0の配布物を残すため、別の作業ディレクトリで`build_package_all.sh`を実行した。
x86系4構成とArm・RISC-Vの5構成に分け、計9構成でインストールとCLI・GTKの起動、版表示を確認した。
各作業ディレクトリで、検証対象のコミットと4つのサブモジュールの参照先が一致することも確認した。

| 配布先 | 音声を処理した実装 | ビルドとファイル検査までの実装 |
| --- | --- | --- |
| Debian trixie、Ubuntu 24.04・26.04のamd64 | Scalar、SIMD、x86-64-v3 | x86-64-v4 |
| Debian trixieのi386 | Scalar、SIMD、x86-64-v3 | なし |
| Debian trixie、Ubuntu 24.04・26.04のarm64 | Scalar、SIMD、SVE | なし |
| Debian trixieのarmhf、riscv64 | Scalar、SIMD | なし |

ArmとRISC-VはQEMU上で実行した。検証機はx86-64-v4に必要な命令に対応していない。
音声を処理した延べ25本の共有ライブラリすべてで、118種類のDSPを確認した。
96 kHz、512タップ、線形位相、Latency 128のFIR Crossoverでは、遅延とピーク位置はともに384フレームだった。
上流の設計値との最大絶対誤差は0.0000000265未満だった。
Channel Dividerの境界を続けて変更した後の最大絶対振幅は約0.000000587で、基準の0.00001を下回った。

### 警告の確認

PipeTuneのコードにはコンパイラの警告が出なかった。
試験環境の準備時に、npmが[esbuild](https://www.npmjs.com/package/esbuild/v/0.25.12)と
[tesseract.js](https://www.npmjs.com/package/tesseract.js/v/7.0.0)のインストール後のスクリプトを実行しなかった。
esbuildは実行ファイルの版が0.25.12と一致し、実際に試験を実行できた。
tesseract.jsのスクリプトは寄付の案内で、GTKの操作試験も通った。

Ubuntu 24.04と26.04のarm64では、依存関係を計算する`dpkg-shlibdeps`が
[動的ローダーの移設](https://bugs.debian.org/cgi-bin/bugreport.cgi?bug=1064840)を警告した。
CLIとGTKの参照先をたどり、どちらの環境でも`libc6`が実ファイルを提供していることを確認した。
要求する`libc6`の下限は順に2.38、2.43で、導入済みの2.39、2.43が条件を満たしていた。
9構成すべてでパッケージの依存関係は2.21.0と一致した。

[同梱のFFmpeg 6.1.6](https://github.com/FFmpeg/FFmpeg/tree/n6.1.6)のビルドログには、
配列境界、書式、未使用関数、並列ビルド数などの警告があった。
i386では[32ビット向けの実装](https://github.com/FFmpeg/FFmpeg/blob/n6.1.6/libavutil/x86/x86inc.asm#L100)に由来するコード領域の再配置も確認した。
2.21.0と比較すると、ビルドごとに変わる作業パスを除いた設定と、9構成に同梱した計36本のライブラリの機械語部分が一致した。
外部コードの変更や警告の抑制は行っていない。

以上を各工程の完了条件と照合し、工程1〜5の完了を確認した。
検証環境では、ログを`build/effetune-2220-logs/`、検証した9構成のパッケージを
`build/effetune-2220-packaging/artifacts/deb/`に保存した。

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
