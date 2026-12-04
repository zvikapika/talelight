#include "common_connect_util.h"
#include "common_util.h"   // DBG/DBGLN/DBGF debug macros
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <esp_mac.h>
#include <time.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>   // esp_netif_get_netif_impl
#include <lwip/etharp.h>
#include <lwip/tcpip.h>            // LOCK_TCPIP_CORE (core locking is on in arduino-esp32 3.x)

#define WIFI_NVS_KEY        "networks"  // key (within the configured namespace) holding the JSON blob
#define WIFI_MAX_NETWORKS   5           // max networks kept (oldest evicted)
#define WIFI_JSON_CAPACITY  2048        // ArduinoJson doc size for the network list

// A scan can fail transiently (WIFI_SCAN_FAILED), especially the first one
// after a mode change. A failed scan is NOT "nothing in range" — treating it
// that way sent devices to the portal while standing next to their router.
#define WIFI_SCAN_MAX_ATTEMPTS     3

// Targeted connects tried from the scan results (strongest first). Bounds the
// worst case when several known APs are in range but unreachable.
#define WIFI_TARGET_MAX_CANDIDATES 3

// ── Configuration (set via wifiConnectSetup / wifiConnectSetCallbacks) ────────
static String   cfgNvsNamespace     = "wifi";
static String   cfgApTemplate       = "%sAP-%02x%02x%02x%02x%02x%02x";
static String   cfgApPass           = "12345678";
static uint16_t cfgPortalTimeoutSecs = 300;
static uint32_t cfgS1TimeoutMs      = 5000;
static uint32_t cfgS2TimeoutMs      = 8000;
static uint32_t cfgMultiTimeoutMs   = 10000;
static bool     cfgScanFirst        = true;
static void   (*cbWaiting)()        = nullptr;
static void   (*cbDone)(bool)       = nullptr;
// v1.4.0: optional abort check (wifiConnectSetAbortCheck); sticky per autoConnect().
static bool   (*cbAbort)()          = nullptr;
static bool     sAborted            = false;
static bool abortNow() {
  if (!sAborted && cbAbort && cbAbort()) {
    sAborted = true;
    DBGLN(F("[wifi] abort requested -- giving up the connect"));
  }
  return sAborted;
}

// ── Cached-lease (DHCP skip) policy — see wifiConnectSetLeasePolicy() ────────
static uint16_t cfgLeaseMaxReuses   = WIFI_LEASE_DEFAULT_MAX_REUSES;
static uint32_t cfgLeaseMaxAgeSecs  = WIFI_LEASE_DEFAULT_MAX_AGE_S;
static String   cfgProbeHost        = "";
static uint16_t cfgProbePort        = 443;
static uint32_t cfgProbeTimeoutMs   = WIFI_LEASE_DEFAULT_PROBE_MS;

// State of the CURRENT connection (valid after autoConnect()/RenewLease()).
static bool     sLeaseCached        = false;  // lease re-applied statically (no DHCP)
static uint16_t sLeaseUses          = 0;      // reuse count of that lease, incl. this one

// time(nullptr) values below this are an unset RTC (1970 + uptime), not a date
#define WIFI_CLOCK_VALID_EPOCH 1700000000UL

// ── WiFiManager (S4 portal) module state ──────────────────────────────────────
static WiFiManager wm;
static char        apId[40];

void wifiConnectSetup(const char* nvsNamespace, const char* apSsidTemplate,
                      const char* apPassphrase, uint16_t portalTimeoutSecs,
                      uint32_t s1TimeoutMs, uint32_t s2TimeoutMs, uint32_t multiTimeoutMs,
                      bool scanFirst) {
  cfgNvsNamespace      = nvsNamespace;
  cfgApTemplate        = apSsidTemplate;
  cfgApPass            = apPassphrase;
  cfgPortalTimeoutSecs = portalTimeoutSecs;
  cfgS1TimeoutMs       = s1TimeoutMs;
  cfgS2TimeoutMs       = s2TimeoutMs;
  cfgMultiTimeoutMs    = multiTimeoutMs;
  cfgScanFirst         = scanFirst;
}

void wifiConnectSetCallbacks(void (*onWaiting)(), void (*onDone)(bool)) {
  cbWaiting = onWaiting;
  cbDone    = onDone;
}

// ── Optional custom captive-portal fields ──────────────────────────────────
// Stored as one Preferences key per field, "param_<id>", under the same
// cfgNvsNamespace as the WiFi network list — separate key so it survives
// autoConnectDeleteAllCredentials() untouched (that only clears the
// "networks" key + WiFiManager's own store, not arbitrary Preferences keys
// in this namespace). Small, fixed cap (WIFI_MAX_PARAMS) — this is for a
// handful of project-specific fields, not a general config store.
#define WIFI_MAX_PARAMS 4
static WiFiManagerParameter* paramObjs[WIFI_MAX_PARAMS];
static String                paramIds[WIFI_MAX_PARAMS];
static String                paramDefaults[WIFI_MAX_PARAMS];
static int                   paramCount = 0;

static String paramNvsKey(const char* id) {
  return String("param_") + id;
}

static String loadParamValue(const char* id, const char* fallback) {
  Preferences prefs;
  prefs.begin(cfgNvsNamespace.c_str(), true);
  String v = prefs.getString(paramNvsKey(id).c_str(), fallback);
  prefs.end();
  return v;
}

