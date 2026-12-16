import { chromium } from 'playwright';

const url = process.env.STREAMFIND_FRONTEND_URL || 'http://127.0.0.1:8787/';
const browser = await chromium.launch({ headless: true });
const page = await browser.newPage();
const errors = [];

page.on('pageerror', (error) => errors.push(error.message));
page.on('console', (message) => {
  if (message.type() === 'error') errors.push(message.text());
});

try {
  await page.goto(url, { waitUntil: 'networkidle' });
  await page.waitForTimeout(3_300);

  if (process.env.STREAMFIND_EXPECT_LOOP_CANVAS === '1') {
    const expectTypedAnchor = async (id, expectedClass, expectedIcon) => {
      const anchor = page.locator(`[data-canvas-anchor="${id}"]`);
      await anchor.waitFor({ state: 'visible' });
      const classes = (await anchor.getAttribute('class')) || '';
      if (!classes.split(/\s+/).includes(expectedClass))
        throw new Error(`Anchor ${id} is not styled as ${expectedClass}: ${classes}`);
      const icon = (await anchor.locator('i').getAttribute('class')) || '';
      if (!icon.includes(expectedIcon)) throw new Error(`Anchor ${id} has no ${expectedIcon} type icon: ${icon}`);
    };

    await expectTypedAnchor('3|input|input:items', 'sf-port-type-array-string', 'fa-list');
    await expectTypedAnchor('3|input|input:delimiter', 'sf-port-type-json', 'fa-code');
    await expectTypedAnchor('3|output|output:table', 'sf-port-type-table', 'fa-table');
    await expectTypedAnchor('3|output|output:first_record', 'sf-port-type-array-structured', 'fa-layer-group');
    const parentConnections = await page.locator('.sf-canvas-edges path').count();
    if (parentConnections < 3) {
      const currentStatus = await page.locator('.sf-canvas-status-feed').innerText().catch(() => 'unavailable');
      const nodeTitles = await page.locator('.sf-canvas-node .sf-node-title').allTextContents();
      throw new Error(`Expected three parent connections; found ${parentConnections}. Status: ${currentStatus}. Nodes: ${nodeTitles.join(', ')}.`);
    }

    await page.getByRole('button', { name: 'Edit the body of For each' }).click();
    await expectTypedAnchor('__for_each_input__|output|item', 'sf-port-type-string', 'fa-font');
    await expectTypedAnchor('__for_each_input__|output|delimiter', 'sf-port-type-json', 'fa-code');
    await expectTypedAnchor('10|output|table', 'sf-port-type-table', 'fa-table');
    await expectTypedAnchor('11|input|table', 'sf-port-type-table', 'fa-table');
    await expectTypedAnchor('11|output|record', 'sf-port-type-json', 'fa-code');
    await expectTypedAnchor('__for_each_output__|input|table', 'sf-port-type-table', 'fa-table');
    await expectTypedAnchor('__for_each_output__|input|first_record', 'sf-port-type-json', 'fa-code');
    const bodyConnections = page.locator('.sf-canvas-edges path');
    const originalBodyConnectionCount = await bodyConnections.count();
    if (originalBodyConnectionCount < 6)
      throw new Error(`Expected six loop-body connections; found ${originalBodyConnectionCount}.`);

    const dragAnchorTo = async (sourceId, targetSelector, targetPoint = null) => {
      const sourceBox = await page.locator(`[data-canvas-anchor="${sourceId}"]`).boundingBox();
      const targetBox = await page.locator(targetSelector).boundingBox();
      if (!sourceBox || !targetBox) throw new Error(`Cannot locate connector drag endpoint for ${sourceId}.`);
      await page.mouse.move(sourceBox.x + sourceBox.width / 2, sourceBox.y + sourceBox.height / 2);
      await page.mouse.down();
      await page.mouse.move(sourceBox.x + sourceBox.width / 2 + 12, sourceBox.y + sourceBox.height / 2 + 4);
      await page.waitForTimeout(100);
      await page.mouse.move(
        targetBox.x + (targetPoint?.x ?? targetBox.width / 2),
        targetBox.y + (targetPoint?.y ?? targetBox.height / 2),
        { steps: 12 },
      );
      const expectedAnchor = targetSelector.match(/data-canvas-anchor="([^"]+)"/)?.[1];
      if (expectedAnchor) {
        const hit = await page.evaluate(({ x, y }) => {
          const element = document.elementFromPoint(x, y);
          return {
            anchor: element?.closest('[data-canvas-anchor]')?.getAttribute('data-canvas-anchor'),
            tag: element?.tagName,
            className: typeof element?.className === 'string' ? element.className : element?.getAttribute('class'),
            outer: element?.outerHTML.slice(0, 240),
          };
        },
        { x: targetBox.x + (targetPoint?.x ?? targetBox.width / 2),
          y: targetBox.y + (targetPoint?.y ?? targetBox.height / 2) });
        if (hit.anchor !== expectedAnchor)
          throw new Error(`Connector drop hit ${JSON.stringify(hit)} instead of ${expectedAnchor}.`);
      } else {
        const hitNode = await page.evaluate(({ x, y, selector }) =>
          document.elementFromPoint(x, y)?.closest(selector)?.className || null,
        { x: targetBox.x + (targetPoint?.x ?? targetBox.width / 2),
          y: targetBox.y + (targetPoint?.y ?? targetBox.height / 2), selector: targetSelector });
        if (!hitNode) throw new Error(`Connector drop did not land inside ${targetSelector}.`);
      }
      await page.mouse.up();
      await page.waitForTimeout(150);
    };

    const readCsvNode = page.locator('.sf-canvas-node').filter({
      has: page.locator('.sf-node-title', { hasText: 'Read CSV' }),
    });
    await readCsvNode.getByRole('button', { name: 'Parameters' }).click();
    const delimiterParameter = '10|input|parameter:delimiter';
    await page.locator(`[data-canvas-anchor="${delimiterParameter}"]`).waitFor({ state: 'visible' });
    await dragAnchorTo('__for_each_input__|output|delimiter', `[data-canvas-anchor="${delimiterParameter}"]`);
    if (await bodyConnections.count() !== originalBodyConnectionCount)
      throw new Error('The generic JSON capture connected directly to the string CSV delimiter parameter.');
    const mismatchStatus = await page.locator('.sf-canvas-status-feed').innerText();
    if (!mismatchStatus.includes('Only operation output connectors can connect to compatible operation inputs.'))
      throw new Error(`The editor did not report the rejected JSON-to-string connection: ${mismatchStatus}`);

    await page.getByText('Drop an operation output here to expose it on For each.', { exact: true }).waitFor();
    await dragAnchorTo('12|output|text', '.sf-canvas-node.subgraph_output', { x: 80, y: 20 });
    const bodyOutputAnchor = '__for_each_output__|input|text';
    await page.waitForTimeout(150);
    if (await page.locator(`[data-canvas-anchor="${bodyOutputAnchor}"]`).count() === 0) {
      const currentStatus = await page.locator('.sf-canvas-status-feed').innerText();
      throw new Error(`Dropping onto the loop output did not expose a port. Status: ${currentStatus}`);
    }
    await expectTypedAnchor(bodyOutputAnchor, 'sf-port-type-string', 'fa-font');
    await page.getByRole('button', { name: 'Return to parent workflow' }).click();
    await expectTypedAnchor('3|output|output:text', 'sf-port-type-array-string', 'fa-list');
    await dragAnchorTo('1|output|selected_paths_result', '.sf-canvas-node.for_each', { x: 80, y: 20 });
    const dynamicCaptureAnchor = '3|input|input:selected_paths_result';
    await expectTypedAnchor(dynamicCaptureAnchor, 'sf-port-type-array-string', 'fa-list');
    const dynamicCaptureEdge = page.locator('[data-canvas-edge="1-selected_paths_result-3-input:selected_paths_result"]');
    await dynamicCaptureEdge.dispatchEvent('click');
    await page.keyboard.press('Delete');
    await page.locator(`[data-canvas-anchor="${dynamicCaptureAnchor}"]`).waitFor({ state: 'detached' });
    await page.getByRole('button', { name: 'Edit the body of For each' }).click();
    if (await page.locator('[data-canvas-anchor="__for_each_input__|output|selected_paths_result"]').count() !== 0)
      throw new Error('Deleting the parent capture connection left its loop-body input behind.');
  } else {
    await page.getByText('Create workflow', { exact: true }).waitFor();
    await page.getByText('Open workflow', { exact: true }).waitFor();
    const expectedProjectName = process.env.STREAMFIND_EXPECT_PROJECT_NAME;
    if (expectedProjectName) await page.getByText(expectedProjectName, { exact: true }).waitFor();
    await page.getByRole('main').waitFor();

    await page.getByRole('button', { name: 'Open appearance settings' }).click();
    await page.getByRole('heading', { name: 'Settings' }).waitFor();
    await page.getByRole('button', { name: 'Close settings' }).click();

    await page.getByRole('button', { name: /System health:/ }).click();
    await page.getByRole('heading', { name: 'System health' }).waitFor();
    await page.getByRole('button', { name: 'Close backend details' }).click();
  }

  if (errors.length > 0) throw new Error(`Browser console errors: ${errors.join(' | ')}`);
  console.log(`Browser smoke passed: ${url}`);
} finally {
  await browser.close();
}
