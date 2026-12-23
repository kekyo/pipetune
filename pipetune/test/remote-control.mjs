import assert from "node:assert/strict";
import { spawn, spawnSync, execFileSync } from "node:child_process";
import { once } from "node:events";
import { join } from "node:path";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import { createHash } from "node:crypto";
import { setTimeout as delay } from "node:timers/promises";

const [bin, render] = process.argv.slice(2);
const cli = (...args) =>
  execFileSync(bin, args, {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
  }).trim();
const preset = join(process.env.XDG_RUNTIME_DIR, "local.effetune_preset");
const local = (value) =>
  JSON.stringify({
    pipeline: [{ name: "Volume", enabled: true, parameters: { vl: value } }],
  });
await writeFile(preset, local(-6));
const daemon = spawn(bin, ["daemon"], { stdio: ["ignore", "ignore", "pipe"] });
const stopped = once(daemon, "exit");
let diagnostic = "";
daemon.stderr.on("data", (chunk) => (diagnostic += chunk));
const connect = async (link) => {
  const url = new URL(link);
  url.protocol = url.protocol === "https:" ? "wss:" : "ws:";
  const socket = new WebSocket(url);
  const messages = [];
  socket.addEventListener("message", (e) => messages.push(JSON.parse(e.data)));
  await once(socket, "open", { signal: AbortSignal.timeout(5000) });
  let seq = 0;
  const receive = async (match) => {
    for (let i = 0; i < 500; i++) {
      const index = messages.findIndex(match);
      if (index >= 0) return messages.splice(index, 1)[0];
      await delay(10);
    }
    throw Error("Missing remote reply, received " + JSON.stringify(messages));
  };
  return {
    socket,
    receive,
    request: async (message, op, success = true) => {
      const number = ++seq;
      socket.send(JSON.stringify({ ...message, seq: number }));
      const ack = await receive((m) => m.op === "ack" && m.seq === number);
      assert.equal(ack.ok, success, JSON.stringify(ack));
      return op && receive((m) => m.op === op && m.seq === number);
    },
  };
};
try {
  for (let i = 0; i < 200 && spawnSync(bin, ["--status"]).status !== 0; i++)
    await delay(25);
  assert.equal(spawnSync(bin, ["remote", "link"]).status, 1);
  cli("--load-preset", preset);
  const pair = cli("remote", "enable", "127.0.0.1", "0");
  const publicStatus = () => JSON.parse(cli("--status")).remoteListener;
  assert.equal(publicStatus().port, Number(new URL(pair).port));
  assert.equal(publicStatus().address, "127.0.0.1");
  assert.equal(publicStatus().clients, 0);
  const firstRevision = publicStatus().revision;
  const token = new URL(pair).searchParams.get("t");
  assert.ok(!cli("--status").includes(token), "status subscribers must not receive pairing credentials");
  assert.equal(cli("remote", "link"), pair);
  assert.match(await (await fetch(pair)).text(), /<html/iu);
  assert.equal((await fetch(new URL("/electron/main.cjs", pair))).status, 404);
  assert.equal(
    (await fetch(pair, { headers: { Origin: "http://other.invalid" } })).status,
    403,
  );
  const editor = await connect(pair);
  const initial = await editor.request({ op: "hello", v: 1 }, "state");
  assert.equal(publicStatus().clients, 1);
  assert.equal(initial.appName, "PipeTune");
  assert.ok(initial.effects.includes("Volume"));
  assert.ok(initial.features.includes("savePreset"));
  for (const name of ["Mode Swap", "Swing", "Room Tuning Reverb", "Speaker Virtualizer"])
    assert.ok(initial.effects.includes(name), name);
  assert.deepEqual(initial.pipeline, [{ nm: "Volume", en: true, vl: -6 }]);
  const corrections = [
    { nm: "Headphone EQ", en: true, tp: 8192, lt: "0" },
    { nm: "15Band PEQ", en: true, mg: -3 },
    { nm: "Distortion Correction", en: true },
  ];
  assert.ok(corrections.every(stage => initial.effects.includes(stage.nm)));
  await editor.request({ op: "chain", pipeline: corrections });
  assert.deepEqual((await editor.request({ op: "get" }, "state")).pipeline, corrections);
  assert.equal(JSON.parse(cli("--status")).activePluginCount, 3);
  await editor.request({
    op: "chain",
    pipeline: [{ nm: "Volume", en: true, vl: -12 }],
  });
  await editor.request(
    { op: "chain", pipeline: [{ nm: "unknown" }] },
    null,
    false,
  );
  await editor.request({ op: "bypass", on: true });
  await editor.request({ op: "params", index: 0, params: { vl: -4 } });
  await editor.request({ op: "bypass", on: false });
  const state = await editor.request({ op: "get" }, "state");
  assert.equal(state.pipeline[0].vl, -4);
  assert.equal(state.masterBypass, false);
  assert.ok(state.rev > initial.rev);
  const presets = await editor.request({ op: "listPresets" }, "presets");
  assert.ok(presets.names.length > 0);
  assert.ok(
    Array.isArray(
      (
        await editor.request(
          { op: "getPreset", name: presets.names[0] },
          "preset",
        )
      ).pipeline,
    ),
  );
  const closed = once(editor.socket, "close");
  const rotated = cli("remote", "rotate");
  assert.ok(publicStatus().revision > firstRevision);
  assert.equal(publicStatus().clients, 0);
  assert.equal((await closed)[0].code, 4401);
  assert.notEqual(rotated, pair);
  const invalid = new WebSocket(pair.replace(/^http/u, "ws"));
  assert.equal(
    (await once(invalid, "close", { signal: AbortSignal.timeout(5000) }))[0]
      .code,
    4401,
  );
  const next = await connect(rotated);
  assert.deepEqual(
    (await next.request({ op: "get" }, "state")).pipeline,
    state.pipeline,
  );
  const observer = await connect(rotated);
  const current = await observer.request({ op: "get" }, "state");
  await observer.request(
    { op: "params", index: 0, params: { vl: 900 } },
    null,
    false,
  );
  const missing = [
    {
      nm: "IR Reverb",
      en: true,
      ir: "aaaaaaaaaaaaaaaaaaaaaaaa",
      cr: "full",
      lt: 128,
    },
  ];
  await next.request({ op: "chain", pipeline: missing }, null, false);
  assert.equal((await next.request({ op: "get" }, "state")).rev, current.rev);
  // The pending candidate must lose to a later accepted edit on the same stream.
  const canceled = next.request(
    { op: "chain", pipeline: missing },
    null,
    false,
  );
  await next.request({ op: "params", index: 0, params: { vl: -8 } });
  await canceled;
  await observer.receive((m) => m.op === "state" && m.pipeline[0]?.vl === -8);
  await observer.request({
    op: "chain",
    pipeline: [{ nm: "Volume", en: true, vl: -10 }],
  });
  await next.receive((m) => m.op === "state" && m.pipeline[0]?.vl === -10);
  assert.equal(JSON.parse(cli("--status")).activePluginCount, 1);
  cli("rate", "set", "48000", "suggest");
  await next.request({ op: "chain", pipeline: [{ nm: "MD Simulator", md: "SP (292 kbps)" }] });
  for (const [md, frames] of [["SP (292 kbps)", 3026], ["LP2 (132 kbps)", 3154],
                              ["LP4 (66 kbps)", 3154], ["SP (292 kbps)", 3026]]) {
    await next.request({ op: "params", index: 0, params: { md } });
    assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, frames);
  }
  const tuning = join(process.env.XDG_RUNTIME_DIR, "tuning.effetune_preset");
  await writeFile(tuning, JSON.stringify([{ nm: "Just Intonation", ch: "34" }]));
  cli("--load-preset", tuning);
  for (const rate of ["48000", "44100", "automatic", "192000", "48000"]) {
    if (rate === "automatic") cli("rate", "set", rate);
    else cli("rate", "set", rate, "suggest");
    const status = JSON.parse(cli("--status"));
    if (rate === "automatic") assert.ok([48000, 96000].includes(status.dspSampleRate));
    else assert.equal(status.dspSampleRate, Number(rate));
    const latency = { 48000: 5963, 96000: 11956 }[status.dspSampleRate] ?? 0;
    assert.equal(status.dspLatencyFrames, latency);
    assert.equal(status.activePluginCount, latency ? 1 : 0);
    assert.equal(status.outputPeaks.length, latency ? 4 : 2);
    assert.equal(status.presetEntries[0].state, latency ? "enabled" : "ignored");
  }
  await next.request({ op: "params", index: 0, params: { ch: "A" } });
  assert.equal(JSON.parse(cli("--status")).activePluginCount, 0);
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 0);
  await next.request({ op: "params", index: 0, params: { ch: "34" } });
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 5963);
  await next.request({ op: "chain", pipeline: [{ nm: "Volume", en: true, vl: -10 }] });
  cli("rate", "set", "96000", "suggest");
  assert.equal(
    (await next.request({ op: "get" }, "state")).pipeline[0].vl,
    -10,
  );
  if (
    JSON.parse(cli("--status")).availableDspBackends.some(
      (backend) => backend.name === "simd" && backend.available,
    )
  ) {
    cli("dsp", "set", "simd");
    assert.equal(
      (await next.request({ op: "get" }, "state")).pipeline[0].vl,
      -10,
    );
  }
  cli("dsp", "set", "scalar");
  assert.equal(
    (await next.request({ op: "get" }, "state")).pipeline[0].vl,
    -10,
  );
  cli("--load-preset", preset);
  await observer.receive((m) => m.op === "state" && m.pipeline[0]?.vl === -6);
  await writeFile(preset, local(-3));
  await observer.receive((m) => m.op === "state" && m.pipeline[0]?.vl === -3);

  const metered = [
    { nm: "Volume", en: true, vl: -7 },
    { nm: "Level Meter", en: true, ch: "A" },
    { nm: "Matrix", en: true, mx: "0011" },
    { nm: "Spectrum Analyzer", en: true, dr: -80, pt: 10 },
    { nm: "Stereo Meter", en: true, dc: 250 },
  ];
  const meteredPreset = join(process.env.XDG_RUNTIME_DIR, "metered.effetune_preset");
  await writeFile(meteredPreset, JSON.stringify(metered));
  cli("--load-preset", meteredPreset);
  const echoed = (await next.request({ op: "get" }, "state")).pipeline;
  assert.deepEqual(echoed, metered);
  // EffeTune sends the whole chain even when the user moves just the volume slider.
  echoed[0].vl = -13;
  await next.request({ op: "chain", pipeline: echoed });
  assert.deepEqual((await observer.request({ op: "get" }, "state")).pipeline, echoed);
  assert.ok(metered.every((stage) => initial.effects.includes(stage.nm)));
  await next.request({ op: "params", index: 2, params: { mx: "0110" } });
  echoed[2].mx = "0110";
  assert.deepEqual((await observer.request({ op: "get" }, "state")).pipeline, echoed);
  const meteredStatus = JSON.parse(cli("--status"));
  assert.equal(meteredStatus.activePluginCount, 2);
  assert.equal(meteredStatus.presetEntries[1].state, "ignored");
  assert.equal(meteredStatus.presetEntries[4].state, "ignored");

  const library = join(process.env.XDG_CONFIG_HOME, "effetune");
  await mkdir(library, { recursive: true });
  const mixed = [
    { nm: "Volume", en: true, vl: -2 },
    { nm: "VST 3", en: true, kd: "inst", st: "private-vst" },
    { nm: "Audio Unit", en: true, kd: "fx", st: "private-au" },
    { nm: "Volume", en: true, vl: -3 },
  ];
  await writeFile(
    join(library, "effetune_presets.json"),
    JSON.stringify({ Metered: { plugins: metered }, Mixed: { plugins: mixed } }),
  );
  assert.ok((await next.request({ op: "listPresets" }, "presets")).names.includes("Metered"));
  assert.deepEqual((await next.request({ op: "getPreset", name: "Metered" }, "preset")).pipeline, metered);

  const visible = [mixed[0], mixed[3]];
  const mixedPath = join(process.env.XDG_RUNTIME_DIR, "mixed.effetune_preset");
  await writeFile(mixedPath, JSON.stringify(mixed));
  cli("--load-preset", mixedPath);
  const pushed = await observer.receive((msg) => msg.op === "state" && msg.pipeline[0]?.vl === -2);
  assert.deepEqual(pushed.pipeline, visible);
  const hello = await next.request({ op: "hello", v: 1 }, "state");
  assert.deepEqual(hello.pipeline, visible);
  assert.ok(!hello.effects.includes("VST 3") && !hello.effects.includes("Audio Unit"));
  assert.deepEqual((await next.request({ op: "getPreset", name: "Mixed" }, "preset")).pipeline, visible);
  await next.request({ op: "params", index: 1, params: { vl: -8 } });
  const edited = (await observer.request({ op: "get" }, "state")).pipeline;
  assert.deepEqual(edited, [visible[0], { ...visible[1], vl: -8 }]);
  edited[0].vl = -9;
  await observer.request({ op: "chain", pipeline: edited });
  assert.deepEqual((await next.request({ op: "get" }, "state")).pipeline, edited);
  await next.request({ op: "params", index: 2, params: { vl: -1 } }, null, false);
  for (const stage of mixed.slice(1, 3))
    await next.request({ op: "chain", pipeline: [stage] }, null, false);
  assert.deepEqual(JSON.parse(cli("--status")).presetEntries.map((item) => item.name), mixed.map((item) => item.nm));
  assert.equal(await readFile(mixedPath, "utf8"), JSON.stringify(mixed));
  await next.request({ op: "chain", pipeline: [edited[0]] });
  const shortened = JSON.parse(cli("--status")).presetEntries;
  assert.deepEqual(shortened.map((item) => item.name), ["Volume", "VST 3", "Audio Unit"]);
  assert.deepEqual(shortened.map((item) => item.state), ["enabled", "ignored", "ignored"]);
  mixed[3].vl = -5;
  await writeFile(mixedPath, JSON.stringify(mixed));
  const reloaded = await observer.receive((msg) => msg.op === "state" && msg.pipeline.at(-1)?.vl === -5);
  assert.deepEqual(reloaded.pipeline, visible);
  assert.equal(JSON.parse(cli("--status")).activePluginCount, 2);

  const widePreset = join(process.env.XDG_RUNTIME_DIR, "wide.effetune_preset");
  const matrix = [{ nm: "Matrix", en: true, mx: "0213", ch: "A" }];
  await writeFile(widePreset, JSON.stringify(matrix));
  await next.request({ op: "bypass", on: true });
  cli("--load-preset", widePreset);
  assert.equal(
    (await next.request({ op: "get" }, "state")).masterBypass,
    false,
    "selecting a local preset must resume DSP when it changes the channel count",
  );
  await next.request({ op: "bypass", on: true });
  cli("bypass");
  assert.equal(
    (await next.request({ op: "get" }, "state")).masterBypass,
    false,
  );
  await next.request({ op: "chain", pipeline: matrix });
  assert.equal(JSON.parse(cli("--status")).inMemoryPreset, true);
  await next.request({ op: "bypass", on: true });
  await next.request({
    op: "chain",
    pipeline: [{ nm: "Volume", en: true, vl: -6 }],
  });
  assert.equal(
    (await next.request({ op: "get" }, "state")).masterBypass,
    true,
    "changing channel count from an editor must preserve its master bypass",
  );
  await next.request({ op: "bypass", on: false });
  const irDir = join(library, "ir-library"),
    measurements = join(library, "measurement-backups"),
    bank = join(library, "instruments");
  for (const directory of [irDir, measurements, bank])
    await mkdir(directory, { recursive: true });
  const wave = Buffer.alloc(44 + 512 * 4);
  wave.write("RIFF");
  wave.writeUInt32LE(wave.length - 8, 4);
  wave.write("WAVEfmt ", 8);
  wave.writeUInt32LE(16, 16);
  wave.writeUInt16LE(3, 20);
  wave.writeUInt16LE(2, 22);
  wave.writeUInt32LE(48000, 24);
  wave.writeUInt32LE(384000, 28);
  wave.writeUInt16LE(8, 32);
  wave.writeUInt16LE(32, 34);
  wave.write("data", 36);
  wave.writeUInt32LE(wave.length - 44, 40);
  wave.writeFloatLE(1, 44);
  const sha256 = createHash("sha256").update(wave).digest("hex"),
    id = sha256.slice(0, 24);
  await writeFile(join(irDir, id + ".wav"), wave);
  await writeFile(
    join(irDir, "index.json"),
    JSON.stringify({
      version: 1,
      entries: {
        [id]: {
          irId: id,
          composition: "single",
          bytes: wave.length,
          originals: [
            {
              role: "single",
              fileName: "impulse.wav",
              storageName: id + ".wav",
              sha256,
              byteLength: wave.length,
            },
          ],
        },
      },
    }),
  );
  await writeFile(join(bank, "a.wav"), wave);
  await writeFile(join(bank, "note.sfz"), "<region> sample=a.wav key=83");
  await writeFile(
    join(library, "sfz-references.json"),
    JSON.stringify([
      { id, name: "test", root: bank, path: join(bank, "note.sfz") },
    ]),
  );
  for (const side of ["left", "right"])
    await writeFile(
      join(measurements, side + ".json"),
      JSON.stringify({
        id: side,
        averageFrequencyResponse: [
          [20, 0],
          [1000, 4],
          [20000, 0],
        ],
      }),
    );
  for (const stage of [
    { nm: "IR Reverb", ir: id, cr: "full", lt: 128 },
    { nm: "Room EQ", ms0: "left", ms1: "right", pm: "lin", tp: 8192, lt: 128 },
    { nm: "SoundFont Note Player", sf: id, mn: 83, mx: 83 },
  ]) {
    await next.request({ op: "chain", pipeline: [stage] });
    const status = JSON.parse(cli("--status"));
    assert.equal(status.activePluginCount, 1);
    assert.ok(status.dspLatencyFrames > 0, stage.nm);
  }
  cli("rate", "set", "48000", "suggest");
  const roomChain = [
    { nm: "Mode Swap", en: true, im: "Auto", ms: "Natural" },
    { nm: "Swing", en: true, am4: 0, am8: 0, am16: 0 },
    { nm: "Room Tuning Reverb", en: true, ir: id, roomName: "Studio", roomLayout: "plan" },
    { nm: "Speaker Virtualizer", en: true, hd: "ku100", sa: 30, lt: "128" },
  ];
  const source = join(library, "effetune_presets.json");
  const beforeSave = await readFile(source, "utf8");
  const name = "Studio 2.23";
  await next.request({ op: "chain", pipeline: roomChain });
  await next.request({ op: "savePreset", name, pipeline: roomChain });
  for (const [index, params] of [
    [0, { ms: "Harmonic" }], [1, { am8: 5 }], [2, { dw: -3 }],
    [3, { sa: 50, rm: 45 }], [3, { sa: 20, hd: "s2", lt: "256" }],
  ]) {
    await next.request({ op: "params", index, params });
    Object.assign(roomChain[index], params);
  }
  const revised = await next.request({ op: "get" }, "state");
  assert.deepEqual(revised.pipeline, roomChain);
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 11264 + 13440 + 128 + 416);
  await next.request({ op: "savePreset", name, pipeline: revised.pipeline });
  await next.request({ op: "savePreset", name: "Metered", pipeline: [roomChain[0]] });
  for (const invalid of ["", "  ", "__proto__", "x".repeat(257)])
    await next.request({ op: "savePreset", name: invalid, pipeline: [] }, null, false);
  await next.request({ op: "savePreset", name, pipeline: [{ nm: "unknown" }] }, null, false);
  assert.equal((await next.request({ op: "get" }, "state")).rev, revised.rev);
  assert.equal(await readFile(source, "utf8"), beforeSave);
  await next.request({ op: "chain", pipeline: [] });
  assert.ok((await observer.request({ op: "listPresets" }, "presets")).names.includes(name));
  const saved = await observer.request({ op: "getPreset", name }, "preset");
  assert.deepEqual(saved.pipeline, roomChain);
  const comparePath = join(process.env.XDG_RUNTIME_DIR, "studio.effetune_preset");
  const play = async (pipeline) => {
    await writeFile(comparePath, JSON.stringify(pipeline));
    return execFileSync(render, [comparePath, "48000", "2", "32768", "stereo-impulse"], {
      maxBuffer: 2 * 1024 * 1024, stdio: ["ignore", "pipe", "pipe"],
    });
  };
  const before = await play(revised.pipeline);
  assert.equal((await play(saved.pipeline)).equals(before), true);
  const [active, latency, ...samples] = before.toString().trim().split(/\s+/).map(Number);
  assert.equal(active, 4);
  assert.equal(latency, 25248);
  assert.ok(samples.slice(0, 32768).some((value) => Math.abs(value) > 0.001));
  assert.ok(samples.slice(32768).some((value) => Math.abs(value) > 0.001));
  await next.request({ op: "chain", pipeline: saved.pipeline });
  assert.equal(JSON.parse(cli("--status")).activePluginCount, 4);
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 11264 + 13440 + 128 + 416);
  assert.deepEqual((await observer.request({ op: "getPreset", name: "Metered" }, "preset")).pipeline, [roomChain[0]]);
  const remoteFile = join(process.env.XDG_CONFIG_HOME, "pipetune", "remote-presets.json");
  const stored = await readFile(remoteFile, "utf8");
  assert.deepEqual(JSON.parse(stored)[name].plugins, roomChain);
  await writeFile(remoteFile, "{");
  await next.request({ op: "savePreset", name, pipeline: [] }, null, false);
  assert.equal(await readFile(remoteFile, "utf8"), "{");
  await writeFile(remoteFile, stored);
  cli("rate", "set", "96000", "suggest");
  const liveIr = { nm: "IR Reverb", en: true, ir: id, cr: "full", lt: 128 };
  const trim = { nm: "Volume", en: true, vl: -3 };
  await next.request({ op: "chain", pipeline: [liveIr, trim] });
  await next.request({ op: "bypass", on: true });
  await next.request({ op: "params", index: 0, params: { lt: 256 } });
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 256);
  const rejected = next.request({
    op: "params", index: 0, params: { ir: "aaaaaaaaaaaaaaaaaaaaaaaa" },
  }, null, false);
  await next.request({ op: "params", index: 1, params: { vl: -7 } });
  await rejected;
  const retimed = { ...liveIr, lt: 256 };
  const reordered = [{ ...trim, vl: -7 }, retimed];
  await next.request({ op: "chain", pipeline: reordered });
  const accepted = await observer.request({ op: "get" }, "state");
  assert.equal(accepted.masterBypass, true);
  assert.deepEqual(accepted.pipeline, reordered);
  await next.request({ op: "bypass", on: false });
  await next.request({ op: "params", index: 1, params: { ir: "" } });
  assert.equal(JSON.parse(cli("--status")).dspLatencyFrames, 0);
  observer.socket.close();
  const disabled = once(next.socket, "close");
  cli("remote", "disable");
  assert.equal((await disabled)[0].code, 1001);
  assert.equal(publicStatus().port, 0);
  const certificate = join(process.env.XDG_RUNTIME_DIR, "certificate.pem"),
    key = join(process.env.XDG_RUNTIME_DIR, "key.pem");
  execFileSync(
    "openssl",
    [
      "req",
      "-x509",
      "-newkey",
      "rsa:2048",
      "-nodes",
      "-days",
      "1",
      "-subj",
      "/CN=127.0.0.1",
      "-addext",
      "subjectAltName=IP:127.0.0.1",
      "-keyout",
      key,
      "-out",
      certificate,
    ],
    { stdio: "ignore" },
  );
  assert.equal(
    spawnSync(bin, ["remote", "enable", "127.0.0.1", "0", key, certificate])
      .status,
    1,
  );
  const secure = cli("remote", "enable", "127.0.0.1", "0", certificate, key);
  assert.match(secure, /^https:/u);
  assert.equal(publicStatus().certificate, certificate);
  assert.equal(publicStatus().key, key);
  execFileSync(
    process.execPath,
    [
      "--input-type=module",
      "-e",
      `
    import assert from "node:assert/strict";
    import {once} from "node:events";
    const link = process.env.PAIRED_LINK;
    assert.match(await (await fetch(link)).text(),/<html/i);
    const ws = new WebSocket(link.replace(/^https/,"wss"));
    await once(ws,"open");
    ws.send(JSON.stringify({op:"get",seq:1}));
    const [reply] = await once(ws,"message");
    assert.ok(JSON.parse(reply.data).ok);
    ws.close();`,
    ],
    {
      env: {
        ...process.env,
        NODE_EXTRA_CA_CERTS: certificate,
        PAIRED_LINK: secure,
      },
      timeout: 10000,
    },
  );
  cli("remote", "disable");
  assert.equal(spawnSync(bin, ["remote", "link"]).status, 1);
} finally {
  daemon.kill("SIGTERM");
  await stopped;
  if (diagnostic) process.stderr.write(diagnostic);
}
