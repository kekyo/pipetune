import { afterEach, describe, expect, it } from 'vitest';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { resolve } from 'node:path';
import { PNG } from 'pngjs';

import type {
  GtkCaptureBounds,
  GtkElementOfKind,
  GtkWidgetElement,
  GtkWidgetKind,
} from 'gestament';
import { toPass, waitForResult } from 'gestament/testing';

import {
  launchPipeTuneGtk,
  type FakeControlRequest,
  type PipeTuneGtkTestSession,
} from '../support/session';

let session: PipeTuneGtkTestSession | undefined;

afterEach(async () => {
  if (session !== undefined) {
    await session.release();
    session = undefined;
  }
});

const elementOfKind = <Kind extends GtkWidgetKind>(
  element: GtkWidgetElement,
  kind: Kind
): GtkElementOfKind<Kind> => {
  if (element.kind !== kind) {
    throw new Error(`Expected ${kind}, received ${element.kind}`);
  }
  return element as GtkElementOfKind<Kind>;
};

const getWidget = async (id: string): Promise<GtkWidgetElement> => {
  if (session === undefined) {
    throw new Error('GTK session is unavailable');
  }
  return session.app.getById(id);
};

const getElement = async <Kind extends GtkWidgetKind>(
  id: string,
  kind: Kind
): Promise<GtkElementOfKind<Kind>> => {
  return elementOfKind(await getWidget(id), kind);
};

// GtkStack exposes only the selected page through AT-SPI. Keep a reference
// before leaving Status when a test must observe updates during another action.
const waitForLabel = async (
  target: string | GtkElementOfKind<'label'>,
  expected: string
): Promise<void> => {
  const label =
    typeof target === 'string' ? await getElement(target, 'label') : target;
  await toPass(
    async () => {
      expect(await label.text()).toBe(expected);
    },
    {
      timeoutMs: 10_000,
      message: `${typeof target === 'string' ? target : 'Observed status'} did not become ${expected}`,
    }
  );
};

const waitForConnected = async (): Promise<void> => {
  await waitForLabel('status-system-connection', 'Connected');
  await waitForLabel('status-live-processing', 'Preset');
};

const waitForCommands = async (
  expected: readonly string[]
): Promise<readonly FakeControlRequest[]> => {
  if (session === undefined) {
    throw new Error('GTK session is unavailable');
  }
  return waitForResult(
    async () => {
      const requests = await session?.readRequests();
      const commands = requests?.map((request) => request.command) ?? [];
      for (const command of expected) {
        if (!commands.includes(command)) {
          throw new Error(
            `Missing ${command}; received ${commands.join(', ')}`
          );
        }
      }
      return requests ?? [];
    },
    {
      timeoutMs: 10_000,
      message: `Control commands did not arrive: ${expected.join(', ')}`,
    }
  );
};

const selectComboItem = async (id: string, index: number): Promise<void> => {
  await toPass(
    async () => {
      const combo = await getElement(id, 'comboBox');
      if (!(await combo.isChildSelected(index))) {
        await combo.selectChildAt(index);
      }
      expect(
        await (await getElement(id, 'comboBox')).isChildSelected(index)
      ).toBe(true);
    },
    {
      timeoutMs: 10_000,
      message: `${id} did not select item ${String(index)}`,
    }
  );
};

const findComboItem = async (id: string, name: string): Promise<number> =>
  waitForResult(
    async () => {
      const combo = await getElement(id, 'comboBox');
      const count = await combo.getChildCount();
      for (let index = 0; index < count; index += 1) {
        const child = await combo.childAt(index);
        if (child !== undefined && (await child.info()).name === name) {
          return index;
        }
      }
      throw new Error(`${name} is unavailable in ${id}`);
    },
    {
      timeoutMs: 10_000,
      message: `${id} did not expose ${name}`,
    }
  );

const expectComboItemSelected = async (
  id: string,
  index: number
): Promise<void> => {
  await toPass(
    async () => {
      expect(
        await (await getElement(id, 'comboBox')).isChildSelected(index)
      ).toBe(true);
    },
    {
      timeoutMs: 10_000,
      message: `${id} did not display item ${String(index)}`,
    }
  );
};

const applyOutputConfiguration = async (): Promise<void> => {
  await (await getElement('outputConfigurationApplyButton', 'button')).click();
  await toPass(async () => expect(await session?.app.getWindowCount()).toBe(1));
};

const reopenOutputConfiguration = async (): Promise<void> => {
  await (await getElement('outputConfigureButton', 'button')).click();
  await getElement('outputConfigurationDialog', 'window');
};

const openMultipleOutputConfiguration = async (): Promise<void> => {
  await (await getElement('outputModeCombo', 'comboBox')).selectChildAt(1);
  await getElement('outputConfigurationDialog', 'window');
};

const reassignOutputToFirstCandidate = async (row: number): Promise<void> => {
  await selectOutputRow(row === 0 ? 0 : row - 1);
  await (await getElement('outputReplaceButton', 'button')).click();
  const choices = await getElement('outputAvailableCombo', 'comboBox');
  const candidate = await waitForResult(
    async () => {
      for (let index = 0; index < (await choices.getChildCount()); index += 1) {
        const item = await choices.childAt(index);
        if ((await item?.info())?.name.includes('DAC')) return index;
      }
      throw new Error('Output replacement is unavailable');
    },
    { timeoutMs: 10_000, message: 'No replacement device became available' }
  );
  await choices.selectChildAt(candidate);
  await (await getElement('outputChooseButton', 'button')).click();
};

const choosePickerOutput = async (name: string): Promise<void> => {
  const choices = await getElement('outputAvailableCombo', 'comboBox');
  const candidate = await waitForResult(
    async () => {
      for (let index = 0; index < (await choices.getChildCount()); index += 1) {
        const item = await choices.childAt(index);
        if ((await item?.info())?.name.includes(name)) return index;
      }
      throw new Error(`${name} is unavailable for addition`);
    },
    {
      timeoutMs: 10_000,
      message: `${name} did not appear in the available device picker`,
    }
  );
  await choices.selectChildAt(candidate);
  await (await getElement('outputChooseButton', 'button')).click();
};

const chooseAvailableOutput = async (name: string): Promise<void> => {
  await (await getElement('outputAddButton', 'button')).click();
  await choosePickerOutput(name);
};

const selectOutputRow = async (index: number): Promise<void> => {
  if (session === undefined) throw new Error('GTK session is unavailable');
  const devices = await getElement('outputDeviceView', 'table');
  const cell = await devices.cellAt(index, 0);
  if (cell === undefined)
    throw new Error(`Output row ${String(index)} is unavailable`);
  const dialog = await getElement('outputConfigurationDialog', 'window');
  await dialog.activate();
  const name = (await cell.info()).name;
  const bounds = (await cell.capture()).visibleBounds;
  await session.app.input.moveMouseTo(
    bounds.x + Math.floor(bounds.width / 2),
    bounds.y + Math.floor(bounds.height / 2)
  );
  await session.app.input.setMouseButton('left', true);
  await session.app.input.setMouseButton('left', false);
  await waitForLabel('outputSelectedDeviceLabel', name);
};

const replaceOutputWith = async (name: string): Promise<void> => {
  await (await getElement('outputReplaceButton', 'button')).click();
  await choosePickerOutput(name);
};

const toggleOutputDevice = async (savedIndex: number): Promise<void> => {
  const devices = await getElement('outputDeviceView', 'table');
  if ((await devices.getRowCount()) <= savedIndex) {
    await chooseAvailableOutput(savedIndex === 0 ? 'DAC A' : 'DAC B');
    return;
  }
  await selectOutputRow(savedIndex);
  await (
    await getElement(`output-device-${String(savedIndex)}`, 'checkbox')
  ).toggle();
};

const settingsPages = [
  'status',
  'processing',
  'rate',
  'dsp',
  'output',
  'remote',
  'advanced',
] as const;

const selectSettingsPage = async (
  page: (typeof settingsPages)[number]
): Promise<void> => {
  const index = settingsPages.indexOf(page);
  const switcher = await getElement('settingsSwitcher', 'container');
  const child = await switcher.childAt(index);
  if (child === undefined) {
    throw new Error(`Settings page button ${String(index)} is unavailable`);
  }
  if (
    child.kind !== 'button' &&
    child.kind !== 'radio' &&
    child.kind !== 'toggleButton'
  ) {
    throw new Error(`Expected a settings page button, received ${child.kind}`);
  }
  if (
    (child.kind === 'radio' || child.kind === 'toggleButton') &&
    (await child.isChecked())
  ) {
    return;
  }
  await child.click();
};

const expectInsideWindow = async (
  element: GtkWidgetElement,
  window: GtkElementOfKind<'window'>
): Promise<void> => {
  const windowCapture = await window.capture();
  const elementCapture = await element.capture();
  expect(elementCapture.bounds.x).toBeGreaterThanOrEqual(
    windowCapture.bounds.x
  );
  expect(elementCapture.bounds.y).toBeGreaterThanOrEqual(
    windowCapture.bounds.y
  );
  expect(
    elementCapture.bounds.x + elementCapture.bounds.width
  ).toBeLessThanOrEqual(windowCapture.bounds.x + windowCapture.bounds.width);
  expect(
    elementCapture.bounds.y + elementCapture.bounds.height
  ).toBeLessThanOrEqual(windowCapture.bounds.y + windowCapture.bounds.height);
};

const expectInsideBounds = async (
  element: GtkWidgetElement,
  containerBounds: GtkCaptureBounds
): Promise<void> => {
  await toPass(
    async () => {
      const elementCapture = await element.capture();
      expect(elementCapture.bounds.x).toBeGreaterThanOrEqual(containerBounds.x);
      expect(elementCapture.bounds.y).toBeGreaterThanOrEqual(containerBounds.y);
      expect(
        elementCapture.bounds.x + elementCapture.bounds.width
      ).toBeLessThanOrEqual(containerBounds.x + containerBounds.width);
      expect(
        elementCapture.bounds.y + elementCapture.bounds.height
      ).toBeLessThanOrEqual(containerBounds.y + containerBounds.height);
    },
    {
      timeoutMs: 1_000,
      message: 'Control did not settle inside the settings pane',
    }
  );
};

const resizeStatusPaneTo = async (targetWidth: number): Promise<void> => {
  if (session === undefined) {
    throw new Error('GTK session is unavailable');
  }
  const window = await getElement('mainWindow', 'window');
  const statusPane = await getElement('persistentStatusPane', 'container');
  const initialBounds = (await statusPane.capture()).bounds;
  const handleX = initialBounds.x + initialBounds.width + 2;
  const handleY = initialBounds.y + Math.floor(initialBounds.height / 2);
  await window.activate();
  await session.app.input.moveMouseTo(handleX, handleY);
  await session.app.input.setMouseButton('left', true);
  try {
    await session.app.input.moveMouseTo(initialBounds.x + targetWidth, handleY);
  } finally {
    await session.app.input.setMouseButton('left', false);
  }
  const expectedWidth = Math.max(340, targetWidth);
  await toPass(
    async () => {
      const bounds = (await statusPane.capture()).bounds;
      expect(bounds.x).toBe(initialBounds.x);
      expect(Math.abs(bounds.width - expectedWidth)).toBeLessThanOrEqual(5);
    },
    {
      timeoutMs: 10_000,
      message: 'Status pane did not reach the requested divider position.',
    }
  );
};

