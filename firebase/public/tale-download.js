// Tale audio shared by the web app (index.html) and the admin console.
//
// t_f8420342: the audio bucket is PRIVATE. Every play / download first asks
// the server for a short-lived signed URL (GET /api/talelight/audioUrl,
// members of the light and admins only); a plain storage URL never reaches
// the browser. taleAudioUrl() returns { url, expiresAt }.
//
// Downloads are a plain link navigation to that signed URL; the server signs
// it with response-content-disposition: attachment; filename=<tale name>.mp3,
// so the browser saves it under the tale's name even though a cross-origin
// link's `download` attribute is ignored. No fetch()->blob of the whole 40+ MB
// file.
//
// Before navigating we probe the URL (headers only, then abort) so a failure
// is reported with its real reason: an HTTP status, or a network-level
// failure (e.g. net::ERR_PROXY_CONNECTION_FAILED from a broken system proxy)
// as a network/proxy block. A probe that is merely slow (> PROBE_MS) does not
// block the download.
(function () {
  const PROBE_MS = 4000;

  async function probe(url) {
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort('timeout'), PROBE_MS);
    try {
      const res = await fetch(url, { signal: ctl.signal, cache: 'no-store' });
      return { res };
    } catch (err) {
      return { err, timedOut: ctl.signal.aborted };
    } finally {
      clearTimeout(timer);
      ctl.abort();   // headers are all we need; drop the body
    }
  }

  function httpReason(status) {
    if (status === 404) return 'the audio file is missing on the server (HTTP 404)';
    if (status === 403 || status === 401) return `access to the audio file was denied (HTTP ${status})`;
    return `the server answered HTTP ${status}`;
  }

  // Signed URL for one tale. getToken: async () => Firebase ID token.
  // Resolves { url, expiresAt } or rejects with an Error whose .reason is a
  // user-facing phrase (and .status the HTTP status, if any).
  async function taleAudioUrl(getToken, deviceId, trackId, { download = false } = {}) {
    const fail = (reason, status) => { const e = new Error(reason); e.reason = reason; e.status = status; return e; };
    if (navigator.onLine === false) throw fail('you are offline');
    const q = `deviceId=${encodeURIComponent(deviceId)}&trackId=${encodeURIComponent(trackId)}` + (download ? '&download=1' : '');
    let res;
    try {
      const token = await getToken();
      res = await fetch(`/api/talelight/audioUrl?${q}`, { headers: { Authorization: 'Bearer ' + token }, cache: 'no-store' });
    } catch (err) {
      console.warn('[audio] audioUrl request failed:', err);
      throw fail(`your network/proxy blocked the request (${location.host})`);
    }
    if (res.status === 403) throw fail('only members of this light can play its tales', 403);
    if (res.status === 404 || res.status === 410) throw fail('this tale’s audio is no longer on the server', res.status);
    if (!res.ok) throw fail(`the server answered HTTP ${res.status}`, res.status);
    const j = await res.json();
    if (!j || !j.url) throw fail('the server sent no audio link');
    return j;
  }

  // Returns { ok: true } or { ok: false, reason: string }.
  // url: a signed URL from taleAudioUrl(..., { download: true }).
  async function taleDownload(url, label) {
    if (!url) return { ok: false, reason: 'this tale has no audio file' };
    if (navigator.onLine === false) return { ok: false, reason: 'you are offline' };
    // A signed URL is used exactly as signed (an extra query parameter would
    // break the signature); it is unique per request, so no cache-busting.
    const href = url;

    const p = await probe(href);
    if (p.res && !p.res.ok) return { ok: false, reason: httpReason(p.res.status) };
    if (p.err && !p.timedOut) {
      // The link would take the same network path and fail too (and a failed
      // navigation would replace the app with a browser error page).
      console.warn('[download] probe failed:', p.err);
      return { ok: false, reason: `your network/proxy blocked the download (${new URL(url).host})` };
    }

    const a = document.createElement('a');
    a.href = href;
    a.download = '';   // honoured same-origin only; the signed URL's header names the file
    a.rel = 'noopener';
    document.body.appendChild(a);
    a.click();
    a.remove();
    return { ok: true };
  }

  // Signed URL -> download, with the reasons of both steps.
  async function taleDownloadTrack(getToken, deviceId, trackId, label) {
    let s;
    try { s = await taleAudioUrl(getToken, deviceId, trackId, { download: true }); }
    catch (e) { return { ok: false, reason: e.reason || e.message }; }
    return taleDownload(s.url, label);
  }

  // An <audio> that plays one tale from a signed URL. Created and started
  // inside the click handler (a silent clip first, so iOS Safari counts the
  // later play() as user-initiated), then pointed at the signed URL once it
  // arrives. If the URL expired while paused, the media error that follows
  // fetches a fresh one and resumes at the same position.
  const SILENT_WAV = 'data:audio/wav;base64,UklGRiQAAABXQVZFZm10IBAAAAABAAEAQB8AAEAfAAABAAgAZGF0YQAAAAA=';
  function taleAudioPlayer(getToken, deviceId, trackId) {
    const audio = new Audio();
    audio.preload = 'auto';
    audio.src = SILENT_WAV;
    audio.play().catch(() => {});
    let expiresAt = 0, refreshing = false, stopped = false;
    const load = async (resumeAt) => {
      const s = await taleAudioUrl(getToken, deviceId, trackId);
      if (stopped) return;
      expiresAt = s.expiresAt;
      audio.src = s.url;
      if (resumeAt) audio.currentTime = resumeAt;
      await audio.play();
    };
    // Registered first, so they can hide the silent clip's own events and an
    // expiry error from the page's 'ended' / 'error' handlers.
    const silent = () => !stopped && audio.src.startsWith('data:');
    audio.addEventListener('ended', (ev) => { if (silent()) ev.stopImmediatePropagation(); });
    audio.addEventListener('error', async (ev) => {
      if (silent()) { ev.stopImmediatePropagation(); return; }
      if (stopped || refreshing || !expiresAt || Date.now() < expiresAt - 30000) return;
      ev.stopImmediatePropagation();
      refreshing = true;
      try { await load(audio.currentTime || 0); } catch (e) { audio.dispatchEvent(new Event('error')); }
      finally { refreshing = false; }
    });
    return {
      audio,
      start: () => load(0),
      stop: () => { stopped = true; audio.pause(); audio.removeAttribute('src'); audio.load(); },
    };
  }

  window.taleAudioUrl = taleAudioUrl;
  window.taleDownload = taleDownload;
  window.taleDownloadTrack = taleDownloadTrack;
  window.taleAudioPlayer = taleAudioPlayer;
})();
