const OVERLAY_SELECTOR = [
  '.sf-dialog-backdrop',
  '.sf-ontology-wiki-layer',
  '.sf-side-pane-backdrop',
  '.sf-json-editor-overlay',
  '.sf-artifact-viewer-backdrop',
  '.sf-suspect-modal-backdrop',
  '.sf-suspects-explorer-modal-backdrop',
  '.sf-quantification-detail-backdrop',
  '.sf-project-folder-picker-backdrop',
  '.sf-project-folder-wizard-backdrop',
].join(',');

export function installOverlayStack(): () => void {
  let order = 0;
  const opened = new Map<HTMLElement, number>();
  const promote = (element: HTMLElement) => {
    order += 1;
    opened.set(element, order);
    element.style.zIndex = String(1000 + order);
  };
  const register = (root: ParentNode) => {
    root.querySelectorAll<HTMLElement>(OVERLAY_SELECTOR).forEach((element) => {
      if (!opened.has(element)) promote(element);
    });
  };
  register(document);

  const observer = new MutationObserver((records) => {
    for (const record of records) {
      record.addedNodes.forEach((node) => {
        if (!(node instanceof HTMLElement)) return;
        if (node.matches(OVERLAY_SELECTOR)) promote(node);
        register(node);
      });
      record.removedNodes.forEach((node) => {
        if (!(node instanceof HTMLElement)) return;
        if (opened.has(node)) opened.delete(node);
        node.querySelectorAll<HTMLElement>(OVERLAY_SELECTOR).forEach((element) => opened.delete(element));
      });
    }
  });
  observer.observe(document.body, { childList: true, subtree: true });

  const promoteFromInteraction = (event: Event) => {
    const target = event.target;
    if (!(target instanceof Element)) return;
    const overlay = target.closest<HTMLElement>(OVERLAY_SELECTOR);
    if (overlay && opened.has(overlay)) promote(overlay);
  };
  const closeTopOverlay = (event: KeyboardEvent) => {
    if (event.key !== 'Escape') return;
    const top = [...opened.entries()]
      .filter(([element]) => element.isConnected)
      .sort((left, right) => right[1] - left[1])[0]?.[0];
    if (!top) return;
    const closeButton = top.querySelector<HTMLButtonElement>(
      'button[aria-label^="Close"], button[aria-label="Close"], .sf-close-button',
    );
    if (!closeButton) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    closeButton.click();
  };

  document.addEventListener('pointerdown', promoteFromInteraction, true);
  document.addEventListener('keydown', closeTopOverlay, true);
  return () => {
    observer.disconnect();
    document.removeEventListener('pointerdown', promoteFromInteraction, true);
    document.removeEventListener('keydown', closeTopOverlay, true);
    opened.forEach((_, element) => { element.style.zIndex = ''; });
    opened.clear();
  };
}
