// Mirrors FilamentPlanService::state() in C++.
export interface PlanKey {
  filament_id: string;
  color: string; // "#RRGGBB", empty for supports
}

// Set for multi color filaments, whose key holds the first color only.
export interface PlanColors {
  colors?: string[];
  color_type?: 0 | 1 | 2; // gradient, multi color, single
}

export interface PlanUsage extends PlanKey {
  type: string;
  grams: number;
}

export type PlanFileStatus = 'reading' | 'ready' | 'needs_slicing' | 'incomplete' | 'failed' | 'missing_file';

export interface PlanFile {
  path: string;
  name: string;
  folder: string;
  status: PlanFileStatus;
  error: string;
  warning: string; // why Studio might not print it as it is
  copies: number; // 0 when it is not in the plan
  usage: PlanUsage[];
}

export interface PlanSource extends PlanUsage {
  poor_match: boolean;
  overridden: boolean;
}

export interface PlanRow extends PlanKey, PlanColors {
  name: string;
  color_name: string;
  needed: number;
  opened: number;
  unopened: number;
  short_by: number;
  spool_grams: number;
  spools_to_order: number;
  sources: PlanSource[];
  similar?: PlanKey & { name: string; color_name: string; grams: number }; // owned, when the row is short
}

export interface PlanChoice extends PlanKey, PlanColors {
  name: string;
  color_name: string;
  codes: string[]; // store numbers, such as "10603"
  owned: boolean;
}

export interface Plan {
  orders: string[];
  files: PlanFile[]; // every file that was sliced or added
  rows: PlanRow[];
  choices: PlanChoice[];
  missing_files: number;
  missing_spools: number; // in the cloud, but not returned by the last sync
  job: { running: boolean; current: string; done: number; total: number };
}

export interface OrderLine extends PlanKey, PlanColors {
  name: string;
  color_name: string;
  quantity: number;
  grams: number;
}
