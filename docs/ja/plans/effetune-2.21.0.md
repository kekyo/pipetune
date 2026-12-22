# EffeTune 2.21.0の取り込みとJust Intonationの対応計画

PipeTune 2.20.0を基準に、[EffeTune 2.21.0][release]のネイティブDSPエンジンを取り込む。新しいエフェクトのJust Intonationで音声を純正律に近づけられるようにする。処理条件を満たさない場合も、同じプリセットのほかのエフェクトで再生を続けられるようにする。

この計画で扱うのはDSP本体の更新、再生中の遅延補正、外部プラグインを含むプリセットの読み込みとリモート編集である。VST 3プラグインを実行する機能は別の開発課題とする。

## 取り込み範囲

| 項目 | PipeTuneでの扱い |
| --- | --- |
| [DSP本体][core] | バージョンを1.20.0から1.21.0へ更新する。登録済みのDSPは117件から118件に増える。既存DSPの演算や処理効率の改善も取り込む。 |
| [Just Intonation][ji-guide] | プリセットの主音と長調・短調の指定を反映する。動作条件を外れたときは、このエフェクトだけをバイパスする。 |
| [MD Simulator][md] | サンプリング周波数に加えて録音モードで変わる遅延を、再生中の編集にも反映する。 |
| [VST 3][vst3]と[Audio Unit][au] | エフェクトとインストゥルメントの両方を対象に、該当する項目を読み飛ばして警告する。前後の対応済みエフェクトは再生、編集できるようにする。 |
| デスクトップ版固有の変更 | macOSのApp Audio、ネイティブ機器の再接続処理、スピーカーの歪み測定中の入力レベル表示は移植しない。Linuxの音声入出力には引き続きPipeWireを使う。 |

EffeTuneデスクトップ版はLinuxでもVST 3を実行できる。外部プラグインを読み込んで音声を渡す[専用ホスト][host]は、PipeTuneが組み込むDSP本体とは別にビルドされる。将来のLinux向けVST 3対応では、プラグインの探索、別プロセスでの実行、プロセス間の音声転送、保存状態の復元、遅延補正、異常終了からの復旧をまとめて検討する。Audio Unitの実行はmacOS専用のため対象外とする。

## 予備検証で確認したこと

PipeTuneのタグ`2.20.0`（`f6b66d4d`）を一時ディレクトリに展開し、[上流のタグ間差分][delta]と実際の再生処理を調べた。`deps/effetune`の基準は`v2.20.0`（`06e29d842006db071fe6f13bca7a6138737b0921`）、取り込み先は`v2.21.0`（`0f86fb39590dd36cf41f939cb08df7b969484fd2`）である。以下の結果は実装前の調査記録であり、各工程の完了判定は変更後のソースで改めて行う。

### ビルドは通るが、既存のプリセットを読み込めない

[カタログ生成処理][generator]は、[上流の登録一覧][registry]と[パラメーター定義][ji-params]からJust Intonationを自動で認識した。一方、[ネイティブ実装][ji-asset]はスロット0に検証用データを最大16 MiB受け取れると報告する。パラメーター定義にはこのスロットの記載がなく、生成したカタログでは容量が0になる。

[バックエンドの読み込み処理][loader]は、すべてのDSPについてスロットごとの容量を照合する。ここで不一致が起きると、Just Intonationを含まないプリセットも読み込めない。

| 一時環境での操作 | 関連試験の結果 |
| --- | --- |
| EffeTuneの参照だけを更新 | 16件中8件が成功。Scalar実装の読み込み時に容量の不一致を確認した。 |
| 生成したカタログでJust Intonationのスロット0だけを16 MiBに補正 | 16件中14件が成功。残る2件は旧バージョンと登録件数の照合で失敗した。 |
| 版と件数の期待値を更新し、失敗した2件を再実行 | 2件とも成功。累計で16件の成功を確認した。 |

この16件には、パラメーター変換、ネイティブDSPの出力比較、プリセット、外部音源と補正データ、再生中の設定変更、リモート操作、上流のJust IntonationとMD Simulatorの試験を含む。全体テストと配布パッケージの検証は工程5で行う。

### 音程補正と処理条件

容量を補正した環境で、PipeTuneのDSP処理に平均律のド・ミ・ソを合成したステレオ音声を2秒間、128フレームずつ入力した。Just Intonationの設定はC Majorとした。

