// Adopt new data-derived defaults only for controls that still use their old defaults.
export function refreshNumericFilterDefaults<T extends { min: string; max: string }>(
  current: Record<string, T>, previousDefaults: Record<string, T>, nextDefaults: Record<string, T>,
): Record<string, T> {
  const updated = { ...current };
  for (const [key, next] of Object.entries(nextDefaults)) {
    const value = current[key];
    const previous = previousDefaults[key];
    if (!value) updated[key] = next;
    else if (previous) updated[key] = { ...value,
      min: value.min === previous.min ? next.min : value.min,
      max: value.max === previous.max ? next.max : value.max };
  }
  return updated;
}
