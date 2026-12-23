import { spawnSync } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { expect, test } from 'vitest';

const cases = [
  ...[512, 1024, 2048, 4096, 8192].flatMap((tp) =>
    ['lin', 'min'].map((pm) => ({ rate: 96000, bc: 2, tp, pm, lt: 128 }))
  ),
  ...[0, 256, 512, 1024].flatMap((lt) =>
    ['lin', 'min'].map((pm) => ({ rate: 48000, bc: 4, tp: 512, pm, lt }))
  ),
  { rate: 96000, bc: 3, tp: 4096, pm: 'lin', lt: 128 },
  { rate: 96000, bc: 2, tp: '512', pm: 'lin', lt: 128 },
  { rate: 96000, bc: 2, tp: 3000, pm: 'lin', lt: 128 },
];

test.each(cases)(
  'FIR Crossover at $rate Hz, $bc bands, $tp taps, $pm phase, latency $lt',
  async ({ rate, bc, tp, pm, lt }) => {
    const upstream = await import(
      /* @vite-ignore */ pathToFileURL(
        process.env.PIPETUNE_EFFETUNE_SOURCE +
          '/js/fir-crossover/design-core.js'
      ).href
    );
    const { channels, latencyInfo } = upstream.designFIRCrossover({
      sampleRate: rate,
      bandCount: bc,
      taps: tp,
      phase: pm,
      frequencies: [3000, 6000, 10000],
      slopes: [24, 24, 24],
    });
    const directory = await mkdtemp(join(tmpdir(), 'pipetune-crossover-'));
    try {
      const preset = join(directory, 'split.effetune_preset');
      const parameters = {
        bc,
        tp,
        pm,
        lt: String(lt),
        fd: 16384, // Stale delay from a previous 32768-tap linear filter.
        f1: 3000,
        f2: 6000,
        f3: 10000,
        s1: -24,
        s2: -24,
        s3: -24,
      };
      await writeFile(
        preset,
        JSON.stringify({
          pipeline: [{ name: 'FIR Crossover', channel: 'A', parameters }],
        })
      );
      const frames = channels[0].length + lt + 128;
      const result = spawnSync(
        process.env.PIPETUNE_ASSET_DRIVER!,
        [
          preset,
          String(rate),
          String(2 * bc),
          String(frames),
          'stereo-impulse',
        ],
        { encoding: 'utf8', maxBuffer: 8 * 1024 * 1024 }
      );
      expect(result.status, result.stderr).toBe(0);
      const [count, delay, ...pcm] = result.stdout
        .trim()
        .split(/\s+/)
        .map(Number);
      expect(count).toBe(1);
      expect(delay).toBe(lt + latencyInfo.filterDelaySamples);
      expect(pcm).toHaveLength(frames * 2 * bc);

      let error = 0;
      for (const [side, gain] of [1, -0.5].entries()) {
        let peak = 0,
          peakFrame = -1;
        for (let frame = 0; frame < frames; ++frame) {
          let sum = 0;
          for (let band = 0; band < bc; ++band) {
            const sample = pcm[(2 * band + side) * frames + frame];
            const expected = gain * (channels[band][frame - lt] ?? 0);
            error = Math.max(error, Math.abs(sample - expected));
            sum += sample;
          }
          if (Math.abs(sum) > peak) {
            peak = Math.abs(sum);
            peakFrame = frame;
          }
        }
        if (pm === 'lin') expect(peakFrame).toBe(delay);
      }
      expect(error).toBeLessThanOrEqual(0.0002);
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  }
);