| 条件 | ド | ミ | ソ | 報告遅延 |
| --- | ---: | ---: | ---: | ---: |
| 入力 | 261.626 Hz | 329.628 Hz | 391.995 Hz | 該当なし |
| 48 kHzで処理 | 261.626 Hz | 327.028 Hz | 392.435 Hz | 5,963フレーム（約124.2 ms） |
| 96 kHzで処理 | 261.626 Hz | 327.028 Hz | 392.435 Hz | 11,956フレーム（約124.5 ms） |

どちらの周波数でもドを1としたときのミは1.24998、ソは1.49999となり、純正律の周波数比4対5対6に近づいた。

一方、44.1 kHzと192 kHzではDSPの生成に失敗し、プリセット全体を読み込めなかった。48 kHzでLeft、Right、Allを指定すると、いずれも有効なエフェクトとして数えられた。4チャンネルのAllでは先頭の音が遅延せずに通過した一方で、5,963フレームの遅延が報告された。[EffeTuneの対応条件][ji-modes]をPipeTune側でも判定する必要がある。

## 実施手順

各工程で、期待する動作を試験にして変更前の失敗を確認する。修正後は同じ試験と関連する既存試験を実行し、ビルドと動作確認ができる単位でコミットする。既存の実装で条件を満たす項目は、確認結果を記録する。上流のソースは変更しない。

### 工程1　DSP本体を更新し、既存プリセットを再生する

`deps/effetune`をアプリケーションのタグ`v2.21.0`に更新する。現行の[CPU別ビルド][backends]を使い、Just Intonation本体と補助ソースが各共有ライブラリに組み込まれることを確認する。

[DSPの定義][catalog]では、ネイティブ実装が受け取れるデータの容量と、再生に外部ファイルが必要かどうかを別々に表せる。生成処理でJust Intonationの検証専用スロット0に16 MiBを設定し、外部ファイルの要否を示す`requiresExternalAssets`は偽に保つ。利用者が検証用データを用意する必要はない。ほかのスロットの容量と、読み込み時の照合は維持する。

[統合試験][integration]と[共有ライブラリの試験][artifact]で、版、登録件数、Just Intonationの識別名、2つのパラメーター、容量を照合する。[パラメーター変換試験][packer]も実行する。

完了条件は、118件の定義が一致し、Scalarと検証機で実行可能なSIMD実装で既存プリセットを再生できること。誤った容量を報告する実装は引き続き拒否できること。

### 工程2　Just Intonationの音程補正とバイパスを確認する

主音を指定するKey（`ky`）は12種類、Mode（`md`）はMajorとMinorに対応する。省略時はC Majorを使う。利用者が指定した周波数や音源の周波数とは別に、実際にDSPが処理する周波数を確認する。

| 処理条件 | 期待する動作 |
| --- | --- |
| 48 kHzまたは96 kHzで既定のStereo | 先頭の2チャンネルを処理する。モノラル構成では唯一のチャンネルを処理する。 |
| 同じ周波数で3+4などの有効なペアを指定 | 選択したペアに音程補正を適用する。ほかのチャンネルには補正をかけない。 |
| 上記以外の周波数、All、Left、Right、単一チャンネルの明示指定 | Just Intonationだけを読み飛ばして理由を表示する。ほかのエフェクトを処理し、この項目の遅延は加算しない。 |

[プリセットの処理][pipeline]では、チャンネル数の推定と実際のエフェクトの有効化で同じ条件を使う。既定のStereoをモノラル用に変換する前に、単一チャンネルを明示した場合と区別する。Automaticで処理周波数が変わるときは条件を再評価する。

[プリセット試験][presets]では、前後にVolumeとPolarity Inversionを置き、条件外でも両方の効果が残ることを確認する。条件内では[上流の音声試験][ji-test]を参考に、合成和音の周波数比と遅延を測る。予備検証の小数値は比較の参考とし、周波数比の判定には上流の許容差を使う。

完了条件は、48 kHzと96 kHzで音程補正と報告遅延が測定結果に合い、条件外では警告、処理件数、出力チャンネル数、遅延が実際の音声と一致すること。Automaticで対応周波数に戻ると補正が再開すること。

### 工程3　再生中のモード変更と遅延補正を検証する

[MD Simulatorの遅延][md]は録音モードに応じて変わる。48 kHzで新たに読み込んだ際の報告値は、SPが3,026フレーム、LP2とLP4が3,154フレームだった。差は128フレームである。

[再生中の編集試験][slot]でSP、LP2、LP4、SPの順に切り替える。各モードを新規に読み込んだ場合と、信号の到達位置、並列経路の合流位置、`pipetune --status`のDSP遅延を比べる。Just Intonationの有効化とバイパスでも同じ観点で確認する。[PipeWireへの通知][pipewire]はサンプリング周波数の換算と変換処理の遅延も含めて照合する。

