export const initialAirSearch = { revision: 0, query: '', language: null, status: 'idle', cities: [] };

export function airSearchReducer(state, action) {
  if (action.type === 'edit' || action.type === 'search' || action.type === 'clear') {
    return {
      revision: action.revision,
      query: action.type === 'clear' ? '' : action.query,
      language: action.language ?? null,
      status: action.type === 'search' ? 'loading' : 'idle',
      cities: [],
    };
  }
  if (action.type !== 'done' || state.revision !== action.revision || state.status !== 'loading') return state;
  const status = action.result?.status;
  if (status === 'ok' && Array.isArray(action.result.cities) && action.result.cities.length) {
    return { ...state, status, cities: action.result.cities };
  }
  return { ...state, status: ['empty', 'invalid', 'timeout'].includes(status) ? status : 'error' };
}

export function airCityLabel(city, separator) {
  return [city.name, city.admin, city.country].filter(Boolean).join(separator);
}

export function airCityChoices(cities, separator) {
  const labels = cities.map(city => airCityLabel(city, separator));
  return cities.map((city, index) => ({
    city,
    label: labels[index],
    // Some localities share even their administrative labels. Coordinates are
    // used only for those rows, whose ids still stay distinct.
    detail: labels.some((label, other) => other !== index && label === labels[index])
      ? [city.lat, city.lon].join(', ') + ' · #' + city.id : '',
  }));
}
