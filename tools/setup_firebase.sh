#!/usr/bin/env bash
# TaleLight -- set up YOUR Firebase project for the TaleLight backend.
#
#   bash tools/setup_firebase.sh <project-id> <admin-email> [--region us-central1] [--tz "<POSIX TZ>"] [--no-deploy]
#
# Before you run it (docs/firebase-setup.md steps 1-4):
#   - the Firebase project exists and is on the Blaze (pay-as-you-go) plan,
#   - Authentication is started and the Google sign-in provider is enabled (console),
#   - `firebase login` and `gcloud auth login` are done with an account that owns the project,
#   - Node.js 22+ is installed.
#
# What it does (each step is idempotent, so you can run it again after a fix):
#   1. checks the project, its billing, and the tools
#   2. enables the Google Cloud APIs the backend uses
#   3. creates the default Realtime Database instance (if missing)
#   4. creates two Cloud Storage buckets:
#        <project>-talelight-audio  PRIVATE (uniform access, public access prevention) - the tales
#        <project>-talelight-fw     public read of single objects (no listing)         - OTA firmware
#   5. grants the functions' service account what it needs (sign URLs, read/write both buckets)
#   6. writes firebase/.firebaserc and firebase/functions/.env (admin email)
#   7. installs the functions' npm packages and deploys functions + hosting + database rules
#   8. writes firmware/include/user_config.h for this project
# It never touches any other project: every command gets --project <project-id>.
set -euo pipefail

usage() { sed -n '2,24p' "$0"; exit 1; }
[ $# -ge 2 ] || usage
PROJECT="$1"; ADMIN_EMAIL="$2"; shift 2
REGION="us-central1"; DEPLOY=1; TZSTR="UTC0"
while [ $# -gt 0 ]; do
  case "$1" in
    --region) REGION="$2"; shift 2 ;;
    --no-deploy) DEPLOY=0; shift ;;
    --tz) TZSTR="$2"; shift 2 ;;
    *) usage ;;
  esac
done

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FB="$ROOT/firebase"
AUDIO_BUCKET="$PROJECT-talelight-audio"
FW_BUCKET="$PROJECT-talelight-fw"
say() { printf '\n\033[1;35m== %s\033[0m\n' "$*"; }
die() { printf '\n\033[1;31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------- 1. checks
say "1/8 checking tools, project and billing"
for t in gcloud firebase node npm curl; do command -v "$t" >/dev/null || die "$t not found (docs/firebase-setup.md 'Tools')"; done
node -e 'process.exit(+process.versions.node.split(".")[0] >= 22 ? 0 : 1)' || die "Node.js 22+ needed (node --version)"
gcloud projects describe "$PROJECT" --format='value(projectId)' >/dev/null 2>&1 || die "project $PROJECT not found for $(gcloud config get-value account 2>/dev/null)"
PNUM="$(gcloud projects describe "$PROJECT" --format='value(projectNumber)')"
BILLING="$(gcloud billing projects describe "$PROJECT" --format='value(billingEnabled)' 2>/dev/null || true)"
[ "$BILLING" = "True" ] || die "billing is not enabled on $PROJECT: switch it to the Blaze plan in the Firebase console (step 2)"
SITES_JSON="$(firebase hosting:sites:list --project "$PROJECT" --json 2>/dev/null || true)"
SITE="$(printf '%s' "$SITES_JSON" | node -e '
  let s="";process.stdin.on("data",d=>s+=d).on("end",()=>{try{const j=JSON.parse(s);
  const d=((j.result||{}).sites||[]).find(x=>x.type==="DEFAULT_SITE");console.log(d?d.name.split("/").pop():"")}catch(e){console.log("")}})')"
[ -n "$SITE" ] || die "$PROJECT is not a Firebase project for the account of 'firebase login' (add Firebase to it in the console, step 1)"
echo "project $PROJECT (#$PNUM), billing on, region $REGION, Hosting site $SITE.web.app"

# ---------------------------------------------------------------- 2. APIs
say "2/8 enabling APIs (takes a minute the first time)"
gcloud services enable --project "$PROJECT" \
  cloudfunctions.googleapis.com run.googleapis.com cloudbuild.googleapis.com artifactregistry.googleapis.com \
  eventarc.googleapis.com pubsub.googleapis.com iamcredentials.googleapis.com storage.googleapis.com \
  firebasedatabase.googleapis.com firebasehosting.googleapis.com identitytoolkit.googleapis.com \
  cloudresourcemanager.googleapis.com compute.googleapis.com

TOKEN="$(gcloud auth print-access-token)"
api() { curl -sS -H "Authorization: Bearer $TOKEN" -H "x-goog-user-project: $PROJECT" -H 'Content-Type: application/json' "$@"; }

# ---------------------------------------------------------------- 3. RTDB
say "3/8 Realtime Database (default instance)"
DB_LOC="us-central1"
case "$REGION" in europe-*) DB_LOC="europe-west1" ;; asia-*) DB_LOC="asia-southeast1" ;; esac
INST="$(api "https://firebasedatabase.googleapis.com/v1beta/projects/$PNUM/locations/-/instances" | node -e '
  let s="";process.stdin.on("data",d=>s+=d).on("end",()=>{const j=JSON.parse(s||"{}");
  const d=(j.instances||[]).find(i=>i.type==="DEFAULT_DATABASE");console.log(d?d.databaseUrl:"")})')"
