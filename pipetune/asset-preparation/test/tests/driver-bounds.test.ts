import { spawnSync } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect, test } from 'vitest';

test.each([
  ['4294967298', '1'],
  ['2', '4294967297'],
])(
  'rejects unrepresentable PCM dimensions %s x %s',
  async (channels, frames) => {
    const directory = await mkdtemp(join(tmpdir(), 'pipetune-driver-'));
    try {
      const preset = join(directory, 'empty.effetune_preset');
      await writeFile(preset, '{"pipeline":[]}');
      const result = spawnSync(process.env.PIPETUNE_ASSET_DRIVER!, [
        preset,
        '48000',
        channels,
        frames,
        '0',
      ]);
      expect(result.status).toBe(2);
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  }
);
