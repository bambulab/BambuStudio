import { expect, test, type Page } from '@playwright/test';

const usage = (filament_id: string, color: string, grams: number) => ({ filament_id, color, grams, type: 'PLA' });
const file = (path: string, rest: object) => ({
  path, name: path.split('/').pop(), folder: path.slice(0, path.lastIndexOf('/')), status: 'ready', error: '', warning: '', copies: 0, usage: [], ...rest,
});
const PLAN = {
  orders: ['1001'],
  missing_files: 1,
  missing_spools: 3,
  job: { running: false, current: '', done: 0, total: 0 },
  files: [
    file('/prints/models/Batman.3mf', { copies: 10, usage: [usage('GFA00', '#FCC403', 28.2), usage('GFA00', '#000000', 35.9)] }),
    file('/prints/models/Boo.3mf', { status: 'needs_slicing', copies: 1 }),
    file('/prints/toys/Star.3mf', { copies: 1, usage: [usage('GFL99', '#FFC800', 500)] }),
    file('/prints/toys/Duck.3mf', { copies: 2, usage: [usage('GFL99', '#FFC800', 150)] }),
    file('/prints/toys/Bee.3mf', { copies: 1, usage: [usage('GFL99', '#FFC800', 100)] }),
    file('/prints/toys/Sun.3mf', { copies: 1, usage: [usage('GFL99', '#FFC800', 52)] }),
    file('/prints/toys/Half.3mf', { status: 'incomplete', copies: 1, usage: [usage('GFL99', '#FFC800', 900)] }),
    file('/prints/models/Broken.3mf', { status: 'failed', error: 'Found an object partly outside the plate' }),
    file('/prints/pokemon/Gengar.3mf', { warning: 'G-code outside of the printable area', usage: [usage('GFA00', '#5E43B7', 93.8), usage('GFA05', '#FF9425', 12)] }),
    file('/prints/pokemon/Onix.3mf', { status: 'missing_file', usage: [usage('GFA00', '#8E9089', 120)] }),
  ],
  rows: [
    { filament_id: 'GFA00', color: '#FEC600', name: 'PLA Basic', color_name: 'Sunflower Yellow', needed: 1296, opened: 437, unopened: 0, short_by: 859, spool_grams: 1000, spools_to_order: 1, similar: { filament_id: 'GFA01', color: '#F7D959', name: 'PLA Matte', color_name: 'Lemon Yellow', grams: 640 }, sources: [{ ...usage('GFA00', '#FCC403', 282), poor_match: false, overridden: false }, { ...usage('GFL99', '#FFC800', 952), poor_match: false, overridden: false }] },
    { filament_id: 'GFA01', color: '#000000', name: 'PLA Matte', color_name: 'Charcoal', needed: 377, opened: 798, unopened: 1000, short_by: 0, spool_grams: 1000, spools_to_order: 0, sources: [{ ...usage('GFA00', '#000000', 359), poor_match: false, overridden: false }] },
  ],
  choices: [
    { filament_id: 'GFA00', color: '#FEC600', name: 'PLA Basic', color_name: 'Sunflower Yellow', codes: ['10402'], owned: true },
    { filament_id: 'GFA01', color: '#000000', name: 'PLA Matte', color_name: 'Charcoal', codes: ['11101'], owned: true },
    { filament_id: 'GFA00', color: '#00AE42', name: 'PLA Basic', color_name: 'Bambu Green', codes: ['10501'], owned: false },
    { filament_id: 'GFA05', color: '#FF9425', name: 'PLA Silk', color_name: 'Gilded Rose', codes: ['13901'], owned: false, colors: ['#FF9425', '#C16784'], color_type: 1 },
  ],
};

type Sent = { submod: string; action: string; payload: Record<string, unknown> };

