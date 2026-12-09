# Run TaleLight on your own Firebase project

TaleLight needs a small backend: a web app where the family records tales, a few HTTPS functions the light talks to, a
database for the tale list, and storage for the audio and for firmware updates. This guide puts all of it in **your own**
Google Firebase project, on your own Google account. Nothing talks to the original product's servers.

The guide was tested end to end on 2026-12-04 by deploying this repo into a brand-new, empty project (see
[What was tested](#what-was-tested)). It takes about 30 minutes, most of it waiting for the first deploy.

```
 light (ESP32) ──HTTPS──> https://<project-id>.web.app/api/talelight/*  ──> Cloud Functions ──> Realtime Database
      │                                                                            │
      ├──── tale MP3 (short-lived signed URL) ─────────────> Cloud Storage  <───────┘  private audio bucket
      └──── firmware .bin (OTA) ───────────────────────────> Cloud Storage            public firmware bucket
 family's phone / laptop ──> https://<project-id>.web.app (web app, Google sign-in)
```

**Contents:** [Tools](#tools) · [1 Create the project](#1-create-a-firebase-project) ·
[2 Blaze plan](#2-switch-to-the-blaze-plan-and-what-it-costs) · [3 Google sign-in](#3-turn-on-google-sign-in) ·
[4 Log in](#4-log-in-from-the-command-line) · [5 Run the setup script](#5-run-the-setup-script) ·
[6 What the script did](#6-what-the-script-did-or-do-it-by-hand) · [7 Check the web app](#7-check-the-web-app) ·
[8 Admins](#8-admins) · [9 Configure the firmware](#9-configure-the-firmware) ·
[10 Build and flash](#10-build-and-flash-over-usb) · [11 First start](#11-first-start-wi-fi-and-activation) ·
[12 Updates over the air](#12-publish-firmware-updates-to-your-lights-ota) ·
[Troubleshooting](#troubleshooting) · [Remove everything](#remove-everything) · [What was tested](#what-was-tested)

## Tools

| Tool | Version tested | Get it |
|---|---|---|
| Node.js | 22 or newer (the functions run on Node 22) | https://nodejs.org |
| Firebase CLI | 15.24.0 | `npm install -g firebase-tools` |
| Google Cloud CLI (`gcloud`) | 2026-11 release | https://cloud.google.com/sdk/docs/install |
| PlatformIO Core | 6.2.0 (or the PlatformIO extension for VS Code) | https://platformio.org/install |
| git, bash, curl | any recent | macOS / Linux; on Windows use WSL |

The setup script is bash. On Windows, run it inside WSL, or do the steps of [section 6](#6-what-the-script-did-or-do-it-by-hand) by hand.

## 1. Create a Firebase project

1. Open https://console.firebase.google.com and click **Create a project** (or **Add project**).
2. Give it a name, for example `TaleLight Family`. Firebase proposes a **project ID** under the name, such as
   `talelight-family-1a2b3`. Write it down: everything below uses it as `<project-id>`.
3. Google Analytics is not needed. Turn it off, then click **Create project**.

Your web app address will be `https://<project-id>.web.app`. (If that name was already taken, Firebase gives the default
Hosting site another name; the setup script reads the real one.)

## 2. Switch to the Blaze plan, and what it costs

In the console, click **Upgrade** (bottom left, next to "Spark") and choose **Blaze (pay as you go)**. Link a billing
account (a card is needed). While you're there, set a **budget alert**, for example $1 a month: Google emails you if the
project ever gets near it.

**Why Blaze:** the free Spark plan cannot deploy Cloud Functions, and TaleLight's backend is Cloud Functions (2nd gen):
the light's API, the tale upload that converts your recording to MP3 with ffmpeg, and the short-lived **signed URLs**
that let only your light download your tales. Signed URLs and the two extra Cloud Storage buckets also need billing.

**What it costs a family:** most likely **$0 a month**, at most a few cents. Blaze keeps the free quotas, and a family's
use stays far below them. Measured and estimated for one light and about 30 tales of 5 minutes a month:

| What | One family's use | Free each month (Blaze) | Source |
|---|---|---|---|
| Function calls | the light syncs once an hour + at 02:00, ~2 calls each: **~1,600** | 2,000,000 | Cloud Run functions free tier |
| Function compute | ~30 uploads × ~3-10 s at 2 GiB (the test tale converted in 2.7 s) | 360,000 GB-s | Cloud Run free tier |
| Audio stored | MP3 mono 128 kb/s ≈ 1 MB per minute: **~150 MB** new per month | 5 GB (us-central1, us-east1, us-west1) | Cloud Storage free tier |
| Downloads | each tale once by the light, plus listening in the app: **~0.3-0.5 GB** | 100 GB | Cloud Storage free tier |
| Database | a few hundred kB | 1 GB stored, 10 GB/month downloaded | Firebase Realtime Database |
| Function images | **435 MB** measured after deploying all 39 functions (old images are deleted after 1 day) | 0.5 GB, then $0.10 per GB-month | Artifact Registry free tier |
| Deploy builds | ~5 build-minutes per full deploy | 2,500 build-minutes | Cloud Build free tier |

Free-tier numbers: https://cloud.google.com/free/docs/free-cloud-features and https://firebase.google.com/pricing,
read on 2026-12-04. They can change. Keep the budget alert.

## 3. Turn on Google sign-in

The family signs in to the web app with their Google accounts.

1. In the console: **Build → Authentication → Get started**.
2. **Sign-in method → Google → Enable**. Pick a **support email** (your own) and click **Save**.

`<project-id>.web.app` and `<project-id>.firebaseapp.com` are already on the **Authorized domains** list (Authentication →
Settings). If you add your own domain later, add it there too.

## 4. Log in from the command line

```sh
git clone https://github.com/zvikapika/talelight.git
cd talelight
firebase login                      # the Google account that owns the project
gcloud auth login                   # the same account
```

## 5. Run the setup script

```sh
bash tools/setup_firebase.sh <project-id> <your-google-email> --tz "<your time zone>"
```

- `<your-google-email>` becomes the admin of the admin console (`admin.html`).
- `--tz` is a POSIX time zone string. The light syncs every night at **02:00 local time**, and shows dates in it. Examples:
  `UTC0`, `GMT0BST,M3.5.0/1,M10.5.0` (UK), `CET-1CEST,M3.5.0,M10.5.0/3` (Central Europe), `EST5EDT,M3.2.0,M11.1.0`
  (US Eastern), `PST8PDT,M3.2.0,M11.1.0` (US Pacific), `IST-2IDT,M3.4.4/26,M10.5.0` (Israel).
- Optional `--region <gcp-region>` puts the buckets in another region (default `us-central1`, which is also where the
  free storage quota applies). The functions always run in `us-central1`.

It prints each step (`1/8` ... `8/8`) and ends with `Done.` It is safe to run again, for example after fixing something:
every step checks what already exists. The first deploy takes 3-6 minutes. On a brand-new project the first deploy
sometimes fails with `Could not create bucket gcf-v2-sources-...` or `Repository "gcf-artifacts" not found`: that is a
race inside Google Cloud while it creates its own build storage. The script waits 30 s and tries again (up to 3 times);
in our test the second attempt went through.

The last check calls `https://<project-id>.web.app/api/talelight/myDevices` without signing in and expects **HTTP 401**:
that means Hosting, the rewrite and the function all answer.

## 6. What the script did (or do it by hand)

You don't need this section if the script finished. It lists every step with its command, so you can see what was
changed in your project, or do it by hand.

**a. Check the project** (`gcloud projects describe`, `gcloud billing projects describe`: billing must be enabled;
`firebase hosting:sites:list`: the default Hosting site).

**b. Enable the APIs** the backend uses:

```sh
gcloud services enable --project <project-id> cloudfunctions.googleapis.com run.googleapis.com cloudbuild.googleapis.com \
  artifactregistry.googleapis.com eventarc.googleapis.com pubsub.googleapis.com iamcredentials.googleapis.com \
  storage.googleapis.com firebasedatabase.googleapis.com firebasehosting.googleapis.com identitytoolkit.googleapis.com \
  cloudresourcemanager.googleapis.com compute.googleapis.com
```

**c. Realtime Database.** By hand: console → **Build → Realtime Database → Create Database**, location *United States
(us-central1)*, **Start in locked mode**. The script creates the same default instance (`<project-id>-default-rtdb`)
through the Firebase Realtime Database Management API. The rules deployed from `firebase/database.rules.json` are
**deny-all**:

```json
{ "rules": { ".read": false, ".write": false } }
```

No browser or light ever touches the database directly. Only the Cloud Functions do, with admin rights, after they
have checked who is asking (a signed-in family member, or a request signed by the light's own key).

**d. Two Cloud Storage buckets** (not the default Firebase Storage bucket; TaleLight doesn't use that one):

```sh
# the tales: PRIVATE. Uniform access, public access prevention on.
gcloud storage buckets create gs://<project-id>-talelight-audio --project <project-id> --location US-CENTRAL1 \
  --uniform-bucket-level-access --public-access-prevention
# firmware for the lights' over-the-air updates: anyone may GET an object by its exact URL
gcloud storage buckets create gs://<project-id>-talelight-fw --project <project-id> --location US-CENTRAL1 \
  --uniform-bucket-level-access
gcloud storage buckets add-iam-policy-binding gs://<project-id>-talelight-fw --project <project-id> \
  --member=allUsers --role=roles/storage.legacyObjectReader
```

`roles/storage.legacyObjectReader` allows reading an object you know the name of, and nothing else. Don't use
`roles/storage.objectViewer` for `allUsers`: it also allows **listing** the bucket.

The audio bucket has no public access at all. The functions hand out **V4 signed URLs** for single tales: 60 minutes
for the light, 15 minutes for the web app.

**e. Permissions of the functions' service account.** 2nd-gen Cloud Functions run as the project's default compute
service account, `<project-number>-compute@developer.gserviceaccount.com`:

```sh
SA=<project-number>-compute@developer.gserviceaccount.com
# sign URLs with its own key (IAM signBlob)
gcloud iam service-accounts add-iam-policy-binding $SA --project <project-id> \
  --member=serviceAccount:$SA --role=roles/iam.serviceAccountTokenCreator
# read/write/delete tales and firmware
gcloud storage buckets add-iam-policy-binding gs://<project-id>-talelight-audio --member=serviceAccount:$SA --role=roles/storage.objectAdmin
gcloud storage buckets add-iam-policy-binding gs://<project-id>-talelight-fw    --member=serviceAccount:$SA --role=roles/storage.objectAdmin
# build the functions (new projects build with this account) and use the database
gcloud projects add-iam-policy-binding <project-id> --member=serviceAccount:$SA --role=roles/cloudbuild.builds.builder
gcloud projects add-iam-policy-binding <project-id> --member=serviceAccount:$SA --role=roles/firebasedatabase.admin
```

**f. Config files** (all git-ignored, so they never end up in a commit):

| File | Content |
|---|---|
| `firebase/.firebaserc` | your project as the default, and the Hosting target `talelight` → your site (template: `.firebaserc.example`) |
| `firebase/functions/.env` | `TL_ADMIN_EMAILS=<your email>`; optional bucket / database / origin overrides (template and every option: `functions/.env.example`) |
| `firmware/include/user_config.h` | `TL_SITE_HOST`, `TL_TZ_INFO` (template: `user_config.h.example`) |

Everything project-specific in the functions comes from [`firebase/functions/tl_config.js`](../firebase/functions/tl_config.js):
unset values are derived from the project id (`<project-id>-talelight-audio`, `<project-id>-talelight-fw`, the default
RTDB instance, the two `web.app` / `firebaseapp.com` origins).

**g. Deploy:**

```sh
cd firebase/functions && npm ci && cd ..
firebase deploy --project <project-id> --only functions,hosting,database
```

This deploys 39 HTTPS functions (codebase `talelight`, region `us-central1`), the web app and admin console from
`firebase/public/`, and the deny-all database rules.

## 7. Check the web app

Open `https://<project-id>.web.app` and sign in with Google. You should see **My Devices** with "No devices yet. Scan
the QR code on your TaleLight's screen (hold the knob, then Show QR) and start recording." That's right: the light isn't
built yet.

## 8. Admins

The admin console is `https://<project-id>.web.app/admin.html` (lights, tales, members, device keys, firmware). Who is
an admin:

- every email in `TL_ADMIN_EMAILS` in `firebase/functions/.env` (comma-separated). After changing it, deploy the
  functions again: `firebase deploy --project <project-id> --only functions`.
- plus, if you like, a comma-separated list at the database path `tale-light/config/admins` (console → Realtime
  Database → add the key by hand). No redeploy needed for that one.

## 9. Configure the firmware

The script wrote `firmware/include/user_config.h`. If you skipped the script, copy
`firmware/include/user_config.h.example` to `firmware/include/user_config.h` and set:

```c
#define TL_SITE_HOST   "<project-id>.web.app"     // your Hosting site, no https://, no slash
#define TL_TZ_INFO     "CET-1CEST,M3.5.0,M10.5.0/3"   // your time zone
```

That is all the firmware needs (FW 3.7.63): every API call goes to `https://TL_SITE_HOST/api/talelight/...`, the QR code points to
`https://TL_SITE_HOST/d/<the light's id>`, and tale and firmware URLs come from your functions. The build stops with an
error if `user_config.h` is missing or still says `your-project-id.web.app`.

## 10. Build and flash over USB

The light's brain is a **Wemos/Lolin D32** (classic ESP32, CH340 USB chip; macOS and Windows may need the CH340 driver).

```sh
cd firmware
pio run -e esp32dev                 # build (the first build downloads the toolchain: a few minutes)
pio run -e esp32dev -t upload       # flash over USB
pio device monitor                  # serial log, 115200 baud (Ctrl-C to quit)
```

- This builds FW **3.7.63**. A plain build or USB flash **never uploads anything to the internet**: it ends with the line
  `Not published (set TL_PUBLISH=1 to upload, TL_ACTIVATE=1 to also activate)`. Publishing is opt-in, step 12.
- `pio test -e native` runs the firmware's host unit tests (476 tests, no hardware).
- Test the hardware first with the separate test firmware: [`test-firmware/`](../test-firmware/README.md).

## 11. First start: Wi-Fi and activation

The same steps as the user guide ([user-guide.md §1](user-guide.md#1-getting-started)), with your own web address:

1. **Wake it:** press the knob. A new light shows `Connecting...`, then its Wi-Fi setup because it doesn't know your
   network yet. The light pulses blue and the screen shows `TaleLight Wifi Setup`, `Connect to network:`
   `TaleLightAP-XXXXXX` (the last 6 hex digits of the light's MAC) and `Password:` `12345678`.
2. **Wi-Fi:** join that network with your phone. A setup page opens (otherwise browse to `192.168.4.1`): **Configure
   WiFi**, pick your home network (2.4 GHz), type its password, **Save**. The setup network stays open for 5 minutes.
3. **QR code:** once online, the screen shows a QR code. Scan it: it opens `https://<project-id>.web.app/d/<id>`. Sign
   in with Google and tap **Yes** to add the light. The first person to add a light becomes its **owner**.
4. **Activation code:** press the knob. For 3 seconds the screen shows `Activate this TaleLight with this code in the
   app:` and a code like `7KQ2-M9`. Type it in the app's **Activate this light** box and tap **Activate**. A code lasts
   24 hours; press the knob again for the current one.
5. The light shows `Activated!` and fetches its tales. In the app: **Add Tale**, record, **Save**. Within the hour the
   light shows a soft purple pulse; hold the top for 5 seconds to fetch right away.

Why the code: every light makes its own Ed25519 key and signs every request. Typing the code binds that key to the
light's page, so only the real light can download your tales ([security.md](security.md)).

### Set the light's Board revision

Once the light is activated, open the admin console (`https://<project-id>.web.app/admin.html`) → the light → **Board
revision**, pick the board it is built on and **Save**:

- **v4.5** for a light on an **AudioApp 4.5** board (soundapp v4.5). This turns on the 13 dB amp compensation, the
  charge sense (the charging light, [user-guide.md §4](user-guide.md#4-night-light-sleep-and-battery)) and the digital
  touch input (the TTP223 module on GPIO34; GPIO15 is the USB sense on this board).
- **up to v4.3** (the default) for older boards; **v4.4** for AudioApp 4.4.

The board's silk says `AudioApp 4.x`. The light picks the setting up at its next sync (hold the top for 5 s); charge
sense starts from the light's next wake. Board details: [FIRMWARE_MIGRATION_4.2_to_4.5.md](../pcb/soundapp-v4.5/FIRMWARE_MIGRATION_4.2_to_4.5.md).

## 12. Publish firmware updates to your lights (OTA)

Updating over USB always works. To update lights that are already on the shelf, publish a build in two steps:
**upload** it to your firmware store, then **activate** it (every light installs the active version). Nothing is
published unless you ask for it.

1. Change the code, then **raise `FW_VERSION`** in `firmware/include/constants.h` (for example `3.7.63` → `3.7.64`).
   The version is the key in the firmware store, and the store never overwrites a version: uploading the same version
   with a different binary is refused.
2. Build and publish in one go, from `firmware/` (the project id comes from `TL_SITE_HOST` when it is
   `<project-id>.web.app` or `<project-id>.firebaseapp.com`; otherwise add `TL_PROJECT=<project-id>`):

   ```sh
   TL_PUBLISH=1  pio run -e esp32dev      # build + upload to the store (not active yet)
   TL_ACTIVATE=1 pio run -e esp32dev      # build + upload (if needed) + activate it for all your lights
   TL_PUBLISH_DRYRUN=1 TL_PUBLISH=1 pio run -e esp32dev   # only print what it would run
   ```

   Or run the publisher yourself after a build, from the repo root:

   ```sh
   node tools/publish_firmware.js status   --project <project-id>              # active version + this version's record
   node tools/publish_firmware.js upload   --project <project-id>              # upload only
   node tools/publish_firmware.js activate --project <project-id> --version 3.7.64
   ```

   `upload` sends `firmware/.pio/build/esp32dev/firmware.bin` (or `--bin <file>`) to
   `gs://<project-id>-talelight-fw/firmware/PCBV3/<x_y_z>.bin`, downloads it back anonymously and compares the
   SHA-256, then writes the store entry. `activate` sets `tale-light/config/activeFirmware/PCBV3`; it refuses a version
   that is not in the store or whose public file does not match the stored SHA-256. `--dry-run` runs every check and
   writes nothing. It uses your `gcloud auth login` (no key files, no npm packages). The older form still works:
   `--project <project-id>` (upload), `--activate` (upload + activate), `--activate --no-upload --version x.y.z`.
3. A light checks for an update on every **interactive** sync: when you hold the top for 5 seconds, and after a power-on.
   It installs the active version whenever it differs from its own (`Firmware update 3.7.63 -> 3.7.64` and an orange
   sweep, then `Updated to 3.7.64`). The hourly and nightly background syncs never update.
4. **Roll back:** activating a version OLDER than the active one is refused unless you say so:
   `node tools/publish_firmware.js activate --project <project-id> --version 3.7.63 --allow-rollback`
   (or `TL_ACTIVATE=1 TL_ALLOW_ROLLBACK=1 pio run -e esp32dev` on a checkout of that version).

The admin console's **Firmware** tab shows the same store: upload a `.bin`, activate a version, delete old ones.

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| Script: `billing is not enabled` | Step 2: switch the project to Blaze. |
| Script: `is not a Firebase project for the account of 'firebase login'` | `firebase login` with the owner account (`firebase login:list`), or add Firebase to the Google Cloud project in the console. |
| First deploy: `Could not create bucket gcf-v2-sources-...`, `Repository "gcf-artifacts" not found`, `Build failed ... unexpected error` | A first-deploy race in Google Cloud. Run the script (or `firebase deploy`) again. |
| Deploy: `Failed to create function ... Permission denied` / Cloud Build errors | Step 6e: the compute service account needs `roles/cloudbuild.builds.builder`. Some organisation policies remove default grants. |
| Deploy analysis fails with a bare "unexpected error" | `npm ci` in `firebase/functions` first. |
| `https://<project-id>.web.app` shows "Site Not Found" | Hosting was never released (the deploy stopped early). Deploy again. |
| `/api/talelight/...` returns the web page (HTML) instead of JSON | The Hosting deploy is older than `firebase.json`: `firebase deploy --only hosting`. |
| Sign-in popup: `auth/operation-not-allowed` | Step 3: enable the Google provider. |
| Sign-in: `auth/unauthorized-domain` | Add your domain under Authentication → Settings → Authorized domains. |
| Upload fails with a CORS error in the browser | The site's origin is not in `TL_WEB_ORIGINS` (only needed when you use another domain): add it to `functions/.env`, deploy functions. |
| Light: `Not activated` / the app keeps asking for a code | Step 11.4: the owner types the code shown after a knob press. |
| Light: `No internet` | Wrong Wi-Fi, or 5 GHz only: hold the top for 5 s to reopen the setup network. Check that `TL_SITE_HOST` is your site. |
| Tales never download, the app is fine | The light's requests reach your functions but the audio URL fails: step 6e (`serviceAccountTokenCreator` and `objectAdmin` on the audio bucket). The functions log says `signBlob` / `Permission denied`: console → Functions → Logs. |
| OTA: `public read-back failed` | Step 6d: `allUsers` needs `roles/storage.legacyObjectReader` on the firmware bucket. |
| OTA: the light says `up to date` | You didn't activate (`TL_ACTIVATE=1` / `activate`), or `FW_VERSION` didn't change, or the sync wasn't interactive (hold 5 s). |
| Publish: `REFUSED: ... already in the store with a DIFFERENT binary` | Raise `FW_VERSION` and build again: a version is never overwritten. |
| Publish: `REFUSED: ... OLDER than the active` | A rollback: add `--allow-rollback` (`TL_ALLOW_ROLLBACK=1`). |
| Build: `NOT published: cannot derive the Firebase project` | `TL_SITE_HOST` is a custom domain: add `TL_PROJECT=<project-id>`. |
| Logs | `firebase functions:log --project <project-id>`, or console → Functions → a function → Logs. Serial log: `pio device monitor`. |

## Remove everything

Console → Project settings → **Delete project** (or `gcloud projects delete <project-id>`). That deletes the functions,
the database, both buckets and every tale. The lights keep their downloaded tales on the SD card until you erase it.

## What was tested

On 2026-12-04, in two brand-new, empty projects (Blaze, Firebase added) on a personal Google account:

- **Project 1** (while the repo was being prepared): `tools/setup_firebase.sh` ran twice. The first run did steps 1-6,
  and its deploy created 37 of 39 functions before it hit the first-deploy race described above. The second run
  finished the deploy and returned HTTP 401 from `myDevices`. That run is why the script now retries.
- **Project 2**, from a clean `git clone` of this public repo, following this guide: **one** run of
  `tools/setup_firebase.sh`. Deploy attempt 1 created 37 of 39 functions and failed on 2 (the same race). The script's
  automatic retry finished the deploy, the 401 check passed, and it wrote `user_config.h`. Then:
  - `pio run -e esp32dev` built the firmware for that project;
  - `tools/publish_firmware.js --activate` published it;
  - the two checks below passed.
- An end-to-end script played the light (Ed25519-signed requests, exactly like the firmware) and the family (Firebase
  Auth test users): **23/23** checks passed in each project. They covered:
  - a new light gets a `401` plus an activation code;
  - the owner adds the light and types the code, and the light's requests become `X-TL-Auth: ok`;
  - a tale upload is converted by ffmpeg to MP3 (about 3 s) and stored in the private bucket;
  - the light receives a V4 signed URL and downloads the MP3 (`audio/mpeg`). The same URL without its signature gets a `403`;
  - neither bucket can be listed anonymously, and unsigned or stranger requests are refused;
  - the admin from `TL_ADMIN_EMAILS` passes the admin check, and a normal user doesn't.
- OTA (**3/3** in each project): a light reporting 3.7.56 was offered 3.7.57, and the anonymous download matched the
  build's SHA-256. A light on 3.7.57 was told it is up to date.
- The web app on the project-1 site loaded that project's config, built the upload URL from it, signed in, and listed
  "My Devices".
- Not tested: the Google sign-in popup itself (the tests used email/password test users, because the Google provider
  is switched on in the console with a real account, step 3), and a physical light on these backends. The firmware is
  the product firmware 3.7.57 except for the backend address, the time zone setting and the removed debug log.
- Both test projects were deleted afterwards.

On 2026-12-09, for the FW 3.7.63 update of this repo (no cloud project, no light): `pio test -e native` 476/476,
`pio run -e esp32dev` OK, the functions tests (`npm test`) 119/119, the publish decision tests (11 Python, 6 Node), a
plain build printing `Not published ...`, and `TL_PUBLISH_DRYRUN=1` with `TL_PUBLISH=1` / `TL_ACTIVATE=1` printing the
planned commands. The new upload / activate path was not run against a real project.
