# 詳細

## エフェクトの対象チャンネル

EffeTune 2.23.0のプリセットでエフェクトの対象チャンネルを省略すると、先頭の2チャンネルに効果がかかります。
`pipetune --preset … --channels 1`でモノラル処理を指定した場合の対象は、1チャンネル目です。
3チャンネル以上をまとめて処理するには、全チャンネルに対応するエフェクトで`A`を選びます。
[EffeTuneのチャンネル指定](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/audio/dsp-pipeline-descriptor.js)

## FIR Crossover

[FIR Crossover](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/basics.md#fir-crossover)は、
ステレオの音声を2〜4帯域に分け、帯域ごとに別のステレオペアへ出力します。
分割するには、4〜16の偶数チャンネルのバスでエフェクトの対象チャンネル（Ch）をAllにします。
ステレオペアを選ぶと、バスの幅にかかわらず音声はそのまま通り、遅延も加わりません。
単一チャンネルや奇数チャンネルを指定した場合は、警告を表示してこのエフェクトを省きます。

EffeTuneの`Taps`はフィルターの長さです。512から131,072まで、2倍刻みで選べます。
短いフィルターは線形位相での遅延を抑え、長いフィルターは低域を細かく分けられます。
帯域を分けるときの遅延は、線形位相（Linear Phase）ではタップ数の半分に`Latency`の値を加えたフレーム数です。
最小位相（Minimum Phase）では`Latency`の値だけが遅延として報告されます。
たとえば96 kHz、512タップ、`Latency`が128なら、線形位相で384フレーム（4 ms）です。

## Channel Divider

[Channel Divider](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/basics.md#channel-divider)も、
帯域ごとに別のステレオペアへ出力します。2帯域には4チャンネル、3帯域には6チャンネル、4帯域には8チャンネルが必要です。
帯域の境界周波数は、2帯域ならF1、3帯域ならF1とF2、4帯域ならF1からF3で設定します。

リモート操作やプリセットの再読み込みで境界周波数だけを変えても、ほかのエフェクトの遅延音や残響は途切れません。
帯域数、フィルターの傾き、対象チャンネル、入出力バスなども変える場合は、必要に応じて処理経路を組み直します。

## MultiChannel Panel

[MultiChannel Panel](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/basics/multi_channel_panel/params.json)では、
チャンネルごとに極性を反転できます。対象は最大16チャンネルです。

## Just Intonation

Just Intonationは、和音を構成する音の周波数比を単純な整数比に近づけます。これを純正律といいます。
伸ばした和音で音のうなりがどう変わるか、オンとオフを切り替えて聴き比べてください。
`Mode`の初期設定は`Auto`です。曲の主音と長調か短調かを自動で判定し、調がわかるまでは元の音程を保ちます。
手動で指定するときは、ハ長調なら`Mode`を`Major`、`Key`を`C`にします。イ短調なら`Minor`と`A`です。
[EffeTuneの設定方法](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/modulation.md#just-intonation)

DSPのサンプリング周波数を48 kHzまたは96 kHzにします。対象チャンネルは既定のStereoか、3・4チャンネルなどのペアを選びます。
モノラルで使うときは既定のままにしてください。処理による遅延は48 kHzで5,963フレーム、96 kHzで11,956フレームです。
どちらも約124ミリ秒かかるので、映像と音を合わせるときはこの遅延を考慮してください。

警告に周波数が表示されたら、PipeTuneで実際に処理している周波数を確認してください。
Automaticで対応範囲を外れると、Just Intonationだけを省いて再生を続けます。対応する周波数に戻ると補正が再開します。
チャンネルの警告が出たら、All、Left、Right、単一のチャンネル番号を指定していないか確認してください。
処理を省いた項目は「無視」と表示され、遅延も加算されません。
[対応する周波数とチャンネル](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/just_intonation.js#L10-L15)

## Mode Swap

[Mode Swap](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/modulation.md#mode-swap)は主音とリズムを保って長調と短調を切り替えます。
`Input Mode`を`Auto`にすると曲の調を自動で判定します。短調に変えるときは`Minor Scale`で音階を選んでください。

[対応する周波数](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/mode_swap.js)は44.1、48、88.2、96、176.4、192、352.8、384 kHzです。
対象は既定のままにするか、ステレオペアを選びます。モノラルでは既定のままにしてください。
48 kHzでの遅延は11,264フレーム（約235ミリ秒）です。Allや単一チャンネルを指定すると、この効果だけを省いて再生します。

## Swing

[Swing](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/modulation.md#swing)は拍の位置と音程を保ちながら、拍の間で音が鳴るタイミングを変えます。
PipeTuneで拍を検出するのはSwing自身です。MIDIやRhythm Analyzerとは同期しません。

[対応する周波数](https://github.com/Frieve-A/effetune/blob/v2.23.0/plugins/modulation/swing.js)は44.1、48、88.2、96、176.4、192 kHzです。
単一チャンネル、ステレオペア、Allを選べます。48 kHzでの遅延は13,440フレーム（280ミリ秒）です。
3つの調整値をすべて0%にしても遅延は残ります。遅延をなくすにはSwingをオフにしてください。

## Room Tuning Reverb

[Room Tuning Reverb](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/reverb.md#room-tuning-reverb)は、EffeTuneで設計した部屋の聴取位置での反射音と残響を再現します。
短いパルスを鳴らしたときにその位置に届く音をインパルス応答（IR）と呼びます。
部屋の設計とIRの作成にはEffeTuneを使ってください。別のPCでも再生するには、プリセットと一緒に、
[部屋のIR](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/ir-library/room-tuning-ir.js)の登録情報と48 kHzのステレオWAVを移してください。

ステレオペアを選んでください。左右の音量差と反射音が届くまでの時間を保って再生します。
処理による遅延は48 kHzで128フレーム、96 kHzで382フレームです。
リモート画面で残響の音量などを変えて保存しても、部屋の名前、現在の配置か計画中の配置かの区別、IRの参照先はそのままです。

## Speaker Virtualizer

[Speaker Virtualizer](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/spatial.md#speaker-virtualizer)は、左右のスピーカーから両耳に届く音をヘッドホンで再現します。
[ヨーク大学の測定データ](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/SADIE-II.NOTICE.txt)を同梱しています。選べる頭部は20種類、スピーカーの角度は5種類です。
部屋の響きを加えるときは`Room`で反射量、`Room Decay`で残響時間を調整します。

[対応する周波数](https://github.com/Frieve-A/effetune/blob/v2.23.0/js/speaker-virtualizer/config.js)は44.1、48、88.2、96、176.4、192 kHzです。
ステレオペアを選んでください。既定の遅延は48 kHzで288フレーム、96 kHzで448フレームです。
`Latency`を0にしても、音が耳に届く時間を再現するために48 kHzで160フレーム、96 kHzで320フレームの遅延が残ります。

対応外の周波数やチャンネルを選ぶと、PipeTuneは該当するエフェクトだけを省いて理由を表示します。
その効果の遅延は加算しません。対応する設定に戻すと処理を再開します。

## MD Simulator

[MD Simulator](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/plugins/lofi.md#md-simulator)は、
録音モードによって処理時間が変わります。48 kHzでの遅延はSPで3,026フレーム、LP2とLP4で3,154フレームです。
再生中にモードを切り替えると、PipeTuneは並列に処理する音のタイミングを合わせ、PipeWireに新しい遅延を通知します。
`pipetune --status`の`dspLatencyFrames`で、プリセット全体の遅延をDSPのフレーム数で確認できます。

## VST 3とAudio Unitを含むプリセット

[VST 3](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/vst3.md)と
[Audio Unit](https://github.com/Frieve-A/effetune/blob/v2.23.0/docs/i18n/ja/au.md)は、EffeTuneで外部のエフェクトや楽器を使うための仕組みです。
PipeTuneは外部プラグインを実行しません。有効な項目は「無視」と表示して警告し、前後の対応エフェクトを順番に処理します。
外部音源の楽器が鳴らす音や、外部エフェクトによる音の変化は再現されません。

リモート編集画面には、外部プラグインを省いた状態でエフェクトが並びます。
前後のエフェクトは個別に編集できます。外部プラグインの保存データはリモート端末に送信しません。
リモートで設定を変更しても、元のプリセットファイルはそのまま残ります。

## Live Audio Send／Receiveを含むプリセット

Live Audio SendとLive Audio Receiveは、EffeTuneでネットワーク音声を送受信する位置を示すマーカーです。
PipeTuneはPipeWireの音声をプリセットの先頭から処理するため、マーカーの前後に置いたエフェクトが順番どおりにかかります。
有効なマーカーの表示は「無視」です。ネットワーク送受信が未対応であることも警告で確認できます。
マーカーや所属するSectionを無効にしたときの表示は「オフ」です。
[EffeTuneのLive Audio Send／Receive](https://github.com/Frieve-A/effetune/blob/v2.18.0/docs/i18n/ja/plugins/control.md)

## Crosstalk Cancellation

EffeTuneで設定したCrosstalk Cancellationを、ステレオスピーカー再生に適用できます。
EffeTuneで左右それぞれの耳位置から左右スピーカーを測定し、4経路を割り当てて
プリセットを保存してください。各耳の2経路は同じ単一ポイント測定から選択します。
測定と設定方法は[EffeTuneの説明](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/i18n/ja/plugins/spatial.md#crosstalk-cancellation)を参照してください。

PipeTuneは保存済みプリセットと同じEffeTune設定ディレクトリの
`measurement-backups/<測定ID>.json`を自動で読み込みます。
設定ディレクトリは`$XDG_CONFIG_HOME/effetune`、未設定なら`~/.config/effetune`です。
デスクトップ版EffeTune 2.13.0は、測定をこの場所へ
[JSONとして自動バックアップ](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/measurement-backup-ipc.cjs)します。
プリセットだけを別のPCへコピーする場合は、参照される測定JSONもコピーしてください。
ブラウザ版ではIRを含む測定JSONをエクスポートし、元の測定IDをファイル名として
同じ場所に配置できます。

測定JSONの更新・削除・復旧はサービスが監視し、GTKを閉じていても反映します。
動作サンプリング周波数が変わった場合はフィルターを再生成します。
測定が欠落・不正な場合やステレオ以外を選択した場合は、このDSPだけを警告付きで
除外します。波形を含む測定バックアップがあることと、プリセットの測定IDを確認してください。
ヘッドホン用ではなく、測定した聴取位置で使用する機能です。
追加遅延はLatencyの指定値とタップ数の半分の合計（サンプル数）です。

## Spatial MapperとTV Audio Simulator

[Spatial Mapper](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/spatial-mapper/index.md)
は、プリセットに保存されたDirect・Diffuse・Residualの行列で処理します。
Transparentも遅延付きの通過で、48 kHzでは2,560フレーム（約53 ms）の遅延が
加わります。報告する遅延は動作サンプリング周波数に追従します。

多チャンネルへアップミックスするには、EffeTuneでCh = Allを選択し、PipeTuneの
起動時に`--channels`で十分なチャンネル数を指定してください。既定は2chで、
プリセットを読み込んでもストリームの幅は変わりません。ペアを選択すると、そのペア内で
処理します。出力接続も確認してください。PipeTuneの6ch配置はFL, FR, FC, LFE,
RL, RRで、9ch以上はAUX配置です。12chの7.1.4プリセットは出力先への明示的な
接続が必要で、高さ方向のスピーカーを自動的に割り当てる機能はありません。

[TV Audio Simulator](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/tv-audio-simulator/index.md)
は44.1、48、88.2、96、176.4、192、352.8、384 kHzに対応します。
Automaticで非対応のレートになった場合は、対応する固定レートを選択してください。
処理対象は単一chまたはステレオペアで指定します。
[上流カーネル](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/lofi/tv_audio_simulator/kernel.cpp)
はAll指定でも先頭2chのみを加工し、3ch目以降は遅延を揃えずに通過させます。
複数ペアを加工する場合は、ペアごとにノードを追加してください。

Broadcast Offでも受信ノイズは出力され、Mix = 0でもdry経路の遅延は残ります。
無音時停止の既定値Ignoreでは、入力が無音でも受信ノイズを出力し続けます。
停止時間を明示した場合は、フェードして処理を停止し、入力再開時に復帰します。

## Attack Tonal BalanceとBass Extender

[Attack Tonal Balance](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/attack-tonal-balance/index.md)
はアタック成分と持続音成分を調整します。48 kHzでは5,120フレーム（約106.67 ms）の
遅延が加わり、両ゲインが0 dBでも遅延は残ります。遅延は動作レートに応じて変わります。
両成分を無効にしても残差音が残る場合があります。元の音声経路へ戻すにはPipeTuneの
Bypassを使用してください。高レート・多チャンネルでは処理負荷が増えます。

[Bass Extender](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/saturation/bass_extender/kernel.cpp)
は44.1、48、88.2、96、176.4、192 kHz、処理対象1〜2chに対応し、追加の処理遅延は
ありません。ステレオでは左右入力の平均から共通の低域成分を生成します。
多チャンネルのストリームでは、単一chまたはステレオペアを指定してください。
3ch以上をAllで選択すると読込エラーになります。Automaticで非対応レートになる場合は、
48 kHzなどの対応する固定レートを選択してください。

## Tonal Balance EQ

[Tonal Balance EQ](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/tonal-balance-eq/index.md)
は、音楽のスペクトルを測定し、音色のバランスを徐々に補正します。EffeTuneでAll、
スタイル別の目標、またはTiltとTarget Adjustを設定し、保存したプリセットを
PipeTuneで読み込んでください。補正には測定の蓄積が必要です。既定の平均時間では、
約30秒の音楽を処理してから比較してください。選択された全チャンネルに同じ補正を
適用し、処理遅延は追加しません。選択外のチャンネルは変更しません。

Averaging Time = 100（`at: 100`）は100秒の窓ではなく、作成またはリセット以降の
累積測定です。Measurement Paused（`mp`）は測定を止めますが、既に得られた補正で
音声処理を続けます。Amount = 0またはRange = 0では音声を変更しません。
Target Adjustは補正の目標を変更する設定で、固定EQを別に追加するものではありません。
ラウドネス調整によりピークが上がる場合があります。必要に応じて後段のゲインを下げるか、
リミッターを追加してください。[上流の処理契約](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/eq/tonal_balance_eq/kernel.cpp)に従います。

## Rhythm Analyzerと無音時の休止

[Rhythm Analyzer](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/rhythm-analyzer/index.md)
は、PipeTuneでも解析を実行します。Metronome Click（`ck`）は既定でオフで、
PCMを変更しませんが、解析の処理負荷があり、有効DSP数にも含まれます。オンの場合は、
一定の拍を検出してからクリック音を加えます。意図したテンポの半分や倍で検出される場合は、
EffeTuneでMin BPM / Max BPMを調整してください。

EffeTune 2.16.0で追加された表示方式`dm`の`band`と`drums`を含むプリセットを読み込めます。
どちらの方式でもクリックの動作と報告遅延は同じです。表示方式の指定がない場合は`band`を使います。
[上流のパラメータ](https://github.com/Frieve-A/effetune/blob/v2.16.0/dsp/plugins/analyzer/rhythm_analyzer/params.json)に従います。

クリックは選択範囲の先頭2チャンネルへ同じ音を加え、モノラルの場合は1チャンネルへ
加えます。多チャンネルでCh = Allを選んでも、3チャンネル目以降は変更しません。
別のペアへ出したい場合は、そのペアを選択してください。報告する音声遅延は0ですが、
拍の検出には時間が必要です。後段のエフェクトはクリックも処理します。
PipeTuneにはプリセット内の名前と状態を表示し、上流の解析グラフは表示しません。
[上流のチャンネル・クリック契約](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/kernel.cpp)を参照してください。

対応レートは8、11.025、16、22.05、24、32、44.1、48、88.2、96、176.4、192、352.8、384 kHzです。
それ以外では解析・クリックを行わず入力を通します。Automaticで別のレートになった場合は、
対応する固定レートを選択してください。[上流のレートフィルター](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/rhythm_d_tables.h)に従います。

「無音時にDSPを休止」がオンの場合、これらのDSPも、無音入力が続くとフェード後に
リセットして休止します。Tonalの累積測定とRhythmの拍検出はクリアされ、入力再開後に
測定し直します。クリックがオンの場合も同様です。無音中もホストによるリセットをせず
処理を続けたい場合は、無音時の休止をオフ（CLIではIgnore）にしてください。
静かな入力を測定に含めるかどうかは、各DSPの処理に従います。休止をオフにしても、
プリセットの再読込、サンプルレート変更、バックエンド変更では測定を開始し直します。

PipeTuneの休止設定とは独立して、EffeTune 2.13.0のRhythmは約1秒のデジタル無音で
内部の検出状態をクリアします。Ignoreでも、次の拍は再検出が必要です。
[上流の無音処理](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/analyzer/rhythm_analyzer/rd6_engine.h)を参照してください。

## Bass Management

[Bass Management](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/bass-management/index.md)
のIIRとLinearに対応します。Ch = Allを選択し、PipeTuneの起動時に
`--channels`で必要なチャンネル数（1〜16）を指定してください。EffeTuneで入力の
役割とサブウーファーへの宛先を設定してからプリセットを保存します。サブ出力は
Full RangeまたはManagedのメイン出力を兼ねられません。サブ出力を設定した場合、ManagedとLFEには、
設定済みサブ出力の中から有効な宛先が必要です。不正な経路は読込エラーになり、
現在動作中のパイプラインを維持します。

実際の出力接続も確認してください。プリセットのch番号から物理スピーカーを自動的に
割り当てる機能はなく、9ch以上はAUX配置です。複数サブへの分配は入力を等分する
`1 / 宛先数`です。IIRには追加の処理遅延がありません。Linearはプリセットから
必要なフィルターを生成するため、別途IRファイルを用意する必要はありません。

| Linearのタップ数 | 追加遅延 | 48 kHzの場合 |
| --- | --- | --- |
| 8,192 | 4,224フレーム | 88 ms |
| 16,384 | 8,320フレーム | 約173.33 ms |
| 32,768 | 16,512フレーム | 344 ms |

サブが未設定でもLinearの遅延は残ります。レートやバックエンド変更時には
フィルターを再生成し、準備中はサブ出力が無音になる場合があります。
アセットと処理領域の32 MiB制限を超える構成はエラーになり、タップ数を自動的に
減らすことはありません。[上流の処理・アセット契約](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/basics/bass_management/kernel.cpp)に従います。

## オーバーサンプリングと遅延調整

Saturation、Dynamic Saturation、Exciter、Hard Clipping、Harmonic Distortion、
Multiband Saturationは1・2・4・8倍、Hard Clippingはさらに16倍に対応します。
既定は1倍で、有効な2倍以上の設定ではdry混合を含め64フレームの遅延が加わります。
プリセット再読込時に遅延表示も更新されます。
[上流のオーバーサンプリング契約](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/include/effetune/dsp/oversampled_shaper.h)を参照してください。

Brickwall LimiterのOS有効時の遅延はlookahead＋64フレームです。
1倍では近似逆数計算により、設定した上限をわずかに超える場合があります。
PipeTuneはこの上流の音声を維持します。出力サンプルを設定上限内に収める必要が
ある場合は2倍以上を選択してください。
[Limiterの実装](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/dynamics/brickwall_limiter/kernel.cpp)を参照してください。

[Time Alignment](https://github.com/Frieve-A/effetune/blob/v2.13.0/dsp/plugins/delay/time_alignment/kernel.cpp)
は最大500 msに対応します。これはスピーカー配置を合わせるための意図的な遅延で、
ホストの自動遅延補償には加算しません。

## Adaptive PredictionとCassette Artifacts

[Adaptive Prediction](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/adaptive-prediction-effect/index.md)
は入力を学習し、原音・予測音・残差を混合します。単一chまたはステレオペアを選択してください。
3ch以上のAllは読込エラーになります。左右の学習は独立し、学習内容はプリセットに保存されません。
再読込・レートやバックエンドの変更・無音時休止では学習状態をリセットします。
休止がオフの場合は、DSPのHold・Freeze・無音時の規則に従って処理を継続します。
Holdで音を生成するには学習済みの信号が必要です。予測のGapは報告レイテンシーではありません。

[Cassette Artifacts](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/cassette-artifacts/index.md)
はAll、Encode Only、Encode + Artifacts、Artifacts + Decode、Decode Onlyの5モードに対応し、
EffeTuneで保存した選択を反映します。Noise ReductionがOffの場合はDolby段を通過するため、
Dolby段だけを使うモードでは音声が変化しない場合があります。
テープの回転むらを表す[Wow/Flutter](https://github.com/Frieve-A/effetune/blob/v2.23.0/dsp/plugins/lofi/cassette_artifacts/params.json)は3%まで指定できます。

## Headphone EQ

Headphone EQは、ヘッドホンの測定カーブと目標カーブをプリセットに保存します。
PipeTuneで同じ補正を使うには、EffeTuneで両方のカーブを読み込んでからプリセットを保存してください。
補正量を負にすると、ヘッドホンの特性と目標との差を音に加えます。
Auto Headroomを有効にすると、Target Adjustによる調整も含めて最大ゲインが0 dBを超えないように出力を下げます。
対応サンプリング周波数は44.1、48、88.2、96、176.4、192 kHzです。
[EffeTuneのHeadphone EQ](https://github.com/Frieve-A/effetune/blob/v2.19.0/docs/i18n/ja/plugins/eq.md#headphone-eq)

## 外部アセット

SoundFont Note Player、IR Reverb、Room Tuning Reverb、Room EQ、Distortion Correctionは、デスクトップ版EffeTuneが登録したデータを
`$XDG_CONFIG_HOME/effetune`から読み込みます。XDG未指定時は`~/.config/effetune`です。
プリセットに保存されるのは参照なので、プリセットだけをコピーしても音源・IR・測定は移動しません。
同じユーザーのデスクトップ版EffeTuneに原本を登録してからPipeTuneで読み込んでください。
ブラウザー内にしかないライブラリは利用できません。
ARIAのバンク定義は、SFZ音源で使う変数やサンプルの配置を指定するXMLファイルです。

| DSP | 必要な保存データ |
| --- | --- |
| SoundFont Note Player | `sfz-references.json`、登録されたSFZルート、利用するARIAバンク定義、include先の定義と参照サンプル |
| IR Reverb | `ir-library/index.json`と、そのindexが参照する単一原音またはL/R原音ペア |
| Room Tuning Reverb | `ir-library/index.json`の登録情報と、部屋ごとの48 kHzステレオWAV |
| Room EQ | `measurement-backups/<id>.json`内の対象chの応答。Correctionには全測定点のIRも必要 |
| Distortion Correction | `measurement-backups/<id>.json`に保存したスピーカーの歪み補正モデル（`speakerModel`） |

Distortion Correctionを使うには、EffeTuneでスピーカーの歪みを測定し、その測定を選んでプリセットを保存してください。
PipeTuneは44.1 kHz以上で、選択したチャンネルに偶数次と奇数次の歪み補正を適用します。
Autoは、偶数次と奇数次のそれぞれについて、測定時に判定したチャンネルごとの設定を使うモードです。
測定を選んでいない場合は、音声をそのまま通します。
[EffeTuneのDistortion Correction](https://github.com/Frieve-A/effetune/blob/v2.19.0/docs/i18n/ja/plugins/others.md#distortion-correction)

保存形式は上流の[音源登録](https://github.com/Frieve-A/effetune/blob/v2.17.0/electron/sfz-library-ipc.js)、
[IRライブラリ](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/ir-library-ipc.js)、
[測定バックアップ](https://github.com/Frieve-A/effetune/blob/v2.13.0/electron/measurement-backup-ipc.cjs)に従います。
PipeTuneは原本を読み取るだけで、EffeTuneのライブラリを書き換えません。
初回準備・再生・キャッシュ再生成は全てネイティブ処理です。Node.jsやffmpegコマンド、
EffeTune / Electronの起動は必要ありません。

EffeTune 2.16.0の測定バックアップに歪み解析の追加情報`harmonicAnalysis`が含まれる場合も、
Room EQとCrosstalk Cancellationは保存された線形IRから補正を作ります。
保存形式は[上流の測定データ](https://github.com/Frieve-A/effetune/blob/v2.16.0/features/measurement/dataStorage.js)を参照してください。
バックアップは追加情報も含めて1ファイル64 MiBまで読み込めます。
上限を超えるファイルへ更新されて再読込に失敗した場合は、適用中のプリセットを保ちます。

Room EQとCrosstalk Cancellationの補正には、エフェクトを通さずに取得した測定を選んでください。
EffeTune 2.18.0でエフェクトを通した測定の目印は、測定JSONの`effectPipeline`です。
その測定を選ぶとRoom EQは読み込みを拒否し、適用中の音声処理を続けます。
Crosstalk Cancellationは警告を表示してそのエフェクトを省き、残りの処理を続けます。
[EffeTuneの測定方法](https://github.com/Frieve-A/effetune/blob/v2.18.0/docs/measurement.md#measuring-with-the-effect-pipeline)

Room EQの補正を有効にしたままDSPが無音で休止した場合、再開後の先頭サンプルから補正がかかります。
[EffeTuneのRoom EQ](https://github.com/Frieve-A/effetune/blob/v2.18.0/dsp/plugins/eq/room_eq/kernel.cpp)

SoundFont Note Playerは、EffeTune 2.17.0でSFZ Note Playerから改名されたDSPです。
PipeTuneでは、入力音から検出した音符を既存のSFZ音源で鳴らします。
SF2/SF3音源は未対応です。登録一覧に混在していてもSFZは読み込めますが、SF2/SF3を選ぶと
読み込みを拒否して、それまでの音声処理を保ちます。

MIDI専用のSoundFont Playerが有効な場合は警告を表示し、このプレーヤーを除外します。
EffeTune 2.20.0で加わった調律方式と調の設定も、このプレーヤー専用です。
同じプリセットの対応済みエフェクトは処理を続けます。
両プレーヤーの違いは[公式プラグインガイド](https://github.com/Frieve-A/effetune/blob/v2.20.0/docs/i18n/ja/plugins/others.md)を参照してください。

SFZのinclude、領域継承、ループ、エンベロープ等を扱います。対応する外部サンプルは、
WAV・AIFF・FLACのmono / stereoです。
音源ライブラリにARIAのバンク定義がある場合は、`$sample_dir`などの定義をSFZへ適用します。
SFZ本体、include先、ARIAのXMLはUTF-8を優先して読み、不正なバイト列にはWindows-1252を適用します。
サンプルに`*sine`、`*saw`、`*square`、`*triangle`、`*tri`、`*noise`、`*silence`を指定した
生成波形は、外部の音声ファイルなしで再生できます。
`*noise`は2.17.0の方式で連続生成します。
スクリプト、追加の変調命令、内蔵エフェクト、埋込みサンプル、ストリーミング指定を含む音源は、
未対応機能を示して読込を拒否します。
上流の全機能との違いは[SFZの公式仕様](https://github.com/Frieve-A/effetune/blob/v2.17.0/specifications/sfz/README.md)を参照してください。
Sample Shift（`ss`）は選ぶサンプルを最大6半音ずらします。出力する音高は同じです。
SoundFont Note Playerの音符検出方式はEffeTune 2.17.0の設定画面にあるDetection Modeで
`Classic`または`Event`を選び、プリセットに保存します。PipeTuneは保存された方式を使用し、
指定がない場合は`Classic`で再生します。`Event`は確定した音符の開始と終了を使って発音を制御し、
`Classic`より約140 ms遅延が増えます。この遅延は他の音声経路との自動補償に含まれます。
検出方式を切り替えるだけなら、準備済み音源の再読込は不要です。
設定項目は[EffeTune 2.17.0のSoundFont Note Player](https://github.com/Frieve-A/effetune/blob/v2.17.0/plugins/others/sfz_note_player.js)を参照してください。

PipeTuneのバンク予算はSFZ音源ごとのメモリ使用量の上限です。既定値は256 MiBです。
設定画面では64、128、256、512、1,024 MiBを選べます。
直接実行では`--sfz-max-size MIB`、デーモンの設定では`PIPETUNE_SFZ_MAX_SIZE_MIB`を使います。
上限を引き上げても、起動時にその容量分のメモリを確保することはありません。
SoundFont Note Playerが有効で音源が未指定のときは、プレーヤー自体の動作に必要な領域だけを使います。

バンク予算の対象は音源データと再生準備用の領域です。必要量は処理レートやチャンネル数によって変わります。
全レイヤーと元ファイルの容量を確認し、上限を超える音源は読み込みエラーになります。
容量不足によるレイヤーの自動削減は行いません。この扱いは
[EffeTune 2.17.0の容量検証](https://github.com/Frieve-A/effetune/blob/v2.17.0/js/sfz/service.js)に合わせています。
除外領域、使用可能な部分音源での欠損サンプル、範囲外のエンベロープ時間の補正は
稼働中DSPの診断へ表示します。
参照サンプルは登録されたルート内に置いてください。

IR ReverbはWAV / IRS、AIFF、FLAC、MP3、Ogg、M4Aの原音を、インストール済みのFFmpegライブラリで
デコードします。元のch順を保持し、独立ch・true stereo・L/Rペア、Direct Cut・Decay・Trimと保存された
畳み込みモードを反映します。原音ファイルとデコードPCMはそれぞれ64 MiBまで、最大16chです。
畳み込み器の作業領域は32 MiBまでで、必要な短縮は診断へ表示します。
[上流のIR設定](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/ir-reverb/index.md)を参照してください。

Room EQは測定から補正FIRを設計します。測定IRをそのままリバーブとして再生するものではありません。
Minimum / Linearは周波数応答だけのバックアップも利用できます。Correctionには完全なIRセットが必要で、
直接音位相・低域拡張・残響補正・Consensus・Reference Pointに対応します。
共有測定とch別測定は選択範囲に対応し、3/4ペアでは先頭2つの測定スロットが出力3/4chに適用されます。
単一ch選択は共有測定を使い、ch別の空欄は共有測定へフォールバックします。
意図的な未割当chは他chと遅延を揃えます。Allで8chを超える場合、実効タップ数は65,536までです。
位相・残響補正が縮小または省略される場合は、理由と実効量を稼働中の診断に表示します。
Gain・手動Delayも反映し、手動Delayは自動レイテンシー補償へ含めません。
[上流のRoom EQ設定](https://github.com/Frieve-A/effetune/blob/v2.13.0/docs/dsp/effects/room-eq/index.md)を参照してください。

準備結果は`$XDG_CACHE_HOME/pipetune/assets-v1`、XDG未指定時は`~/.cache/pipetune/assets-v1`へ保存します。
キャッシュは再生成できるデータで、合計2 GiBを上限に管理します。原本の代わりにはなりません。
原本やARIAバンク定義の変更、欠損ファイルの復元は自動再読込され、破損キャッシュは再生成します。
キャッシュに書けなくても準備に成功した音声処理は利用できます。
2.17.0から2.18.0への更新後、Room EQが測定からフィルターを作り直すのは初回だけです。
2回目からは作成済みのフィルターを使用します。登録済みSFZ音源とIR Reverbのキャッシュは引き続き使用できます。
SFZ、IR Reverb、Room Tuning Reverb、Room EQ、Distortion Correctionの再読み込みに失敗した場合は、それまでの音声処理を続け、エラーを表示します。
未設定DSPは診断付きで有効のままです。無効ノード・無効Sectionでは外部ファイルを読みません。
Crosstalk Cancellationは従来どおり、不正測定のノードを警告付きで除外します。

準備中と旧・新パイプラインのアセットは、プロセス内で64bitなら4 GiB、32bitなら1 GiBの
メモリ予算を共有します。SFZのバンク予算とは別で、プロセス全体のRSS制限ではありません。
予算に収まらず読込が失敗した場合は、音源の予算、FIRサイズ、アセットDSP数を減らして再試行してください。

## 制約

FIR Crossover、5Band FIR PEQ、Group Delay EQ、Group Delay PEQに対応しています。
PipeTuneは、プリセットのパラメータと現在のサンプリング周波数から、これらのDSPに
必要な畳み込み係数を再生成します。[FIR Crossover](#fir-crossover)の処理は対象チャンネルによって変わります。

Level Meter、Note Spectrogram、Pitch Meter、Oscilloscope、Spectrogram、Spectrum Analyzer、
Stereo Meter、Chroma Spiral、Analog Meterの9種類は警告なしで無視します。有効DSP数や遅延には含めず、バス間の転送も
行いません。表示機能に加えて音声を加工するDSPは、引き続き処理します。
Note Spectrogramのコード・調の検出`ck`を有効にしたプリセットでも、この扱いは同じです。
