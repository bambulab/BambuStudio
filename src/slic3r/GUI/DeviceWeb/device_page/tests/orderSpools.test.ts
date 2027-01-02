import assert from 'node:assert/strict';
import { buildOrderedSpools } from '../src/features/filament-manager/orderSpools.ts';
import type { PresetVendor } from '../src/features/filament-manager/types.ts';

const vendors: PresetVendor[] = [{
  name: 'Bambu Lab',
  types: [{ name: 'PLA', series: ['Bambu PLA Matte'], items: [{ series: 'Bambu PLA Matte', filament_id: 'GFA01' }] }],
}];
const line = { filament_id: 'GFA01', color: '#FFFFFF', name: 'PLA Matte', color_name: 'Ivory White', grams: 1000 };

const spools = buildOrderedSpools([{ ...line, quantity: 2 }, { ...line, quantity: 0 }], vendors, '2027-01-01', '42');
assert.equal(spools.length, 2);
assert.equal(spools[0].material_type, 'PLA');
assert.equal(spools[0].series, 'Bambu PLA Matte');
assert.equal(spools[0].note, 'Ordered 2027-01-01 #42');
assert.equal(spools[0].net_weight, 1000);
assert.equal(spools[0].tag_uid, undefined);
assert.equal(spools[0].color_type, 2);
assert.ok(!('colors' in spools[0]));

const [rose] = buildOrderedSpools([{ ...line, color: '#FF9425', colors: ['#FF9425', '#C16784'], color_type: 1, quantity: 1 }], vendors, '2027-01-01', '');
assert.equal(rose.color_code, '#FF9425');
assert.deepEqual(rose.colors, ['#FF9425', '#C16784']);
assert.equal(rose.color_type, 1);