// Answers like the C++ FilamentManagerVM and keeps what the page sent.
async function openPlanner(page: Page) {
  await page.addInitScript((plan) => {
    const sent: unknown[] = [];
    const sync = { logged_in: true, is_syncing: false, is_pulling: false, last_synced_at: '', last_error: { code: 0, message: '' } };
    const reply = (body: { submod: string; action: string }) => {
      if (body.submod === 'init') return { theme: 'dark', spools: [], presets: { vendors: [] }, cloud_sync: sync };
      if (body.submod === 'sync') return sync;
      if (body.submod === 'planner') return plan;
      return body.submod === 'preset' ? { vendors: [] } : [];
    };
    const chrome = { webview: { postMessage: (text: string) => {
      const { head, body } = JSON.parse(text);
      sent.push(body);
      setTimeout(() => document.dispatchEvent(new CustomEvent('cpp:device', { detail: {
        head: { ...head, type: 'response' },
        body: { ...body, error_code: 0, message: '', payload: reply(body) },
      } })));
    } } };
    Object.assign(window, { __sent: sent, chrome });
  }, PLAN);
  await page.goto('/?lang=en#/filament_manager');
  await page.getByTestId('filament-tab-plan').click();
  await expect(page.getByTestId('planner')).toBeVisible();
}

const sent = (page: Page, action: string) =>
  page.evaluate((a) => (window as unknown as { __sent: Sent[] }).__sent.filter((b) => b.action === a).map((b) => b.payload), action);

