import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { parseOrder } from '../src/features/filament-manager/parseOrder.ts';
import type { PlanChoice } from '../src/features/filament-manager/plannerTypes.ts';

// Items of a real order, looked up in the color list that ships with Studio.
const order = `Order Summary

PLA Basic x 1
Cyan (10603) / Refill / 1kg
Filament Bulk Sale -$1.00
$9.00
$10.00

PLA Silk+ x 1
White (13110) / Filament with spool / 1 kg
$10.00

PLA Matte x 2
Charcoal (11101) / Refill / 1kg
$20.00

AMS 2 Pro Feeder Unit x 3
AMS 2 Pro
$30.00

 Gift
PETG Matte x 1
Black(35101) / Filament with spool / 1kg
$0.00
Subtotal    $70.00
Shipping 3-6 business days to deliver, after order is shipped.    $0.00`;

const codes = new URL('../../../../../../resources/profiles/BBL/filament/filaments_color_codes.json', import.meta.url);
type Row = { fila_id: string; fila_type: string; fila_color: string[]; fila_color_code: string; fila_color_name: { en: string } };
const choices: PlanChoice[] = (JSON.parse(readFileSync(codes, 'utf8')).data as Row[]).map((r) => ({
  filament_id: r.fila_id, color: r.fila_color[0].slice(0, 7), name: r.fila_type, color_name: r.fila_color_name.en, codes: [r.fila_color_code], owned: false,
}));

const { lines, skipped } = parseOrder(order, choices);
assert.deepEqual(lines.map((l) => [l.filament_id, l.name, l.color_name, l.quantity, l.grams]), [
  ['GFA00', 'PLA Basic', 'Cyan', 1, 1000],
  ['GFA06', 'PLA Silk+', 'White', 1, 1000],
  ['GFA01', 'PLA Matte', 'Charcoal', 2, 1000],
  ['GFG03', 'PETG Matte', 'Black', 1, 1000],
]);
assert.deepEqual(skipped, ['AMS 2 Pro Feeder Unit x 3']);

// An unknown code is reported, and a weight of 0.5 kg is kept.
assert.deepEqual(parseOrder('PLA New x 1\nTeal (99999) / Refill / 1kg', choices), { lines: [], skipped: ['PLA New x 1 – Teal (99999) / Refill / 1kg'] });
assert.equal(parseOrder('PLA Basic x 1\r\nCyan (10603) / Refill / 0.5 kg', choices).lines[0].grams, 500);
assert.deepEqual(parseOrder('hello', choices), { lines: [], skipped: [] });