interface PixelBounds {
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

const findOpaqueColorBounds = (
  image: Buffer,
  target: readonly [number, number, number]
): PixelBounds => {
  const png = PNG.sync.read(image);
  let minimumX = Number.POSITIVE_INFINITY;
  let minimumY = Number.POSITIVE_INFINITY;
  let maximumX = -1;
  let maximumY = -1;
  for (let y = 0; y < png.height; y += 1) {
    for (let x = 0; x < png.width; x += 1) {
      const offset = (y * png.width + x) * 4;
      if (
        png.data[offset] === target[0] &&
        png.data[offset + 1] === target[1] &&
        png.data[offset + 2] === target[2] &&
        png.data[offset + 3] === 255
      ) {
        minimumX = Math.min(minimumX, x);
        minimumY = Math.min(minimumY, y);
        maximumX = Math.max(maximumX, x);
        maximumY = Math.max(maximumY, y);
      }
    }
  }
  if (!Number.isFinite(minimumX)) {
    throw new Error(
      'The load meter HUE was not present in the window capture.'
    );
  }
  return {
    x: minimumX,
    y: minimumY,
    width: maximumX - minimumX + 1,
    height: maximumY - minimumY + 1,
  };
};

interface LoadMeterRasterMeasurement {
  readonly width: number;
  readonly rightInset: number;
}

const measureLoadMeterRaster = async (
  window: GtkElementOfKind<'window'>,
  statusPane: GtkElementOfKind<'container'>
): Promise<LoadMeterRasterMeasurement> => {
  const windowCapture = await window.capture();
  const statusCapture = await statusPane.capture();
  const filled = findOpaqueColorBounds(windowCapture.image, [134, 166, 78]);
  // Rounded ends exclude three boundary pixels from the exact solid HUE.
  const width = (filled.width + 3) / 0.6;
  const right = windowCapture.visibleBounds.x + filled.x + width;
  return {
    width,
    rightInset: statusCapture.bounds.x + statusCapture.bounds.width - right,
  };
};

const expectLoadMeterBelowConnectionStatus = async (
  meter: GtkElementOfKind<'progressBar'>
): Promise<void> => {
  const heading = await getElement('statusHeadingLabel', 'label');
  const summary = await getElement('connectionSummaryLabel', 'label');
  const icon = await getElement('statusImage', 'image');
  const [meterCapture, headingCapture, summaryCapture, iconCapture] =
    await Promise.all([
      meter.capture(),
      heading.capture(),
      summary.capture(),
      icon.capture(),
    ]);
  const summaryBottom = summaryCapture.bounds.y + summaryCapture.bounds.height;
  const iconRight = iconCapture.bounds.x + iconCapture.bounds.width;
  expect(
    Math.abs(meterCapture.bounds.x - headingCapture.bounds.x)
  ).toBeLessThanOrEqual(2);
  expect(
    Math.abs(summaryCapture.bounds.x - headingCapture.bounds.x)
  ).toBeLessThanOrEqual(2);
  expect(meterCapture.bounds.y).toBeGreaterThan(summaryBottom);
  expect(meterCapture.bounds.y - summaryBottom).toBeLessThanOrEqual(8);
  expect(meterCapture.bounds.x).toBeGreaterThan(iconRight);
};

const changeRateTo96Khz = async (): Promise<void> => {
  await selectSettingsPage('rate');
  await selectComboItem('rateCombo', 3);
  await waitForCommands(['set-rate']);
  await waitForLabel(
    'transactionStateLabel',
    'Live preview active · changes are not saved'
  );
};

const hideWithKeyboard = async (method: 'escape' | 'close'): Promise<void> => {
  if (session === undefined) {
    throw new Error('GTK session is unavailable');
  }
  const window = await getElement('mainWindow', 'window');
  await window.activate();
  if (method === 'escape') {
    await session.app.input.pressKey('Escape');
  } else {
    await (await getElement('closeButton', 'button')).click();
  }
};

describe('PipeTune GTK dialog', () => {
  it('retains independent status groups and flags new errors while collapsed', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const system = await getElement('status-section-system', 'expander');
    const live = await getElement(
      'status-section-live-configuration',
      'expander'
    );
    const saved = await getElement(
      'status-section-saved-configuration',
      'expander'
    );
    const input = await getElement('status-section-input-rates', 'expander');
    const dsp = await getElement('status-section-dsp-performance', 'expander');
    const errors = await getElement('status-section-errors', 'expander');
    for (const section of [system, live])
      expect(await section.isExpanded()).toBe(true);
    for (const section of [saved, input, dsp, errors]) {
      expect(await section.isExpanded()).toBe(false);
    }
    expect((await dsp.info()).description).toContain('Warnings: 3');
    expect((await errors.info()).description).toBe('');
    await session.publishStatus();
    await toPass(async () =>
      expect((await errors.info()).description).toContain('Errors: 1')
    );
    expect(await errors.isExpanded()).toBe(false);
    // The whole header must toggle, including the area past the label.
    const header = (await errors.capture()).bounds;
    await (await getElement('mainWindow', 'window')).activate();
    await session.app.input.moveMouseTo(
      header.x + header.width - 12,
      header.y + Math.floor(header.height / 2)
    );
    await session.app.input.setMouseButton('left', true);
    await session.app.input.setMouseButton('left', false);
    await toPass(async () => expect(await errors.isExpanded()).toBe(true));
    await waitForLabel('status-errors-configuration', 'E2E manual status 1');
    await errors.collapse();
    await system.collapse();
    await saved.expand();
    await toPass(async () => {
      expect(await live.isExpanded()).toBe(true);
      expect(await saved.isExpanded()).toBe(true);
      expect(
        (await (await getWidget('status-saved-preset')).info()).states
      ).toContain('showing');
    });

    await selectSettingsPage('processing');
    await session.publishStatus();
    await selectSettingsPage('status');
    expect(await system.isExpanded()).toBe(false);
    expect(await saved.isExpanded()).toBe(true);
    await errors.expand();
    await waitForLabel('status-errors-configuration', 'E2E manual status 2');
    await hideWithKeyboard('close');
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    await (await session.app.getTrayItem({ id: 'pipetune' })).click();
    await getWidget('statusList');
    expect(
      await (await getElement('status-section-system', 'expander')).isExpanded()
    ).toBe(false);
    expect(
      await (
        await getElement('status-section-saved-configuration', 'expander')
      ).isExpanded()
    ).toBe(true);
  });

  it('uses the preset output width across output modes and clears stale levels', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    const expectPeak = async (
      channel: number,
      db: number | undefined
    ): Promise<void> => {
      const meter = await getElement(
        `output-level-${String(channel)}`,
        'progressBar'
      );
      await toPass(async () => {
        expect((await meter.valueInfo()).value).toBeCloseTo(
          db === undefined ? 0 : Math.max(0, Math.min(60, db + 60)),
          2
        );
        const text =
          db === undefined
            ? 'Unavailable'
            : db === -Infinity
              ? '−∞ dBFS'
              : `${db.toFixed(1)} dBFS`;
        expect((await meter.info()).name).toContain(text);
      });
    };
    await expectPeak(1, 20 * Math.log10(0.5));
    await expectPeak(2, 20 * Math.log10(0.25));
    const meters = await getElement('outputLevelMeters', 'container');
    expect(await meters.getChildCount()).toBe(2);
    const load = await getElement('status-dsp-load-meter', 'progressBar');
    await toPass(async () => {
      const meterBounds = (await meters.capture()).bounds;
      const loadBounds = (await load.capture()).bounds;
      expect(meterBounds.y).toBeGreaterThan(loadBounds.y + loadBounds.height);
    });

    await session.setOutputPeaks([0.5, 0.25, 0.125, 0]);
    await toPass(async () => expect(await meters.getChildCount()).toBe(4));
    await expectPeak(3, 20 * Math.log10(0.125));
    await expectPeak(4, -Infinity);

    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    expect(await meters.getChildCount()).toBe(4);
    await applyOutputConfiguration();
    await toPass(async () => expect(await meters.getChildCount()).toBe(4));
    await session.clearRequests();
    await session.setOutputPeaks([0, 0.5, 0, 0.25]);
    await expectPeak(1, -Infinity);
    await expectPeak(2, 20 * Math.log10(0.5));
    await expectPeak(3, -Infinity);
    await expectPeak(4, 20 * Math.log10(0.25));
    await session.setOutputPeaks([0, 0]);
    await toPass(async () => expect(await meters.getChildCount()).toBe(2));
    for (const channel of [1, 2]) await expectPeak(channel, -Infinity);
    await session.setOutputPeaks([0, 0, 0, 0, 0.5, 0.25]);
    await toPass(async () => expect(await meters.getChildCount()).toBe(6));
    await expectPeak(5, 20 * Math.log10(0.5));
    await expectPeak(6, 20 * Math.log10(0.25));
    expect(
      (await session.readRequests()).filter(
        (request) => request.command !== 'subscribe'
      )
    ).toHaveLength(0);
    await session.disconnectDaemon();
    for (const channel of [1, 2, 3, 4, 5, 6])
      await expectPeak(channel, undefined);
  });

  for (const physicalWidth of [6, 16]) {
    it(`keeps two preset meters with ${String(physicalWidth)} configured output channels`, async () => {
      session = await launchPipeTuneGtk(
        physicalWidth === 6
          ? {
              rejectedCommand: undefined,
              outputProfilesEnabled: true,
              unknownOutputProfile: true,
            }
          : { rejectedCommand: undefined }
      );
      await waitForConnected();
      await selectSettingsPage('output');
      if (physicalWidth === 16) {
        await session.setOutputInventory('wide');
      }
      await openMultipleOutputConfiguration();
      if (physicalWidth === 6) {
        await toggleOutputDevice(0);
        await selectComboItem('output-profile-0', 1);
        await (
          await getElement('outputConfigurationApplyButton', 'button')
        ).click();
        await toPass(async () =>
          expect(
            await (await getElement('outputErrorLabel', 'label')).text()
          ).toContain('review discovered channels')
        );
        await replaceOutputWith('DAC A · iec958-stereo');
        await waitForLabel('output-physical-0-3', '4 (RR)');
        await chooseAvailableOutput('DAC B');
      } else {
        await chooseAvailableOutput('DAC A');
      }
      expect(
        await (await getElement('outputChangeSummaryLabel', 'label')).text()
      ).toContain(`Output channels: 2 → ${String(physicalWidth)}`);
      await applyOutputConfiguration();
      const meters = await getElement('outputLevelMeters', 'container');
      await toPass(async () => expect(await meters.getChildCount()).toBe(2));
      await session.setOutputPeaks([0.25, 0.5]);
      await toPass(async () => {
        expect(await meters.getChildCount()).toBe(2);
        expect(
          (await (await getElement('output-level-2', 'progressBar')).info())
            .name
        ).toContain('-6.0 dBFS');
      });
    });
  }

