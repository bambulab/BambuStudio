import type { PlanColors, PlanKey } from './plannerTypes';

export const BUTTON = 'inline-flex items-center justify-center h-[28px] px-3 rounded-lg border border-fm-border-focus/50 bg-fm-inner text-fm-text-primary text-xs whitespace-nowrap cursor-pointer hover:bg-fm-hover disabled:opacity-40 disabled:cursor-not-allowed';
export const PRIMARY_BUTTON = 'inline-flex items-center justify-center h-[28px] px-3 rounded-lg border-none bg-fm-brand text-white text-xs font-medium whitespace-nowrap cursor-pointer hover:bg-fm-brand-hover disabled:opacity-40 disabled:cursor-not-allowed';
export const INPUT = 'h-[28px] px-2 rounded-md border border-fm-border bg-fm-input text-fm-text-primary text-xs';

export const TH = 'text-left font-normal text-fm-text-detail px-2 py-1 sticky top-0 bg-fm-inner';
export const TD = 'px-2 py-1 align-top border-t border-fm-border';

export const grams = (g: number) => `${Math.round(g)} g`;

export const keyOf = (k: PlanKey) => `${k.filament_id}|${k.color}`;

export const chipColors = (k: PlanKey & PlanColors) => ({ colorCode: k.color || '#FFFFFF', colors: k.colors, colorType: k.color_type });

export const choiceLabel = (c: PlanKey & { name: string; color_name: string }) =>
  [c.name, c.color_name || c.color].filter(Boolean).join(' · ');
