export class ApiError extends Error {
  constructor(code, status = 0, requestRejected = false) {
    super(code);
    this.status = status;
    this.requestRejected = requestRejected;
  }
}

export async function api(path, method = 'GET', body) {
  let response;
  try {
    response = await fetch('/api/v1' + path, {
      method,
      headers: body === undefined ? {} : { 'Content-Type': 'application/json' },
      body: body === undefined ? undefined : JSON.stringify(body),
      signal: AbortSignal.timeout(5000),
    });
  } catch {
    throw new ApiError('connection_lost');
  }
  const json = await response.json().catch(() => null);
  if (!response.ok || json === null) {
    throw new ApiError(json?.error?.code ?? 'invalid_response', json === null ? 0 : response.status,
      json?.error?.requestRejected === true);
  }
  return json;
}
