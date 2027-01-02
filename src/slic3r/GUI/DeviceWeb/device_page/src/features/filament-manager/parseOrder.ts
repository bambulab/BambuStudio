import type { OrderLine, PlanChoice } from './plannerTypes';

export interface ParsedOrder {
  lines: OrderLine[];
  skipped: string[]; // items that are no known filament, as written in the order
}

// Reads the items of a Bambu Lab store order, as copied from the confirmation email:
//   PLA Matte x 2
//   Charcoal (11101) / Refill / 1kg
// The five-digit code identifies the filament and its color. Everything stays on this computer.
export function parseOrder(text: string, choices: PlanChoice[]): ParsedOrder {
  const items: { title: string; quantity: number; details: string[] }[] = [];
  for (const line of text.split(/\r?\n/).map((l) => l.trim()).filter(Boolean)) {
    const item = /^(.+?)\s*[x×]\s*(\d+)$/i.exec(line);
    if (item) items.push({ title: item[1], quantity: Number(item[2]), details: [] });
    else if (items.length > 0) items[items.length - 1].details.push(line);
  }

  const lines: OrderLine[] = [];
  const skipped: string[] = [];
  for (const { title, quantity, details } of items) {
    const variant = details.find((d) => /\(\d{5}\)/.test(d));
    const code = variant && /\((\d{5})\)/.exec(variant)?.[1];
    const choice = code ? choices.find((c) => c.codes?.includes(code)) : undefined;
    if (!choice) {
      skipped.push([`${title} x ${quantity}`, variant].filter(Boolean).join(' – '));
      continue;
    }
    const weight = /(\d+(?:\.\d+)?)\s*(kg|g)\b/i.exec(variant ?? '');
    lines.push({
      filament_id: choice.filament_id, color: choice.color, name: choice.name, color_name: choice.color_name, quantity,
      grams: weight ? Math.round(Number(weight[1]) * (weight[2].toLowerCase() === 'kg' ? 1000 : 1)) : defaultGrams(choice.filament_id),
      colors: choice.colors, color_type: choice.color_type,
    });
  }
  return { lines, skipped };
}

// Bambu sells supports on 0.5 kg spools and nearly everything else on 1 kg ones.
export const defaultGrams = (filamentId: string) => (filamentId.startsWith('GFS') ? 500 : 1000);
