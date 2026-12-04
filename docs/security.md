# Security and privacy

What protects a family's tales in a TaleLight backend set up with [firebase-setup.md](firebase-setup.md), and what
doesn't. Paths are relative to the repo root.

## Summary

| Area | State | Where |
|---|---|---|
| Realtime Database | **deny-all** client rules. Only the Cloud Functions (Admin SDK) read or write it, after their own checks | `firebase/database.rules.json` |
| Tale audio | **private** bucket (`<project-id>-talelight-audio`, uniform access, public access prevention). A tale is reachable only through a **V4 signed URL** for that one file: 60 min for the light, 15 min for the web app. The stored reference is an internal `gs://` path no client sees | `firebase/functions/audio_access.js` |
| Who gets an audio URL | the light itself (a request signed by its **bound** key, for its own tales only), members of that light (owner or invited), admins | `talelightGetDeviceState`, `talelightTrackUrl`, `talelightAudioUrl` in `firebase/functions/index.js` |
| Light → API | every request is signed with the light's own Ed25519 key; tales are only served to the key the owner activated | `firebase/functions/device_auth.js`, `firmware/src/device_auth.cpp` |
| People → API | Google sign-in (Firebase Auth ID token) + per-light membership (owner = primary, family = secondary) + admin email list | `verifyAuth`, `getMemberRole`, `checkIsAdmin` in `index.js` |
| TLS on the light | certificate-validated on every connection (API, tale downloads, OTA) against a CA bundle in the firmware; no insecure fallback | `firmware/include/ca_bundle.h`, `firmware/scripts/gen_ca_bundle.py` |
| Delete | deleting a tale erases its MP3 at once; the database keeps a "deleted" entry (title, sender, dates) | `deleteTaleAndAudio()` in `index.js` |
| Firmware images | public-read bucket (`<project-id>-talelight-fw`, `allUsers: legacyObjectReader` = get by exact URL, **no listing**). Images are **not signed**; the download is TLS-validated | `audio_access.js`, `tools/publish_firmware.js` |
| Secrets in this repo | none. No service-account keys are needed: the setup and publish tools use your own `gcloud` login | `tools/` |

## Device authentication

**The key.** On its first sync with Wi-Fi up, a light makes an Ed25519 key pair (libsodium in the Arduino core), checks
that it signs and verifies, and keeps the 32-byte seed in NVS (`tlauth/seed`). The key id (`kid`) is the first 16
characters of base64url(SHA-256(public key)). A full flash erase or a new board means a new key, and the owner activates
again.

**Signed requests.** Every call to `https://<site>/api/talelight/...` carries `X-TL-Kid`, `X-TL-Pub` (base64url public
key), `X-TL-Ts` (Unix seconds) and `X-TL-Sig` (base64url Ed25519 signature) over this string (`\n`-joined):

```
TL1
<deviceId>
<GET|POST>
<endpoint>?<query parameters, sorted as raw k=v strings>
<ts>
<lowercase hex SHA-256 of the body; of "" for GET>
```

Query parameters are sorted because Firebase Hosting can reorder them before the function sees them. Signatures are
accepted within ±300 s; every response carries `X-TL-Time`, and the light sets its clock from it when needed. The
firmware is tested against golden vectors generated from the server code (`firmware/scripts/gen_auth_vectors.js` →
`firmware/test/test_auth/vectors.h`).

**Activation.** A signature by a key that is not yet bound gets an **activation code**: 6 Crockford base32 characters
(no I, L, O, U), shown as `XXXX-XX`, derived from SHA-256(public key ‖ server nonce ‖ deviceId). A code lives 24 hours.
The light shows it only after a knob press, for 3 seconds. The owner (or an admin) types it in the web app
(`POST /api/talelight/deviceAuth`): that binds the key. 5 wrong codes within 15 minutes drop every pending code of the
light. Until a key is bound, `deviceState` answers `401` and no tales.

**Admin console → Device auth.** Per light: state, key, pending codes, events; actions Enforce, Log-only, Revoke key,
Require activation, Clear pending codes. Global: Mode (`on` / `off`) and New devices (`open` / `activation-required`).

**The deviceId is public.** It is base64url(SHA-256(the Wi-Fi MAC)) cut to 24 characters, printed in the QR code, and the
MAC can be guessed from the setup network name. Never treat it as a secret: knowing it gives nothing without an invite
or the light's key.

## People and permissions

| Who | Can |
|---|---|
| The first signed-in account that adds an unclaimed light (QR code) | becomes the **owner**: settings, rename / reorder / pin / hide / delete tales, invite, remove members, activate the light |
| Someone with a live invite link (7 days) | joins as **family**: send tales, see the list |
| Any member, or an admin | the tale list and audio links of that light; anyone else gets 403 |
| Admins (`TL_ADMIN_EMAILS`, plus `tale-light/config/admins`) | the admin console; act as owner on any light |

The upload function checks membership (or an invite, or admin) before converting anything, and allows CORS only from
your site's origins (`TL_WEB_ORIGINS`, default `https://<project-id>.web.app` and `https://<project-id>.firebaseapp.com`).

## Known limits

| Topic | What it means for you |
|---|---|
| First claim wins | Whoever adds a new light first becomes its owner. Add your light yourself before you give it away. |
| Signed URLs are bearer links | Anyone you pass a tale link to can fetch that one file until it expires (15 or 60 min). |
| No flash encryption, no secure boot | Someone with the light and a USB cable can read its flash, copy its key and act as **that one light** (see its tale list, mark tales played). Other lights are not exposed. |
| Unsigned OTA images | Whoever can write your firmware store (project owners, admins) can push any image to your lights. Keep the project's owners to people you trust. |
| Setup Wi-Fi | The setup network uses the fixed password `12345678` for at most 5 minutes while the setup page runs. |
| Google sign-in is project-wide | Anyone with a Google account can sign in to your web app, but sees nothing without membership or an invite. |
| Rate limits | Only the activation code is rate-limited (5 wrong per 15 min per light). |
| Removed from this public build | The original product also sent touch/sync diagnostics to a private log service; that code is compiled out here (`TL_REMOTE_LOG 0`). |