  it('keeps all channels aligned below the load meter even with the action log open', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const window = await getElement('mainWindow', 'window');
    await window.resizeTo(900, 560);
    // Drag past the minimum. The first channels must not slide off the window.
    await resizeStatusPaneTo(250);
    const pane = await getWidget('persistentStatusPane');
    const load = await getWidget('status-dsp-load-meter');
    const dsp = await getWidget('output-level-1');
    const single = (await dsp.capture()).bounds;
    await session.setMixedOutputPeaks([0, 0, 0.5, 0.25]);
    const mixed = await getWidget('mixed-output-level-1');
    await toPass(async () => {
      const upper = (await dsp.capture()).bounds;
      const lower = (await mixed.capture()).bounds;
      expect(upper.x).toBe(lower.x);
      expect(upper.height).toBeLessThan(single.height);
      expect(upper.y + upper.height).toBeLessThan(lower.y);
    });
    const peaks = Array.from({ length: 16 }, (_, index) => (index + 1) / 16);
    // A width change in just one of the two signals must reflow both rows.
    for (const next of [peaks, [0.25, 0.5]]) {
      await session.setMixedOutputPeaks(next);
      const row = await getElement('mixedOutputMeters', 'container');
      await toPass(async () => {
        expect(await row.getChildCount()).toBe(next.length);
        const first = await getWidget('mixed-output-level-1');
        expect((await dsp.capture()).bounds.x).toBe(
          (await first.capture()).bounds.x
        );
      });
    }
    await session.setOutputPeaks(peaks);
    await session.setMixedOutputPeaks(peaks);
    await (await getElement('logToggleButton', 'toggleButton')).toggle();
    const drawer = await getWidget('logDrawer');
    const footer = await getWidget('dialogFooter');
    await toPass(async () => {
      const bounds = (await drawer.capture()).bounds;
      expect(bounds.height).toBeGreaterThanOrEqual(120);
      expect(bounds.y + bounds.height).toBeLessThanOrEqual(
        (await footer.capture()).bounds.y
      );
      expect((await window.bounds()).height).toBe(560);
    });
    const area = (await pane.capture()).bounds;
    const loadBounds = (await load.capture()).bounds;
    let right = area.x;
    for (let channel = 1; channel <= 16; channel += 1) {
      const upper = await getElement(
        `output-level-${String(channel)}`,
        'progressBar'
      );
      const lower = await getElement(
        `mixed-output-level-${String(channel)}`,
        'progressBar'
      );
      const a = (await upper.capture()).bounds;
      const b = (await lower.capture()).bounds;
      expect(a.x).toBeGreaterThanOrEqual(right);
      expect(a.x).toBe(b.x);
      expect(a.width).toBeGreaterThan(0);
      expect(a.y).toBeGreaterThan(loadBounds.y + loadBounds.height);
      expect(a.height).toBeGreaterThanOrEqual(30);
      expect(a.y + a.height).toBeLessThan(b.y);
      expect(b.height).toBeGreaterThanOrEqual(30);
      expect(b.y + b.height).toBeLessThanOrEqual(area.y + area.height);
      expect((await upper.info()).name).toContain(`Ch ${String(channel)}:`);
      right = a.x + a.width;
    }
    expect(right).toBeLessThanOrEqual(area.x + area.width);
    await (await getElement('logToggleButton', 'toggleButton')).toggle();
    await session.setMixedOutputPeaks([]);
    await toPass(async () => {
      const first = await getWidget('output-level-1');
      expect((await first.capture()).bounds.height).toBeGreaterThan(
        single.height / 2
      );
    });
  });

  it('records output meter movement and clearing across page changes in video', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await session.setMixedOutputPeaks([0, 0]);
    const window = await getElement('mainWindow', 'window');
    await window.resizeTo(1200, 930);
    // Resizing preserves the original position, which would clip the larger
    // window at the Xvfb screen edge and crop its footer from the recording.
    await window.moveTo(20, 20);
    await window.activate();
    await toPass(async () => {
      expect((await window.capture()).clipped).toBe(false);
    });
    const bars = await Promise.all(
      [
        'output-level-1',
        'output-level-2',
        'mixed-output-level-1',
        'mixed-output-level-2',
      ].map(async (id) => getElement(id, 'progressBar'))
    );
    const captures = await waitForResult(async () => {
      const captured = await Promise.all(
        bars.map(async (bar) => bar.capture())
      );
      if (captured.some((item) => item.clipped))
        throw new Error('Meters are not fully visible');
      return captured;
    });
    const first = captures[0]?.bounds;
    const last = captures[3]?.bounds;
    if (first === undefined || last === undefined)
      throw new Error('Meter bounds unavailable');
    const width =
      Math.max(...captures.map((item) => item.bounds.x + item.bounds.width)) -
      first.x;
    const height = last.y + last.height - first.y;
    const directory = resolve('test-results');
    await mkdir(directory, { recursive: true });
    const path = resolve(directory, 'output-levels.mkv');
    const recording = spawn(
      'ffmpeg',
      [
        '-hide_banner',
        '-loglevel',
        'error',
        '-y',
        '-f',
        'x11grab',
        '-framerate',
        '10',
        '-draw_mouse',
        '0',
        '-video_size',
        `${String(width)}x${String(height)}`,
        '-i',
        `${(await session.app.environment()).DISPLAY}+${String(first.x)},${String(first.y)}`,
        '-c:v',
        'ffv1',
        '-threads',
        '1',
        '-stats_period',
        '0.1',
        '-progress',
        'pipe:1',
        path,
      ],
      { env: await session.app.environment(), stdio: ['pipe', 'pipe', 'pipe'] }
    );
    const recordingFinished = once(recording, 'close');
    let frames = 0;
    let error = '';
    recording.stdout.on('data', (chunk: Buffer) => {
      for (const match of chunk.toString().matchAll(/(?:^|\n)frame=(\d+)/gu))
        frames = Number(match[1]);
    });
    recording.stderr.on('data', (chunk: Buffer) => {
      error += chunk.toString();
    });
    try {
      // Wait for encoded frames of each confirmed state, rather than sleeping
      // for an assumed draw interval on fast or emulated test environments.
      for (const [step, peaks] of [
        [0.5, 0, 0, 0.25],
        [0, 0.25, 0.5, 0],
        [0, 0, 0, 0],
      ].entries()) {
        await selectSettingsPage(
          (['processing', 'output', 'status'] as const)[step]
        );
        await session.setOutputPeaks(peaks.slice(0, 2));
        await session.setMixedOutputPeaks(peaks.slice(2));
        await toPass(async () => {
          for (let channel = 0; channel < bars.length; channel += 1) {
            const peak = peaks[channel] ?? 0;
            const value = (await bars[channel]?.valueInfo())?.value;
            expect(value).toBeCloseTo(
              peak === 0 ? 0 : 60 + 20 * Math.log10(peak),
              2
            );
          }
        });
        const previous = frames;
        await toPass(async () => {
          if (recording.exitCode !== null) throw new Error(error);
          expect(frames).toBeGreaterThan(previous + 2);
        });
      }
      await writeFile(
        resolve(directory, 'output-levels.png'),
        (await window.capture()).image
      );
    } finally {
      recording.stdin.end('q\n');
      await recordingFinished;
    }
    expect(recording.exitCode, error).toBe(0);
    const decoder = spawn('ffmpeg', [
      '-hide_banner',
      '-loglevel',
      'error',
      '-i',
      path,
      '-f',
      'rawvideo',
      '-pix_fmt',
      'rgb24',
      '-threads',
      '1',
      'pipe:1',
    ]);
    const decoded = once(decoder, 'close');
    const chunks: Buffer[] = [];
    decoder.stdout.on('data', (chunk: Buffer) => {
      chunks.push(chunk);
    });
    decoder.stderr.on('data', (chunk: Buffer) => {
      error += chunk.toString();
    });
    await decoded;
    expect(decoder.exitCode, error).toBe(0);
    const pixels = Buffer.concat(chunks);
    const frameBytes = width * height * 3;
    const expected = [
      [true, false, false, true],
      [false, true, true, false],
      [false, false, false, false],
    ];
    let matched = 0;
    for (
      let frame = 0;
      frame + frameBytes <= pixels.length;
      frame += frameBytes
    ) {
      const active = captures.map((capture) => {
        let green = 0;
        for (
          let y = capture.bounds.y - first.y;
          y < capture.bounds.y - first.y + capture.bounds.height;
          y += 1
        ) {
          for (
            let x = capture.bounds.x - first.x;
            x < capture.bounds.x - first.x + capture.bounds.width;
            x += 1
          ) {
            const offset = frame + (y * width + x) * 3;
            const red = pixels[offset] ?? 0;
            const color = pixels[offset + 1] ?? 0;
            const blue = pixels[offset + 2] ?? 0;
            if (color > red * 1.4 && color > blue * 1.3 && color > 100)
              green += 1;
          }
        }
        return green > 100;
      });
      if (JSON.stringify(active) === JSON.stringify(expected[matched]))
        matched += 1;
      if (matched === expected.length) break;
    }
    expect(
      matched,
      'Video must show independent DSP and mixed peaks, then all bars empty in order'
    ).toBe(3);
    await window.resizeTo(900, 560);
    for (const bar of bars) {
      expect((await bar.info()).states).toContain('showing');
      await expectInsideBounds(
        bar,
        (await (await getWidget('persistentStatusPane')).capture()).bounds
      );
    }
  });

  it('records steady DSP load while duplicate statuses move output meters', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('output');
    const window = await getElement('mainWindow', 'window');
    await window.activate();
    const load = await getElement('status-dsp-load-meter', 'progressBar');
    const bars = await Promise.all(
      [1, 2].map(async (channel) =>
        getElement(`output-level-${String(channel)}`, 'progressBar')
      )
    );
    await toPass(async () =>
      expect((await load.info()).name).toBe('Load 60.0%')
    );
    const windowBounds = (await window.capture()).visibleBounds;
    const loadBounds = (await load.capture()).visibleBounds;
    const barBounds = await Promise.all(
      bars.map(async (bar) => (await bar.capture()).visibleBounds)
    );
    const width = windowBounds.width;
    const height = windowBounds.height;
    const directory = resolve('test-results');
    await mkdir(directory, { recursive: true });
    const path = resolve(directory, 'stable-dsp-load.mkv');
    const recording = spawn(
      'ffmpeg',
      [
        '-hide_banner',
        '-loglevel',
        'error',
        '-y',
        '-f',
        'x11grab',
        '-framerate',
        '10',
        '-draw_mouse',
        '0',
        '-video_size',
        `${String(width)}x${String(height)}`,
        '-i',
        `${(await session.app.environment()).DISPLAY}+${String(windowBounds.x)},${String(windowBounds.y)}`,
        '-c:v',
        'ffv1',
        '-threads',
        '1',
        '-stats_period',
        '0.1',
        '-progress',
        'pipe:1',
        path,
      ],
      { env: await session.app.environment(), stdio: ['pipe', 'pipe', 'pipe'] }
    );
    const recordingFinished = once(recording, 'close');
    let frames = 0;
    let error = '';
    recording.stdout.on('data', (chunk: Buffer) => {
      for (const match of chunk.toString().matchAll(/(?:^|\n)frame=(\d+)/gu))
        frames = Number(match[1]);
    });
    recording.stderr.on('data', (chunk: Buffer) => {
      error += chunk.toString();
    });
    try {
      await session.freezeDspTelemetry();
      for (const [index, peaks] of [
        [0.5, 0],
        [0, 0.25],
        [0, 0],
      ].entries()) {
        await session.advanceDspTelemetry();
        await session.publishStatus();
        await waitForLabel(
          configurationError,
          `E2E manual status ${String(index + 1)}`
        );
        await session.setOutputPeaks(peaks);
        await toPass(async () => {
          expect((await load.info()).name).toBe('Load 60.0%');
          for (let channel = 0; channel < bars.length; channel += 1) {
            const peak = peaks[channel] ?? 0;
            expect((await bars[channel]?.valueInfo())?.value).toBeCloseTo(
              peak === 0 ? 0 : 60 + 20 * Math.log10(peak),
              2
            );
          }
        });
        const previous = frames;
        await toPass(async () => {
          await session?.advanceDspTelemetry();
          if (recording.exitCode !== null) throw new Error(error);
          expect(frames).toBeGreaterThan(previous + 2);
        });
      }
      await writeFile(
        resolve(directory, 'stable-dsp-load.png'),
        (await window.capture()).image
      );
    } finally {
      recording.stdin.end('q\n');
      await recordingFinished;
    }
    expect(recording.exitCode, error).toBe(0);
    const decoder = spawn('ffmpeg', [
      '-hide_banner',
      '-loglevel',
      'error',
      '-i',
      path,
      '-f',
      'rawvideo',
      '-pix_fmt',
      'rgb24',
      '-threads',
      '1',
      'pipe:1',
    ]);
    const decoded = once(decoder, 'close');
    const chunks: Buffer[] = [];
    decoder.stdout.on('data', (chunk: Buffer) => {
      chunks.push(chunk);
    });
    decoder.stderr.on('data', (chunk: Buffer) => {
      error += chunk.toString();
    });
    await decoded;
    expect(decoder.exitCode, error).toBe(0);
    const pixels = Buffer.concat(chunks);
    const frameBytes = width * height * 3;
    const expected = [
      [true, false],
      [false, true],
      [false, false],
    ];
    let matched = 0;
    let consecutive = 0;
    let referenceLoadPixels: number | undefined;
    for (
      let frame = 0;
      frame + frameBytes <= pixels.length;
      frame += frameBytes
    ) {
      const greenCount = (bounds: GtkCaptureBounds, loadColor: boolean) => {
        let found = 0;
        for (
          let y = bounds.y - windowBounds.y;
          y < bounds.y - windowBounds.y + bounds.height;
          y += 1
        ) {
          for (
            let x = bounds.x - windowBounds.x;
            x < bounds.x - windowBounds.x + bounds.width;
            x += 1
          ) {
            const offset = frame + (y * width + x) * 3;
            const red = pixels[offset] ?? 0;
            const green = pixels[offset + 1] ?? 0;
            const blue = pixels[offset + 2] ?? 0;
            if (
              loadColor
                ? red === 134 && green === 166 && blue === 78
                : green > red * 1.4 && green > blue * 1.3 && green > 100
            )
              found += 1;
          }
        }
        return found;
      };
      const active = barBounds.map((bounds) => greenCount(bounds, false) > 100);
      const pattern = JSON.stringify(active);
      const current = JSON.stringify(expected[matched]);
      const previous = matched > 0 ? JSON.stringify(expected[matched - 1]) : '';
      if (pattern !== current && pattern !== previous) {
        consecutive = 0;
        continue;
      }
      const loadPixels = greenCount(loadBounds, true);
      expect(
        loadPixels,
        'The video load bar must remain filled while the output meters change'
      ).toBeGreaterThan(100);
      referenceLoadPixels ??= loadPixels;
      expect(
        Math.abs(loadPixels - referenceLoadPixels),
        'The video load bar must retain its width across peak updates'
      ).toBeLessThanOrEqual(Math.max(20, referenceLoadPixels * 0.05));
      if (pattern !== current) continue;
      consecutive += 1;
      if (consecutive < 2) continue;
      matched += 1;
      consecutive = 0;
      if (matched === expected.length) break;
    }
    expect(
      matched,
      'The video must show each output peak state with stable DSP load'
    ).toBe(3);
  });

  it('shows device, state, and channel columns in the parent and editor', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    const summary = await getElement('outputSummaryView', 'table');
    expect(await summary.getColumnCount()).toBe(3);
    expect(await summary.getRowCount()).toBe(0);
    await openMultipleOutputConfiguration();
    const devices = await getElement('outputDeviceView', 'table');
    expect(await devices.getColumnCount()).toBe(3);
    expect(await devices.getRowCount()).toBe(0);
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
  });

  it('orders visible devices by channel numbers while retaining their saved assignments', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC B');
    await chooseAvailableOutput('DAC A');
    expect(
      await (await getElement('outputChangeSummaryLabel', 'label')).text()
    ).toContain('Output channels: 2 → 4');
    const devices = await getElement('outputDeviceView', 'table');
    await selectOutputRow(1);
    await selectComboItem('output-channel-1-0', 0);
    expect((await (await devices.cellAt(0, 0))?.info())?.name).toContain(
      'DAC A'
    );
    const firstChannels = (await (await devices.cellAt(0, 2))?.info())?.name;
    expect(firstChannels).toContain('Ch 1');
    expect(firstChannels).toContain('Ch 4');
    expect((await (await devices.cellAt(1, 0))?.info())?.name).toContain(
      'DAC B'
    );
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await applyOutputConfiguration();
    const summary = await getElement('outputSummaryView', 'table');
    expect((await (await summary.cellAt(0, 0))?.info())?.name).toContain(
      'DAC A'
    );
    expect((await (await summary.cellAt(1, 0))?.info())?.name).toContain(
      'DAC B'
    );
    const requests = (await session.readRequests()).filter(
      (item) => item.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]?.configuration).toMatchObject({
      outputs: [{ device: { name: 'DAC B' } }, { device: { name: 'DAC A' } }],
    });
  });

  it('keeps channel gaps after removing a device and compacts only on request', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    await applyOutputConfiguration();
    await (await getElement('applyButton', 'button')).click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    await session.clearRequests();
    await reopenOutputConfiguration();
    await selectOutputRow(0);
    await session.setOutputInventory('missing');
    await waitForLabel('output-presence-0', 'Not connected');
    expect(
      (
        await (
          await (await getElement('outputDeviceView', 'table')).cellAt(0, 1)
        )?.info()
      )?.name
    ).toContain('Not connected');
    await (await getElement('outputDeleteButton', 'button')).click();
    const devices = await getElement('outputDeviceView', 'table');
    expect(await devices.getRowCount()).toBe(1);
    expect((await (await devices.cellAt(0, 0))?.info())?.name).toContain(
      'DAC B'
    );
    expect((await (await devices.cellAt(0, 2))?.info())?.name).toContain(
      'Ch 3, Ch 4'
    );
    expect(
      await (await getElement('outputChangeSummaryLabel', 'label')).text()
    ).toContain('Removed devices: 1');
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await (await getElement('outputCompactButton', 'button')).click();
    expect((await (await devices.cellAt(0, 2))?.info())?.name).toContain(
      'Ch 1, Ch 2'
    );
    expect(
      await (await getElement('outputChangeSummaryLabel', 'label')).text()
    ).toContain('Output channels: 4 → 2');
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await applyOutputConfiguration();
    const requests = (await session.readRequests()).filter(
      (item) => item.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]?.configuration).toMatchObject({
      outputs: [{ device: { name: 'DAC B' } }],
      channels: [{}, {}],
    });
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () => {
      expect(
        (await session?.readRequests())
          ?.filter((item) => item.command === 'set-output')
          .at(-1)?.configuration
      ).toEqual(saved.outputConfiguration);
    });
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('shrinks trailing channels on deletion and rejects an empty output draft', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    await applyOutputConfiguration();
    await (await getElement('applyButton', 'button')).click();
    await session.clearRequests();
    await reopenOutputConfiguration();
    await selectOutputRow(1);
    await (await getElement('outputDeleteButton', 'button')).click();
    const devices = await getElement('outputDeviceView', 'table');
    expect(await devices.getRowCount()).toBe(1);
    expect((await (await devices.cellAt(0, 2))?.info())?.name).toContain(
      'Ch 1, Ch 2'
    );
    expect(
      await (await getElement('outputChangeSummaryLabel', 'label')).text()
    ).toContain('Output channels: 4 → 2');
    await selectOutputRow(0);
    await (await getElement('outputDeleteButton', 'button')).click();
    expect(await devices.getRowCount()).toBe(0);
    expect(
      (
        await (
          await getElement('outputConfigurationApplyButton', 'button')
        ).info()
      ).states
    ).not.toContain('sensitive');
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
  });

  it('does not offer a registered device as a replacement and discards a deleted profile draft', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    await selectOutputRow(0);
    await (await getElement('outputReplaceButton', 'button')).click();
    const choices = await getElement('outputAvailableCombo', 'comboBox');
    for (let index = 0; index < (await choices.getChildCount()); index += 1) {
      expect(
        (await (await choices.childAt(index))?.info())?.name
      ).not.toContain('DAC B');
    }
    await (await getElement('outputChooseCancelButton', 'button')).click();
    await selectComboItem('output-profile-0', 1);
    await (await getElement('outputDeleteButton', 'button')).click();
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await applyOutputConfiguration();
    const requests = (await session.readRequests()).filter(
      (item) => item.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]?.profileSelections ?? []).toEqual([]);
  });

  it('keeps unfinished device edits while selecting another row and discards them on editor Cancel', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const saved = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    await selectOutputRow(0);
    await (
      await getElement('output-purpose-0-0', 'entry')
    ).setText('Front left');
    await selectOutputRow(1);
    expect(
      await (await getElement('output-purpose-1-0', 'entry')).text()
    ).not.toBe('Front left');
    await selectOutputRow(0);
    expect(await (await getElement('output-purpose-0-0', 'entry')).text()).toBe(
      'Front left'
    );
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    expect(await session.inspectConfig()).toEqual(saved);
    await reopenOutputConfiguration();
    expect(
      await (await getElement('outputDeviceView', 'table')).getRowCount()
    ).toBe(0);
  });

  it('retains a profile draft when a success reply does not confirm the selected OS profile', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
      unconfirmedOutputProfile: true,
    });
    await waitForConnected();
    const saved = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await toPass(async () =>
      expect(
        (
          await (
            await getElement('outputConfigurationCancelButton', 'button')
          ).info()
        ).states
      ).toContain('sensitive')
    );
    expect(
      (await (await getElement('outputConfigurationDialog', 'window')).info())
        .states
    ).toContain('visible');
    await expectComboItemSelected('output-profile-0', 1);
    expect(await session.inspectConfig()).toEqual(saved);
    expect(
      (await (await getElement('applyButton', 'button')).info()).states
    ).not.toContain('sensitive');
  });

  it('waits for automatic profile restoration before completing parent Cancel', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('output');
    await session.setOutputRestoration('restoring');
    await session.publishStatus();
    await waitForLabel(configurationError, 'E2E manual status 1');
    await (await getElement('cancelButton', 'button')).click();
    expect(await session.app.getWindowCount()).toBe(1);
    await session.setOutputRestoration('ready');
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(0);
  });

  it('waits for profile restoration before confirming a draft and shows restoration failures', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    await session.setOutputRestoration('restoring');
    await session.setOutputProfile('iec958-stereo');
    await waitForLabel('outputErrorLabel', 'Waiting for output devices…');
    expect(
      (
        await (
          await getElement('outputConfigurationApplyButton', 'button')
        ).info()
      ).states
    ).not.toContain('sensitive');
    await session.setOutputProfile('analog-stereo');
    await session.setOutputRestoration('ready');
    await waitForLabel('outputErrorLabel', '');
    await applyOutputConfiguration();
    await session.setOutputRestoration('failed');
    await toPass(async () =>
      expect(
        await (await getElement('outputModeNotice', 'label')).text()
      ).toContain('E2E profile restoration failed')
    );
    await reopenOutputConfiguration();
    await waitForLabel('outputErrorLabel', 'E2E profile restoration failed');
    expect(
      (
        await (
          await getElement('outputConfigurationApplyButton', 'button')
        ).info()
      ).states
    ).toContain('sensitive');
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
  });

  it('discards a profile choice when its device is replaced by another card', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    await replaceOutputWith('DAC B');
    await applyOutputConfiguration();
    const requests = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]?.profileSelections ?? []).toEqual([]);
    expect(requests[0]?.configuration).toMatchObject({
      outputs: [{ device: { name: 'DAC B' } }],
    });
  });

  it('saves a confirmed profile without another output request and preserves it across reconnect', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    await applyOutputConfiguration();
    await (await getElement('applyButton', 'button')).click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    expect(saved.outputConfiguration).toMatchObject({
      outputs: [{ profileIntent: { outputKey: 'iec958-stereo' } }],
    });
    await session.disconnectDaemon();
    await session.reconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Connected and monitoring');
    await reopenOutputConfiguration();
    await expectComboItemSelected('output-profile-0', 1);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('explains an external OS profile conflict and preserves the local draft', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    await session.setOutputProfile('iec958-stereo');
    await toPass(async () =>
      expect(
        await (await getElement('outputErrorLabel', 'label')).text()
      ).toContain('changed outside this dialog')
    );
    expect(
      (
        await (
          await getElement('outputConfigurationApplyButton', 'button')
        ).info()
      ).states
    ).not.toContain('sensitive');
    await expectComboItemSelected('output-profile-0', 1);
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(0);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await (await getElement('cancelButton', 'button')).click();
    const restored = (await waitForCommands(['set-output'])).filter(
      (r) => r.command === 'set-output'
    );
    expect(restored).toHaveLength(1);
    expect(restored[0]).toMatchObject({
      profileSelections: [
        { outputKey: 'analog-stereo', allowMissingForRestore: true },
      ],
    });
  });

  it('captures a newly connected card for rollback while the output editor is open', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await session.setOutputProfile('analog-stereo');
    await session.publishStatus();
    await waitForLabel(configurationError, 'E2E manual status 1');
    await toggleOutputDevice(0);
    await expectComboItemSelected('output-profile-0', 0);
    await selectComboItem('output-profile-0', 1);
    await applyOutputConfiguration();
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    const requests = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(requests).toHaveLength(2);
    expect(requests[1]).toMatchObject({
      profileSelections: [
        { outputKey: 'analog-stereo', allowMissingForRestore: true },
      ],
    });
  });

  it('keeps an interrupted output draft editable without replaying it on reconnect', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      holdOutputChange: true,
    });
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    const saved = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await (await getElement('output-purpose-0-0', 'entry')).setText('Front');
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await waitForCommands(['set-output']);
    await session.disconnectDaemon();
    await toPass(async () =>
      expect(
        (
          await (
            await getElement('outputConfigurationCancelButton', 'button')
          ).info()
        ).states
      ).toContain('sensitive')
    );
    await session.reconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Connected and monitoring');
    await session.publishStatus();
    await waitForLabel(configurationError, 'E2E manual status 1');
    expect(
      (await (await getElement('outputConfigurationDialog', 'window')).info())
        .states
    ).toContain('visible');
    expect(await (await getElement('output-purpose-0-0', 'entry')).text()).toBe(
      'Front'
    );
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await expectComboItemSelected('outputModeCombo', 0);
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('prevents duplicate output submissions and skips an unchanged confirmation', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      holdOutputChange: true,
    });
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    const apply = await getElement('outputConfigurationApplyButton', 'button');
    await apply.click();
    await waitForCommands(['set-output']);
    expect((await apply.info()).states).not.toContain('sensitive');
    await session.publishStatus();
    await waitForLabel(configurationError, 'E2E manual status 1');
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
    await session.releaseOutputChange();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(1)
    );
    await reopenOutputConfiguration();
    await applyOutputConfiguration();
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
  });

  it('retains the draft after profile discovery and requires review of the observed channels', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
      unknownOutputProfile: true,
    });
    await waitForConnected();
    const saved = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await (await getElement('output-purpose-0-0', 'entry')).setText('Front');
    await selectComboItem('output-profile-0', 1);
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await toPass(async () =>
      expect(
        await (await getElement('outputErrorLabel', 'label')).text()
      ).toContain('review discovered channels')
    );
    expect(await session.app.getWindowCount()).toBe(2);
    expect(await (await getElement('output-purpose-0-0', 'entry')).text()).toBe(
      'Front'
    );
    expect(await session.inspectConfig()).toEqual(saved);
    await replaceOutputWith('DAC A · iec958-stereo');
    await waitForLabel('output-physical-0-3', '4 (RR)');
    await expectComboItemSelected('output-channel-0-3', 3);
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
    await applyOutputConfiguration();
    const requests = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(requests).toHaveLength(2);
    expect(requests[1]).toMatchObject({
      configuration: { channels: [{ label: 'Front' }, {}, {}, {}] },
    });
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('applies a profile with its channels and restores the original OS profile on parent Cancel', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      outputProfilesEnabled: true,
    });
    await waitForConnected();
    const initial = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await selectComboItem('output-profile-0', 1);
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(0);
    await applyOutputConfiguration();
    const requests = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]).toMatchObject({
      profileSelections: [
        {
          cardProfileName: 'output:iec958-stereo+input:analog-stereo',
          outputKey: 'iec958-stereo',
        },
      ],
      configuration: {
        outputs: [
          {
            device: { profile: 'iec958-stereo' },
            profileIntent: { outputKey: 'iec958-stereo' },
          },
        ],
      },
    });
    expect(await session.inspectConfig()).toEqual(initial);
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    const restored = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(restored).toHaveLength(2);
    expect(restored[1]).toMatchObject({
      configuration: initial.outputConfiguration,
      profileSelections: [
        {
          cardProfileName: 'output:analog-stereo+input:analog-stereo',
          outputKey: 'analog-stereo',
          allowMissingForRestore: true,
        },
      ],
    });
    expect(await session.inspectConfig()).toEqual(initial);
  });

  it('batches device edits until confirmation and preserves parent Apply and Cancel', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const initial = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    const dialog = await getElement('outputConfigurationDialog', 'window');
    await toggleOutputDevice(0);
    await expectInsideWindow(
      await getElement('output-device-0', 'checkbox'),
      dialog
    );
    await toggleOutputDevice(1);
    await selectComboItem('output-channel-1-0', 1);
    await (await getElement('output-purpose-1-0', 'entry')).setText('Bass');
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(initial);
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(1)
    );
    const requests = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(requests).toHaveLength(1);
    expect(requests[0]?.configuration).toMatchObject({
      mode: 'multiple',
      channels: [
        { outputId: 'output-1' },
        { outputId: 'output-2', label: 'Bass' },
        {},
        {},
      ],
    });
    expect(await session.inspectConfig()).toEqual(initial);
    await (await getElement('applyButton', 'button')).click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(1);
    await (await getElement('outputConfigureButton', 'button')).click();
    await toggleOutputDevice(1);
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(1)
    );
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    const restored = (await session.readRequests()).filter(
      (r) => r.command === 'set-output'
    );
    expect(restored).toHaveLength(3);
    expect(restored.at(-1)?.configuration).toEqual(saved.outputConfiguration);
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('discards modal device edits without changing the live mode', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const saved = await session.inspectConfig();
    await selectSettingsPage('output');
    for (const method of ['button', 'escape', 'close'] as const) {
      await openMultipleOutputConfiguration();
      await toggleOutputDevice(0);
      if (method === 'button')
        await (
          await getElement('outputConfigurationCancelButton', 'button')
        ).click();
      else {
        await (
          await getElement('outputConfigurationDialog', 'window')
        ).activate();
        if (method === 'escape') await session.app.input.pressKey('Escape');
        else {
          await session.app.input.setModifier('alt', true);
          await session.app.input.pressKey('F4');
          await session.app.input.setModifier('alt', false);
        }
      }
      await toPass(async () =>
        expect(await session?.app.getWindowCount()).toBe(1)
      );
      await expectComboItemSelected('outputModeCombo', 0);
    }
    expect(
      (await session.readRequests()).filter((r) => r.command === 'set-output')
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('discards an unfinished output purpose when cancelling and reopening the window', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await applyOutputConfiguration();
    const apply = await getElement('applyButton', 'button');
    await toPass(async () =>
      expect((await apply.info()).states).toContain('sensitive')
    );
    await apply.click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    await session.clearRequests();
    await reopenOutputConfiguration();
    const purpose = await getElement('output-purpose-0-0', 'entry');
    await purpose.setText('unfinished');
    await (await getElement('outputConfigurationDialog', 'window')).activate();
    await session.app.input.pressKey('Escape');
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(1)
    );
    await reopenOutputConfiguration();
    expect(await (await getElement('output-purpose-0-0', 'entry')).text()).toBe(
      ''
    );
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await (await getElement('closeButton', 'button')).click();
    await toPass(async () =>
      expect(await session?.app.getWindowCount()).toBe(0)
    );
    await (await session.app.getTrayItem({ id: 'pipetune' })).click();
    await toPass(async () => {
      expect((await (await getWidget('statusList')).info()).states).toContain(
        'showing'
      );
    });
    await selectSettingsPage('output');
    await reopenOutputConfiguration();
    await toPass(async () =>
      expect(
        await (await getElement('output-purpose-0-0', 'entry')).text()
      ).toBe('')
    );
    expect(await session.inspectConfig()).toEqual(saved);
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
  });

  it('explains the channel limit and lets an available device take over disabled channels', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await session.setOutputInventory('wide');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await waitForLabel('output-physical-0-15', '16 (AUX15)');
    await expectComboItemSelected('output-channel-0-15', 15);
    await (await getElement('outputAddButton', 'button')).click();
    await choosePickerOutput('DAC B');
    expect(
      await (await getElement('outputErrorLabel', 'label')).text()
    ).toContain('exceeds sixteen channels');
    await (await getElement('outputChooseCancelButton', 'button')).click();
    await replaceOutputWith('DAC B');
    await waitForLabel('output-presence-0', 'Connected');
    expect(
      await (await getElement('outputSelectedDeviceLabel', 'label')).text()
    ).toContain('DAC B');
    expect(
      await (await getElement('output-device-0', 'checkbox')).isChecked()
    ).toBe(true);
    await expectComboItemSelected('output-channel-0-0', 0);
    await expectComboItemSelected('output-channel-0-1', 1);
    await expectComboItemSelected('output-channel-reserved-0', 2);
    await expectComboItemSelected('output-channel-reserved-13', 15);
    expect(
      (await session.readRequests()).filter(
        (item) => item.command === 'set-output'
      )
    ).toHaveLength(0);
    await applyOutputConfiguration();
    await toPass(async () => {
      const request = ((await session?.readRequests()) ?? [])
        .filter((item) => item.command === 'set-output')
        .at(-1);
      expect(request?.configuration).toMatchObject({
        outputs: [{ enabled: true, device: { name: 'DAC B' } }],
        channels: [
          { deviceChannel: 0 },
          { deviceChannel: 1 },
          ...Array.from({ length: 14 }, () => ({ outputId: '' })),
        ],
      });
    });
  });

  it('preserves channel assignments while selecting devices and replacing a changed profile', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await toggleOutputDevice(1);
    await selectOutputRow(0);
    await expectComboItemSelected('output-channel-0-0', 0);
    await expectComboItemSelected('output-channel-0-1', 1);
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    await expectComboItemSelected('output-channel-1-1', 3);
    await selectOutputRow(0);
    await session.setOutputInventory('profileChanged');
    await waitForLabel('output-presence-0', 'Profile changed');
    expect(
      await (await getElement('output-notice-0', 'label')).text()
    ).toContain('replace the device');
    await replaceOutputWith('DAC A');
    await waitForLabel('output-presence-0', 'Connected');
    await waitForLabel('output-physical-0-0', '1 (AUX0)');
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    await selectOutputRow(0);
    await toggleOutputDevice(0);
    expect(
      await (await getElement('output-device-0', 'checkbox')).isChecked()
    ).toBe(false);
    expect(
      (
        await (
          await (await getElement('outputDeviceView', 'table')).cellAt(0, 1)
        )?.info()
      )?.name
    ).toContain('Disabled');
    await expectComboItemSelected('output-channel-0-0', 0);
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
  });

  it('updates path activity and estimates while retaining channel editing', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await (await getElement('mainWindow', 'window')).resizeTo(1080, 800);
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await toggleOutputDevice(1);
    await applyOutputConfiguration();
    await reopenOutputConfiguration();
    await selectOutputRow(0);
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: 2.000 ms'
    );
    await selectOutputRow(1);
    await waitForLabel(
      'output-timing-1',
      'Audio path active · Estimated compensation: 0.000 ms'
    );
    await selectOutputRow(0);
    const saved = await session.inspectConfig();
    await session.clearRequests();
    const purpose = await getElement('output-purpose-0-0', 'entry');
    const bounds = (await purpose.capture()).bounds;
    await (await getElement('outputConfigurationDialog', 'window')).activate();
    await session.app.input.moveMouseTo(
      bounds.x + Math.floor(bounds.width / 2),
      bounds.y + Math.floor(bounds.height / 2)
    );
    await session.app.input.setMouseButton('left', true);
    await session.app.input.setMouseButton('left', false);
    await session.app.input.pressKey('Return');
    await session.app.input.pressKey('s');
    await session.setOutputTiming('unknown');
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: Unknown'
    );
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await session.app.input.pressKey('u');
    await session.app.input.pressKey('b');
    await session.app.input.pressKey('Return');
    await toPass(async () => {
      expect(await purpose.text()).toBe('sub');
    });
    await session.clearRequests();
    for (const state of ['pending', 'idle', 'error'] as const) {
      await session.setOutputTiming(state);
      await waitForLabel(
        'output-timing-0',
        `Audio path ${state} · Estimated compensation: Unknown`
      );
    }
    await session.setOutputTiming('normal');
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: 2.000 ms'
    );
    for (const state of [
      'missing',
      'profileChanged',
      'ambiguous',
      'unavailable',
      'pending',
    ] as const) {
      await session.setOutputInventory(state);
      await waitForLabel(
        'output-timing-0',
        'Audio path unavailable · Estimated compensation: Unknown'
      );
    }
    await session.setOutputInventory('connected');
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: 2.000 ms'
    );
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(saved);
    await toggleOutputDevice(0);
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: 2.000 ms'
    );
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await selectComboItem('outputModeCombo', 0);
    await toPass(async () => {
      expect(
        await (
          await getElement('outputModeCombo', 'comboBox')
        ).isChildSelected(0)
      ).toBe(true);
    });
    await openMultipleOutputConfiguration();
    await applyOutputConfiguration();
    await reopenOutputConfiguration();
    await waitForLabel(
      'output-timing-0',
      'Audio path active · Estimated compensation: 2.000 ms'
    );
    await session.disconnectDaemon();
    await waitForLabel(
      'output-timing-0',
      'Audio path unavailable · Estimated compensation: Unknown'
    );
  });

  it('updates physical device controls while retaining channel editing', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await (await getElement('mainWindow', 'window')).resizeTo(1080, 800);
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await applyOutputConfiguration();
    await reopenOutputConfiguration();
    await toPass(async () => {
      await expectComboItemSelected('output-channel-0-1', 1);
    });
    await waitForLabel(
      'output-volume-0',
      'Device unmuted · Scalar gain: 0.0 dB · Channel gains: 0.0 dB'
    );
    const saved = await session.inspectConfig();
    await session.clearRequests();
    const purpose = await getElement('output-purpose-0-0', 'entry');
    const bounds = (await purpose.capture()).bounds;
    await (await getElement('outputConfigurationDialog', 'window')).activate();
    await session.app.input.moveMouseTo(
      bounds.x + Math.floor(bounds.width / 2),
      bounds.y + Math.floor(bounds.height / 2)
    );
    await session.app.input.setMouseButton('left', true);
    await session.app.input.setMouseButton('left', false);
    await session.app.input.pressKey('Return');
    await session.app.input.pressKey('s');
    await session.setOutputVolume('muted');
    await waitForLabel(
      'output-volume-0',
      'Device muted · Scalar gain: 0.0 dB · Channel gains: -12.0 dB … -6.0 dB'
    );
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await session.app.input.pressKey('u');
    await session.app.input.pressKey('b');
    await session.app.input.pressKey('Return');
    await toPass(async () => {
      expect(await purpose.text()).toBe('sub');
    });
    await session.clearRequests();
    await session.setOutputVolume('unknown');
    await waitForLabel(
      'output-volume-0',
      'Device mute unknown · Scalar gain: Unknown · Channel gains: Unknown'
    );
    await session.setOutputVolume('normal');
    await waitForLabel(
      'output-volume-0',
      'Device unmuted · Scalar gain: 0.0 dB · Channel gains: 0.0 dB'
    );
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(saved);
    for (const [state, presence] of [
      ['missing', 'Not connected'],
      ['profileChanged', 'Profile changed'],
      ['ambiguous', 'Ambiguous device'],
    ] as const) {
      await session.setOutputInventory(state);
      await waitForLabel('output-presence-0', presence);
      await waitForLabel(
        'output-volume-0',
        'Device mute unknown · Scalar gain: Unknown · Channel gains: Unknown'
      );
    }
    await session.setOutputInventory('connected');
    await waitForLabel(
      'output-volume-0',
      'Device unmuted · Scalar gain: 0.0 dB · Channel gains: 0.0 dB'
    );
    await session.disconnectDaemon();
    await waitForLabel(
      'output-volume-0',
      'Device mute unknown · Scalar gain: Unknown · Channel gains: Unknown'
    );
  });

  it('keeps channel moves and device reassignment in the draft until confirmation', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await (await getElement('mainWindow', 'window')).resizeTo(1080, 800);
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await toggleOutputDevice(1);
    await applyOutputConfiguration();
    const apply = await getElement('applyButton', 'button');
    await toPass(async () => {
      expect((await apply.info()).states).toContain('sensitive');
    });
    await apply.click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    await session.clearRequests();
    await reopenOutputConfiguration();
    await selectOutputRow(1);
    await (await getElement('output-channel-1-0', 'comboBox')).selectChildAt(1);
    await expectComboItemSelected('output-channel-1-0', 1);
    await selectOutputRow(0);
    await expectComboItemSelected('output-channel-0-1', 2);
    await session.app.input.pressKey('Escape');
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await reopenOutputConfiguration();
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    await (await getElement('output-channel-1-0', 'comboBox')).selectChildAt(1);
    await expectComboItemSelected('output-channel-1-0', 1);
    await selectOutputRow(0);
    await expectComboItemSelected('output-channel-0-1', 2);
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await applyOutputConfiguration();
    await toPass(async () =>
      expect((await apply.info()).states).toContain('sensitive')
    );
    await apply.click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    await reopenOutputConfiguration();
    await session.setOutputInventory('profileChanged');
    await waitForLabel('output-presence-0', 'Profile changed');
    await reassignOutputToFirstCandidate(0);
    await waitForLabel('output-physical-0-0', '1 (AUX0)');
    await session.setOutputInventory('connected');
    await waitForLabel('output-presence-0', 'Profile changed');
    await waitForLabel('output-physical-0-0', '1 (AUX0)');
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await waitForLabel(
      'outputErrorLabel',
      'The selected output is no longer available with this profile. Review the configuration.'
    );
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await reopenOutputConfiguration();
    await session.setOutputInventory('profileChanged');
    await waitForLabel('output-presence-0', 'Profile changed');
    await reassignOutputToFirstCandidate(0);
    await waitForLabel('output-physical-0-0', '1 (AUX0)');
    await waitForLabel('output-physical-0-1', '2 (AUX1)');
    await expectComboItemSelected('output-channel-0-1', 2);
    expect(await session.inspectConfig()).toEqual(saved);
    await applyOutputConfiguration();
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () => {
      expect(
        ((await session?.readRequests()) ?? [])
          .filter((request) => request.command === 'set-output')
          .at(-1)?.configuration
      ).toEqual(saved.outputConfiguration);
    });
  });

  it('applies fixed channel mappings once and restores them on parent Cancel', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const initial = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await waitForLabel(
      'outputErrorLabel',
      'Select at least one output device.'
    );
    const apply = await getElement('applyButton', 'button');
    expect((await apply.info()).states).not.toContain('sensitive');
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    await toggleOutputDevice(0);
    await toggleOutputDevice(1);
    await selectOutputRow(0);
    await expectComboItemSelected('output-channel-0-0', 0);
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    await waitForLabel('output-physical-1-0', '1 (FL)');
    const purpose = await getElement('output-purpose-1-0', 'entry');
    const bounds = (await purpose.capture()).bounds;
    await (await getElement('outputConfigurationDialog', 'window')).activate();
    await session.app.input.moveMouseTo(
      bounds.x + Math.floor(bounds.width / 2),
      bounds.y + Math.floor(bounds.height / 2)
    );
    await session.app.input.setMouseButton('left', true);
    await session.app.input.setMouseButton('left', false);
    for (const key of ['s', 'u', 'b']) await session.app.input.pressKey(key);
    await session.app.input.pressKey('Return');
    await toPass(async () => {
      expect(await purpose.text()).toBe('sub');
      expect((await apply.info()).states).not.toContain('sensitive');
    });
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(initial);
    await applyOutputConfiguration();
    await toPass(async () =>
      expect((await apply.info()).states).toContain('sensitive')
    );
    await apply.click();
    await toPass(async () => {
      expect(
        (await session?.inspectConfig())?.outputConfiguration
      ).toMatchObject({
        mode: 'multiple',
        outputs: [{ enabled: true }, { enabled: true }],
        channels: [
          { deviceChannel: 0 },
          { deviceChannel: 1 },
          { deviceChannel: 0, label: 'sub' },
          { deviceChannel: 1 },
        ],
      });
    });
    const saved = await session.inspectConfig();
    await reopenOutputConfiguration();
    await toggleOutputDevice(0);
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(1);
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    await applyOutputConfiguration();
    await toPass(async () => {
      expect(
        ((await session?.readRequests()) ?? [])
          .filter((request) => request.command === 'set-output')
          .at(-1)?.configuration
      ).toMatchObject({
        outputs: [{ enabled: false }, { enabled: true }],
        channels: [{}, {}, {}, {}],
      });
    });
    await selectComboItem('outputModeCombo', 0);
    await toPass(async () => {
      expect((await apply.info()).states).toContain('sensitive');
    });
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () => {
      expect(
        ((await session?.readRequests()) ?? [])
          .filter((request) => request.command === 'set-output')
          .at(-1)?.configuration
      ).toEqual(saved.outputConfiguration);
    });
    expect(await session.inspectConfig()).toEqual(saved);
    await session.restartApplication();
    await waitForConnected();
    await selectSettingsPage('output');
    expect(
      await (await getElement('outputModeCombo', 'comboBox')).isChildSelected(1)
    ).toBe(true);
    await reopenOutputConfiguration();
    await selectOutputRow(0);
    expect(
      await (await getElement('output-device-0', 'checkbox')).isChecked()
    ).toBe(true);
    await selectOutputRow(1);
    await expectComboItemSelected('output-channel-1-0', 2);
    expect(await (await getElement('output-purpose-1-0', 'entry')).text()).toBe(
      'sub'
    );
  });

  it('keeps rejected output choices unsaved and disables Apply', async () => {
    session = await launchPipeTuneGtk({ rejectedCommand: 'setOutput' });
    await waitForConnected();
    const initial = await session.inspectConfig();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await toggleOutputDevice(0);
    await (
      await getElement('outputConfigurationApplyButton', 'button')
    ).click();
    await waitForLabel(
      'transactionStateLabel',
      'Live preview failed · adjust a setting to retry'
    );
    expect(
      (await (await getElement('applyButton', 'button')).info()).states
    ).not.toContain('sensitive');
    expect(await session.inspectConfig()).toEqual(initial);
    await (
      await getElement('outputConfigurationCancelButton', 'button')
    ).click();
    await (await getElement('cancelButton', 'button')).click();
    await toPass(async () => {
      expect(await session?.app.getWindowCount()).toBe(0);
    });
    expect(await session.inspectConfig()).toEqual(initial);
  });

  it('keeps output channel assignments when device presence changes', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('output');
    await openMultipleOutputConfiguration();
    await chooseAvailableOutput('DAC B');
    await toggleOutputDevice(0);
    await chooseAvailableOutput('DAC A');
    await applyOutputConfiguration();
    const apply = await getElement('applyButton', 'button');
    await toPass(async () => {
      expect((await apply.info()).states).toContain('sensitive');
    });
    await apply.click();
    await waitForLabel(
      'transactionStateLabel',
      'Live settings match the saved configuration'
    );
    const saved = await session.inspectConfig();
    await session.clearRequests();
    await reopenOutputConfiguration();
    for (const [state, presence] of [
      ['missing', 'Not connected'],
      ['profileChanged', 'Profile changed'],
      ['ambiguous', 'Ambiguous device'],
      ['unavailable', 'Inventory unavailable'],
      ['pending', 'Waiting for output devices…'],
      ['reversed', 'Connected'],
      ['connected', 'Connected'],
    ] as const) {
      await session.setOutputInventory(state);
      await selectOutputRow(1);
      await waitForLabel('output-presence-1', presence);
      await expectComboItemSelected('output-channel-1-0', 2);
      await selectOutputRow(0);
      await expectComboItemSelected('output-channel-0-0', 0);
      await waitForLabel('outputSelectedDeviceLabel', 'DAC B');
    }
    expect(
      (await session.readRequests()).filter(
        (request) => request.command === 'set-output'
      )
    ).toHaveLength(0);
    expect(await session.inspectConfig()).toEqual(saved);
  });

  it('reports setup failure and still connects to an available daemon', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      setupFails: true,
    });
    await waitForConnected();
    const drawerToggle = await getElement('logToggleButton', 'toggleButton');
    await toPass(
      async () => {
        expect(await drawerToggle.isChecked()).toBe(true);
      },
      {
        timeoutMs: 10_000,
        message: 'Setup failure did not open the action log.',
      }
    );
    await selectComboItem('logFilterCombo', 2);
    expect(await (await getElement('logList', 'list')).getChildCount()).toBe(1);
  });

  it('keeps structured status and controls visible at compact window sizes', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('processing');
    const longPresetName =
      'Measurement 1 · 37db4eddbb8479aa · listening-room correction with an intentionally long saved preset name';
    await session.replaceEffeTuneSavedPresets(
      JSON.stringify({
        [longPresetName]: {
          plugins: [{ nm: 'Volume', en: true, vl: 0, ch: 'A' }],
        },
      })
    );
    await findComboItem('presetCombo', `Saved in EffeTune · ${longPresetName}`);

    const window = await getElement('mainWindow', 'window');
    const hints = await window.resizeHints();
    expect(hints.minWidth).toBe(900);
    expect(hints.minHeight).toBe(560);
    const statusPane = await getElement('persistentStatusPane', 'container');
    const settingsPane = await getElement('settingsPane', 'container');
    const switcher = await getElement('settingsSwitcher', 'container');
    const controlsByPage = [
      ['status-system-connection', 'status-live-processing'],
      ['processingEnabledSwitch', 'presetCombo', 'presetChooser'],
      ['rateCombo', 'rateEnforcementCombo'],
      ['dspBackendCombo', 'dspIdleEnabledSwitch', 'dspIdleTimeoutSpin'],
      ['outputModeCombo', 'outputSummaryScroll', 'outputConfigureButton'],
      ['remoteEnabled', 'remoteAddress', 'remotePort', 'remoteTls'],
      [
        'languageCombo',
        'restoreDefaultsButton',
        'pipeTuneVersionLink',
        'effetuneVersionLink',
      ],
    ] as const;

    await session.setMixedOutputPeaks([0.1, 0.2]);
    for (const [width, height] of [
      [1080, 680],
      [900, 560],
    ] as const) {
      const resized = await window.resizeTo(width, height);
      expect(resized.width).toBe(width);
      expect(resized.height).toBe(height);
      expect((await statusPane.capture()).clipped).toBe(false);
      const settingsCapture = await settingsPane.capture();
      expect(settingsCapture.clipped).toBe(false);
      await expectInsideWindow(statusPane, window);
      await expectInsideWindow(settingsPane, window);
      expect((await statusPane.capture()).bounds.width).toBeGreaterThanOrEqual(
        340
      );

      for (let page = 0; page < controlsByPage.length; page += 1) {
        const pageButton = await switcher.childAt(page);
        expect(pageButton).toBeDefined();
        await expectInsideWindow(pageButton as GtkWidgetElement, window);
        await selectSettingsPage(settingsPages[page]);
        expect(
          await (await getElement('connectionSummaryLabel', 'label')).text()
        ).toBe('Connected and monitoring');
        for (const controlId of controlsByPage[page] ?? []) {
          await expectInsideBounds(
            await getWidget(controlId),
            settingsCapture.bounds
          );
        }
        // The meters stay in the left pane, leaving the device list and
        // configuration action reachable without scrolling the Output page.
        for (const id of ['output-level-1', 'mixed-output-level-1']) {
          const bar = await getWidget(id);
          expect((await bar.info()).states).toContain('showing');
          await expectInsideBounds(bar, (await statusPane.capture()).bounds);
        }
      }
    }

    await expectInsideWindow(
      await getElement('logToggleButton', 'toggleButton'),
      window
    );
    await expectInsideWindow(
      await getElement('dialogFooter', 'container'),
      window
    );
    await expectInsideWindow(
      await getElement('cancelButton', 'button'),
      window
    );
    await expectInsideWindow(await getElement('applyButton', 'button'), window);
    expect(
      (await (await getElement('logRevealer', 'container')).info()).states
    ).not.toContain('showing');
  });

  it('keeps every translated tab within the compact settings pane', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await writeFile(session.languageConfigPath, '[ui]\nlanguage=ru\n');
    await session.restartApplication();
    await waitForLabel('connectionSummaryLabel', 'Подключено и отслеживается');
    const window = await getElement('mainWindow', 'window');
    await window.resizeTo(900, 560);
    const tabs = await getElement('settingsSwitcher', 'container');
    await toPass(async () => {
      expect((await window.bounds()).width).toBe(900);
      await expectInsideWindow(tabs, window);
      await expectInsideWindow(
        await getWidget('status-system-connection'),
        window
      );
    });
    await selectSettingsPage('advanced');
    await expectInsideBounds(
      await getWidget('languageCombo'),
      await window.bounds()
    );
  });

  it('uses expanded settings-pane space for long status values', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const window = await getElement('mainWindow', 'window');
    await window.resizeTo(1200, 740);
    await (
      await getElement('status-section-saved-configuration', 'expander')
    ).expand();
    const savedPreset = await getElement('status-saved-preset', 'label');
    expect((await savedPreset.info()).states).toContain('showing');
    expect(await savedPreset.text()).toBe('e2e.effetune_preset');
    await resizeStatusPaneTo(680);
    const initialWidth = (await savedPreset.capture()).bounds.width;

    await resizeStatusPaneTo(340);

    const expandedWidth = (await savedPreset.capture()).bounds.width;
    expect(expandedWidth).toBeGreaterThanOrEqual(480);
    expect(expandedWidth).toBeGreaterThan(initialWidth + 200);
  });

  it('renders DSP load below the connection status from the label left edge', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await waitForLabel('connectionSummaryLabel', 'Connected and monitoring');
    const window = await getElement('mainWindow', 'window');
    await window.resizeTo(900, 560);
    await resizeStatusPaneTo(340);
    await changeRateTo96Khz();

    const meter = await getElement('status-dsp-load-meter', 'progressBar');
    await toPass(
      async () => {
        const value = await meter.valueInfo();
        expect(value.value).toBeCloseTo(60, 5);
        expect(value.minimum).toBe(0);
        expect(value.maximum).toBe(100);
        expect((await meter.info()).name).toBe('Load 60.0%');
      },
      {
        timeoutMs: 10_000,
        message: 'DSP load meter did not expose its current bounded value.',
      }
    );
    const statusPane = await getElement('persistentStatusPane', 'container');
    await expectLoadMeterBelowConnectionStatus(meter);
    const narrowMeter = await waitForResult(
      async () => measureLoadMeterRaster(window, statusPane),
      {
        timeoutMs: 10_000,
        message: 'DSP load meter was not measurable at the narrow pane width.',
      }
    );
    expect(narrowMeter.width).toBeGreaterThanOrEqual(150);
    expect(narrowMeter.width).toBeLessThan(280);
    expect(narrowMeter.rightInset).toBeGreaterThanOrEqual(15);
    expect(narrowMeter.rightInset).toBeLessThanOrEqual(30);

    await window.resizeTo(1200, 740);
    await resizeStatusPaneTo(680);
    await toPass(
      async () => {
        await expectLoadMeterBelowConnectionStatus(meter);
        const expandedMeter = await measureLoadMeterRaster(window, statusPane);
        expect(expandedMeter.width).toBeGreaterThan(narrowMeter.width);
        expect(expandedMeter.width).toBeGreaterThanOrEqual(278);
        expect(expandedMeter.width).toBeLessThanOrEqual(282);
        expect(expandedMeter.rightInset).toBeGreaterThan(
          narrowMeter.rightInset + 250
        );
      },
      {
        timeoutMs: 10_000,
        message: 'DSP load meter did not grow to its capped width.',
      }
    );
  });

  it('resizes preset and device lists while selecting device details', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('processing');
    const window = await getElement('mainWindow', 'window');
    const content = await getWidget('windowContent');
    const resize = async (width: number, height: number): Promise<void> => {
      const bounds = await window.resizeTo(width, height);
      // X11 acknowledges the resize before GTK allocates its child widgets.
      await toPass(async () => {
        const allocated = (await content.capture()).bounds;
        const border = allocated.x - bounds.x;
        expect(allocated.width).toBe(bounds.width - border * 2);
        expect(allocated.y + allocated.height).toBe(
          bounds.y + bounds.height - border
        );
      });
    };
    const table = await getElement('presetEntryView', 'table');
    // Measure the viewport; tree content relayouts while scrollbars appear.
    const presetViewport = await getWidget('presetEntryScroll');
    await resize(1080, 740);
    const compact = await presetViewport.capture();

    await resize(1080, 880);
    await toPass(async () => {
      const expanded = await presetViewport.capture();
      expect(expanded.bounds.height - compact.bounds.height).toBe(140);
      expect(expanded.clipped).toBe(false);
    });
    const lastRow = await table.cellAt(5, 0);
    expect(lastRow).toBeDefined();
    await expectInsideBounds(
      lastRow as GtkWidgetElement,
      (await table.capture()).visibleBounds
    );

    await resize(1080, 740);
    await toPass(async () => {
      expect((await presetViewport.capture()).bounds.height).toBe(
        compact.bounds.height
      );
    });
    await resize(900, 560);
    await expectInsideWindow(await getWidget('applyButton'), window);

    await selectSettingsPage('output');
    const overview = await getWidget('outputSummaryScroll');
    await resize(1080, 740);
    const initialHeight = (await overview.capture()).bounds.height;
    await resize(1080, 880);
    await toPass(async () => {
      const expanded = await overview.capture();
      expect(expanded.bounds.height - initialHeight).toBe(140);
      expect(expanded.clipped).toBe(false);
    });
    await resize(900, 560);
    const drawer = await getElement('logToggleButton', 'toggleButton');
    await drawer.toggle();
    const scroll = await getElement('outputScrollbar', 'scrollbar');
    await toPass(async () => {
      await scroll.setValue((await scroll.valueInfo()).maximum);
      const viewport = await getWidget('outputScrolledWindow');
      await expectInsideBounds(
        await getWidget('outputConfigureButton'),
        (await viewport.capture()).bounds
      );
    });
    await drawer.toggle();
    await openMultipleOutputConfiguration();
    const outputDialog = await getElement(
      'outputConfigurationDialog',
      'window'
    );
    const devices = await getWidget('outputDeviceScroll');
    const saved = await session.inspectConfig();
    await session.clearRequests();
    await chooseAvailableOutput('DAC A');
    await chooseAvailableOutput('DAC B');
    await selectOutputRow(0);
    await (await getElement('outputDeleteButton', 'button')).click();
    const channels = await getElement('outputReservedExpander', 'expander');
    await channels.collapse();
    const collapsedHeight = (await devices.capture()).bounds.height;
    await channels.expand();
    await toPass(async () => {
      expect(await channels.isExpanded()).toBe(true);
      expect((await devices.capture()).bounds.height).toBe(collapsedHeight);
      await expectInsideWindow(
        await getWidget('output-channel-reserved-0'),
        outputDialog
      );
      await expectInsideWindow(
        await getWidget('outputDeviceView'),
        outputDialog
      );
    });
    await channels.collapse();
    await toPass(async () => {
      expect(await channels.isExpanded()).toBe(false);
      expect((await devices.capture()).bounds.height).toBe(collapsedHeight);
    });
    expect(await session.inspectConfig()).toEqual(saved);
    expect(await session.readRequests()).toHaveLength(0);
    await expectInsideWindow(channels, outputDialog);
    await expectInsideWindow(
      await getWidget('outputConfigurationApplyButton'),
      outputDialog
    );
  });

  it('retains preset entry states after rate/backend changes and bypass', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const backendState = await getElement('status-dsp-backend', 'label');
    const processingState = await getElement('status-live-processing', 'label');
    await selectSettingsPage('processing');
    const table = await getElement('presetEntryView', 'table');
    expect(await table.getColumnCount()).toBe(2);
    expect(await table.getRowCount()).toBe(6);
    const expected = [
      ['Volume', 'Enabled'],
      ['Volume', 'Off'],
      ['Spectrum Analyzer', 'Ignored'],
      ['Tonal Balance EQ', 'Enabled'],
      ['Rhythm Analyzer', 'Enabled'],
      ['Analog Meter', 'Ignored'],
    ];
    for (const transition of ['loaded', 'rate', 'backend', 'bypass']) {
      if (transition === 'rate') {
        await changeRateTo96Khz();
        await selectSettingsPage('processing');
      } else if (transition === 'backend') {
        await selectSettingsPage('dsp');
        await selectComboItem('dspBackendCombo', 0);
        await waitForLabel(backendState, 'Scalar');
        await selectSettingsPage('processing');
      } else if (transition === 'bypass') {
        await (await getElement('processingEnabledSwitch', 'switch')).toggle();
        await waitForLabel(processingState, 'Bypass');
      }
      expect((await table.info()).states).toContain('showing');
      for (const [row, values] of expected.entries()) {
        for (const [column, value] of values.entries()) {
          const cell = await table.cellAt(row, column);
          expect((await cell?.info())?.name).toBe(value);
        }
      }
    }
  });

  it('applies every setting live, persists once, and remains open', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const backendState = await getElement('status-dsp-backend', 'label');
    const processingState = await getElement('status-live-processing', 'label');
    await session.clearRequests();
    const initial = await session.inspectConfig();

    await changeRateTo96Khz();
    await selectSettingsPage('dsp');
    await selectComboItem('dspBackendCombo', 0);
    await waitForCommands(['set-dsp-backend']);
    await waitForLabel(backendState, 'Scalar');
    const dspIdle = await getElement('dspIdleEnabledSwitch', 'switch');
    const dspIdleTimeout = await getElement('dspIdleTimeoutSpin', 'spinButton');
    expect(await dspIdle.isChecked()).toBe(false);
    expect(await dspIdleTimeout.value()).toBe(1);
    await dspIdle.toggle();
    await waitForCommands(['set-dsp-idle']);
    await dspIdleTimeout.setValue(2.5);
    await toPass(
      async () => {
        expect(await session?.readRequests()).toEqual(
          expect.arrayContaining([
            expect.objectContaining({
              command: 'set-dsp-idle',
              timeoutMilliseconds: 2500,
            }),
          ])
        );
      },
      {
        timeoutMs: 10_000,
        message: 'The 2.5 second DSP idle policy was not applied live.',
      }
    );
    await selectSettingsPage('processing');
    const processing = await getElement('processingEnabledSwitch', 'switch');
    await processing.toggle();
    await waitForCommands(['bypass']);
    await waitForLabel(processingState, 'Bypass');

    expect(await session.inspectConfig()).toEqual(initial);
    const apply = await getElement('applyButton', 'button');
    await apply.click();
    await selectSettingsPage('status');
    await waitForLabel('status-saved-processing', 'Bypass');
    expect(await session.inspectConfig()).toEqual({
      preset: null,
      rateMode: 'fixed',
      fixedRate: 96000,
      rateEnforcement: 'force',
      dspBackend: 'scalar',
      dspSimdVariant: 'auto',
      dspIdleTimeoutMilliseconds: 2500,
      outputConfiguration: { mode: 'single', outputs: [], channels: [] },
    });
    expect(await session.app.getWindowCount()).toBeGreaterThan(0);
    const requests = await session.readRequests();
    expect(requests.map((request) => request.command)).toEqual(
      expect.arrayContaining(['set-rate', 'set-dsp-backend', 'bypass'])
    );
  });

  it('retains the selected silence duration while suspension is off', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('dsp');
    await session.clearRequests();
    const enabled = await getElement('dspIdleEnabledSwitch', 'switch');
    const timeout = await getElement('dspIdleTimeoutSpin', 'spinButton');
    expect(await enabled.isChecked()).toBe(false);
    expect(await timeout.value()).toBe(1);

    await enabled.toggle();
    await waitForCommands(['set-dsp-idle']);
    await timeout.setValue(2.5);
    await toPass(async () => {
      expect(await session?.readRequests()).toEqual(
        expect.arrayContaining([
          expect.objectContaining({ timeoutMilliseconds: 2500 }),
        ])
      );
    });
    await enabled.toggle();
    await toPass(async () => {
      expect(await session?.readRequests()).toEqual(
        expect.arrayContaining([
          expect.objectContaining({
            command: 'set-dsp-idle',
            timeoutMilliseconds: null,
          }),
        ])
      );
    });
    expect(await timeout.value()).toBe(2.5);
    expect((await timeout.info()).states).not.toContain('sensitive');

    const beforeReenable = (await session.readRequests()).filter(
      (request) =>
        request.command === 'set-dsp-idle' &&
        request.timeoutMilliseconds === 2500
    ).length;
    await enabled.toggle();
    await toPass(async () => {
      const requests = await session?.readRequests();
      expect(
        requests?.filter(
          (request) =>
            request.command === 'set-dsp-idle' &&
            request.timeoutMilliseconds === 2500
        ).length
      ).toBe(beforeReenable + 1);
    });
  });

  it.each(['standard', 'saved'] as const)(
    'restores the %s preset library selection after restarting',
    async (source) => {
      session = await launchPipeTuneGtk();
      await waitForConnected();
      await selectSettingsPage('processing');
      await session.replaceEffeTuneSavedPresets(
        JSON.stringify({
          'Remembered preset': {
            plugins: [{ nm: 'Volume', en: true, vl: 6, ch: 'A' }],
          },
        })
      );
      const savedIndex = await findComboItem(
        'presetCombo',
        'Saved in EffeTune · Remembered preset'
      );
      const selectedIndex = source === 'standard' ? 1 : savedIndex;
      await session.clearRequests();
      await selectComboItem('presetCombo', selectedIndex);
      const requests = await waitForCommands(['load']);
      const presetPath = requests.find(
        (request) => request.command === 'load'
      )?.preset;

      // A GUI-only restart must reflect the daemon's current preset even
      // before it has been persisted as the startup configuration.
      await session.restartApplication();
      await waitForConnected();
      await selectSettingsPage('processing');
      await expectComboItemSelected('presetCombo', selectedIndex);
      await (await getElement('applyButton', 'button')).click();
      await toPass(async () => {
        expect((await session?.inspectConfig())?.preset).toBe(presetPath);
      });

      await session.disconnectDaemon();
      await session.reconnectDaemon();
      await session.restartApplication();
      await waitForConnected();
      await selectSettingsPage('processing');
      await expectComboItemSelected('presetCombo', selectedIndex);
      expect(
        (await session.readRequests()).filter(
          (request) => request.command === 'load'
        )
      ).toHaveLength(1);
    }
  );

  it('refreshes the active snapshot when an EffeTune saved preset changes', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('processing');
    await session.replaceEffeTuneSavedPresets(
      JSON.stringify({
        'Live saved preset': {
          plugins: [{ nm: 'Volume', en: true, vl: 6, ch: 'A' }],
        },
      })
    );
    const savedIndex = await findComboItem(
      'presetCombo',
      'Saved in EffeTune · Live saved preset'
    );
    await session.clearRequests();
    await selectComboItem('presetCombo', savedIndex);
    const requests = await waitForCommands(['load']);
    const load = requests.find((request) => request.command === 'load');
    expect(load).toBeDefined();
    const snapshotPath = load?.preset;
    expect(typeof snapshotPath).toBe('string');
    if (typeof snapshotPath !== 'string') {
      throw new Error('Saved preset load path is unavailable.');
    }
    expect(
      (
        JSON.parse(await readFile(snapshotPath, 'utf8')) as {
          plugins: Array<{ vl: number }>;
        }
      ).plugins[0]?.vl
    ).toBe(6);

    await session.replaceEffeTuneSavedPresets(
      JSON.stringify({
        'Live saved preset': {
          plugins: [{ nm: 'Volume', en: true, vl: -6, ch: 'A' }],
        },
      })
    );
    await toPass(
      async () => {
        const snapshot = JSON.parse(await readFile(snapshotPath, 'utf8')) as {
          plugins: Array<{ vl: number }>;
        };
        expect(snapshot.plugins[0]?.vl).toBe(-6);
      },
      {
        timeoutMs: 10_000,
        message: 'The active saved-preset snapshot was not refreshed.',
      }
    );
    await expectComboItemSelected('presetCombo', savedIndex);
  });

  it('finishes a processing switch drag across a status refresh', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('processing');
    await session.clearRequests();
    const window = await getElement('mainWindow', 'window');
    const processing = await getElement('processingEnabledSwitch', 'switch');
    // Wait for the page to finish sliding before choosing drag coordinates.
    const pane = (await (await getWidget('settingsPane')).capture()).bounds;
    const page = await getWidget('processingPage');
    await toPass(async () => {
      const bounds = (await page.capture()).bounds;
      expect(bounds.x - pane.x).toBe(
        pane.x + pane.width - bounds.x - bounds.width
      );
    });
    const bounds = (await processing.capture()).bounds;
    await window.activate();
    const centerY = bounds.y + Math.floor(bounds.height / 2);
    const activeX = bounds.x + Math.floor((bounds.width * 3) / 4);
    const inactiveX = bounds.x + Math.floor(bounds.width / 4);
    await session.app.input.moveMouseTo(activeX, centerY);
    await session.app.input.setMouseButton('left', true);
    try {
      await session.app.input.moveMouseTo(
        bounds.x + Math.floor(bounds.width / 2),
        centerY
      );
      await session.publishStatus();
      await waitForLabel(configurationError, 'E2E manual status 1');
      await session.app.input.moveMouseTo(inactiveX, centerY);
    } finally {
      await session.app.input.setMouseButton('left', false);
    }

    await toPass(
      async () => {
        expect(await processing.isChecked()).toBe(false);
      },
      {
        timeoutMs: 10_000,
        message: 'Status refresh interrupted the processing switch action.',
      }
    );
    await waitForCommands(['bypass']);
  });

  it('finishes a native backend selection across a status refresh', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    await selectSettingsPage('dsp');
    await session.clearRequests();
    const backend = await getElement('dspBackendCombo', 'comboBox');
    await backend.click();
    const scalar = await backend.childAt(0);
    expect(scalar).toBeDefined();

    await session.publishStatus();
    await waitForLabel(configurationError, 'E2E manual status 1');
    await scalar?.click();

    await expectComboItemSelected('dspBackendCombo', 0);
    await waitForCommands(['set-dsp-backend']);
  });

  it('keeps confirmed SIMD and sample-rate edits applicable after older status events', async () => {
    session = await launchPipeTuneGtk({
      rejectedCommand: undefined,
      staleStatusAfterChange: true,
    });
    await waitForConnected();
    const configurationError = await getElement(
      'status-errors-configuration',
      'label'
    );
    const fixedRate = await getElement('status-rates-fixed', 'label');
    await session.clearRequests();

    await selectSettingsPage('dsp');
    await selectComboItem('dspBackendCombo', 4);
    await waitForCommands(['set-dsp-backend']);
    await waitForLabel(configurationError, 'E2E stale status');
    await session.publishStatus();
    await waitForLabel(configurationError, 'None');

    const apply = await getElement('applyButton', 'button');
    await toPass(
      async () => {
        expect((await apply.info()).states).toContain('sensitive');
        expect(
          (await (await getElement('dspBackendCombo', 'comboBox')).info())
            .states
        ).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'An older status event locked confirmed SIMD settings.',
      }
    );

    await selectSettingsPage('rate');
    await selectComboItem('rateCombo', 3);
    await waitForCommands(['set-rate']);
    await waitForLabel(configurationError, 'E2E stale status');
    await session.publishStatus();
    await waitForLabel(configurationError, 'None');
    await waitForLabel(fixedRate, '96 kHz');
    await toPass(
      async () => {
        expect((await apply.info()).states).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'Apply did not remain available after the sample-rate edit.',
      }
    );
  });

  it.each(['escape', 'close'] as const)(
    'rolls live changes back before hiding on %s',
    async (method) => {
      session = await launchPipeTuneGtk();
      await waitForConnected();
      await session.clearRequests();
      const initial = await session.inspectConfig();
      await changeRateTo96Khz();
      await session.clearRequests();

      await hideWithKeyboard(method);
      const requests = await waitForCommands(['set-rate']);
      expect(
        requests.find((request) => request.command === 'set-rate')
      ).toMatchObject({ sampleRate: 192000, enforcement: 'force' });
      await waitForResult(
        async () => {
          const count = await session?.app.getWindowCount();
          if (count !== 0) {
            throw new Error(`dialog still has ${String(count)} windows`);
          }
          return true;
        },
        { timeoutMs: 10_000, message: 'Dialog did not hide after rollback.' }
      );
      expect(await session.inspectConfig()).toEqual(initial);
    }
  );

  it('restores defaults live but waits for Apply before persisting', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await session.clearRequests();
    const initial = await session.inspectConfig();
    await selectSettingsPage('advanced');
    const restore = await getElement('restoreDefaultsButton', 'button');
    await restore.click();
    await selectSettingsPage('processing');
    expect(
      await (await getElement('processingEnabledSwitch', 'switch')).isChecked()
    ).toBe(false);
    await selectSettingsPage('rate');
    await expectComboItemSelected('rateCombo', 0);
    await expectComboItemSelected('rateEnforcementCombo', 0);
    await selectSettingsPage('dsp');
    await expectComboItemSelected('dspBackendCombo', 0);
    const requests = await waitForCommands([
      'set-rate',
      'set-dsp-backend',
      'bypass',
    ]);
    expect(requests.map((request) => request.command)).toEqual([
      'set-rate',
      'set-dsp-backend',
      'bypass',
    ]);
    expect(await session.inspectConfig()).toEqual(initial);

    const apply = await getElement('applyButton', 'button');
    await toPass(
      async () => {
        expect((await apply.info()).states).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'Apply did not become available after restoring defaults.',
      }
    );
    await apply.click();
    await selectSettingsPage('status');
    await waitForLabel('status-saved-processing', 'Bypass');
    expect(await session.inspectConfig()).toEqual({
      preset: null,
      rateMode: 'automatic',
      fixedRate: 0,
      rateEnforcement: 'suggest',
      dspBackend: 'scalar',
      dspSimdVariant: 'auto',
      dspIdleTimeoutMilliseconds: null,
      outputConfiguration: { mode: 'single', outputs: [], channels: [] },
    });
  });

  it('stages the UI language until Apply and uses it after restart', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const initial = await session.inspectConfig();
    await selectSettingsPage('advanced');
    await selectComboItem('languageCombo', 6);
    const apply = await getElement('applyButton', 'button');
    await toPass(
      async () => {
        expect((await apply.info()).states).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'Apply did not become available after changing language.',
      }
    );
    await expect(
      readFile(session.languageConfigPath, 'utf8')
    ).rejects.toThrow();
    await waitForLabel(
      'languageRestartNotice',
      'Restart PipeTune GTK to use the selected language.'
    );
    expect(await session.inspectConfig()).toEqual(initial);

    await apply.click();
    await toPass(
      async () => {
        expect(await readFile(session?.languageConfigPath ?? '', 'utf8')).toBe(
          '[ui]\nlanguage=ja\n'
        );
      },
      {
        timeoutMs: 10_000,
        message: 'Japanese language preference was not saved by Apply.',
      }
    );

    await toPass(
      async () => {
        expect(await session?.app.getWindowCount()).toBe(2);
      },
      {
        timeoutMs: 10_000,
        message: 'The UI language restart dialog did not appear.',
      }
    );
    const restartDialog = await getElement(
      'ui_language_restart_dialog',
      'infoBar'
    );
    expect((await restartDialog.info()).states).toContain('modal');
    expect(
      (
        await (
          await getElement('ui_language_restart_now_button', 'button')
        ).info()
      ).name
    ).toBe('Restart now');
    await (
      await getElement('ui_language_restart_later_button', 'button')
    ).click();
    await toPass(
      async () => {
        expect(await session?.app.getWindowCount()).toBe(1);
      },
      {
        timeoutMs: 10_000,
        message: 'The restart dialog did not close after choosing Later.',
      }
    );
    await waitForLabel('statusHeadingLabel', 'PipeTune Status');

    await session.restartApplication();
    await waitForLabel('statusHeadingLabel', 'PipeTune の状態');
    await waitForLabel('status-system-connection', '接続済み');
    const first = await (
      await getElement('settingsSwitcher', 'container')
    ).childAt(0);
    expect((await first?.info())?.name).toBe('ステータス');
    await selectSettingsPage('advanced');
    const combo = await getElement('languageCombo', 'comboBox');
    expect(await combo.isChildSelected(6)).toBe(true);
    expect(await session.inspectConfig()).toEqual(initial);
  });

  it('restarts immediately with the saved UI language', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('advanced');
    await selectComboItem('languageCombo', 6);
    await (await getElement('applyButton', 'button')).click();
    await (
      await getElement('ui_language_restart_now_button', 'button')
    ).click();

    await waitForLabel('statusHeadingLabel', 'PipeTune の状態');
    await waitForLabel('status-system-connection', '接続済み');
    await selectSettingsPage('advanced');
    expect(
      await (await getElement('languageCombo', 'comboBox')).isChildSelected(6)
    ).toBe(true);
  });

  it('discards a staged UI language when Cancel closes the dialog', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await selectSettingsPage('advanced');
    await selectComboItem('languageCombo', 6);
    await (await getElement('cancelButton', 'button')).click();
    await waitForResult(
      async () => {
        const count = await session?.app.getWindowCount();
        if (count !== 0) {
          throw new Error(`dialog still has ${String(count)} windows`);
        }
        return true;
      },
      { timeoutMs: 10_000, message: 'Dialog did not close after Cancel.' }
    );
    await expect(
      readFile(session.languageConfigPath, 'utf8')
    ).rejects.toThrow();

    await session.restartApplication();
    await waitForConnected();
    await selectSettingsPage('advanced');
    const combo = await getElement('languageCombo', 'comboBox');
    expect(await combo.isChildSelected(0)).toBe(true);
  });

  it('keeps the staged language applicable after a save failure', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    await session.blockLanguagePreferenceSave();
    await selectSettingsPage('advanced');
    await selectComboItem('languageCombo', 6);
    const combo = await getElement('languageCombo', 'comboBox');
    const apply = await getElement('applyButton', 'button');
    await toPass(
      async () => {
        expect((await apply.info()).states).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'Staged language did not enable Apply.',
      }
    );
    await apply.click();
    expect(await combo.isChildSelected(6)).toBe(true);
    expect((await apply.info()).states).toContain('sensitive');
    expect(
      (await (await getElement('languageRestartNotice', 'label')).info()).states
    ).toContain('showing');
    await toPass(
      async () => {
        expect(
          await (
            await getElement('logToggleButton', 'toggleButton')
          ).isChecked()
        ).toBe(true);
      },
      {
        timeoutMs: 10_000,
        message: 'Language preference failure was not logged.',
      }
    );
  });

  it('retains, filters, clears, and dismisses rejected-action logs', async () => {
    session = await launchPipeTuneGtk({ rejectedCommand: 'setRate' });
    await waitForConnected();
    await session.clearRequests();
    await selectSettingsPage('rate');
    await selectComboItem('rateCombo', 3);
    await waitForCommands(['set-rate']);
    const drawerToggle = await getElement('logToggleButton', 'toggleButton');
    await toPass(
      async () => {
        expect(await drawerToggle.isChecked()).toBe(true);
      },
      { timeoutMs: 10_000, message: 'Error did not open the log drawer.' }
    );
    const logList = await getElement('logList', 'list');
    expect(await logList.getChildCount()).toBeGreaterThan(1);
    await selectComboItem('logFilterCombo', 2);
    expect(await logList.getChildCount()).toBe(1);
    await (await getElement('logClearButton', 'button')).click();
    expect(await logList.getChildCount()).toBe(0);
    await drawerToggle.toggle();
    expect(await drawerToggle.isChecked()).toBe(false);
    expect(await session.app.getWindowCount()).toBeGreaterThan(0);
  });

  it('keeps the dialog open and the saved snapshot intact after persistence failure', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const initial = await session.inspectConfig();
    await session.clearRequests();
    await changeRateTo96Khz();
    await session.setConfigDirectoryWritable(false);
    await (await getElement('applyButton', 'button')).click();
    const drawerToggle = await getElement('logToggleButton', 'toggleButton');
    await toPass(
      async () => {
        expect(await drawerToggle.isChecked()).toBe(true);
      },
      {
        timeoutMs: 10_000,
        message: 'Persistence error did not open the log drawer.',
      }
    );
    expect(await session.inspectConfig()).toEqual(initial);
    expect(await session.app.getWindowCount()).toBeGreaterThan(0);
    await session.setConfigDirectoryWritable(true);
  });

  it('becomes read-only on disconnect and reapplies pending live state after reconnect', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const fixedRate = await getElement('status-rates-fixed', 'label');
    await session.clearRequests();
    await changeRateTo96Khz();
    await session.clearRequests();

    await session.disconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Control service unavailable');
    const rateCombo = await getElement('rateCombo', 'comboBox');
    expect((await rateCombo.info()).states).not.toContain('sensitive');

    await session.reconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Connected and monitoring');
    const requests = await waitForCommands(['subscribe', 'set-rate']);
    expect(
      requests.find((request) => request.command === 'set-rate')
    ).toMatchObject({ sampleRate: 96000 });
    await waitForLabel(fixedRate, '96 kHz');
  });

  it('keeps Restore defaults usable while disconnected', async () => {
    session = await launchPipeTuneGtk();
    await waitForConnected();
    const processingState = await getElement('status-live-processing', 'label');
    await selectSettingsPage('advanced');
    await session.clearRequests();

    await session.disconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Control service unavailable');
    const restore = await getElement('restoreDefaultsButton', 'button');
    expect((await restore.info()).states).toContain('sensitive');
    await restore.click();

    await session.reconnectDaemon();
    await waitForLabel('connectionSummaryLabel', 'Connected and monitoring');
    const requests = await waitForCommands([
      'subscribe',
      'set-rate',
      'set-dsp-backend',
      'bypass',
    ]);
    expect(requests.map((request) => request.command)).toEqual(
      expect.arrayContaining([
        'subscribe',
        'set-rate',
        'set-dsp-backend',
        'bypass',
      ])
    );
    await waitForLabel(processingState, 'Bypass');
    await toPass(
      async () => {
        expect(
          (await (await getElement('applyButton', 'button')).info()).states
        ).toContain('sensitive');
      },
      {
        timeoutMs: 10_000,
        message: 'Restored defaults did not become applicable after reconnect.',
      }
    );
  });
});