if [ -z "$INST" ]; then
  api -X POST "https://firebasedatabase.googleapis.com/v1beta/projects/$PNUM/locations/$DB_LOC/instances?databaseId=$PROJECT-default-rtdb" \
    -d '{"type":"DEFAULT_DATABASE"}' >/dev/null
  sleep 3
  INST="$(api "https://firebasedatabase.googleapis.com/v1beta/projects/$PNUM/locations/-/instances" | node -e '
    let s="";process.stdin.on("data",d=>s+=d).on("end",()=>{const j=JSON.parse(s||"{}");
    const d=(j.instances||[]).find(i=>i.type==="DEFAULT_DATABASE");console.log(d?d.databaseUrl:"")})')"
  [ -n "$INST" ] || die "could not create the Realtime Database: create it in the console (Build > Realtime Database > Create, locked mode) and re-run"
  echo "created $INST"
else
  echo "exists: $INST"
fi

# ---------------------------------------------------------------- 4. buckets
say "4/8 Cloud Storage buckets"
LOC="$(echo "$REGION" | tr '[:lower:]' '[:upper:]')"
if ! gcloud storage buckets describe "gs://$AUDIO_BUCKET" --project "$PROJECT" >/dev/null 2>&1; then
  gcloud storage buckets create "gs://$AUDIO_BUCKET" --project "$PROJECT" --location "$LOC" \
    --uniform-bucket-level-access --public-access-prevention
else echo "exists: gs://$AUDIO_BUCKET"; fi
if ! gcloud storage buckets describe "gs://$FW_BUCKET" --project "$PROJECT" >/dev/null 2>&1; then
  gcloud storage buckets create "gs://$FW_BUCKET" --project "$PROJECT" --location "$LOC" --uniform-bucket-level-access
else echo "exists: gs://$FW_BUCKET"; fi
# firmware: anyone may GET an object by its exact URL (the lights' OTA), nobody may LIST the bucket.
# (roles/storage.objectViewer would also allow listing -- don't use it.)
gcloud storage buckets add-iam-policy-binding "gs://$FW_BUCKET" --project "$PROJECT" \
  --member=allUsers --role=roles/storage.legacyObjectReader >/dev/null
echo "gs://$FW_BUCKET: allUsers legacyObjectReader (get only)"

# ---------------------------------------------------------------- 5. IAM
say "5/8 service account permissions"
SA="$PNUM-compute@developer.gserviceaccount.com"   # 2nd-gen Cloud Functions run as the default compute SA
gcloud iam service-accounts describe "$SA" --project "$PROJECT" >/dev/null 2>&1 || die "default compute service account $SA missing (is the Compute Engine API disabled?)"
# V4 signed URLs are signed with the SA's own key through the IAM signBlob API
gcloud iam service-accounts add-iam-policy-binding "$SA" --project "$PROJECT" \
  --member="serviceAccount:$SA" --role=roles/iam.serviceAccountTokenCreator >/dev/null
for b in "$AUDIO_BUCKET" "$FW_BUCKET"; do
  gcloud storage buckets add-iam-policy-binding "gs://$b" --project "$PROJECT" \
    --member="serviceAccount:$SA" --role=roles/storage.objectAdmin >/dev/null
