import { useState } from 'react';
import { useTranslation } from 'react-i18next';
import { SpoolColorChip } from './SpoolColorChip';
import { BUTTON, INPUT, TD, chipColors, choiceLabel, grams, keyOf } from './plannerUi';
import type { Plan, PlanChoice, PlanFile } from './plannerTypes';

interface Props {
  plan: Plan;
  run: (action: string, payload?: Record<string, unknown>) => Promise<void>;
}

const needsSlicing = (f: PlanFile) => f.status === 'needs_slicing' || f.status === 'incomplete' || f.status === 'failed';

// Every file that was sliced, by folder. Files are added to the plan from here.
export function PlanLibrary({ plan, run }: Props) {
  const { t } = useTranslation();
  const [search, setSearch] = useState('');
  const [collapsed, setCollapsed] = useState<ReadonlySet<string>>(new Set());

  const choices = new Map(plan.choices.map((c) => [keyOf(c), c]));
  const words = search.toLowerCase().split(/\s+/).filter(Boolean);
  const shown = plan.files.filter((f) => words.every((w) => f.path.toLowerCase().includes(w)));
  const unsliced = shown.filter(needsSlicing).map((f) => f.path);
  const folders = new Map<string, PlanFile[]>();
  for (const file of shown) folders.set(file.folder, [...(folders.get(file.folder) ?? []), file]);

  const toggle = (folder: string) => setCollapsed((old) => {
    const next = new Set(old);
    if (!next.delete(folder)) next.add(folder);
    return next;
  });

  return (
    <div className="flex-1 min-w-0 flex flex-col gap-2" data-testid="plan-library">
      <div className="flex items-center gap-2 shrink-0">
        <input className={`${INPUT} flex-1 min-w-0`} type="search" value={search} placeholder={t('Search sliced files')} aria-label={t('Search sliced files')}
          onChange={(e) => setSearch(e.target.value)} />
        <button type="button" className={BUTTON} title={t('Adds the 3mf files of a folder, so that they can be sliced from here.')}
          onClick={() => void run('add_folder')}>{t('Add folder')}</button>
        {!plan.job.running && unsliced.length > 0 && (
          <button type="button" className={BUTTON} onClick={() => void run('slice', { paths: unsliced })}>
            {t('Slice missing files ({{n}})', { n: unsliced.length })}
          </button>
        )}
      </div>
      <div className="flex-1 min-h-0 overflow-auto rounded-lg bg-fm-inner">
        {shown.length === 0 && (
          <div className="p-6 text-center text-fm-text-detail">
            {plan.files.length === 0 ? t('Files appear here once you slice them.') : t('No files match the search.')}
          </div>
        )}
        {[...folders].map(([folder, files]) => {
          const open = !collapsed.has(folder);
          return (
            <div key={folder}>
              <button type="button" aria-expanded={open} title={folder} onClick={() => toggle(folder)}
                className="w-full sticky top-0 flex items-center gap-2 px-2 py-1 border-none bg-fm-inner2 text-fm-text-strong text-xs text-left cursor-pointer">
                <span>{open ? '▾' : '▸'}</span>
                <span className="shrink-0">{folder.split(/[\\/]/).filter(Boolean).pop() ?? folder}</span>
                <span className="truncate text-fm-text-detail">{folder}</span>
                <span className="ml-auto text-fm-text-detail">{files.length}</span>
              </button>
              {open && (
                <table className="w-full border-collapse">
                  <tbody>
                    {files.map((file) => <LibraryRow key={file.path} file={file} choices={choices} busy={plan.job.running} run={run} />)}
                  </tbody>
                </table>
              )}
            </div>
          );
        })}
      </div>
    </div>
  );
}

function LibraryRow({ file, choices, busy, run }: { file: PlanFile; choices: Map<string, PlanChoice>; busy: boolean; run: Props['run'] }) {
  const { t } = useTranslation();
  return (
    <tr data-testid="library-row">
      <td className={TD} title={file.path}>
        <FileName file={file} />
        <div className="flex flex-wrap gap-x-2 text-fm-text-secondary">
          {file.usage.map((u) => {
            // Supports are listed without a color.
            const official = choices.get(keyOf(u)) ?? choices.get(keyOf({ ...u, color: '' }));
            return (
              <span key={keyOf(u)} className="inline-flex items-center gap-1" title={official ? choiceLabel(official) : `${u.type} ${u.color}`}>
                <SpoolColorChip {...chipColors({ ...official, ...u })} size={12} />{grams(u.grams)}
              </span>
            );
          })}
        </div>
      </td>
      <td className={`${TD} text-right whitespace-nowrap`}>{file.usage.length > 0 && <FileGrams file={file} />}</td>
      <td className={`${TD} text-right whitespace-nowrap`}>
        <span className="inline-flex items-center gap-1">
          {needsSlicing(file) && (
            <button type="button" className={BUTTON} disabled={busy} aria-label={`${t('Slice')} ${file.name}`}
              onClick={() => void run('slice', { paths: [file.path] })}>{t('Slice')}</button>
          )}
          {file.copies > 0
            ? <span className="px-2 text-fm-text-detail">{t('In plan')}</span>
            : <button type="button" className={BUTTON} aria-label={`${t('Add to plan')} ${file.name}`}
                onClick={() => void run('set_copies', { path: file.path, copies: 1 })}>{t('Add to plan')}</button>}
          <button type="button" className="bg-transparent border-none cursor-pointer text-fm-text-secondary" title={t('Remove from this list. The file is kept.')}
            aria-label={`${t('Remove from list')} ${file.name}`} onClick={() => void run('remove_file', { path: file.path })}>×</button>
        </span>
      </td>
    </tr>
  );
}

export function FileGrams({ file }: { file: PlanFile }) {
  return <>{grams(file.usage.reduce((sum, u) => sum + u.grams, 0))}</>;
}

// The name, with what keeps the file from being planned or printed as it is.
export function FileName({ file }: { file: PlanFile }) {
  const { t } = useTranslation();
  const status = {
    ready: '',
    reading: t('Reading'),
    needs_slicing: t('Needs slicing'),
    incomplete: t('Some plates are not sliced'),
    failed: `${t('Failed')}: ${file.error}`,
    missing_file: t('File not found'),
  }[file.status];
  const warning = file.warning && `${t('The grams are counted, but check this before you print:')}\n${file.warning.trim()}`;
  return (
    <>
      <div className="break-words">
        {file.name}
        {warning && <span role="img" className="ml-1 text-fm-warning cursor-help" title={warning} aria-label={warning}>⚠&#xFE0E;</span>}
      </div>
      {status && <div className={file.status === 'failed' ? 'text-fm-danger' : 'text-fm-text-detail'}>{status}</div>}
    </>
  );
}
