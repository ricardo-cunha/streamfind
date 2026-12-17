import { useEffect, useMemo, useRef } from 'react';
import { useVirtualizer } from '@tanstack/react-virtual';
import type { ResultDataResponse } from '../../../framework/backend/streamfindApiClient';
import { LoadingLogo } from '../../../framework/ui/LoadingLogo';

function displayCellValue(value: unknown): string {
  if (value == null) return 'NULL';
  if (typeof value === 'string') return value;
  try {
    return JSON.stringify(value) ?? String(value);
  } catch {
    return String(value);
  }
}

function measureTextWidth(value: string, context: CanvasRenderingContext2D | null): number {
  return context ? context.measureText(value).width : value.length * 8;
}

export function VirtualArtifactTable({
  columns,
  pages,
  pageOffset,
  loading,
}: {
  columns: ResultDataResponse['columns'];
  pages: Record<number, ResultDataResponse>;
  pageOffset: number;
  loading: boolean;
}) {
  const page = pages[pageOffset];
  const rows = page?.rows ?? [];
  const scrollRef = useRef<HTMLDivElement | null>(null);
  const rowHeight = 34;
  const headerHeight = 48;
  const columnWidths = useMemo(
    () => {
      const canvas = typeof document === 'undefined' ? null : document.createElement('canvas');
      const context = canvas?.getContext('2d') ?? null;
      if (context && typeof document !== 'undefined') {
        const font = getComputedStyle(document.body).font;
        if (font) context.font = font;
      }
      const widthCache = new Map<string, number>();
      const measuredWidth = (value: string) => {
        const cached = widthCache.get(value);
        if (cached !== undefined) return cached;
        const width = measureTextWidth(value, context);
        widthCache.set(value, width);
        return width;
      };
      const rows = pages[pageOffset]?.rows ?? [];
      return columns.map((column) => {
        let contentWidth = Math.max(measuredWidth(column.name), measuredWidth(column.type)) + 18;
        for (const row of rows) {
          contentWidth = Math.max(contentWidth, measuredWidth(displayCellValue(row[column.name])) + 18);
        }
        // Keep the full cell value in the column. The table's horizontal
        // scroll area provides room for long names instead of ellipsizing them.
        return Math.ceil(contentWidth + 2);
      });
    },
    [columns, pageOffset, pages],
  );
  // Only the active server-side page is kept in the vertical DOM window.
  // eslint-disable-next-line react-hooks/incompatible-library
  const rowVirtualizer = useVirtualizer({
    count: rows.length,
    getScrollElement: () => scrollRef.current,
    estimateSize: () => rowHeight,
    overscan: 8,
  });
  const columnVirtualizer = useVirtualizer({
    count: columns.length,
    getScrollElement: () => scrollRef.current,
    estimateSize: (index) => columnWidths[index] ?? 160,
    horizontal: true,
    overscan: 2,
  });
  useEffect(() => {
    columnWidths.forEach((width, index) => columnVirtualizer.resizeItem(index, width));
  }, [columnVirtualizer, columnWidths]);
  const virtualColumns = columnVirtualizer.getVirtualItems();
  const virtualRows = rowVirtualizer.getVirtualItems();
  const totalWidth = columnVirtualizer.getTotalSize();

  useEffect(() => {
    const scrollElement = scrollRef.current;
    if (!scrollElement || typeof scrollElement.scrollTo !== 'function') return;
    scrollElement.scrollTo({ top: 0, left: scrollElement.scrollLeft, behavior: 'auto' });
  }, [pageOffset]);

  return (
    <div
      ref={scrollRef}
      className="sf-artifact-virtual-scroll"
      role="table"
      aria-label="Result table"
      aria-rowcount={page?.total_rows ?? undefined}
      tabIndex={0}
    >
      {loading ? (
        <div className="sf-artifact-viewer-loading">
          <LoadingLogo label="Loading table rows…" />
        </div>
      ) : null}
      <div className="sf-artifact-virtual-header" style={{ width: totalWidth, height: headerHeight }}>
        {virtualColumns.map((virtualColumn) => {
          const column = columns[virtualColumn.index];
          return (
            <div
              className="sf-artifact-virtual-cell sf-artifact-virtual-header-cell"
              key={column.name}
              role="columnheader"
              style={{ left: virtualColumn.start, top: 0, width: virtualColumn.size, height: headerHeight }}
            >
              {column.name}
              <small>{column.type}</small>
            </div>
          );
        })}
      </div>
      <div className="sf-artifact-virtual-canvas" style={{ width: totalWidth, height: rowVirtualizer.getTotalSize() }}>
        {virtualRows.map((virtualRow) => {
          const row = rows[virtualRow.index];
          return virtualColumns.map((virtualColumn) => {
            const column = columns[virtualColumn.index];
            const value = row?.[column.name];
            const cellValue = !row ? 'Loading…' : displayCellValue(value);
            return (
              <div
                className="sf-artifact-virtual-cell sf-artifact-virtual-body-cell"
                key={`${virtualRow.index}-${column.name}`}
                role="cell"
                style={{
                  left: virtualColumn.start,
                  top: virtualRow.start,
                  width: virtualColumn.size,
                  height: virtualRow.size,
                }}
              >
                <span title={cellValue}>{cellValue}</span>
              </div>
            );
          });
        })}
      </div>
      {!loading && rows.length === 0 ? <div className="sf-artifact-viewer-empty">No matching rows.</div> : null}
    </div>
  );
}