done
# 2nd-gen functions are built by Cloud Build running as the same SA on new projects
for r in roles/cloudbuild.builds.builder roles/firebasedatabase.admin; do
  gcloud projects add-iam-policy-binding "$PROJECT" --member="serviceAccount:$SA" --role="$r" --condition=None >/dev/null
done
echo "$SA: tokenCreator on itself, objectAdmin on both buckets, Cloud Build builder, RTDB admin"

# ---------------------------------------------------------------- 6. config files
say "6/8 config files"
cat > "$FB/.firebaserc" <<EOF
{
  "projects": { "default": "$PROJECT" },
  "targets": { "$PROJECT": { "hosting": { "talelight": ["$SITE"] } } }
}
EOF
ENVF="$FB/functions/.env"
[ -f "$ENVF" ] || cp "$FB/functions/.env.example" "$ENVF"
if grep -q '^TL_ADMIN_EMAILS=' "$ENVF"; then
  sed -i.bak "s|^TL_ADMIN_EMAILS=.*|TL_ADMIN_EMAILS=$ADMIN_EMAIL|" "$ENVF" && rm -f "$ENVF.bak"
else echo "TL_ADMIN_EMAILS=$ADMIN_EMAIL" >> "$ENVF"; fi
case "$INST" in
  "https://$PROJECT-default-rtdb.firebaseio.com"|"https://$PROJECT-default-rtdb.firebaseio.com/") ;;
  *) grep -q '^TL_DATABASE_URL=' "$ENVF" || echo "TL_DATABASE_URL=${INST%/}" >> "$ENVF" ;;
esac
if [ "$SITE" != "$PROJECT" ]; then   # the default site got another name (the project id was taken as a site name)
  grep -q '^TL_WEB_ORIGINS=' "$ENVF" || echo "TL_WEB_ORIGINS=https://$SITE.web.app,https://$SITE.firebaseapp.com" >> "$ENVF"
fi
echo "wrote firebase/.firebaserc, firebase/functions/.env (admin: $ADMIN_EMAIL)"

# ---------------------------------------------------------------- 7. deploy
if [ "$DEPLOY" = 1 ]; then
  say "7/8 npm ci + deploy (functions take 3-6 minutes the first time)"
  (cd "$FB/functions" && npm ci --no-audit --no-fund)
  # The very first deploy into a new project sometimes loses a race inside Google Cloud
  # ("Could not create bucket gcf-v2-sources-...", "Repository gcf-artifacts not found"): retry.
  ok=0
  for attempt in 1 2 3; do
    if (cd "$FB" && firebase deploy --project "$PROJECT" --only functions,hosting,database --force); then ok=1; break; fi
    echo "deploy attempt $attempt failed; retrying in 30 s (first deploys into a new project often need 2 tries)"
    sleep 30
  done
  [ "$ok" = 1 ] || die "firebase deploy failed 3 times: read the errors above and docs/firebase-setup.md 'Troubleshooting'"
  say "checking the deployed API"
  CODE="$(curl -s -o /dev/null -w '%{http_code}' "https://$SITE.web.app/api/talelight/myDevices")"
  echo "GET https://$SITE.web.app/api/talelight/myDevices -> HTTP $CODE (401 = the function answers and wants a sign-in: good)"
  [ "$CODE" = "401" ] || echo "WARNING: expected 401; see docs/firebase-setup.md 'Troubleshooting'"
else
  say "7/8 deploy skipped (--no-deploy)"
fi

# ---------------------------------------------------------------- 8. firmware config
say "8/8 firmware/include/user_config.h"
UC="$ROOT/firmware/include/user_config.h"
sed -e "s|your-project-id.web.app|$SITE.web.app|" -e "s|^#define TL_TZ_INFO .*|#define TL_TZ_INFO     \"$TZSTR\"|" \
  "$ROOT/firmware/include/user_config.h.example" > "$UC"
echo "wrote $UC (TL_SITE_HOST $SITE.web.app, TL_TZ_INFO $TZSTR)"

cat <<EOF

Done. Next:
  - open https://$SITE.web.app and sign in with Google ($ADMIN_EMAIL is admin: https://$SITE.web.app/admin.html)
  - build + flash the light:  cd firmware && pio run -e esp32dev -t upload
  - publish OTA updates later: node tools/publish_firmware.js --project $PROJECT ...  (docs/firebase-setup.md step 12)
EOF