static void saveParamValue(const char* id, const String& value) {
  Preferences prefs;
  prefs.begin(cfgNvsNamespace.c_str(), false);
  prefs.putString(paramNvsKey(id).c_str(), value);
  prefs.end();
}

void wifiConnectAddParam(const char* id, const char* label,
                         const char* defaultValue, int maxLength) {
  if (paramCount >= WIFI_MAX_PARAMS) {
    DBGF("[wifi] wifiConnectAddParam(%s): WIFI_MAX_PARAMS reached, ignoring\n", id);
    return;
  }
  String current = loadParamValue(id, defaultValue);
  paramIds[paramCount]      = id;
  paramDefaults[paramCount] = defaultValue;
  paramObjs[paramCount] = new WiFiManagerParameter(id, label, current.c_str(), maxLength);
  paramCount++;
}

void wifiConnectAddSelectParam(const char* id, const char* label,
                               const char** choices, int choiceCount,
                               const char* defaultValue) {
  if (paramCount >= WIFI_MAX_PARAMS) {
    DBGF("[wifi] wifiConnectAddSelectParam(%s): WIFI_MAX_PARAMS reached, ignoring\n", id);
    return;
  }
  String current = loadParamValue(id, defaultValue);

  // WiFiManager's own per-parameter template is a single fixed <input> tag
  // ("<input id='{i}' name='{n}' ... {c}>") — the "custom" slot ({c}) is
  // inserted as extra ATTRIBUTES on that one <input>, not as a sibling
  // element, so a raw "<select>...</select>" string handed to `custom`
  // would land INSIDE the <input> tag's attribute list and produce broken
  // markup, not a working dropdown alongside it.
  //
  // The standard workaround (used by other WiFiManager dropdown
  // implementations for the same reason): make the real <input> hidden
  // (still carrying the real id/name, so WiFiManager's own submit-time
  // lookup — server->arg(id) — keeps working unmodified) and drive its
  // value from a separate, visible <select> via a plain onchange handler.
  // custom breaks out of the <input> tag deliberately (closes it early
  // with type='hidden'>, then the real <select> + JS, all still inside
  // what WiFiManager treats as one opaque "attributes" string) — this is
  // the same technique documented in tzapu/WiFiManager's own examples for
  // dropdown/radio custom parameters.
  String html = "type='hidden'><select onchange=\"document.getElementById('";
  html += id; html += "').value=this.value\">";
  for (int i = 0; i < choiceCount; i++) {
    html += "<option value='"; html += choices[i]; html += "'";
    if (current == choices[i]) html += " selected";
    html += ">"; html += choices[i]; html += "</option>";
  }
  html += "</select>";

  paramIds[paramCount]      = id;
  paramDefaults[paramCount] = defaultValue;
  paramObjs[paramCount] = new WiFiManagerParameter(
      id, label, current.c_str(), /*length=*/64, html.c_str(), WFM_LABEL_BEFORE);
  paramCount++;
}

String wifiConnectGetParamValue(const char* id) {
  for (int i = 0; i < paramCount; i++) {
    if (paramIds[i] == id) return loadParamValue(id, paramDefaults[i].c_str());
  }
  // Never registered this boot (e.g. called before wifiConnectAddParam, or
  // from a project that never registers this id at all) — fall back to
  // whatever's in NVS with no default to fall back on further than that.
  return loadParamValue(id, "");
}

// ── NVS-backed network store ──────────────────────────────────────────────────
// Stored as a JSON blob under <cfgNvsNamespace>/WIFI_NVS_KEY:
//   {"networks":[{"ssid","pass","bssid","channel",
//                 "ip","gw","sn","dns",   <- last lease (ip 0 = none)
//                 "uses",                 <- times that lease was re-applied
//                                            without DHCP (v1.3.0+; absent in
//                                            older entries = refresh once)
//                 "t"}, ...]}             <- epoch when DHCP issued it (0 = no clock)
// Index 0 is always the most-recently-successful network.

static void loadNetworks(JsonDocument& doc) {
  Preferences prefs;
  prefs.begin(cfgNvsNamespace.c_str(), true); // read-only
  String json = prefs.getString(WIFI_NVS_KEY, "");
  prefs.end();

  doc.to<JsonObject>(); // start empty
  if (json.length() > 0) {
    DeserializationError err = deserializeJson(doc, json);
    if (err) {
      doc.to<JsonObject>();
      DBGF("[wifi] NVS network list parse error: %s\n", err.c_str());
    }
  }
  if (!doc["networks"].is<JsonArray>()) doc.createNestedArray("networks");
}

static void saveNetworks(JsonDocument& doc) {
  String json;
  serializeJson(doc, json);
  Preferences prefs;
  prefs.begin(cfgNvsNamespace.c_str(), false); // read-write
  prefs.putString(WIFI_NVS_KEY, json);
  prefs.end();
  DBGF("[wifi] stored %u network(s) to NVS\n", (unsigned)doc["networks"].size());
}

static String bssidToString(const uint8_t* b) {
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
  return String(s);
}

static bool parseBssid(const char* s, uint8_t* out) {
  if (!s || strlen(s) < 17) return false;
  int v[6];
  if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
  for (int i = 0; i < 6; ++i) out[i] = (uint8_t)v[i];
  return true;
}

