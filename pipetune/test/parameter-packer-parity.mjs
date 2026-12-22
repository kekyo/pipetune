import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import process from 'node:process';
import { spawnSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const [runner, effetuneRoot] = process.argv.slice(2);
if (!runner || !effetuneRoot) {
  throw new Error('usage: parameter-packer-parity.mjs RUNNER EFFETUNE_ROOT');
}

const { loadParamSpecs } = await import(
  pathToFileURL(path.join(effetuneRoot, 'scripts/gen-dsp-params.mjs'))
);
const { DSP_PARAM_PACKERS } = await import(
  pathToFileURL(path.join(effetuneRoot, 'js/audio/dsp-params.generated.js'))
);

const makeDirectParameters = (spec, mode) => {
  const parameters = {};
  for (const field of spec.fields) {
    field.keys.forEach((key, index) => {
      if (mode === 'valid') {
        if (field.kind === 'bool') parameters[key] = index % 2 === 0;
        else if (field.kind === 'enum') parameters[key] = field.values.at(-1);
        else parameters[key] = index % 2 === 0 ? field.min : field.max;
      } else {
        parameters[key] = field.kind === 'bool' ? 2 : { invalid: true };
      }
    });
  }
  if (spec.structured) {
    parameters[spec.structured.key] = mode === 'valid' ? 'p00112x3456p78' : 12;
  }
  return parameters;
};

const makeContainerParameters = spec => {
  const parameters = {};
  for (const field of spec.fields) {
    if (field.arrayKey) {
      parameters[field.arrayKey] = field.defaults.map((value, index) =>
        field.kind === 'bool' ? index % 2 : field.kind === 'enum' ? field.values.at(-1) : field.max
      );
    }
    if (field.objectArrayKey) {
      parameters[field.objectArrayKey] ??= Array.from({ length: field.count }, () => ({}));
      parameters[field.objectArrayKey].forEach((entry, index) => {
        entry[field.memberKey] =
          field.kind === 'bool' ? index % 2 : field.kind === 'enum' ? field.values.at(-1) : field.min;
      });
    }
  }
  return parameters;
};

const cases = [];
for (const spec of loadParamSpecs(path.join(effetuneRoot, 'dsp/plugins'))) {
  cases.push({ type: spec.type, parameters: {} });
  cases.push({ type: spec.type, parameters: makeDirectParameters(spec, 'valid') });
  cases.push({ type: spec.type, parameters: makeDirectParameters(spec, 'invalid') });
  for (const field of spec.fields.filter(field => field.rejectInvalid)) {
    for (const key of field.keys) {
      cases.push({
        type: spec.type,
        parameters: { [key]: { invalid: true } },
        expectedRejectedKey: key
      });
    }
  }
  if (spec.fields.some(field => field.arrayKey || field.objectArrayKey)) {
    cases.push({ type: spec.type, parameters: makeContainerParameters(spec) });
  }
}
for (const matrix of [[], [0, -0.5], Array.from({ length: 256 }, (_, i) => (i - 128) / 128)]) {
  cases.push({ type: 'SpatialMapperPlugin', parameters: { dm: matrix, fm: matrix, rm: matrix } });
}
for (const type of ['SaturationPlugin', 'DynamicSaturationPlugin', 'ExciterPlugin',
  'HardClippingPlugin', 'HarmonicDistortionPlugin', 'MultibandSaturationPlugin']) {
  for (const os of [0, 1, 2, 3, 4, 8, 16, 17]) {
    cases.push({ type, parameters: { os } });
  }
}
for (const mask of [-1, 0, 1, 1.5, 32768, 65535, 65536]) {
  cases.push({
    type: 'BassManagementPlugin',
    parameters: {
      su: mask, ro: [1, 2, 3], fc: [20, 300], sl: [24, 36, 48, 96],
      rt: Array(16).fill(mask), ri: Array(16).fill(mask),
      rt0: 32768, ri0: 0, ro15: 2, fc15: 45, sl15: 96, lo: true
    }
  });
}
for (const tg of ['All', 'Classical', 'Electronic', 'Pop', 'Rock', 'Tilt']) {
  for (const mp of [false, true]) {
    cases.push({type: 'TonalBalanceEQPlugin', parameters: {tg, mp, at: 100}});
  }
}
const tonalSpec = loadParamSpecs(path.join(effetuneRoot, 'dsp/plugins'))
  .find(spec => spec.type === 'TonalBalanceEQPlugin');
for (const field of tonalSpec.fields) {
  for (const key of field.keys) {
    const values = field.kind === 'bool' ? [false, true, 0, 1, 2, null] :
      field.kind === 'enum' ? [...field.values, 'invalid', null] :
      [field.min - 1, field.min, field.max, field.max + 1, null, 'invalid'];
    for (const value of values) {
      cases.push({type: tonalSpec.type, parameters: {[key]: value}});
    }
  }
}
const adaptiveSpec = loadParamSpecs(path.join(effetuneRoot, 'dsp/plugins'))
  .find(spec => spec.type === 'AdaptivePredictionEffectPlugin');
for (const field of adaptiveSpec.fields) {
  const values = field.kind === 'bool' ? [false, true, 0, 1, 2, null, 'invalid'] :
    [field.min - 1, field.min, field.max, field.max + 1, -0.5, 0.5, null, 'invalid'];
  for (const value of values) {
    cases.push({type: adaptiveSpec.type, parameters: {[field.keys[0]]: value}});
  }
}
for (const mn of [0, 40, 100, 192, 300]) {
  for (const mx of [0, 50, 140, 240, 300]) {
    for (const ck of [false, true]) {
      cases.push({type: 'RhythmAnalyzerPlugin', parameters: {
        mn, mx, ck, sp: 16, vt: false, vm: true, ve: false, vl: true
      }});
    }
  }
}
for (const dm of ['band', 'drums', 'invalid', null, 0, 1, false]) {
  for (const ck of [false, true]) {
    cases.push({type: 'RhythmAnalyzerPlugin', parameters: {dm, ck}});
  }
}
for (const md of ['VU', 'PPM', 'RMS', 'Sample Peak', 'True Peak', 'Loudness', 'Custom']) {
  cases.push({type: 'AnalogMeterPlugin', parameters: {md}});
}
for (const de of ['Average Rectified', 'RMS', 'Sample Peak', 'True Peak', 'invalid', null]) {
  for (const nr of [0, 1, 300, 3000, 3001, null, 'invalid']) {
    for (const os of [-1, 0, 1.25, 25, 26, null, 'invalid']) {
      cases.push({type: 'AnalogMeterPlugin', parameters: {md: 'Custom', de, nr, os}});
    }
  }
}
for (const [key, values] of [
  ['ss', [-7, -6, -0.5, 0, 0.5, 6, 7, null, 'invalid']],
  ['pm', [-2, -1, 0, 60.5, 127, 128, null, 'invalid']],
  ['pv', [0, 1, 63.5, 100, 127, 128, null, 'invalid']],
  ['sp0', [-2, -1, 0, 1.5, 8388607, 8388608, null, 'invalid']],
  ['dt', ['Classic', 'Event', 'invalid', null, 0, 1, false]]
]) {
  for (const value of values) {
    cases.push({type: 'SFZNotePlayerPlugin', parameters: {[key]: value}});
  }
}
for (const tu of [-1, 0, 1, 2, 3, 'invalid']) {
  for (const tk of [-1, 0, 12, 23, 24, 'invalid']) {
    cases.push({type: 'SoundFontPlayerPlugin', parameters: {tu, tk}});
  }
}
for (const md of ['Encode Only', 'Encode + Artifacts', 'All', 'Artifacts + Decode',
  'Decode Only', 'invalid', null]) {
  cases.push({type: 'CassetteArtifactsPlugin', parameters: {md}});
}
for (const mn of [0, 21, 28, 108, 128]) {
  for (const mx of [0, 21, 91, 108, 128]) {
    for (const te of [false, true, 0, 1, 2, null, 'invalid']) {
      cases.push({type: 'NoteSpectrogramPlugin', parameters: {mn, mx, te}});
    }
  }
}
const noteDefaults = [...DSP_PARAM_PACKERS.get('NoteSpectrogramPlugin').pack({})];
if (JSON.stringify(noteDefaults) !== '[28,91,0,0]') {
  throw new Error('Note Spectrogram must use the app 2.16 default range with timbre and chord/key analysis disabled');
}
const rhythmDefaults = [...DSP_PARAM_PACKERS.get('RhythmAnalyzerPlugin').pack({})];
if (JSON.stringify(rhythmDefaults) !== '[40,240,0,0]') {
  throw new Error('Rhythm Analyzer must default to band display with metronome clicks disabled');
}
for (const ck of [false, true, 0, 1, 2, null, 'invalid']) {
  cases.push({type: 'NoteSpectrogramPlugin', parameters: {ck}});
}
cases.push({type: 'OscilloscopePlugin', parameters: {tm: 'Off'}});
for (const dt of [0, 0.001, 0.1, 1, 10, 11, null, 'invalid']) {
  cases.push({type: 'OscilloscopePlugin', parameters: {dt}});
}
const integerSpec = loadParamSpecs(path.join(effetuneRoot, 'dsp/plugins')).find(spec =>
  spec.fields.some(field =>
    field.kind === 'int' && field.min <= 1 && field.max >= 1 && !field.defaults.includes(1)
  )
);
if (!integerSpec) throw new Error('EffeTune has no suitable integer field for real-number parity');
const integerField = integerSpec.fields.find(field =>
  field.kind === 'int' && field.min <= 1 && field.max >= 1 && !field.defaults.includes(1)
);
cases.push({
  type: integerSpec.type,
  parameters: { [integerField.keys[0]]: '__PIPETUNE_REAL_ONE__' },
  expectedParameters: { [integerField.keys[0]]: 1 }
});
cases.push({
  type: 'MatrixPlugin',
  parameters: { mx: '00'.repeat(1025) },
  expectedError: true
});

const temporaryDirectory = fs.mkdtempSync(path.join(os.tmpdir(), 'pipetune-packer-'));
const requestPath = path.join(temporaryDirectory, 'request.json');
try {
  const encodedRequest = JSON.stringify({ cases })
    .replaceAll('"__PIPETUNE_REAL_ONE__"', '1.0');
  fs.writeFileSync(requestPath, encodedRequest);
  const execution = spawnSync(runner, [requestPath], {
    encoding: 'utf8',
    maxBuffer: 16 * 1024 * 1024
  });
  if (execution.status !== 0) {
    throw new Error(`native parameter packer failed:\n${execution.stderr}`);
  }
  const actual = JSON.parse(execution.stdout);
  if (!Array.isArray(actual.cases) || actual.cases.length !== cases.length) {
    throw new Error('native parameter packer returned an invalid case count');
  }

  cases.forEach((testCase, index) => {
    const packer = DSP_PARAM_PACKERS.get(testCase.type);
    if (!packer) throw new Error(`missing upstream packer for ${testCase.type}`);
    const expectedParameters = testCase.expectedParameters ?? testCase.parameters;
    let expectedFloats = [];
    let expectedBytes = [];
    let expectedError = false;
    try {
      expectedFloats = [...packer.pack(expectedParameters)];
      expectedBytes = packer.packBytes ? [...packer.packBytes(expectedParameters)] : [];
    } catch {
      expectedError = true;
    }
    const native = actual.cases[index];
    if (testCase.expectedRejectedKey) {
      if (!expectedError || native.error !== `invalid enum parameter ${testCase.expectedRejectedKey}`) {
        throw new Error(
          `parameter packing must reject invalid enum ${testCase.expectedRejectedKey} for ${testCase.type}`
        );
      }
      return;
    }
    if (testCase.expectedError) {
      if (native.error !== 'structured parameter capacity exceeded') {
        throw new Error(`parameter packing must reject excess structured data for ${testCase.type}`);
      }
      return;
    }
    if (expectedError) {
      if (native.error === '') {
        throw new Error(`parameter packing must reject invalid parameters for ${testCase.type}`);
      }
      return;
    }
    if (native.type !== testCase.type ||
        native.error !== '' ||
        native.hash !== packer.hash ||
        native.floatCount !== packer.floatCount ||
        JSON.stringify(native.floats) !== JSON.stringify(expectedFloats) ||
        JSON.stringify(native.bytes) !== JSON.stringify(expectedBytes)) {
      throw new Error(
        `parameter packing differs for ${testCase.type}, case ${index}\n` +
        `parameters: ${JSON.stringify(testCase.parameters)}\n` +
        `expected: ${JSON.stringify({ floats: expectedFloats, bytes: expectedBytes })}\n` +
        `actual: ${JSON.stringify({ floats: native.floats, bytes: native.bytes })}`
      );
    }
  });
  console.log(`Matched ${cases.length} native parameter-packing cases across ${DSP_PARAM_PACKERS.size} DSPs.`);
} finally {
  fs.rmSync(temporaryDirectory, { recursive: true, force: true });
}