完了条件は、遅延が増える場合、減る場合、変わらない場合のすべてで、再生音と報告値が整合すること。再生中に設定を続けて変更しても、古い遅延が残らず、変更していない経路の信号が欠落、重複しないこと。

### 工程4　VST 3とAudio Unitを含むプリセットを扱う

予備検証では、VolumeとPolarity Inversionの間にVST 3とAudio Unitを置いて読み込んだ。両方の外部プラグインに警告が出て、前後のエフェクトだけが有効になった。この動作を通常の読み込みと再読み込みの試験で確認する。

現在の[リモート編集処理][remote]は、パラメーターを1つ変更する場合も処理経路全体を検証する。非対応の項目が1つでも残っていると、対応済みエフェクトの編集まで拒否される。また、[外部プラグインの保存状態][host-state]にはホスト固有のデータ本体（`st`）が含まれる場合がある。

元のプリセットとリモート側に公開する内容を分ける。[上流のリモート編集][upstream-remote]と同様にVST 3とAudio Unitを追加可能なエフェクトの一覧から除き、初回接続、状態取得、変更通知、プリセット取得で保存状態の本体を送らない。対応済みエフェクトの編集先がずれないようにし、元ファイルと外部プラグインの保存内容を保持する。未知のエフェクトや不正な編集要求への検証も維持する。

完了条件は、[リモート操作試験][remote-test]で外部プラグインの前後にある対応済みエフェクトを個別に編集でき、変更が音声に反映されること。外部プラグインは実行されず、保存状態の本体が応答や通知に含まれないこと。

### 工程5　利用者向けの説明と配布物を確認する

[日本語README][readme-ja]と[詳細情報][details-ja]に、Just Intonationの設定、対応条件、遅延、警告の読み方、外部プラグインを含むプリセットの扱いを記載する。日本語版を原本として英語版にも反映する。DSP本体の参照先、登録件数、検証専用スロットの説明は既存の開発者向け文書に反映する。

最終コミットから[全体テスト][make]、[アセット準備の試験][assets]、[配布パッケージのビルド][packages]を実行する。時間のかかる処理はログを保存し、タイマーで完了を確認する。

```sh
GDK_BACKEND=x11 make test TEST_BUILD_DIR=build/effetune-2210-debug
cmake -S . -B build/effetune-2210-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/effetune-2210-release --parallel
GDK_BACKEND=x11 ctest --test-dir build/effetune-2210-release --output-on-failure
make -C pipetune/asset-preparation test BUILD_DIR=../../build/effetune-2210-assets
./build_package_all.sh
```

完了条件は、日本語版と英語版の説明が実際の動作と一致し、DebugとReleaseの全体テスト、アセット準備の試験、配布対象のパッケージ検証がすべて成功すること。配布物ではCLIとGTKのバージョン表示、DSP共有ライブラリの読み込み、Just Intonationの再生を確認する。

## 計画全体の完了条件

工程1から5の完了条件と実測結果を照合し、すべての条件を満たしたことを確認する。実行したCPU別の実装とビルドのみ確認した実装を区別し、検証したコミット、試験結果、警告への対処をこの計画書に追記する。

## 実装後の検証結果

検証対象はPipeTuneの`d476a991`と、EffeTuneの`v2.21.0`（`0f86fb39`）である。上流のファイルには手を加えず、PipeTune側で読み込みと再生の処理を変更した。

### 読み込みと音程補正（工程1と2）

`3d290e5`で、検証用スロットの容量が一致せず、既存のプリセットまで読み込めなくなる問題を修正した。118件のDSP定義を照合し、Just Intonationのスロット0は16 MiB、外部ファイルは不要と確認した。容量に誤りのあるバックエンドは引き続き読み込みを拒否する。

`1ba621b`で、実際のDSP処理周波数とチャンネル指定から補正の可否を判定するようにした。48 kHzの既定のステレオと96 kHzの3・4チャンネルで和音を測定した。ドを1としたミとソの周波数比は、どちらも純正律の許容範囲に収まった。モノラルでは、既定の指定で補正が有効になり、報告遅延は48 kHzで5,963フレームだった。

| DSP処理周波数 | ミとドの比 | ソとドの比 | 遅延 |
| --- | ---: | ---: | ---: |
| 48 kHz | 1.24998 | 1.49999 | 5,963フレーム |
| 96 kHz | 1.24998 | 1.49999 | 11,956フレーム |