// Look up the stored passphrase for a given SSID (used after a WiFiMulti connect,
// where we learn which network we landed on only after the fact).
static String passForSsid(JsonArray nets, const String& ssid) {
  for (JsonObject n : nets) {
    if (n["ssid"].as<String>() == ssid) return n["pass"].as<String>();
  }
  return String();
}

// Upsert the connected network as the new last-successful entry (index 0),
// refreshing its live BSSID + channel. Dedupes by SSID, caps at WIFI_MAX_NETWORKS.
static void recordSuccess(const String& ssid, const String& pass) {
  if (ssid.length() == 0) return;

  DynamicJsonDocument in(WIFI_JSON_CAPACITY);
  loadNetworks(in);
  JsonArray oldNets = in["networks"].as<JsonArray>();

  DynamicJsonDocument out(WIFI_JSON_CAPACITY);
  JsonArray newNets = out.createNestedArray("networks");

  // Fresh last-successful entry at the front, with the live BSSID + channel
  // and the lease (IP/gateway/subnet/DNS) so the next connect to this network
  // can skip DHCP (~1-2 s). DNS matters: a static config without it resolves
  // no hostnames.
  //
  // Lease age bookkeeping (v1.3.0): a connect that re-applied the cached lease
  // must NOT look like a fresh DHCP lease. Before v1.3.0 every cached-IP
  // connect re-stored the same static values, so a network was never asked for
  // DHCP again and the device kept using an address the DHCP server had long
  // since expired (and possibly handed to someone else). "uses" counts reuses
  // since the last real DHCP; "t" keeps the DHCP time when a wall clock exists.
  // Both reset only when the connection really ran DHCP.
  uint32_t prevUses = 0, prevT = 0;
  for (JsonObject n : oldNets) {
    if (n["ssid"].as<String>() != ssid) continue;
    prevUses = n["uses"] | 0U;
    prevT    = n["t"]    | 0U;
    break;
  }
  time_t now = time(nullptr);

  JsonObject e = newNets.createNestedObject();
  e["ssid"]    = ssid;
  e["pass"]    = pass;
  e["bssid"]   = bssidToString(WiFi.BSSID());
  e["channel"] = WiFi.channel();
  e["ip"]      = (uint32_t)WiFi.localIP();
  e["gw"]      = (uint32_t)WiFi.gatewayIP();
  e["sn"]      = (uint32_t)WiFi.subnetMask();
  e["dns"]     = (uint32_t)WiFi.dnsIP();
  e["uses"]    = sLeaseCached ? prevUses + 1 : 0U;
  e["t"]       = sLeaseCached ? prevT
                              : ((uint32_t)now > WIFI_CLOCK_VALID_EPOCH ? (uint32_t)now : 0U);

  // Append the rest, skipping the same SSID (dedupe) and honouring the cap.
  for (JsonObject n : oldNets) {
    if (n["ssid"].as<String>() == ssid) continue;
    if (newNets.size() >= WIFI_MAX_NETWORKS) break;
    newNets.add(n);
  }
  saveNetworks(out);
}

// Zero the stored lease of one network (ssid) or of all (ssid == nullptr), so
// the next connect to it runs DHCP. Credentials/BSSID/channel are kept.
static void forgetLease(const char* ssid) {
  DynamicJsonDocument doc(WIFI_JSON_CAPACITY);
  loadNetworks(doc);
  bool changed = false;
  for (JsonObject n : doc["networks"].as<JsonArray>()) {
    if (ssid && n["ssid"].as<String>() != ssid) continue;
    if ((n["ip"] | 0U) == 0) continue;
    n["ip"] = 0U; n["uses"] = 0U; n["t"] = 0U;
    changed = true;
  }
  if (changed) saveNetworks(doc);
  DBGF("[wifi] cached lease dropped for %s%s\n", ssid ? ssid : "all networks",
       changed ? "" : " (none stored)");
}

// ── Low-level connection helpers ──────────────────────────────────────────────

static boolean waitConnect(unsigned long timeoutMs) {
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    if (abortNow()) return false;
    delay(cbAbort ? 20 : 100);   // v1.4.0: finer with an abort check (same total wait)
    yield();
  }
  return WiFi.status() == WL_CONNECTED;
}

static void resetSta() {
  WiFi.disconnect();
  delay(100);
}

// Re-enable DHCP (all-zero config) — must run before any attempt that follows
// a cached-lease connect, or the stale static config leaks into it.
static void useDhcp() {
  WiFi.config(IPAddress((uint32_t)0), IPAddress((uint32_t)0), IPAddress((uint32_t)0));
}

// ── S1 — targeted connect from live scan data ────────────────────────────────
// One scan yields SSID + BSSID + channel + RSSI for everything in range: all a
// targeted connect needs, and always fresh — where the cached-BSSID fast path
// burned its timeout whenever the AP had moved channel or a mesh had
// reassigned. Candidates are matched against the stored list and tried
// strongest-first; several APs broadcasting the same SSID (mesh) each become a
// candidate. Their BSSID/channel are snapshotted DURING the scan walk — a
// failed WiFi.begin() can free the scan table on some cores, so reading
// WiFi.BSSID(i) between attempts could hand the next candidate garbage.
struct ScanCandidate {
  int      net;        // index into the stored networks array
  uint8_t  bssid[6];
  int32_t  channel;
  int32_t  rssi;
};

