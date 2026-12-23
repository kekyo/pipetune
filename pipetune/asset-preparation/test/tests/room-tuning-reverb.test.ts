import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { expect, test } from 'vitest';
import { encodeWave } from '../support/wave';

const upstream = process.env.PIPETUNE_EFFETUNE_SOURCE!;
const load = (file: string) =>
  import(/* @vite-ignore */ pathToFileURL(join(upstream, file)).href);

test('Room Tuning preserves the two arrivals and the measured room at every processing rate', async () => {
  const directory = await mkdtemp(join(tmpdir(), 'pipetune-room-tuning-'));
  const { prepareRoomIrKernel, ROOM_IR_PROCESSING } = await load(
    'js/ir-library/room-tuning-ir.js'
  );
  const { emitPreparedIr } = await load('js/ir-library/ir-preparation.js');
  const { instantiateDsp } = await load('js/audio/dsp-wasm-loader.js');
  const { DSP_PARAM_PACKERS } = await load('js/audio/dsp-params.generated.js');
  const bytes = await readFile(
    join(upstream, 'plugins/dsp/effetune-dsp.simd.wasm')
  );
  const { createProject } = await load('features/room-tuning/model.js');
  const { acousticSolids } = await load('features/room-tuning/acoustics.js');
  const { solveModes } = await load('features/room-tuning/modal.js');
  const { generateRoomIr } = await load('features/room-tuning/reverb.js');
  try {
    const library = join(directory, 'effetune', 'ir-library');
    await mkdir(library, { recursive: true });
    const preset = join(directory, 'room.effetune_preset');
    const render = (rate: number, ch: number, backend: string) =>
      spawnSync(
        process.env.PIPETUNE_ASSET_DRIVER!,
        [preset, String(rate), '2', '8192', String(ch), backend],
        {
          encoding: 'utf8',
          env: {
            ...process.env,
            XDG_CONFIG_HOME: directory,
            XDG_CACHE_HOME: directory,
            PATH: '/nonexistent',
          },
        }
      );
    const impulses = [new Float32Array(2048), new Float32Array(2048)];
    impulses[0][480] = 0.8;
    impulses[1][486] = 0.4;
    // Use the same model calculation as EffeTune's Room Tuning worker.
    const model = createProject();
    const table = solveModes(acousticSolids(model, 'current'), {
      mobile: true,
    });
    const roomIr = generateRoomIr(model, 'current', table);
    for (const channels of [impulses, roomIr.channels, [impulses[0]]]) {
      const wav = encodeWave(channels, 48000);
      const sha256 = createHash('sha256').update(wav).digest('hex');
      const ir = sha256.slice(0, 24);
      const storageName = ir + '.wav';
      await writeFile(join(library, storageName), wav);
      const original = {
        role: 'single',
        fileName: 'Room.wav',
        storageName,
        sha256,
        byteLength: wav.length,
      };
      const entry = {
        irId: ir,
        composition: 'single',
        originals: [original],
        bytes: wav.length,
      };
      await writeFile(
        join(library, 'index.json'),
        JSON.stringify({ version: 1, entries: { [ir]: entry } })
      );
      const settings =
        channels === impulses ? { de: false } : { dw: -3, dl: -6, pd: 1 };
      await writeFile(
        preset,
        JSON.stringify([{ nm: 'Room Tuning Reverb', ir, ...settings }])
      );
      if (channels.length !== 2) {
        const invalid = render(48000, 0, 'scalar');
        expect(invalid.status).not.toBe(0);
        expect(invalid.stderr).toContain('stereo');
        continue;
      }
      for (const rate of [
        32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000,
      ]) {
        const { descriptor } = await prepareRoomIrKernel(
          { channels, sampleRate: 48000 },
          { sampleRate: rate },
          { emit: emitPreparedIr }
        );
        const engine = await instantiateDsp(new Uint8Array(bytes).buffer);
        try {
          expect(engine.createEngine()).not.toBe(0);
          expect(engine.prepare(rate, 2, 128, 0)).toBe(0);
          const type = 'RoomTuningReverbPlugin';
          const id = engine.createInstance(type);
          const packer = DSP_PARAM_PACKERS.get(type);
          expect(
            engine.instanceSetParams(
              id,
              packer.pack({ ...ROOM_IR_PROCESSING, ...settings }),
              packer.hash
            )
          ).toBe(0);
          expect(
            engine.instanceSetAsset(
              id,
              0,
              descriptor.payload,
              descriptor,
              descriptor.formatTag
            )
          ).toBe(0);
          const block = engine
            .getArenaViews()
            .scratch.allChannels.subarray(0, 256);
          const pointer = engine.pointerForArenaView(block);
          for (
            let n = 0;
            n < 128 && (engine.instanceAssetState(id, 0) & 255) === 2;
            n++
          ) {
            block.fill(0);
            expect(
              engine.instanceProcess(id, pointer, 2, 128, (n * 128) / rate)
            ).toBe(0);
          }
          expect(engine.instanceAssetState(id, 0) & 255).toBe(3);
          for (const ch of [0, 1]) {
            expect(engine.resetInstance(id)).toBe(0);
            const expected = new Float32Array(8192);
            for (let frame = 0; frame < 8192; frame += 128) {
              block.fill(0);
              if (!frame) block[128 * ch] = 1;
              expect(
                engine.instanceProcess(id, pointer, 2, 128, frame / rate)
              ).toBe(0);
              expected.set(block.subarray(128 * ch, 128 * ch + 128), frame);
            }
            for (const backend of ['scalar', 'simd']) {
              const output = render(rate, ch, backend);
              expect(output.status, output.stderr).toBe(0);
              const [count, delay, ...pcm] = output.stdout
                .trim()
                .split(/\s+/)
                .map(Number);
              expect(count, output.stderr).toBe(1);
              expect(delay).toBe(rate >= 88200 ? 382 : 128);
              expect(pcm.length).toBe(16384);
              let error = 0;
              for (let i = 0; i < 8192; i++)
                error = Math.max(
                  error,
                  Math.abs(pcm[ch * 8192 + i] - expected[i]),
                  Math.abs(pcm[(1 - ch) * 8192 + i])
                );
              expect(error, backend + ' ' + rate).toBeLessThanOrEqual(0.0002);
              if (ch === 1) expect(output.stderr).toContain('cacheHits=1');
            }
          }
        } finally {
          engine.close();
        }
      }
      await writeFile(preset, JSON.stringify([{ nm: 'IR Reverb', ir }]));
      expect(render(48000, 0, 'scalar').stderr).toContain('cacheHits=0');
      await rm(join(library, storageName));
      await writeFile(
        preset,
        JSON.stringify([{ nm: 'Room Tuning Reverb', ir }])
      );
      expect(render(48000, 0, 'scalar').status).not.toBe(0);
    }
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