44.1 kHz、192 kHz、All、単一チャンネルの明示指定では、警告が出て前後の音量調整と極性反転が残った。3・4チャンネルを使う項目がJust Intonationだけの場合、補正を省くと出力表示が4チャンネルから2チャンネルに戻った。Automaticで48 kHzに戻ると補正が再開し、4チャンネルに戻った。

### 再生中の遅延補正（工程3）

変更前は、モードを切り替えると、別の経路で遅延させていた信号が消えた。`650ff1e`で、変更した項目と遅延補正を同じ音声ブロックから切り替えるようにした。

追加試験で、最初からオフのJust Intonationを初めてオンにする場合にも信号の欠落を確認した。チャンネル指定で補正を省いた状態でMD Simulatorのモードを変えても、同じ問題が起きた。`d476a991`で両方を修正した。切り替え前に別の経路へ入力した信号は、20ミリ秒と補正分の遅延を経て1回だけ届いた。

48 kHzで音声を流しながらMD SimulatorをSP、LP2、LP4、SPの順に切り替えた。`pipetune --status`と、`pw-dump`で取得した入出力ポートの遅延は、いずれも3,026、3,154、3,154、3,026フレームと変化した。96 kHzで処理して48 kHzで出力する試験では、Just Intonationの遅延は出力側で5,978フレームに相当する。PipeWireに通知する値は、これに周波数変換の実測遅延を加えた値と一致した。

### 外部プラグインを含むプリセット（工程4）

`f401c1a`で、VST 3とAudio Unitを含むプリセットをリモートから編集できるようにした。外部プラグインは実行せず、前後の音量を個別に変更できた。どちらの変更も出力波形に反映され、極性反転も残った。

初回接続、状態取得、変更通知、プリセット取得のいずれでも、外部プラグインと保存状態の本体は送信されなかった。リモート側で項目を減らしても、ローカル側では外部プラグインの順序と保存内容を保持した。元ファイルは変わらず、再読み込みにも成功した。不正な編集先と未知のエフェクトは引き続き拒否した。

### 文書、全体試験、配布物（工程5）

`7650def`で、日本語と英語のREADME、詳細情報、開発者向け文書を更新した。検証した実行ファイルの表示は、CLIとGTKの両方でPipeTune 2.20.7、EffeTune DSP 2.21.0だった。PipeTuneの番号は検証対象のコミットから`screw-up`が算出した。