static int collectCandidates(JsonArray nets, int found, ScanCandidate* out, int maxOut) {
  int n = 0;
  for (int i = 0; i < found; i++) {
    String seen = WiFi.SSID(i);
    for (int j = 0; j < (int)nets.size(); j++) {
      if (seen != (const char*)(nets[j]["ssid"] | "")) continue;
      int32_t rssi = WiFi.RSSI(i);
      int at = (n < maxOut) ? n : -1;
      if (at < 0) {   // full: replace the weakest if this one is stronger
        int weakest = 0;
        for (int k = 1; k < n; k++) if (out[k].rssi < out[weakest].rssi) weakest = k;
        if (rssi <= out[weakest].rssi) break;
        at = weakest;
      } else {
        n++;
      }
      out[at].net     = j;
      out[at].channel = WiFi.channel(i);
      out[at].rssi    = rssi;
      memcpy(out[at].bssid, WiFi.BSSID(i), 6);
      break;
    }
  }
  // strongest first (tiny N — insertion sort)
  for (int i = 1; i < n; i++) {
    ScanCandidate key = out[i];
    int j = i - 1;
    while (j >= 0 && out[j].rssi < key.rssi) { out[j + 1] = out[j]; j--; }
    out[j + 1] = key;
  }
  return n;
}

// Is the stored lease of `net` still OK to re-apply without DHCP? `why` gets
// the reason when it isn't (for the log line).
static bool leaseUsable(JsonObject net, const char*& why) {
  if ((net["ip"] | 0U) == 0)    { why = "no stored lease";      return false; }
  if (cfgLeaseMaxReuses == 0)   { why = "lease reuse disabled"; return false; }
  // Entries written before v1.3.0 have no reuse count: their lease may be
  // arbitrarily old (it was re-stored on every cached connect), so refresh it.
  if (!net.containsKey("uses")) { why = "legacy entry, lease age unknown"; return false; }
  if ((net["uses"] | 0U) >= cfgLeaseMaxReuses) { why = "lease reuse limit reached"; return false; }
  uint32_t t   = net["t"] | 0U;
  uint32_t now = (uint32_t)time(nullptr);
  if (cfgLeaseMaxAgeSecs && t > WIFI_CLOCK_VALID_EPOCH && now > WIFI_CLOCK_VALID_EPOCH &&
      now - t > cfgLeaseMaxAgeSecs) { why = "lease older than max age"; return false; }
  return true;
}

// L2/L3 reachability of the gateway: ARP for it and wait for the reply. A
// statically re-applied lease that the network no longer honours (DHCP
// snooping / dynamic ARP inspection on enterprise and guest WLANs, a subnet
// that was renumbered) gets association but no ARP answer, so this fails
// within timeoutMs. Doesn't depend on the gateway listening on any port.
static bool arpProbeGateway(IPAddress gw, uint32_t timeoutMs) {
  esp_netif_t* en = WiFi.STA.netif();
  struct netif* nif = en ? (struct netif*)esp_netif_get_netif_impl(en) : nullptr;
  if (!nif) return true;   // can't probe: don't fail the connection on it
  ip4_addr_t gwa;
  gwa.addr = (uint32_t)gw;
  unsigned long t0 = millis(), lastReq = 0;
  bool sent = false;
  while (millis() - t0 < timeoutMs) {
    if (abortNow()) return true;   // v1.4.0: cut short -- don't judge the lease on it
    if (!sent || millis() - lastReq >= 500) {
      LOCK_TCPIP_CORE();
      etharp_request(nif, &gwa);
      UNLOCK_TCPIP_CORE();
      lastReq = millis();
      sent = true;
    }
    delay(30);
    struct eth_addr*  ea  = nullptr;
    const ip4_addr_t* ipr = nullptr;
    LOCK_TCPIP_CORE();
    ssize_t idx = etharp_find_addr(nif, &gwa, &ea, &ipr);
    UNLOCK_TCPIP_CORE();
    if (idx >= 0) return true;
  }
  return false;
}

// End-to-end check against the project's own server (optional, see
// wifiConnectSetLeasePolicy): DNS through the lease's DNS server + a TCP
// connect to probeHost:probePort.
static bool hostProbe() {
  IPAddress addr;
  unsigned long t0 = millis();
  if (!WiFi.hostByName(cfgProbeHost.c_str(), addr)) {
    DBGF("[wifi] probe: DNS %s FAILED after %lums (dns=%s)\n", cfgProbeHost.c_str(),
         millis() - t0, WiFi.dnsIP().toString().c_str());
    return false;
  }
  unsigned long t1 = millis();
  WiFiClient c;
  bool ok = c.connect(addr, cfgProbePort, (int32_t)cfgProbeTimeoutMs);
  c.stop();
  DBGF("[wifi] probe: DNS %s=%s (%lums), TCP :%u %s (%lums)\n", cfgProbeHost.c_str(),
       addr.toString().c_str(), t1 - t0, (unsigned)cfgProbePort, ok ? "ok" : "FAILED",
       millis() - t1);
  return ok;
}

