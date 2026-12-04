# TaleLight backend (Firebase)

| Path | What |
|---|---|
| `functions/` | Cloud Functions (2nd gen, Node 22, codebase `talelight`, `us-central1`): 39 HTTPS functions, one per `/api/talelight/<name>` route in `firebase.json` |
| `functions/tl_config.js` | every project-specific name (database URL, buckets, web origins, admin emails), from `functions/.env` or derived from the project id |
| `functions/.env.example` | template for `functions/.env` (git-ignored) |
| `functions/test/` | `npm test`: 106 unit / handler tests with an in-memory database and storage stub, no network |
| `public/index.html` | the family web app |
| `public/admin.html` | the admin console |
| `public/config.js` | optional web-app overrides (functions region / upload URL) |
| `database.rules.json` | deny-all Realtime Database rules |
| `firebase.json` | Hosting rewrites, functions codebase, database rules, emulator ports |
| `.firebaserc.example` | template for `.firebaserc` (git-ignored; `tools/setup_firebase.sh` writes it) |

Set up and deploy: [../docs/firebase-setup.md](../docs/firebase-setup.md). Endpoints and data model:
[../docs/architecture.md](../docs/architecture.md).

Local run with the emulators (tested with functions + hosting: all 39 functions load and
`/api/talelight/myDevices` answers 401 through the Hosting emulator). The database and auth emulators also need Java 11+;
uploads and signed URLs need real buckets, so for the full flow deploy to a project.

```sh
cd functions && npm ci && npm test && cd ..
firebase target:apply hosting talelight demo-talelight --project demo-talelight
firebase emulators:start --project demo-talelight --only functions,hosting        # + database,auth with Java
```