| 試験 | 結果 |
| --- | --- |
| Debug | 320件すべて成功。うち1件は単独で再実行した。 |
| Release | 319件すべて成功。[メモリ割り当ての検査](https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/CMakeLists.txt#L807-L818)はDebugだけで実行する。 |
| アセット準備 | 3件すべて成功。 |
| 配布パッケージ | Debian trixieのamd64、i386、arm64、armhf、riscv64と、Ubuntu 24.04、26.04の各amd64、arm64の計9構成で成功。 |

Debugの並列実行中に、GTKの出力設定でDAC AからDAC Bへの選択変更を確認する試験が1回タイムアウトした。該当操作は単独で5回連続して成功し、GTKの操作試験一式も単独で通った。原因は特定できていない。待ち時間と判定条件は変えていない。ReleaseではGTKの操作試験を順番に実行した。どちらの構成も、CTestに登録された試験名と成功記録が一致した。

配布物は2.20.0の成果物を残すため、別の作業ディレクトリで作成した。初回のビルド中に親プロセスが終了したため、処理を続けていた各コンテナの終了コードとログを回収した。追加修正後にx86系4構成を作り直し、ArmとRISC-Vの5構成は同じビルドディレクトリの内容を引き継いだ。変更したソースの再コンパイルを確認し、各パッケージに収めるファイルを新たに配置してから検査した。

配布先ごとにパッケージをインストールし、CLIとGTKの起動を確認した。実行できるDSP共有ライブラリに合成和音を入力して、48 kHzと96 kHzで周波数比と遅延を測った。

| 配布先 | 音声を処理した実装 | ビルドとファイル検査までの実装 |
| --- | --- | --- |
| amd64 | Scalar、SIMD、x86-64-v3 | x86-64-v4 |
| i386 | Scalar、SIMD、x86-64-v3 | なし |
| arm64 | Scalar、SIMD、SVE | なし |
| armhf、riscv64 | Scalar、SIMD | なし |

ArmとRISC-VはQEMUで実行した。検証機はx86-64-v4に必要な命令に対応していない。実行した延べ25本の共有ライブラリでは、両方の周波数で工程2の測定結果と一致した。

### 警告の確認

初回有効化に備える処理で、構造体の一部だけを初期化した際にコンパイラから指摘を受けた。構造体全体を初期化するように修正し、最終ビルドでPipeTuneのコードに警告が出ないことを確認した。

Ubuntu 24.04と26.04のarm64では、パッケージの依存関係を計算する`dpkg-shlibdeps`が[動的ローダーの移設](https://bugs.debian.org/cgi-bin/bugreport.cgi?bug=1064840)を警告した。どちらもCLIとGTKの参照先から実ファイルをたどり、`libc6`の所有を確認した。パッケージが要求する`libc6`の下限は順に2.38、2.43で、導入済みの2.39、2.43が条件を満たす。9構成とも、パッケージの依存関係は保存済みの2.20.0と一致した。

[同梱のFFmpeg 6.1.6](https://github.com/FFmpeg/FFmpeg/tree/n6.1.6)の別ログには、Linuxで使わないデコーダー、未使用関数、配列境界、書式、並列ビルド数などに関する既存の警告があった。i386では[32ビット向けの実装](https://github.com/FFmpeg/FFmpeg/blob/n6.1.6/libavutil/x86/x86inc.asm#L100)に由来するコード領域の再配置も確認した。2.20.0と比べて、ビルドごとに変わる作業パスを除いた設定と、全9構成の同梱ライブラリ計36本の機械語部分が一致した。外部コードの変更や警告の抑制は行っていない。

以上の結果を各工程の完了条件と照合し、工程1から5までの完了を確認した。検証環境では、ログを`build/effetune-2210-logs/final/`、検証したパッケージを`build/effetune-2210-final-packaging/artifacts/deb/`に保存した。

[release]: https://github.com/Frieve-A/effetune/releases/tag/v2.21.0
[delta]: https://github.com/Frieve-A/effetune/compare/v2.20.0...v2.21.0
[core]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/CMakeLists.txt
[registry]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/registry.inc
[ji-guide]: https://github.com/Frieve-A/effetune/blob/v2.21.0/docs/i18n/ja/plugins/modulation.md#just-intonation
[ji-params]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/plugins/modulation/just_intonation/params.json
[ji-asset]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/plugins/modulation/just_intonation/kernel.cpp#L109-L115
[ji-modes]: https://github.com/Frieve-A/effetune/blob/v2.21.0/plugins/modulation/just_intonation.js#L14-L25
[ji-test]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/plugins/modulation/just_intonation/native_test.cpp
[md]: https://github.com/Frieve-A/effetune/blob/v2.21.0/dsp/plugins/lofi/md_simulator/kernel.cpp#L170-L178
[vst3]: https://github.com/Frieve-A/effetune/blob/v2.21.0/docs/i18n/ja/vst3.md
[au]: https://github.com/Frieve-A/effetune/blob/v2.21.0/docs/i18n/ja/au.md
[host]: https://github.com/Frieve-A/effetune/blob/v2.21.0/native/audio-engine/plugin-host/CMakeLists.txt
[host-state]: https://github.com/Frieve-A/effetune/blob/v2.21.0/plugins/hosted-plugin.js#L190-L203
[upstream-remote]: https://github.com/Frieve-A/effetune/blob/v2.21.0/js/remote/effect-describe.js
[generator]: ../../../pipetune/tools/generate-dsp-catalog.mjs
[loader]: ../../../pipetune/src/dsp_backend.cpp
[backends]: ../../../pipetune/cmake/EffeTuneNativeBackends.cmake
[catalog]: ../../../pipetune/src/dsp_catalog.h
[integration]: ../../../pipetune/test/effetune_integration_test.cpp
[artifact]: ../../../pipetune/test/effetune_backend_artifact_test.cpp
[packer]: ../../../pipetune/test/parameter-packer-parity.mjs
[pipeline]: ../../../pipetune/src/dsp_pipeline.cpp
[presets]: ../../../pipetune/test/preset_pipeline_test.cpp
[slot]: ../../../pipetune/test/dsp_pipeline_slot_test.cpp
[pipewire]: ../../../pipetune/src/pipewire_pipeline.cpp
[remote]: ../../../pipetune/src/remote_editor.cpp
[remote-test]: ../../../pipetune/test/remote-control.mjs
[readme-ja]: ../../../README_ja.md
[details-ja]: ../details.md
[make]: ../../../Makefile
[assets]: ../../../pipetune/asset-preparation/Makefile
[packages]: ../../../build_package.sh