// Run right after a cached-lease connect: false = the lease is not usable here.
static bool probeLease() {
  IPAddress gw = WiFi.gatewayIP();
  unsigned long t0 = millis();
  if ((uint32_t)gw != 0) {
    bool ok = arpProbeGateway(gw, cfgProbeTimeoutMs);
    DBGF("[wifi] probe: gateway %s ARP %s (%lums)\n", gw.toString().c_str(),
         ok ? "ok" : "NO REPLY", millis() - t0);
    if (!ok) return false;
  }
  if (abortNow()) return true;   // v1.4.0: aborted -- don't judge the lease
  if (cfgProbeHost.length() && !hostProbe()) return abortNow();   // a probe cut short by an abort isn't a verdict
  return true;
}

static boolean connectCandidate(JsonArray nets, const ScanCandidate& c) {
  JsonObject net = nets[c.net];
  const char* ssid = net["ssid"] | "";
  const char* pass = net["pass"] | "";

  // DHCP skip: reuse the last lease, but only for the last-successful network
  // (index 0) — the lease belongs to that router — and only while it is young
  // enough (leaseUsable). The cached lease is then verified by probeLease()
  // and replaced by a DHCP connect if the network doesn't honour it.
  const char* why = "not the last-successful network";
  bool cachedIp = (c.net == 0) && leaseUsable(net, why);
  uint32_t uses = net["uses"] | 0U;
  if (cachedIp) {
    IPAddress ip((uint32_t)(net["ip"] | 0U));
    WiFi.config(ip, IPAddress((uint32_t)(net["gw"] | 0U)),
                IPAddress((uint32_t)(net["sn"] | 0U)), IPAddress((uint32_t)(net["dns"] | 0U)));
    DBGF("[wifi] S1 targeted connect ssid=%s ch=%d rssi=%d (cached IP %s, DHCP skipped, reuse %u/%u)\n",
         ssid, (int)c.channel, (int)c.rssi, ip.toString().c_str(),
         (unsigned)(uses + 1), (unsigned)cfgLeaseMaxReuses);
  } else {
    useDhcp();
    DBGF("[wifi] S1 targeted connect ssid=%s ch=%d rssi=%d (DHCP: %s)\n",
         ssid, (int)c.channel, (int)c.rssi, why);
  }

  WiFi.begin(ssid, pass, c.channel, c.bssid, true);
  boolean ok = waitConnect(cfgS1TimeoutMs);
  if (ok && cachedIp && !probeLease()) {
    // Associated, but the network doesn't route for this address. Forget the
    // lease (persisted now, so even a total failure below can't bring it back
    // next boot) and redo this same AP with DHCP; recordSuccess() then stores
    // the fresh lease.
    DBGLN(F("[wifi] S1 cached lease unusable on this network -> dropping it, reconnecting with DHCP"));
    forgetLease(ssid);
    net["ip"] = 0U;
    resetSta();
    useDhcp();
    cachedIp = false;
    WiFi.begin(ssid, pass, c.channel, c.bssid, true);
    ok = waitConnect(cfgS2TimeoutMs);   // association + DHCP: the longer budget
    DBGF("[wifi] S1 DHCP reconnect %s\n", ok ? "ok" : "FAILED");
  }
  if (!ok) {
    resetSta();
    if (cachedIp) useDhcp();   // the static config must not leak into the next attempt
  }
  sLeaseCached = ok && cachedIp;
  sLeaseUses   = sLeaseCached ? (uint16_t)(uses + 1) : 0;
  return ok;
}

// S1 — fast connect using a known BSSID + channel (no scan).
static boolean connectBssid(const char* ssid, const char* pass, int channel, const char* bssidStr) {
  uint8_t bssid[6];
  if (channel <= 0 || !parseBssid(bssidStr, bssid)) return false;
  DBGF("[wifi] S1 fast connect ssid=%s ch=%d bssid=%s\n", ssid, channel, bssidStr);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass, channel, bssid);
  return waitConnect(cfgS1TimeoutMs);
}

// S2 — connect by SSID + passphrase only (normal scan + join).
static boolean connectSsid(const char* ssid, const char* pass) {
  DBGF("[wifi] S2 connect ssid=%s\n", ssid);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
  return waitConnect(cfgS2TimeoutMs);
}

// S3 — WiFiMulti picks the strongest reachable network among all stored ones.
static boolean connectMulti(JsonArray nets) {
  if (nets.size() == 0) return false;
  DBGF("[wifi] S3 WiFiMulti over %u network(s)\n", (unsigned)nets.size());
  WiFiMulti multi;
  for (JsonObject n : nets) {
    const char* ssid = n["ssid"] | "";
    const char* pass = n["pass"] | "";
    if (strlen(ssid)) multi.addAP(ssid, pass);
  }
  WiFi.mode(WIFI_STA);
  return multi.run(cfgMultiTimeoutMs) == WL_CONNECTED;
}

// S4 — WiFiManager configuration portal. Title = product name; menu reduced to
// "Configure WiFi" only (no Restart / Exit).
// directPortal: open the hotspot immediately via startConfigPortal — skips
// WiFiManager's own reconnect attempt to its saved credentials (used when the
// pre-scan already established that no known network is in range).

// Number of printf conversions in a template ("%%" is a literal, not one).
static int countConversions(const char* t) {
  int n = 0;
  for (const char* p = t; *p; ++p) {
    if (*p != '%') continue;
    if (p[1] == '%') { ++p; continue; }
    ++n;
  }
  return n;
}

