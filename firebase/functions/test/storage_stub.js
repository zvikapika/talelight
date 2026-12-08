'use strict';
// In-memory Cloud Storage stand-in for the endpoint tests.
// storage().bucket(name) -> bucket with file(path).{exists, delete, copy,
// getSignedUrl, setMetadata, save} and getFiles({prefix}). getSignedUrl
// returns a recognisable fake V4 URL carrying the options it was asked for.
const DEFAULT_BUCKET = 'demo-project-talelight-audio';

function makeStorage() {
  const objects = new Map();   // "<bucket>/<path>" -> { size, metadata }
  const calls = { signed: [], deleted: [], copied: [], metadata: [] };
  let failSigning = false;
  const k = (b, p) => `${b}/${p}`;
  function bucket(name = DEFAULT_BUCKET) {
    const file = (p) => ({
      name: p,
      bucket: { name },
      exists: async () => [objects.has(k(name, p))],
      delete: async () => {
        if (!objects.has(k(name, p))) { const e = new Error('No such object'); e.code = 404; throw e; }
        objects.delete(k(name, p)); calls.deleted.push(k(name, p));
      },
      copy: async (dst) => {
        objects.set(k(dst.bucket.name, dst.name), { ...objects.get(k(name, p)) });
        calls.copied.push([k(name, p), k(dst.bucket.name, dst.name)]);
      },
      save: async (buf, opts) => { objects.set(k(name, p), { size: buf.length, metadata: (opts && opts.metadata) || {} }); },
      setMetadata: async (m) => { calls.metadata.push(k(name, p)); const o = objects.get(k(name, p)); if (o) Object.assign(o.metadata, m); },
      getSignedUrl: async (o) => {
        if (failSigning) throw new Error('signBlob denied');
        calls.signed.push({ bucket: name, path: p, ...o });
        const q = `X-Goog-Algorithm=GOOG4-RSA-SHA256&X-Goog-Expires=${Math.round((o.expires - Date.now()) / 1000)}` +
          (o.responseDisposition ? `&response-content-disposition=${encodeURIComponent(o.responseDisposition)}` : '') +
          '&X-Goog-Signature=' + 'ab'.repeat(256);
        return [`https://storage.googleapis.com/${name}/${p}?${q}`];
      },
    });
    return {
      name,
      file,
      getFiles: async ({ prefix } = {}) => [[...objects.keys()]
        .filter((key) => key.startsWith(`${name}/${prefix || ''}`))
        .map((key) => file(key.slice(name.length + 1)))],
    };
  }
  return {
    storage: () => ({ bucket }),
    objects, calls,
    put: (b, p, size = 1) => objects.set(k(b, p), { size, metadata: {} }),
    has: (b, p) => objects.has(k(b, p)),
    setFailSigning: (v) => { failSigning = v; },
    reset: () => { objects.clear(); calls.signed.length = 0; calls.deleted.length = 0; calls.copied.length = 0; calls.metadata.length = 0; failSigning = false; },
  };
}

module.exports = { makeStorage };
