import { spawnSync } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { expect, test } from 'vitest';

const scenarios = [
  { rate: 48000, lt: 128, design: {} },
  { rate: 44100, lt: 0, design: { hd: 'kemar', sa: 20, tc: 0, hs: 80 } },
  { rate: 88200, lt: 512, design: { hd: 's5', sa: 40, hs: 110, tc: 95 } },
  {
    rate: 96000,
    lt: 128,
    design: { hd: 's1', sa: 60, hs: 120, tc: 100, rm: 20, rd: 100 },
  },
  { rate: 176400, lt: 256, design: { hd: 's13', sa: 50, rm: 50, rd: 250 } },
  { rate: 192000, lt: 1024, design: { hd: 's18', sa: 30, rm: 100, rd: 500 } },
];

test.each(scenarios)(
  'Speaker Virtualizer renders all four paths at $rate Hz, latency $lt',
  async ({ rate, lt, design }) => {
    const upstream = process.env.PIPETUNE_EFFETUNE_SOURCE!;
    const load = (file: string) =>
      import(/* @vite-ignore */ pathToFileURL(join(upstream, file)).href);
    const { HRIR_DATA } = await load(
      'js/speaker-virtualizer/hrir-data.generated.js'
    );
    const { designSpeakerVirtualizer } = await load(
      'js/speaker-virtualizer/design-core.js'
    );
    const { trueStereoAssetChannels } = await load(
      'tests/helpers/fir-plugin-test-utils.mjs'
    );
    const { payload, taps } = designSpeakerVirtualizer(
      { ...design, sampleRate: rate },
      HRIR_DATA
    );
    const paths = trueStereoAssetChannels(payload);
    const directory = await mkdtemp(join(tmpdir(), 'pipetune-virtualizer-'));
    try {
      const preset = join(directory, 'virtual.effetune_preset');
      const frames = taps + lt;
      await writeFile(
        preset,
        JSON.stringify([
          { nm: 'Speaker Virtualizer', ...design, lt: String(lt), fd: 17 },
        ])
      );
      for (const input of [0, 1]) {
        const result = spawnSync(
          process.env.PIPETUNE_ASSET_DRIVER!,
          [
            preset,
            String(rate),
            '2',
            String(frames),
            String(input),
            input ? 'simd' : 'scalar',
          ],
          {
            env: {
              ...process.env,
              XDG_CACHE_HOME: directory,
              PATH: '/nonexistent',
            },
            encoding: 'utf8',
            maxBuffer: 12 * 1024 * 1024,
          }
        );
        expect(result.status, result.stderr).toBe(0);
        const [active, latency, ...pcm] = result.stdout
          .trim()
          .split(/\s+/)
          .map(Number);
        expect(active, result.stderr).toBe(1);
        expect(latency).toBe(lt + Math.round((rate * 160) / 48000));
        expect(pcm).toHaveLength(frames * 2);
        expect(result.stderr).toContain('cacheHits=' + input);
        for (const ear of [0, 1]) {
          const reference = paths[input * 2 + ear];
          let max = 0;
          for (let frame = 0; frame < frames; frame++)
            max = Math.max(
              max,
              Math.abs(pcm[ear * frames + frame] - (reference[frame - lt] ?? 0))
            );
          expect(max, 'input ' + input + ' ear ' + ear).toBeLessThanOrEqual(
            0.0002
          );
        }
      }
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  }
);