// Single source of truth for the hotspot SSID, shared by the portal itself and
// by the public wifiConnectApName() getter.
static void buildApName(const char* productName, char* out, size_t outLen) {
  unsigned char mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA); // reads from eFuse, no WiFi driver needed
  const char* t = cfgApTemplate.c_str();
  if (countConversions(t) == 4) {
    // "%s" + three byte conversions: the LAST three MAC bytes (NIC-specific
    // half) -- a short SSID that does not reveal the full MAC (v1.5.0).
    snprintf(out, outLen, t, productName, mac[3], mac[4], mac[5]);
  } else {
    snprintf(out, outLen, t, productName,
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  }
}

String wifiConnectApName(const char* productName) {
  char buf[sizeof(apId)];
  buildApName(productName, buf, sizeof(buf));
  return String(buf);
}

String wifiConnectApPass() {
  return cfgApPass;
}

static boolean connectPortal(const char* productName, bool directPortal) {
  // apId is a static buffer, not a temporary: WiFiManager holds the pointer.
  buildApName(productName, apId, sizeof(apId));

  wm.setConfigPortalBlocking(false);
  std::vector<const char*> menu = {"wifi"}; // only "Configure WiFi"
  wm.setMenu(menu);
  wm.setTitle(productName);                  // popup window title
  wm.setClass("invert");                     // dark theme

  for (int i = 0; i < paramCount; i++) wm.addParameter(paramObjs[i]);

  DBGF("[wifi] S4 WiFiManager portal AP=%s%s\n", apId,
       directPortal ? " (direct — skipping WiFiManager reconnect)" : "");
  bool submitted;
  if (directPortal) {
    // Non-blocking: brings the AP up and returns; the wait loop below serves it
    submitted = wm.startConfigPortal(apId, cfgApPass.c_str());
  } else {
    submitted = wm.autoConnect(apId, cfgApPass.c_str());
  }
  if (submitted) {
    for (int i = 0; i < paramCount; i++) saveParamValue(paramIds[i].c_str(), paramObjs[i]->getValue());
    return true;
  }

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED &&
         (cfgPortalTimeoutSecs == 0 || (millis() - start) / 1000 < cfgPortalTimeoutSecs)) {
    wm.process();
    if (cbWaiting) cbWaiting();
  }
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected) {
    for (int i = 0; i < paramCount; i++) saveParamValue(paramIds[i].c_str(), paramObjs[i]->getValue());
  }
  return connected;
}

// ── Public API ────────────────────────────────────────────────────────────────

