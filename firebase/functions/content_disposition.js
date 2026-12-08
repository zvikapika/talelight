// Content-Disposition for a tale's mp3 object in Storage.
//
// The web app and the admin console download a tale with a plain link to a
// signed storage.googleapis.com URL (audioUrl?download=1). A
// link's `download` attribute is ignored cross-origin, so the URL is signed
// with response-content-disposition = this value for the tale's CURRENT label;
// that overrides the object's stored header (set once at upload, not updated
// on rename since then). <audio> playback and the firmware's HTTPClient
// download ignore this header.
//
// filename=  : ASCII fallback (old clients). Hebrew-only labels fall back to "tale".
// filename*= : RFC 5987/6266 UTF-8 name, so Hebrew titles keep their name.
'use strict';

const MAX_NAME = 80;
// Characters that break file names on some OS, or the header's quoting.
const UNSAFE = /[\u0000-\u001f\u007f"\\/:*?<>|]/g;

function utf8Name(label) {
  let s = String(label || '').replace(UNSAFE, ' ').replace(/\s+/g, ' ').trim();
  s = s.replace(/^\.+/, '').slice(0, MAX_NAME).trim();
  return s || 'tale';
}

function asciiName(label) {
  let s = utf8Name(label)
    .normalize('NFKD').replace(/[\u0300-\u036f]/g, '')   // é -> e
    .replace(/[^\x20-\x7e]/g, ' ')                       // Hebrew etc. -> space
    .replace(/[%;]/g, ' ')
    .replace(/\s+/g, ' ').trim();
  return /[A-Za-z0-9]/.test(s) ? s : 'tale';
}

// RFC 5987 ext-value: encodeURIComponent leaves !'()* unescaped; ' ( ) * are not attr-chars.
function rfc5987(s) {
  return encodeURIComponent(s).replace(/['()*]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase());
}

function audioContentDisposition(label) {
  return `attachment; filename="${asciiName(label)}.mp3"; filename*=UTF-8''${rfc5987(utf8Name(label) + '.mp3')}`;
}

module.exports = { audioContentDisposition, asciiName, utf8Name };
