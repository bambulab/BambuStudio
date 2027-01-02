import { useState } from 'react';
import { useTranslation } from 'react-i18next';
import { SpoolColorChip } from './SpoolColorChip';
import { defaultGrams, parseOrder } from './parseOrder';
import { BUTTON, INPUT, PRIMARY_BUTTON, chipColors, choiceLabel, keyOf } from './plannerUi';
import type { OrderLine, PlanChoice } from './plannerTypes';

interface Props {
  initialLines: OrderLine[];
  choices: PlanChoice[];
  knownOrders: string[];
  onSubmit: (lines: OrderLine[], orderNumber: string) => Promise<boolean>;
  onClose: () => void;
}

export function OrderDialog({ initialLines, choices, knownOrders, onSubmit, onClose }: Props) {
  const { t } = useTranslation();
  const [lines, setLines] = useState(initialLines);
  const [orderNumber, setOrderNumber] = useState('');
  const [busy, setBusy] = useState(false);
  const [pasted, setPasted] = useState('');
  const [skipped, setSkipped] = useState<string[]>([]);
  const number = orderNumber.trim().replace(/^#/, '');
  const duplicate = number !== '' && knownOrders.includes(number);
  const total = lines.reduce((sum, l) => sum + l.quantity, 0);

  const patch = (index: number, change: Partial<OrderLine>) =>
    setLines((prev) => prev.map((l, i) => (i === index ? { ...l, ...change } : l)));

  const addLine = (key: string) => {
    const choice = choices.find((c) => keyOf(c) === key);
    if (!choice) return;
    setLines((prev) => [...prev, {
      filament_id: choice.filament_id, color: choice.color, name: choice.name, color_name: choice.color_name,
      quantity: 1, grams: defaultGrams(choice.filament_id), colors: choice.colors, color_type: choice.color_type,
    }]);
  };

  // A recognized order replaces the list: it is what was really bought.
  const paste = (text: string) => {
    setPasted(text);
    const order = parseOrder(text, choices);
    setSkipped(order.skipped);
    if (order.lines.length > 0) setLines(order.lines);
  };

  const submit = async () => {
    setBusy(true);
    const ok = await onSubmit(lines, number);
    setBusy(false);
    if (ok) onClose();
  };

  return (
    <div className="fixed inset-0 bg-black/50 flex items-center justify-center z-[1000]" data-testid="order-dialog">
      <div className="w-[600px] max-h-[80vh] flex flex-col bg-fm-sidebar rounded-xl p-6 gap-4" role="dialog" aria-modal="true">
        <div>
          <h3 className="m-0 text-sm font-medium text-fm-text-strong">{t('Add ordered spools')}</h3>
          <p className="m-0 mt-1 text-fm-text-secondary">{t('They count as stock right away. Link each one to its RFID when you load it into the AMS.')}</p>
        </div>
        <textarea className={`${INPUT} min-h-16 py-1 w-full resize-none shrink-0`} value={pasted} placeholder={t('Paste the text of the order email here')}
          aria-label={t('Paste the text of the order email here')} onChange={(e) => paste(e.target.value)} />
        {skipped.length > 0 && (
          <div className="text-fm-text-secondary" data-testid="order-skipped">{t('Not added, no known filament:')} {skipped.join('; ')}</div>
        )}
        <div className="overflow-y-auto flex flex-col gap-2 min-h-0">
          {lines.map((line, i) => (
            <div key={i} className="flex items-center gap-2">
              <SpoolColorChip {...chipColors(line)} size={18} />
              <span className="flex-1 truncate">{choiceLabel(line)}</span>
              <input className={`${INPUT} w-16`} type="number" min={0} max={99} value={line.quantity} aria-label={t('Quantity')}
                onChange={(e) => patch(i, { quantity: Math.min(99, Math.max(0, Math.floor(Number(e.target.value) || 0))) })} />
              <span>×</span>
              <input className={`${INPUT} w-20`} type="number" min={1} value={line.grams} aria-label={t('Weight')}
                onChange={(e) => patch(i, { grams: Math.max(0, Number(e.target.value) || 0) })} />
              <span>g</span>
              <button type="button" className={BUTTON} aria-label={t('Delete')} onClick={() => setLines((prev) => prev.filter((_, j) => j !== i))}>×</button>
            </div>
          ))}
        </div>
        <select className={`${INPUT} w-full`} value="" aria-label={t('Add another filament')} onChange={(e) => addLine(e.target.value)}>
          <option value="">{t('Add another filament')}</option>
          {choices.map((c) => <option key={keyOf(c)} value={keyOf(c)}>{choiceLabel(c)}</option>)}
        </select>
        <div className="flex items-center gap-2">
          <input className={`${INPUT} w-48`} value={orderNumber} placeholder={t('Order number (optional)')} aria-label={t('Order number (optional)')}
            onChange={(e) => setOrderNumber(e.target.value)} />
          {duplicate && <span className="text-fm-danger">{t('This order was already added.')}</span>}
        </div>
        <div className="flex justify-end gap-2">
          <button type="button" className={BUTTON} onClick={onClose}>{t('Cancel')}</button>
          <button type="button" className={PRIMARY_BUTTON} disabled={busy || duplicate || total === 0 || lines.some((l) => l.quantity > 0 && l.grams <= 0)} onClick={submit}>
            {t('Add spools ({{n}})', { n: total })}
          </button>
        </div>
      </div>
    </div>
  );
}