test.describe('filament planner', () => {
  test.beforeEach(async ({ page }) => openPlanner(page));

  test('shows shortages and files without usage', async ({ page }) => {
    await expect(page.getByTestId('planner-verdict')).toContainText('Spools to order: 1');
    await expect(page.getByTestId('planner-verdict')).toContainText('files without usage: 1');
    await expect(page.getByTestId('planner-verdict')).toContainText('did not return 3 spools');
    await expect(page.getByTestId('planner-row').first()).toContainText('859 g');
    await expect(page.getByTestId('planner-row').first()).toContainText('You own a similar one: PLA Matte · Lemon Yellow, 640 g');
    await expect(page.getByText('Found an object partly outside the plate')).toBeVisible();
    await page.screenshot({ path: test.info().outputPath('planner.png') });
  });

  test('sends copies and color choices', async ({ page }) => {
    await page.getByLabel('Copies Boo.3mf').fill('4');
    await page.getByLabel('Copies Boo.3mf').press('Enter');
    await expect.poll(() => sent(page, 'set_copies')).toEqual([{ path: '/prints/models/Boo.3mf', copies: 4 }]);

    await page.getByLabel('Use filament').first().selectOption('GFA00|#00AE42');
    await expect.poll(() => sent(page, 'set_override')).toEqual([
      { from: { filament_id: 'GFA00', color: '#FCC403' }, to: { filament_id: 'GFA00', color: '#00AE42' } },
    ]);
  });

  test('uses a similar spool instead of ordering', async ({ page }) => {
    await page.getByRole('button', { name: 'Use it' }).click();
    const to = { filament_id: 'GFA01', color: '#F7D959' };
    await expect.poll(() => sent(page, 'set_override')).toEqual([
      { from: { filament_id: 'GFA00', color: '#FCC403' }, to }, { from: { filament_id: 'GFL99', color: '#FFC800' }, to },
    ]);
  });

  test('shows which files use each color', async ({ page }) => {
    const uses = page.getByTestId('planner-row').first().getByRole('list', { name: 'Used by' });
    await expect(uses.nth(0).getByRole('listitem')).toHaveText(['Batman × 10 · 282 g']);
    // The biggest first, without the file that is not in the totals.
    await expect(uses.nth(1).getByRole('listitem')).toHaveText(['Star · 500 g', 'Duck × 2 · 300 g', 'Bee · 100 g', 'Show all 4 files']);
    await page.screenshot({ path: test.info().outputPath('files.png') });
    await uses.nth(1).getByRole('button', { name: 'Show all 4 files' }).click();
    await expect(uses.nth(1).getByRole('listitem')).toHaveText(['Star · 500 g', 'Duck × 2 · 300 g', 'Bee · 100 g', 'Sun · 52 g', 'Show fewer']);
  });

  test('opens filaments in the store', async ({ page }) => {
    await page.getByRole('button', { name: 'Open in store PLA Matte · Charcoal' }).click();
    await page.getByRole('button', { name: 'Open all needed in store' }).click(); // only the short one
    await expect.poll(() => sent(page, 'open_store')).toEqual([{ codes: ['11101'] }, { codes: ['10402'] }]);
  });

  test('finds sliced files and adds them to the plan', async ({ page }) => {
    const rows = page.getByTestId('library-row');
    await expect(rows).toHaveCount(10);
    await expect(page.getByTestId('planned-file')).toHaveCount(7);
    await expect(rows.filter({ hasText: 'Gengar' }).getByRole('img', { name: 'G-code outside of the printable area' })).toBeVisible();
    await expect(rows.getByTitle('PLA Silk · Gilded Rose').locator('span span')).toHaveCount(2); // both colors
    await expect(rows.filter({ hasText: 'Onix' })).toContainText('File not found');
    await expect(rows.filter({ hasText: 'Batman' })).toContainText('In plan');

    await page.getByRole('button', { name: /^.*models/ }).first().click();
    await expect(rows).toHaveCount(7);
    await page.getByRole('button', { name: /^.*models/ }).first().click();

    await page.getByRole('button', { name: 'Slice missing files (3)' }).click();
    await page.getByRole('button', { name: 'Slice Boo.3mf' }).click();
    await expect.poll(() => sent(page, 'slice')).toEqual([{ paths: ['/prints/models/Boo.3mf', '/prints/toys/Half.3mf', '/prints/models/Broken.3mf'] }, { paths: ['/prints/models/Boo.3mf'] }]);

    await page.getByLabel('Search sliced files').fill('pokemon GEN');
    await expect(rows).toHaveCount(1);
    await expect(page.getByRole('button', { name: /^Slice missing/ })).toHaveCount(0);
    await page.getByRole('button', { name: 'Add to plan Gengar.3mf' }).click();
    await page.getByRole('button', { name: 'Remove from plan Batman.3mf' }).click();
    await expect.poll(() => sent(page, 'set_copies')).toEqual([{ path: '/prints/pokemon/Gengar.3mf', copies: 1 }, { path: '/prints/models/Batman.3mf', copies: 0 }]);
    await page.getByRole('button', { name: 'Remove from list Gengar.3mf' }).click();
    await expect.poll(() => sent(page, 'remove_file')).toEqual([{ path: '/prints/pokemon/Gengar.3mf' }]);
  });

  test('fills the order from a pasted email', async ({ page }) => {
    await page.getByRole('button', { name: 'I ordered these' }).click();
    await page.getByLabel('Paste the text of the order email here').fill(
      'PLA Basic x 1\nBambu Green (10501) / Refill / 1kg\n$9.00\n\nPLA Matte x 2\nCharcoal (11101) / Refill / 1kg\n\nAMS 2 Pro Feeder Unit x 3\nAMS 2 Pro');
    await expect(page.getByTestId('order-skipped')).toContainText('AMS 2 Pro Feeder Unit x 3');
    await page.screenshot({ path: test.info().outputPath('pasted.png') });
    await page.getByRole('button', { name: 'Add spools (3)' }).click();
    const [{ creates }] = await sent(page, 'batch_create') as [{ creates: Record<string, unknown>[] }];
    expect(creates.map((c) => c.color_code)).toEqual(['#00AE42', '#000000', '#000000']);
  });

  test('adds ordered spools once', async ({ page }) => {
    await page.getByRole('button', { name: 'I ordered these' }).click();
    const add = page.getByRole('button', { name: 'Add spools (2)' });
    await page.getByLabel('Quantity').fill('2');
    await page.getByLabel('Order number (optional)').fill('#1001');
    await expect(add).toBeDisabled();
    await page.getByLabel('Order number (optional)').fill('#1002');
    await page.screenshot({ path: test.info().outputPath('order.png') });
    await add.click();
    await expect(page.getByTestId('order-dialog')).toHaveCount(0);
    const [{ creates }] = await sent(page, 'batch_create') as [{ creates: Record<string, unknown>[] }];
    expect(creates).toHaveLength(2);
    expect(creates[0]).toMatchObject({ setting_id: 'GFA00', color_code: '#FEC600', net_weight: 1000 });
    expect(creates[0].note).toMatch(/^Ordered \d{4}-\d\d-\d\d #1002$/);
    expect(creates[0]).not.toHaveProperty('tag_uid');
    await expect.poll(() => sent(page, 'add_order')).toEqual([{ number: '1002' }]);
  });
});