boolean autoConnect(const char* productName, uint8_t stageMask) {
  DynamicJsonDocument doc(WIFI_JSON_CAPACITY);
  loadNetworks(doc);
  JsonArray nets = doc["networks"].as<JsonArray>();
  bool haveStored = nets.size() > 0;
  sLeaseCached = false;   // only connectCandidate() can set it
  sAborted     = false;   // v1.4.0
  sLeaseUses   = 0;

  // ── Algorithm overview (logged so the staged flow is traceable on serial) ──
  DBGLN(F("[wifi] ===== staged connect ====="));
  DBGF("[wifi] stages enabled: S1-bssid=%d S2-ssid=%d S3-multi=%d S4-portal=%d\n",
       (stageMask & WIFI_STAGE_BSSID) ? 1 : 0, (stageMask & WIFI_STAGE_SSID) ? 1 : 0,
       (stageMask & WIFI_STAGE_MULTI) ? 1 : 0, (stageMask & WIFI_STAGE_PORTAL) ? 1 : 0);
  DBGF("[wifi] stored networks: %u (last-successful first)\n", (unsigned)nets.size());
  for (unsigned i = 0; i < nets.size(); i++) {
    DBGF("[wifi]   [%u] ssid=\"%s\" ch=%d bssid=%s lease=%s uses=%d\n", i,
         (const char*)(nets[i]["ssid"] | ""), (int)(nets[i]["channel"] | 0),
         (const char*)(nets[i]["bssid"] | "-"),
         IPAddress((uint32_t)(nets[i]["ip"] | 0U)).toString().c_str(),
         nets[i].containsKey("uses") ? (int)(nets[i]["uses"] | 0) : -1);
  }

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);   // modem sleep slows association and first packets

  // S0 pre-scan. Three outcomes:
  //  - scan OK, stored SSID(s) visible → targeted connect from the scan's own
  //    BSSID/channel (strongest first); legacy cached-BSSID/SSID stages are
  //    redundant then and are skipped.
  //  - scan OK, nothing visible → S1–S3 are doomed, go straight to the portal
  //    (opened direct, without WiFiManager retrying its own credentials).
  //  - scan FAILED (transient — common right after a mode change) → retry up
  //    to WIFI_SCAN_MAX_ATTEMPTS; if it still fails, fall back to the legacy
  //    chain. A failed scan is NOT "nothing in range": treating it that way
  //    sent devices to the portal while standing next to their router.
  bool storedVisible = haveStored;
  ScanCandidate candidates[WIFI_TARGET_MAX_CANDIDATES];
  int candidateCount = -1;   // -1 = no usable scan (legacy chain applies)
  if (cfgScanFirst && haveStored && (stageMask & (WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI))) {
    unsigned long scanStart = millis();
    int found = -1;
    for (int attempt = 1; attempt <= WIFI_SCAN_MAX_ATTEMPTS && found < 0 && !abortNow(); attempt++) {
      WiFi.scanDelete();
      found = WiFi.scanNetworks();
      if (found < 0) {
        DBGF("[wifi] S0 scan attempt %d failed (%d)\n", attempt, found);
        if (!abortNow()) delay(500);   // v1.4.0: no retry pause once aborted (e.g. esp_wifi_scan_stop())
      }
    }
    if (found >= 0) {
      candidateCount = collectCandidates(nets, found, candidates, WIFI_TARGET_MAX_CANDIDATES);
      DBGF("[wifi] S0 scan: %d network(s) in %lums — %d stored candidate(s)\n",
           found, millis() - scanStart, candidateCount);
    } else {
      DBGLN(F("[wifi] S0 scan kept failing — falling back to the legacy chain"));
    }
    WiFi.scanDelete();
    if (candidateCount == 0) {
      DBGLN(F("[wifi] S0: skipping S1-S3 (no stored SSID in range)"));
      stageMask &= ~(WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI);
      storedVisible = false;
    }
  }

  boolean connected = false;
  String  okSsid, okPass;

  if (candidateCount > 0) {
    // S1 — targeted connects from the scan, strongest AP first.
    if (stageMask & (WIFI_STAGE_BSSID | WIFI_STAGE_SSID)) {
      for (int c = 0; c < candidateCount && !connected && !abortNow(); c++) {
        if (connectCandidate(nets, candidates[c])) {
          connected = true;
          okSsid = nets[candidates[c].net]["ssid"].as<String>();
          okPass = nets[candidates[c].net]["pass"].as<String>();
          DBGLN(F("[wifi] S1 SUCCESS"));
        }
      }
      if (!connected) {
        DBGLN(F("[wifi] S1 targeted connects failed"));
        useDhcp();   // a cached-lease attempt must not leak into S3/S4
      }
    }
  } else if (candidateCount < 0) {
    // No usable scan — legacy chain against the cached targeting data.

    // S1 — fast connect to last-successful via cached BSSID + channel.
    if ((stageMask & WIFI_STAGE_BSSID) && !abortNow()) {
      if (!haveStored) {
        DBGLN(F("[wifi] S1 skipped — no stored network"));
      } else {
        DBGLN(F("[wifi] S1 BSSID fast-connect to last-successful network..."));
        JsonObject n = nets[0];
        if (connectBssid(n["ssid"] | "", n["pass"] | "", n["channel"] | 0, n["bssid"] | "")) {
          connected = true; okSsid = n["ssid"].as<String>(); okPass = n["pass"].as<String>();
          DBGLN(F("[wifi] S1 SUCCESS"));
        } else {
          DBGLN(F("[wifi] S1 failed (no bssid/channel stored, or AP moved/out of range)"));
        }
      }
    }

    // S2 — last-successful via SSID + passphrase (full scan + join).
    if (!connected && (stageMask & WIFI_STAGE_SSID) && !abortNow()) {
      if (!haveStored) {
        DBGLN(F("[wifi] S2 skipped — no stored network"));
      } else {
        DBGLN(F("[wifi] S2 SSID+pass connect to last-successful network..."));
        resetSta();
        JsonObject n = nets[0];
        if (connectSsid(n["ssid"] | "", n["pass"] | "")) {
          connected = true; okSsid = n["ssid"].as<String>(); okPass = n["pass"].as<String>();
          DBGLN(F("[wifi] S2 SUCCESS"));
        } else {
          DBGLN(F("[wifi] S2 failed"));
        }
      }
    }
  }

  // S3 — WiFiMulti picks the strongest reachable network among ALL stored ones.
  if (!connected && (stageMask & WIFI_STAGE_MULTI) && !abortNow()) {
    if (!haveStored) {
      DBGLN(F("[wifi] S3 skipped — no stored network"));
    } else {
      DBGLN(F("[wifi] S3 WiFiMulti across all stored networks..."));
      resetSta();
      if (connectMulti(nets)) {
        connected = true; okSsid = WiFi.SSID(); okPass = passForSsid(nets, okSsid);
        DBGF("[wifi] S3 SUCCESS — joined \"%s\"\n", okSsid.c_str());
      } else {
        DBGLN(F("[wifi] S3 failed"));
      }
    }
  }

  // S4 — WiFiManager portal (also tries WiFiManager's own stored credentials).
  // Read the credentials from the live connection rather than wm.getWiFiPass(),
  // which can return empty with the non-blocking portal — that would store a
  // blank passphrase and break S1/S2 reconnect to a portal-provisioned network.
  if (!connected && (stageMask & WIFI_STAGE_PORTAL) && !abortNow()) {
    DBGLN(F("[wifi] S4 WiFiManager portal (last resort — needs a user)..."));
    // No stored network in range (or none stored at all): open the hotspot
    // immediately — don't let WiFiManager retry its own saved credentials
    if (connectPortal(productName, !storedVisible)) {
      connected = true; okSsid = WiFi.SSID(); okPass = WiFi.psk();
      DBGF("[wifi] S4 SUCCESS — provisioned \"%s\"\n", okSsid.c_str());
    } else {
      DBGLN(F("[wifi] S4 failed (portal timed out)"));
    }
  } else if (!connected) {
    DBGLN(F("[wifi] S4 portal disabled by stageMask — no user interaction available"));
  }

  if (connected) {
    DBGF("[wifi] RESULT: connected to \"%s\" (ch=%d) — saving as last-successful\n",
         okSsid.c_str(), WiFi.channel());
    DBGF("[wifi] %s\n", wifiConnectNetInfo().c_str());
    recordSuccess(okSsid, okPass);
  } else {
    DBGLN(F("[wifi] RESULT: all enabled stages failed — not connected"));
  }
  DBGLN(F("[wifi] ============================"));
  if (cbDone) cbDone(connected);
  return connected;
}

