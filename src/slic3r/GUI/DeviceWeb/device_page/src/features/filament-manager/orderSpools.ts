import type { PresetVendor, Spool } from './types';
import type { OrderLine } from './plannerTypes';

// Spools for an order: no RFID yet, it is linked when the spool is loaded into an AMS.
export function buildOrderedSpools(
  lines: OrderLine[],
  vendors: PresetVendor[],
  date: string,
  orderNumber: string,
): Partial<Spool>[] {
  const note = `Ordered ${date}${orderNumber ? ` #${orderNumber}` : ''}`;
  return lines.flatMap((line) => {
    let brand = 'Bambu Lab';
    let type = line.name.split(' ')[0];
    let series = line.name;
    for (const vendor of vendors) {
      for (const group of vendor.types) {
        const item = group.items?.find((i) => i.filament_id === line.filament_id && !i.is_user);
        if (item) {
          brand = vendor.name;
          type = group.name;
          series = item.series;
        }
      }
    }
    const spool: Partial<Spool> = {
      brand,
      material_type: type,
      series,
      setting_id: line.filament_id,
      color_code: line.color || '#FFFFFF',
      color_name: line.color_name,
      ...(line.colors && line.colors.length > 1 ? { colors: line.colors } : {}),
      color_type: line.color_type ?? 2,
      diameter: 1.75,
      initial_weight: line.grams,
      net_weight: line.grams,
      spool_weight: 0,
      remain_percent: 100,
      entry_method: 'manual',
      note,
    };
    return Array.from({ length: Math.max(0, line.quantity) }, () => ({ ...spool }));
  });
}
