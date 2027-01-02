import { useCallback, useEffect, useState } from 'react';
import { useTranslation } from 'react-i18next';
import useStore from '../../store/AppStore';
import { OrderDialog } from './OrderDialog';
import { SpoolColorChip } from './SpoolColorChip';
import { buildOrderedSpools } from './orderSpools';
import { FileGrams, FileName, PlanLibrary } from './PlanLibrary';
import { BUTTON, PRIMARY_BUTTON, INPUT, TD, TH, chipColors, choiceLabel, grams, keyOf } from './plannerUi';
import type { BridgeResponseBody, Spool } from './types';
import type { OrderLine, Plan, PlanFile, PlanKey, PlanSource } from './plannerTypes';

interface Props {
  request: (action: string, payload?: Record<string, unknown>) => Promise<Record<string, unknown> | null>;
  onCreateSpools: (creates: Partial<Spool>[], updates: Partial<Spool>[]) => Promise<boolean>;
}

export function PlannerView({ request, onCreateSpools }: Props) {
  const { t } = useTranslation();
  const spools = useStore((s) => s.filament.spools);
  const vendors = useStore((s) => s.filament.presets.vendors);
  const [plan, setPlan] = useState<Plan | null>(null);
  const [orderLines, setOrderLines] = useState<OrderLine[] | null>(null);

  const run = useCallback(async (action: string, payload?: Record<string, unknown>) => {
    const res = await request(action, payload);
    if (res && 'files' in res) setPlan(res as unknown as Plan);
  }, [request]);

  // Stock changes with every sync, so the plan is computed again with the spool list.
  useEffect(() => { void run('list'); }, [run, spools]);

  useEffect(() => {
    const handler = (e: Event) => {
      const { head, body } = ((e as CustomEvent).detail ?? {}) as { head?: { type?: string }; body?: BridgeResponseBody };
      if (head?.type === 'report' && body?.module === 'filament' && body.submod === 'planner') setPlan(body.payload as unknown as Plan);
    };
    document.addEventListener('cpp:device', handler);
    return () => document.removeEventListener('cpp:device', handler);
  }, []);

  if (!plan) return <div className="py-20 text-center text-fm-text-detail">{t('Loading...')}</div>;

  const reading = plan.files.filter((f) => f.status === 'reading').length;
  const planned = plan.files.filter((f) => f.copies > 0);
  const shortages = plan.rows.filter((r) => r.spools_to_order > 0);

  const replace = async (sources: PlanSource[], { filament_id, color }: PlanKey) => {
    for (const from of sources) await run('set_override', { from: { filament_id: from.filament_id, color: from.color }, to: { filament_id, color } });
  };

  // A support has a code per color: any of them leads to its page.
  const codes = new Map(plan.choices.map((c) => [keyOf(c), c.codes?.[0]]));
  const neededCodes = shortages.flatMap((r) => codes.get(keyOf(r)) ?? []);

  const submitOrder = async (lines: OrderLine[], orderNumber: string) => {
    const now = new Date();
    const date = [now.getFullYear(), now.getMonth() + 1, now.getDate()].map((n) => String(n).padStart(2, '0')).join('-');
    const ok = await onCreateSpools(buildOrderedSpools(lines, vendors, date, orderNumber), []);
    // Remembered only once the spools are queued, so that a failed attempt can be repeated.
    if (ok && orderNumber) await request('add_order', { number: orderNumber });
    return ok;
  };

  return (
    <div className="flex-1 min-h-0 flex flex-col gap-3" data-testid="planner">
      <div className="flex items-center gap-2 flex-wrap shrink-0">
        <span className="flex-1" />
        {reading > 0 && <span className="text-fm-text-secondary">{t('Reading files ({{n}})', { n: reading })}</span>}
        {plan.job.running && (
          <>
            <span className="text-fm-text-secondary truncate max-w-[320px]">
              {t('Slicing {{n}} of {{total}}', { n: Math.min(plan.job.done + 1, plan.job.total), total: plan.job.total })} {plan.job.current}
            </span>
            <button type="button" className={BUTTON} onClick={() => void run('cancel')}>{t('Cancel')}</button>
          </>
        )}
        <button type="button" className={BUTTON} onClick={() => setOrderLines([])}>{t('Add ordered spools')}</button>
      </div>

      <div className="flex-1 min-h-0 flex gap-3">
        <PlanLibrary plan={plan} run={run} />

        <div className="flex-[1.3] min-w-0 flex flex-col gap-2">
          {planned.length === 0 ? (
            <div className="py-20 text-center text-fm-text-detail">{t('Add files from the list to see how much filament they need.')}</div>
          ) : (
            <>
              <div data-testid="planner-verdict" className="flex items-center gap-3 shrink-0 rounded-lg bg-fm-inner px-4 py-2">
                <div className="flex-1">
                  <div className={`text-sm font-medium ${shortages.length > 0 ? 'text-fm-danger' : 'text-fm-text-strong'}`}>
                    {shortages.length > 0
                      ? t('Spools to order: {{n}}', { n: shortages.reduce((sum, r) => sum + r.spools_to_order, 0) })
                      : plan.missing_files > 0 ? t('Not known yet') : t('You have enough filament')}
                  </div>
                  <div className="text-fm-text-secondary">
                    {t('For the copies entered below, plus 5% spare.')}
                    {plan.missing_files > 0 && ` ${t('Incomplete: files without usage: {{n}}.', { n: plan.missing_files })}`}
                  </div>
                  {plan.missing_spools > 0 && (
                    <div className="text-fm-danger">{t('Stock is incomplete: the cloud did not return {{n}} spools.', { n: plan.missing_spools })}</div>
                  )}
                </div>
                {neededCodes.length > 0 && (
                  <button type="button" className={BUTTON} title={t('Opens a page for each filament to order. Set the quantities there.')}
                    onClick={() => void run('open_store', { codes: neededCodes })}>{t('Open all needed in store')}</button>
                )}
                {shortages.length > 0 && (
                  <button type="button" className={PRIMARY_BUTTON} onClick={() => setOrderLines(shortages.map((r) => ({
                    filament_id: r.filament_id, color: r.color, name: r.name, color_name: r.color_name,
                    quantity: r.spools_to_order, grams: r.spool_grams, colors: r.colors, color_type: r.color_type,
                  })))}>{t('I ordered these')}</button>
                )}
              </div>

              <div className="flex-1 min-h-0 overflow-auto rounded-lg bg-fm-inner">
                <table className="w-full border-collapse">
                  <thead><tr>
                    <th className={TH}>{t('File')}</th><th className={TH}>{t('One copy')}</th><th className={TH}>{t('Copies')}</th><th className={TH} />
                  </tr></thead>
                  <tbody>
                    {planned.map((file) => (
                      <FileRow key={file.path} file={file} onCopies={(copies) => void run('set_copies', { path: file.path, copies })} />
                    ))}
                  </tbody>
                </table>
              </div>

              <div className="flex-[1.5] min-h-0 overflow-auto rounded-lg bg-fm-inner">
                <table className="w-full border-collapse">
                  <thead><tr>
                    <th className={TH}>{t('Filament')}</th><th className={TH}>{t('Needed')}</th><th className={TH}>{t('Opened')}</th>
                    <th className={TH}>{t('Unopened / no RFID')}</th><th className={TH}>{t('Short by')}</th><th className={TH}>{t('Order')}</th><th className={TH} />
                  </tr></thead>
                  <tbody>
                    {plan.rows.map((row) => (
                      <tr key={keyOf(row)} data-testid="planner-row">
                        <td className={TD}>
                          <div className="flex items-center gap-2">
                            <SpoolColorChip {...chipColors(row)} size={18} />{choiceLabel(row)}
                          </div>
                          {row.sources.map((source) => (
                            <div key={keyOf(source)}>
                              <SourceMatch source={source} target={row} choices={plan.choices} onChange={(to) => void replace([source], to)} />
                              <SourceFiles source={source} files={planned} />
                            </div>
                          ))}
                          {row.similar && (
                            <div className="flex items-center gap-2 mt-1 text-fm-text-secondary">
                              {t('You own a similar one: {{name}}, {{grams}} g', { name: choiceLabel(row.similar), grams: Math.round(row.similar.grams) })}
                              <button type="button" className={BUTTON} onClick={() => void replace(row.sources, row.similar!)}>{t('Use it')}</button>
                            </div>
                          )}
                        </td>
                        <td className={TD}>{grams(row.needed)}</td>
                        <td className={TD}>{grams(row.opened)}</td>
                        <td className={TD}>{grams(row.unopened)}</td>
                        <td className={`${TD} ${row.short_by > 0 ? 'text-fm-danger' : ''}`}>{row.short_by > 0 ? grams(row.short_by) : '–'}</td>
                        <td className={TD}>{row.spools_to_order || '–'}</td>
                        <td className={TD}>
                          {codes.get(keyOf(row)) && (
                            <button type="button" className={BUTTON} aria-label={`${t('Open in store')} ${choiceLabel(row)}`}
                              onClick={() => void run('open_store', { codes: [codes.get(keyOf(row))] })}>{t('Store')}</button>
                          )}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            </>
          )}
        </div>
      </div>

      {orderLines && (
        <OrderDialog initialLines={orderLines} choices={plan.choices} knownOrders={plan.orders} onSubmit={submitOrder}
          onClose={() => { setOrderLines(null); void run('list'); }} />
      )}
    </div>
  );
}

function FileRow({ file, onCopies }: { file: PlanFile; onCopies: (copies: number) => void }) {
  const { t } = useTranslation();
  const [text, setText] = useState(String(file.copies || ''));
  useEffect(() => { setText(String(file.copies || '')); }, [file.copies]);

  const commit = () => {
    const copies = Math.min(999, Math.max(0, Math.floor(Number(text) || 0)));
    setText(String(copies || ''));
    if (copies !== file.copies) onCopies(copies);
  };
  return (
    <tr data-testid="planned-file">
      <td className={TD} title={file.path}>
        <FileName file={file} />
      </td>
      <td className={TD}>{file.usage.length > 0 && <FileGrams file={file} />}</td>
      <td className={TD}>
        <input className={`${INPUT} w-14`} type="number" min={0} max={999} value={text} aria-label={`${t('Copies')} ${file.name}`}
          onChange={(e) => setText(e.target.value)} onBlur={commit}
          onKeyDown={(e) => { if (e.key === 'Enter') e.currentTarget.blur(); }} />
      </td>
      <td className={TD}>
        <button type="button" className="bg-transparent border-none cursor-pointer text-fm-text-secondary" aria-label={`${t('Remove from plan')} ${file.name}`}
          onClick={() => onCopies(0)}>×</button>
      </td>
    </tr>
  );
}

// The planned files that use a project color, the biggest use first.
function SourceFiles({ source, files }: { source: PlanSource; files: PlanFile[] }) {
  const { t } = useTranslation();
  const [all, setAll] = useState(false);
  const uses = files.flatMap((file) => {
    if (file.status === 'incomplete') return []; // not in the totals either
    // Supports are planned without a color.
    const one = file.usage.filter((u) => u.filament_id === source.filament_id && (!source.color || u.color === source.color))
      .reduce((sum, u) => sum + u.grams, 0);
    return one > 0 ? [{ file, one, total: one * file.copies }] : [];
  }).sort((a, b) => b.total - a.total);
  const SHOWN = 3;

  return (
    <ul className="list-none m-0 mt-1 p-0 pl-4 text-fm-text-secondary" aria-label={t('Used by')}>
      {(all ? uses : uses.slice(0, SHOWN)).map(({ file, one, total }) => (
        <li key={file.path} title={`${file.path}\n${t('One copy')}: ${grams(one)}`}>
          {file.name.replace(/\.3mf$/i, '')}{file.copies > 1 && ` × ${file.copies}`} · {grams(total)}
        </li>
      ))}
      {uses.length > SHOWN && (
        <li>
          <button type="button" className="bg-transparent border-none p-0 text-xs text-fm-brand cursor-pointer" aria-expanded={all} onClick={() => setAll(!all)}>
            {all ? t('Show fewer') : t('Show all {{n}} files', { n: uses.length })}
          </button>
        </li>
      )}
    </ul>
  );
}

function SourceMatch({ source, target, choices, onChange }: {
  source: PlanSource;
  target: PlanKey;
  choices: Plan['choices'];
  onChange: (to: PlanKey) => void;
}) {
  const { t } = useTranslation();
  const owned = choices.filter((c) => c.owned);
  const others = choices.filter((c) => !c.owned);
  const option = (c: Plan['choices'][number]) => <option key={keyOf(c)} value={keyOf(c)}>{choiceLabel(c)}</option>;

  return (
    <div className="flex items-center gap-1 mt-1 text-fm-text-secondary">
      <SpoolColorChip colorCode={source.color || '#FFFFFF'} size={12} />
      <span title={`${source.filament_id} ${source.color}`}>{source.type} {source.color !== target.color && source.color} {grams(source.grams)}</span>
      <select className={`${INPUT} h-[22px] max-w-[150px]`} aria-label={t('Use filament')} value={source.overridden ? keyOf(target) : ''}
        onChange={(e) => {
          const choice = choices.find((c) => keyOf(c) === e.target.value);
          onChange(choice ?? { filament_id: '', color: '' });
        }}>
        <option value="">{t('Official color')}</option>
        <optgroup label={t('In stock')}>{owned.map(option)}</optgroup>
        <optgroup label={t('Other Bambu colors')}>{others.map(option)}</optgroup>
      </select>
      {source.poor_match && <span className="text-fm-danger">{t('No close Bambu color')}</span>}
    </div>
  );
}