void autoConnectDeleteAllCredentials() {
  Preferences prefs;
  prefs.begin(cfgNvsNamespace.c_str(), false);
  prefs.clear();
  prefs.end();
  wm.resetSettings();
  DBGLN(F("[wifi] cleared stored networks (NVS + WiFiManager)"));
}

int wifiConnectListSsids(String* out, int max) {
  if (!out || max <= 0) return 0;
  DynamicJsonDocument doc(WIFI_JSON_CAPACITY);
  loadNetworks(doc);
  JsonArray nets = doc["networks"].as<JsonArray>();
  int n = 0;
  for (JsonObject e : nets) {
    if (n >= max) break;
    out[n++] = e["ssid"].as<String>();
  }
  return n;
}

bool wifiConnectGetLast(String& ssid, uint8_t& channel, IPAddress& ip, IPAddress& gw) {
  DynamicJsonDocument doc(WIFI_JSON_CAPACITY);
  loadNetworks(doc);
  JsonArray nets = doc["networks"].as<JsonArray>();
  if (nets.size() == 0) return false;
  JsonObject e = nets[0];
  ssid    = e["ssid"].as<String>();
  channel = e["channel"] | 0;
  ip      = IPAddress((uint32_t)(e["ip"] | 0));
  gw      = IPAddress((uint32_t)(e["gw"] | 0));
  return true;
}

// ── Cached-lease policy / recovery (v1.3.0) ──────────────────────────────────

void wifiConnectSetLeasePolicy(uint16_t maxReuses, uint32_t maxAgeSecs,
                               const char* probeHost, uint16_t probePort,
                               uint32_t probeTimeoutMs) {
  cfgLeaseMaxReuses  = maxReuses;
  cfgLeaseMaxAgeSecs = maxAgeSecs;
  cfgProbeHost       = probeHost ? probeHost : "";
  cfgProbePort       = probePort;
  cfgProbeTimeoutMs  = probeTimeoutMs;
}

bool wifiConnectLeaseWasCached() {
  return WiFi.status() == WL_CONNECTED && sLeaseCached;
}

void wifiConnectForgetLease() {
  forgetLease(nullptr);
}

bool wifiConnectRenewLease() {
  if (WiFi.status() != WL_CONNECTED) return false;
  String ssid = WiFi.SSID();
  String pass = WiFi.psk();
  if (ssid.length() == 0) return false;
  if (pass.length() == 0) {   // the non-blocking portal path can leave psk() empty
    DynamicJsonDocument doc(WIFI_JSON_CAPACITY);
    loadNetworks(doc);
    pass = passForSsid(doc["networks"].as<JsonArray>(), ssid);
  }
  uint8_t bssid[6];
  bool    haveBssid = WiFi.BSSID() != nullptr;
  if (haveBssid) memcpy(bssid, WiFi.BSSID(), 6);
  int32_t channel = WiFi.channel();

  DBGF("[wifi] renew lease: was %s -> reconnecting \"%s\" with DHCP\n",
       wifiConnectNetInfo().c_str(), ssid.c_str());
  forgetLease(ssid.c_str());
  resetSta();
  useDhcp();
  sLeaseCached = false;
  sLeaseUses   = 0;
  WiFi.begin(ssid.c_str(), pass.c_str(), channel, haveBssid ? bssid : nullptr, true);
  bool ok = waitConnect(cfgS2TimeoutMs);
  if (!ok) {   // the AP may have changed channel/BSSID meanwhile: plain SSID join
    resetSta();
    WiFi.begin(ssid.c_str(), pass.c_str());
    ok = waitConnect(cfgS2TimeoutMs);
  }
  if (ok) {
    recordSuccess(ssid, pass);
    DBGF("[wifi] renew lease: ok, %s\n", wifiConnectNetInfo().c_str());
  } else {
    DBGLN(F("[wifi] renew lease: FAILED (not connected)"));
  }
  return ok;
}

String wifiConnectNetInfo() {
  if (WiFi.status() != WL_CONNECTED) return String("wifi=not-connected");
  char buf[200];
  snprintf(buf, sizeof(buf), "ssid=%s ip=%s gw=%s sn=%s dns=%s rssi=%d lease=%s",
           WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
           WiFi.gatewayIP().toString().c_str(), WiFi.subnetMask().toString().c_str(),
           WiFi.dnsIP().toString().c_str(), (int)WiFi.RSSI(),
           sLeaseCached ? "cached" : "dhcp");
  String out(buf);
  if (sLeaseCached) { out += "(reuse "; out += sLeaseUses; out += ")"; }
  return out;
}

// ── Abort check (v1.4.0) ─────────────────────────────────────────────────────

void wifiConnectSetAbortCheck(bool (*shouldAbort)()) {
  cbAbort = shouldAbort;
}

bool wifiConnectAborted() {
  return sAborted;
}
