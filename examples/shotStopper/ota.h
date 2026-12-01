// Over-the-air updates and Wi-Fi setup; see FORK.md ("Updates over Wi-Fi").
//
// At power-on a background task joins Wi-Fi, fetches the signed manifest from UPDATE_HOST, and
// writes a newer build into the unused app slot. It never reboots: the next power-on starts the
// new build, and the bootloader goes back to the old one if the new one never gets marked valid.
// The machine always wins: a paddle shot or hub run aborts the check (it tries again next time).
// Wi-Fi credentials come over Improv (serial any time, BLE in the first minutes after power-on).
//
// Included by shotStopper.ino after its globals (shot, remote, paddleOn(), bleClients ...).

#pragma push_macro("N")             // the sketch's N (trend points) clashes with names in these headers
#undef N
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_core_dump.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#pragma pop_macro("N")
#include "version.h"
#if __has_include("secrets.h")
#include "secrets.h"                   // UPDATE_HOST, git-ignored (see secrets.example.h)
#endif
#ifndef UPDATE_HOST
#define UPDATE_HOST ""                 // no host: no update checks
#endif

#define UPDATE_DIR "/shotstopper/"
#define UPDATE_PRODUCT "shotstopper"
#define UPDATE_START_DELAY_MS 3000     // let BLE and the first scale scan settle
#define WIFI_CONNECT_MS 20000
#define HTTP_TIMEOUT_MS 15000
#define MANIFEST_MAX 1024
#define HEAP_MIN_WIFI 80000            // free heap needed to start Wi-Fi at all
#define HEAP_MIN_TLS 50000             // free heap after Wi-Fi is up, to try HTTPS
#define BLOCK_MIN_TLS 24000            // largest free block for the TLS buffers
#define VALID_AFTER_MS 5000            // a new build is kept after this long in loop(), whatever its
                                       // update check does (a crash there must not roll it back)
#define IMPROV_BLE_WINDOW_MS (10UL * 60 * 1000) // BLE Wi-Fi setup only right after power-on

// Let's Encrypt roots (ISRG Root X1 until 2035, X2 until 2040). Only the root is pinned, so
// certificate renewals and new intermediates need no firmware change. The images are signed, so
// TLS only hides what is downloaded; HTTP is the fallback.
static const char UPDATE_CA[] =
"-----BEGIN CERTIFICATE-----\n"
"MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw\n"
"TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh\n"
"cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4\n"
"WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu\n"
"ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY\n"
"MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc\n"
"h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+\n"
"0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U\n"
"A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW\n"
"T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH\n"
"B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC\n"
"B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv\n"
"KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn\n"
"OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn\n"
"jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw\n"
"qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI\n"
"rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV\n"
"HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq\n"
"hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL\n"
"ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ\n"
"3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK\n"
"NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5\n"
"ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur\n"
"TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC\n"
"jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc\n"
"oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq\n"
"4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA\n"
"mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d\n"
"emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=\n"
"-----END CERTIFICATE-----\n"
"-----BEGIN CERTIFICATE-----\n"
"MIICGzCCAaGgAwIBAgIQQdKd0XLq7qeAwSxs6S+HUjAKBggqhkjOPQQDAzBPMQsw\n"
"CQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJuZXQgU2VjdXJpdHkgUmVzZWFyY2gg\n"
"R3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBYMjAeFw0yMDA5MDQwMDAwMDBaFw00\n"
"MDA5MTcxNjAwMDBaME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBT\n"
"ZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgyMHYw\n"
"EAYHKoZIzj0CAQYFK4EEACIDYgAEzZvVn4CDCuwJSvMWSj5cz3es3mcFDR0HttwW\n"
"+1qLFNvicWDEukWVEYmO6gbf9yoWHKS5xcUy4APgHoIYOIvXRdgKam7mAHf7AlF9\n"
"ItgKbppbd9/w+kHsOdx1ymgHDB/qo0IwQDAOBgNVHQ8BAf8EBAMCAQYwDwYDVR0T\n"
"AQH/BAUwAwEB/zAdBgNVHQ4EFgQUfEKWrt5LSDv6kviejM9ti6lyN5UwCgYIKoZI\n"
"zj0EAwMDaAAwZQIwe3lORlCEwkSHRhtFcP9Ymd70/aTSVaYgLXTWNLxBo1BfASdW\n"
"tL4ndQavEi51mI38AjEAi/V3bNTIZargCyzuFJ0nN6T5U6VR5CmD1/iQMVtCnwr1\n"
"/q4AaOeMSQ+2b1tbFfLn\n"
"-----END CERTIFICATE-----\n";

// Release signing key (ECDSA P-256), public half. The private key never goes into the repo.
static const char UPDATE_PUBKEY[] =
"-----BEGIN PUBLIC KEY-----\n"
"MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEZNKk08YjFH5K4g4q0OcX0S4i39It\n"
"anUiy3Kl8lYp2voGRvEvQoozEBS5ych0PoRWPXWCTSEaOCw83dXvX8/sjA==\n"
"-----END PUBLIC KEY-----\n";

// 0xFF19 update state (byte 6)
typedef enum {
  UP_IDLE = 0, UP_CHECKING = 1, UP_DOWNLOADING = 2, UP_STAGED = 3, UP_CURRENT = 4,
  UP_NO_WIFI = 5, UP_WIFI_FAILED = 6, UP_SERVER = 7, UP_BAD_MANIFEST = 8,
  UP_DOWNLOAD_FAILED = 9, UP_ABORTED = 10, UP_LOW_MEMORY = 11, UP_SKIPPED = 12
} UPSTATE;
#define UPF_WIFI_SET 0x01   // credentials stored
#define UPF_HTTPS 0x02      // the last manifest came over HTTPS (0 = HTTP fallback)
#define UPF_IMPROV_BLE 0x04 // BLE Wi-Fi setup window open

// Shared between loop() (core 1) and the update task (core 0)
volatile uint8_t upState = UP_IDLE, upProgress = 0, upFlags = 0;
// 0xFF19 byte 15: why this boot happened (esp_reset_reason, low 4 bits) and how far the previous
// boot's update check got if it did not finish (high 4 bits, CS_*; 0 = it finished or never ran).
uint8_t upBootInfo = 0;
// Steps of a check, saved in NVS before each one, so a restart in the middle names the step
enum { CS_NONE = 0, CS_START = 1, CS_WIFI = 2, CS_MANIFEST = 3, CS_SIGNED = 4, CS_DOWNLOAD = 5, CS_WIFI_OFF = 6 };
static void checkStep(uint8_t s){
  Preferences p; p.begin("ota", false); p.putUChar("step", s); p.end();
  Serial.printf("update: step %d\n", s);
}
volatile bool upAbort = false;      // set by loop() while the machine is in use
volatile bool upCheckDone = false;  // first check of this power-on finished (any result)
volatile uint32_t upStaged = 0, upBlocked = 0;
// Improv -> task: credentials to test and store; result 1 = ok, 2 = failed
char provSsid[33], provPass[65];
volatile bool provRequest = false;
volatile uint8_t provResult = 0;

// 0xFF19 v2: build(4) staged(4) blocked(4) state progress flags 0 freeHeap(4) minFreeHeap(4), LE.
// Up to 3.3.1 it was 18 bytes with 16-bit builds; clients tell the two apart by length.
#define UPDATE_STATUS_LEN 24
#define UPDATE_STATUS_KEY 16              // bytes 0-15: a change there notifies, heap bytes ride along
BLECharacteristic updateCharacteristic("0xFF19", BLERead | BLENotify, UPDATE_STATUS_LEN, true);
// 0xFF1B: the last crash the chip saved to its core dump partition (read only, 104 bytes, LE), see
// FORK.md. Read once at boot; a new crash replaces it.
#define CRASH_INFO_LEN 104
BLECharacteristic crashCharacteristic("0xFF1B", BLERead, CRASH_INFO_LEN, true);

static void crashSetup(){
  uint8_t v[CRASH_INFO_LEN] = {0};
  esp_core_dump_summary_t* d = (esp_core_dump_summary_t*)calloc(1, sizeof(esp_core_dump_summary_t));
  if(d && esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(d) == ESP_OK){
    uint32_t depth = min(d->exc_bt_info.depth, (uint32_t)16);
    v[0] = 1; v[1] = depth; v[2] = d->exc_bt_info.corrupted;
    memcpy(&v[4], &d->exc_pc, 4);
    memcpy(&v[8], &d->ex_info.exc_cause, 4);
    memcpy(&v[12], &d->ex_info.exc_vaddr, 4);
    memcpy(&v[16], d->exc_task, 16);
    memcpy(&v[32], d->app_elf_sha256, 8);
    memcpy(&v[40], d->exc_bt_info.bt, depth * 4);
    Serial.printf("last crash: task %.16s, pc 0x%08lx, cause %lu, build %.8s\n", d->exc_task,
                  (unsigned long)d->exc_pc, (unsigned long)d->ex_info.exc_cause, (const char*)d->app_elf_sha256);
  }
  free(d);
  crashCharacteristic.writeValue(v, CRASH_INFO_LEN);
}

// UPDATE TASK ---------------------------------------------------------------
static void netLog(const char* s){ Serial.printf("update: %s\n", s); }  // whole lines only

static bool wifiJoin(const char* ssid, const char* pass){
  WiFi.persistent(false);           // credentials live in our own NVS namespace
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("shotstopper");
  WiFi.begin(ssid, pass);
  unsigned long t0 = millis();
  while(WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_CONNECT_MS && !upAbort) vTaskDelay(100);
  return WiFi.status() == WL_CONNECTED;
}

// Turning Wi-Fi off releases the DHCP address, and lwIP then aborts every TCP connection still
// open, from the sys_evt task. With a connection still closing, that freed a pbuf twice: assert in
// pbuf_free, abort (core dump of 3.3.4, 2026-12-01: dhcp_release_and_stop -> netif_set_addr ->
// tcp_abort -> pbuf_free). So connections are never kept for reuse (httpOpen), and they get time
// to close before the address goes; then Wi-Fi stops.
#define WIFI_SETTLE_MS 1000
static void wifiOff(){
  vTaskDelay(pdMS_TO_TICKS(WIFI_SETTLE_MS));   // the closed connections finish closing
  WiFi.disconnect(false);                      // leave the network first, Wi-Fi still on
  unsigned long t0 = millis();
  while(WiFi.status() == WL_CONNECTED && millis() - t0 < WIFI_SETTLE_MS) vTaskDelay(pdMS_TO_TICKS(50));
  vTaskDelay(pdMS_TO_TICKS(200));
  WiFi.mode(WIFI_OFF);
}

// Flat JSON only: "key":"string" or "key":number
static bool jsonGet(const String& j, const char* key, char* out, size_t n){
  String k = String("\"") + key + "\"";
  int i = j.indexOf(k);
  if(i < 0) return false;
  i = j.indexOf(':', i + k.length());
  if(i < 0) return false;
  i++;
  while(i < (int)j.length() && (j[i] == ' ' || j[i] == '\t' || j[i] == '\n' || j[i] == '\r')) i++;
  size_t o = 0;
  if(i < (int)j.length() && j[i] == '"'){
    for(i++; i < (int)j.length() && j[i] != '"'; i++){
      if(j[i] == '\\' || o + 1 >= n) return false;
      out[o++] = j[i];
    }
    if(i >= (int)j.length()) return false;
  }else{
    for(; i < (int)j.length() && isdigit((unsigned char)j[i]); i++){
      if(o + 1 >= n) return false;
      out[o++] = j[i];
    }
  }
  out[o] = 0;
  return o > 0;
}

static bool hexDecode(const char* h, uint8_t* out, size_t max, size_t* len){
  size_t n = strlen(h);
  if(n % 2 || n / 2 > max) return false;
  for(size_t i = 0; i < n / 2; i++){
    char b[3] = {h[2 * i], h[2 * i + 1], 0};
    if(!isxdigit((unsigned char)b[0]) || !isxdigit((unsigned char)b[1])) return false;
    out[i] = strtoul(b, NULL, 16);
  }
  *len = n / 2;
  return true;
}

static bool signatureOk(const String& msg, const char* sigHex){
  uint8_t sig[80], hash[32];
  size_t sigLen;
  if(!hexDecode(sigHex, sig, sizeof(sig), &sigLen)) return false;
  if(mbedtls_sha256((const unsigned char*)msg.c_str(), msg.length(), hash, 0) != 0) return false;
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  bool ok = mbedtls_pk_parse_public_key(&pk, (const unsigned char*)UPDATE_PUBKEY, sizeof(UPDATE_PUBKEY)) == 0
         && mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), sig, sigLen) == 0;
  mbedtls_pk_free(&pk);
  return ok;
}

// A host is "host[:port]" (HTTPS, plain HTTP as fallback) or "http://host[:port]" (plain HTTP
// only, e.g. a server on the LAN). Either way the signature is what makes an image trusted.
static bool hostPlainHttp(const char* h){ return strncmp(h, "http://", 7) == 0; }
static const char* hostName(const char* h){ return h + (hostPlainHttp(h) ? 7 : 0); }
// GET https?://UPDATE_HOST UPDATE_DIR file. Returns the HTTP status, or <= 0 on failure.
static int httpOpen(HTTPClient& http, NetworkClient& tcp, NetworkClientSecure& tls, bool https, const char* file){
  String url = String(https ? "https://" : "http://") + hostName(UPDATE_HOST) + UPDATE_DIR + file;
  http.setReuse(false);             // no connection left open for later (see wifiOff)
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  if(https){
    tls.setCACert(UPDATE_CA);
    tls.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);
    if(!http.begin(tls, url)) return -1;
  }else{
    if(!http.begin(tcp, url)) return -1;
  }
  return http.GET();
}

// The manifest into `manifest`, over HTTPS first unless the host is "http://".
static void fetchManifest(String& manifest, bool& https){
  https = !hostPlainHttp(UPDATE_HOST) && ESP.getFreeHeap() >= HEAP_MIN_TLS && ESP.getMaxAllocHeap() >= BLOCK_MIN_TLS;
  for(int attempt = 0; attempt < 2 && !manifest.length() && !upAbort; attempt++){
    if(attempt == 1){
      if(!https) break;
      https = false;                // HTTPS failed: the signature still protects the image
      netLog("HTTPS failed, trying HTTP");
    }
    HTTPClient http; NetworkClient tcp; NetworkClientSecure tls;
    int code = httpOpen(http, tcp, tls, https, "manifest.json");
    if(code == 200 && http.getSize() > 0 && http.getSize() <= MANIFEST_MAX) manifest = http.getString();
    http.end();
  }
}

// One check: manifest, then the image. Wi-Fi must be up.
static void checkAndDownload(){
  String manifest;
  bool https = false;
  fetchManifest(manifest, https);
  if(manifest.length()) checkStep(CS_MANIFEST);
  if(upAbort){ upState = UP_ABORTED; return; }
  if(!manifest.length()){ upState = UP_SERVER; return; }
  if(https) upFlags |= UPF_HTTPS; else upFlags &= ~UPF_HTTPS;

  char product[24], build[12], version[32], file[48], size[12], sha[65], sig[150];
  if(!jsonGet(manifest, "product", product, sizeof product) || !jsonGet(manifest, "build", build, sizeof build)
  || !jsonGet(manifest, "version", version, sizeof version) || !jsonGet(manifest, "file", file, sizeof file)
  || !jsonGet(manifest, "size", size, sizeof size) || !jsonGet(manifest, "sha256", sha, sizeof sha)
  || !jsonGet(manifest, "sig", sig, sizeof sig)){
    netLog("manifest incomplete"); upState = UP_BAD_MANIFEST; return;
  }
  // Signed: product|build|version|file|size|sha256 (exactly as tools/ota-release.sh writes it)
  String signedPart = String(product) + "|" + build + "|" + version + "|" + file + "|" + size + "|" + sha;
  if(!signatureOk(signedPart, sig)){ netLog("bad signature"); upState = UP_BAD_MANIFEST; return; }
  checkStep(CS_SIGNED);
  for(const char* c = file; *c; c++){
    if(!isalnum((unsigned char)*c) && *c != '.' && *c != '-' && *c != '_'){ upState = UP_BAD_MANIFEST; return; }
  }
  uint32_t b = strtoul(build, NULL, 10), len = strtoul(size, NULL, 10);
  const esp_partition_t* slot = esp_ota_get_next_update_partition(NULL);
  if(strcmp(product, UPDATE_PRODUCT) || strlen(sha) != 64 || !slot || len == 0 || len > slot->size){
    netLog("manifest not for this device"); upState = UP_BAD_MANIFEST; return;
  }
  // The build must be the one its version gives, as the release script computes it
  if(b != fwBuildOf(version)){ netLog("build does not match the version"); upState = UP_BAD_MANIFEST; return; }
  Serial.printf("update: server has %s, running %s\n", version, FW_VERSION);
  if(b <= FW_BUILD || b == upBlocked){ upState = UP_CURRENT; return; }

  checkStep(CS_DOWNLOAD);
  upState = UP_DOWNLOADING;
  upProgress = 0;
  HTTPClient http; NetworkClient tcp; NetworkClientSecure tls;
  int code = httpOpen(http, tcp, tls, https, file);
  if(code != 200 || http.getSize() != (int)len || !Update.begin(len, U_FLASH)){
    http.end(); upState = UP_DOWNLOAD_FAILED; return;
  }
  mbedtls_sha256_context sc;
  mbedtls_sha256_init(&sc);
  mbedtls_sha256_starts(&sc, 0);
  NetworkClient* s = http.getStreamPtr();
  uint8_t buf[1024];
  uint32_t got = 0;
  unsigned long last = millis();
  bool failed = false;
  while(got < len && !failed){
    if(upAbort){ failed = true; break; }
    int a = s->available();
    if(a > 0){
      int r = s->readBytes(buf, min((uint32_t)min(a, (int)sizeof(buf)), len - got));
      if(r <= 0) continue;
      if(Update.write(buf, r) != (size_t)r){ failed = true; break; }
      mbedtls_sha256_update(&sc, buf, r);
      got += r;
      upProgress = (uint64_t)got * 100 / len;
      last = millis();
    }else if(!s->connected() || millis() - last > HTTP_TIMEOUT_MS){
      failed = true;
    }else{
      vTaskDelay(1);
    }
  }
  http.end();
  uint8_t hash[32];
  mbedtls_sha256_finish(&sc, hash);
  mbedtls_sha256_free(&sc);
  char hex[65];
  for(int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", hash[i]);
  if(failed || got != len || strcasecmp(hex, sha) != 0){
    Update.abort();
    upState = upAbort ? UP_ABORTED : UP_DOWNLOAD_FAILED;
    netLog(upAbort ? "download aborted, the machine is in use" : "download failed or hash mismatch");
    return;
  }
  if(!Update.end()){                // checks the image and selects the slot for the next boot
    netLog("image rejected"); upState = UP_DOWNLOAD_FAILED; return;
  }
  Preferences p; p.begin("ota", false); p.putUInt("staged32", b); p.end();
  upStaged = b;
  upState = UP_STAGED;
  Serial.printf("update: %s staged, starts with the next power-on\n", version);
}

static void updateCheck(){
  if(!UPDATE_HOST[0]) return;       // built without an update host: state stays "not run"
  upAbort = false;
  upState = UP_CHECKING;
  Preferences w; w.begin("wifi", true);
  String ssid = w.getString("ssid", ""), pass = w.getString("pass", "");
  w.end();
  if(!ssid.length()){ upState = UP_NO_WIFI; return; }
  if(ESP.getFreeHeap() < HEAP_MIN_WIFI){ upState = UP_LOW_MEMORY; netLog("not enough memory, skipped"); return; }

  Preferences p; p.begin("ota", false);
  p.putBool("busy", true);          // cleared below; still set after a crash in here
  p.putUChar("step", CS_START);
  p.end();
  if(!wifiJoin(ssid.c_str(), pass.c_str())){
    upState = upAbort ? UP_ABORTED : UP_WIFI_FAILED;
  }else{
    checkStep(CS_WIFI);
    checkAndDownload();
  }
  checkStep(CS_WIFI_OFF);
  wifiOff();
  p.begin("ota", false); p.putBool("busy", false); p.putUChar("step", CS_NONE); p.end();
  Serial.printf("update: check done, state %d\n", upState);
}

static void updateTask(void*){
  // A staged build that is not running now was rolled back: never install it again.
  // (The keys are 32-bit since 3.3.2; the 16-bit ones of 3.3.1 and older are no longer read.)
  Preferences p; p.begin("ota", false);
  upBlocked = p.getUInt("blocked32", 0);
  uint32_t staged = p.getUInt("staged32", 0);
  if(staged && staged != FW_BUILD){
    upBlocked = staged;
    p.putUInt("blocked32", staged);
    p.remove("staged32");
    Serial.printf("update: build %lu was rolled back, blocked\n", (unsigned long)staged);
  }
  esp_reset_reason_t why = esp_reset_reason();
  uint8_t step = p.getUChar("step", CS_NONE);
  bool crashed = p.getBool("busy", false) && why != ESP_RST_POWERON;
  upBootInfo = (uint8_t)((crashed ? (step & 0x0F) : 0) << 4) | ((uint8_t)why & 0x0F);
  Serial.printf("update: reset reason %d, last check %s (step %d)\n", (int)why, crashed ? "did not finish" : "finished or not run", step);
  p.putBool("busy", false);
  p.putUChar("step", CS_NONE);
  p.end();

  vTaskDelay(UPDATE_START_DELAY_MS);
  if(crashed){
    upState = UP_SKIPPED;           // the last check crashed: skip one power-on
    netLog("last check did not finish, skipped this time");
  }else{
    updateCheck();
  }
  upCheckDone = true;

  for(;;){
    if(provRequest){
      if(WiFi.getMode() != WIFI_OFF) wifiOff();
      upAbort = false;                // was set to stop a running check for this
      bool ok = wifiJoin(provSsid, provPass);
      if(ok){
        Preferences w; w.begin("wifi", false);
        w.putString("ssid", provSsid); w.putString("pass", provPass);
        w.end();
        upFlags |= UPF_WIFI_SET;
      }
      wifiOff();
      memset(provPass, 0, sizeof(provPass));
      provRequest = false;
      provResult = ok ? 1 : 2;
      netLog(ok ? "Wi-Fi saved" : "Wi-Fi test failed, not saved");
      if(ok && upState != UP_STAGED) updateCheck();   // first setup: check right away
    }
    vTaskDelay(100);
  }
}

// IMPROV (Wi-Fi setup) ------------------------------------------------------
// https://www.improv-wifi.com: serial over the USB port, BLE in the first minutes after power-on.
#define IMPROV_SVC "00467768-6228-2272-4663-277478268000"
enum { IS_STOPPED = 0, IS_AUTH_REQUIRED = 1, IS_AUTHORIZED = 2, IS_PROVISIONING = 3, IS_PROVISIONED = 4 };
enum { IE_NONE = 0, IE_INVALID_RPC = 1, IE_UNKNOWN_RPC = 2, IE_UNABLE_TO_CONNECT = 3, IE_NOT_AUTHORIZED = 4 };
enum { IC_WIFI = 1, IC_STATE = 2, IC_INFO = 3 };
#define IMPROV_RPC_MAX 128

BLEService improvService(IMPROV_SVC);
BLEByteCharacteristic improvStateChar("00467768-6228-2272-4663-277478268001", BLERead | BLENotify);
BLEByteCharacteristic improvErrorChar("00467768-6228-2272-4663-277478268002", BLERead | BLENotify);
BLECharacteristic improvRpcChar("00467768-6228-2272-4663-277478268003", BLEWrite | BLEWriteWithoutResponse, IMPROV_RPC_MAX);
BLECharacteristic improvResultChar("00467768-6228-2272-4663-277478268004", BLERead | BLENotify, IMPROV_RPC_MAX);
BLEByteCharacteristic improvCapsChar("00467768-6228-2272-4663-277478268005", BLERead);
uint8_t improvAdvData[6] = {IS_AUTHORIZED, 0, 0, 0, 0, 0};  // service data 0x4677: state, capabilities
uint8_t bleRpc[IMPROV_RPC_MAX + 4];
int bleRpcLen = 0;
unsigned long bleRpcAt = 0;
bool bleRpcReady = false;
uint8_t provBy = 0;                 // 1 serial, 2 BLE: who waits for the result

// [cmd][len][len s1][s1]...[trailing]: checksum for BLE, 0 for serial (as the reference SDK)
static int improvResponse(uint8_t* out, uint8_t cmd, const char* const* s, int n, bool checksum){
  int pos = 2;
  for(int i = 0; i < n; i++){
    int l = strlen(s[i]);
    if(pos + 1 + l + 1 > IMPROV_RPC_MAX) break;
    out[pos++] = l;
    memcpy(out + pos, s[i], l);
    pos += l;
  }
  out[0] = cmd;
  out[1] = pos - 2;
  uint8_t c = 0;
  if(checksum) for(int i = 0; i < pos; i++) c += out[i];
  out[pos++] = c;
  return pos;
}

static void improvSerialSend(uint8_t type, const uint8_t* d, int n){
  uint8_t b[IMPROV_RPC_MAX + 16];
  int i = 0;
  b[i++] = '\n';                    // ends any half-written log line, so the client sees the header
  memcpy(b + i, "IMPROV", 6); i += 6;
  b[i++] = 1;                       // protocol version
  b[i++] = type;
  b[i++] = n;
  memcpy(b + i, d, n); i += n;
  uint8_t c = 0;
  for(int k = 1; k < i; k++) c += b[k];
  b[i++] = c;
  b[i++] = '\n';
  Serial.write(b, i);
}
static void improvSerialByte(uint8_t type, uint8_t v){ improvSerialSend(type, &v, 1); }

static const char* const improvInfo[] = {"ShotStopper (PULL)", FW_VERSION, "ESP32-S3", "shotStopper"};

static void improvBleState(uint8_t s){
  if(improvStateChar.value() != s) improvStateChar.writeValue(s);
  if(improvAdvData[0] != s){
    improvAdvData[0] = s;           // read by the next advertise()
    if(bleClients < MAX_BLE_CLIENTS) BLE.advertise();
  }
}
static void improvBleResult(uint8_t cmd, const char* const* s, int n){
  uint8_t r[IMPROV_RPC_MAX + 1];
  improvResultChar.writeValue(r, improvResponse(r, cmd, s, n, true));
}

static bool improvBleWindow(){ return millis() < IMPROV_BLE_WINDOW_MS; }

// One RPC from either transport: d = [cmd][len][data...] (checksum already checked)
static void improvRpc(uint8_t by, const uint8_t* d, int n){
  uint8_t cmd = d[0], len = d[1];
  if(n < 2 || len != n - 2){
    if(by == 1) improvSerialByte(2, IE_INVALID_RPC); else improvErrorChar.writeValue((uint8_t)IE_INVALID_RPC);
    return;
  }
  if(by == 1) improvSerialByte(2, IE_NONE); else improvErrorChar.writeValue((uint8_t)IE_NONE);
  if(cmd == IC_WIFI){
    uint8_t sl = len >= 1 ? d[2] : 0;
    uint8_t pl = (len >= sl + 2) ? d[3 + sl] : 0;
    if(len < 2 || sl == 0 || sl > 32 || pl > 64 || len != sl + pl + 2){
      if(by == 1) improvSerialByte(2, IE_INVALID_RPC); else improvErrorChar.writeValue((uint8_t)IE_INVALID_RPC);
      return;
    }
    if(by == 2 && !improvBleWindow()){ improvErrorChar.writeValue((uint8_t)IE_NOT_AUTHORIZED); return; }
    if(provRequest || provBy){         // one setup at a time
      if(by == 1) improvSerialByte(2, IE_UNKNOWN_RPC); else improvErrorChar.writeValue((uint8_t)IE_UNKNOWN_RPC);
      return;
    }
    memcpy(provSsid, d + 3, sl); provSsid[sl] = 0;
    memcpy(provPass, d + 4 + sl, pl); provPass[pl] = 0;
    provBy = by;
    provResult = 0;
    upAbort = true;                  // a running update check gives way
    provRequest = true;
    Serial.printf("improv: testing Wi-Fi \"%s\"\n", provSsid);
    if(by == 1) improvSerialByte(1, IS_PROVISIONING); else improvBleState(IS_PROVISIONING);
  }else if(cmd == IC_STATE && by == 1){
    bool set = upFlags & UPF_WIFI_SET;
    improvSerialByte(1, set ? IS_PROVISIONED : IS_AUTHORIZED);
    if(set){ uint8_t r[8]; improvSerialSend(4, r, improvResponse(r, IC_STATE, NULL, 0, false)); }
  }else if(cmd == IC_INFO){
    uint8_t r[IMPROV_RPC_MAX + 1];
    if(by == 1) improvSerialSend(4, r, improvResponse(r, IC_INFO, improvInfo, 4, false));
    else improvBleResult(IC_INFO, improvInfo, 4);
  }else{
    if(by == 1) improvSerialByte(2, IE_UNKNOWN_RPC); else improvErrorChar.writeValue((uint8_t)IE_UNKNOWN_RPC);
  }
}

// BLE writes can arrive in pieces (20-byte packets); collect until [cmd][len][data][checksum]
static void onImprovWrite(BLEDevice, BLECharacteristic c){
  int n = c.valueLength();
  if(millis() - bleRpcAt > 1000) bleRpcLen = 0;      // a stale partial command
  bleRpcAt = millis();
  if(bleRpcReady || bleRpcLen + n > (int)sizeof(bleRpc)){ bleRpcLen = 0; return; }
  memcpy(bleRpc + bleRpcLen, c.value(), n);
  bleRpcLen += n;
  if(bleRpcLen >= 3 && bleRpcLen >= bleRpc[1] + 3) bleRpcReady = true;
}

static void improvSerialPoll(){
  static uint8_t b[IMPROV_RPC_MAX + 12];
  static int pos = 0;
  static unsigned long at = 0;
  if(pos && millis() - at > 500) pos = 0;
  while(Serial.available()){
    uint8_t c = Serial.read();
    at = millis();
    if(pos < 6){
      if(c == (uint8_t)"IMPROV"[pos]) b[pos++] = c;
      else pos = (c == 'I') ? (b[0] = c, 1) : 0;
      continue;
    }
    b[pos++] = c;
    if(pos == 7 && c != 1){ pos = 0; continue; }       // version 1 only
    if(pos >= 9 && pos == 9 + b[8] + 1){                // header, type, len, data, checksum
      uint8_t sum = 0;
      for(int i = 0; i < pos - 1; i++) sum += b[i];
      if(sum != b[pos - 1]) improvSerialByte(2, IE_INVALID_RPC);
      else if(b[7] == 3) improvRpc(1, b + 9, b[8]);
      pos = 0;
    }else if(pos >= (int)sizeof(b)){
      pos = 0;
    }
  }
}

// Advertising: the Improv service and its service data must be in the advertisement itself
// (31 bytes: flags, 128-bit UUID, 0x4677 data). Name and 0x0FFE move to the scan response,
// which active scanners (the hub, phones) read together with it.
void setupAdvertising(BLEService& mainService){
  improvService.addCharacteristic(improvStateChar);
  improvService.addCharacteristic(improvErrorChar);
  improvService.addCharacteristic(improvRpcChar);
  improvService.addCharacteristic(improvResultChar);
  improvService.addCharacteristic(improvCapsChar);
  BLE.addService(improvService);
  improvStateChar.writeValue((uint8_t)IS_AUTHORIZED);
  improvErrorChar.writeValue((uint8_t)IE_NONE);
  improvCapsChar.writeValue((uint8_t)0);
  improvRpcChar.setEventHandler(BLEWritten, onImprovWrite);

  BLEAdvertisingData adv;
  adv.setAdvertisedServiceUuid(IMPROV_SVC);
  adv.setAdvertisedServiceData(0x4677, improvAdvData, sizeof(improvAdvData));
  BLE.setAdvertisingData(adv);
  BLEAdvertisingData scan;
  scan.setLocalName("shotStopper");
  scan.setAdvertisedService(mainService);
  BLE.setScanResponseData(scan);
}

// Call in setup() after the main service is added, before BLE.advertise()
void updateSetup(BLEService& mainService){
  mainService.addCharacteristic(updateCharacteristic);
  mainService.addCharacteristic(crashCharacteristic);
  crashSetup();
  uint8_t z[UPDATE_STATUS_LEN] = {0};
  updateCharacteristic.writeValue(z, UPDATE_STATUS_LEN);
  setupAdvertising(mainService);
  Preferences w; w.begin("wifi", true);
  if(w.isKey("ssid")) upFlags |= UPF_WIFI_SET;
  w.end();
  Serial.printf("firmware %s (build %lu), updates from %s\n", FW_VERSION, (unsigned long)FW_BUILD,
                UPDATE_HOST[0] ? UPDATE_HOST : "nowhere (no secrets.h)");
  // Idle priority: the TLS handshake computes for seconds without yielding, and at priority 1 it
  // starves IDLE0 until the task watchdog resets the board. At 0 they share the core.
  xTaskCreatePinnedToCore(updateTask, "update", 12288, NULL, tskIDLE_PRIORITY, NULL, 0);
}

// The core marks a new build valid at boot unless we take that over: we do it once loop() has
// run for a while, so a build that crashes or hangs before that is rolled back at the next boot.
extern "C" bool verifyRollbackLater(){ return true; }

static void markValidWhenHealthy(){
  static bool done = false;
  if(done || millis() < VALID_AFTER_MS) return;
  done = true;
  esp_ota_img_states_t st;
  if(esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK
  && st == ESP_OTA_IMG_PENDING_VERIFY){
    esp_ota_mark_app_valid_cancel_rollback();
    Preferences p; p.begin("ota", false);
    if(p.getUInt("staged32", 0) == FW_BUILD) p.remove("staged32");
    p.end();
    Serial.println("update: new firmware marked valid");
  }
}

// Heap bytes ride along with state changes only: a heap-only change does not notify.
static void publishUpdateStatus(){
  uint32_t fh = ESP.getFreeHeap(), mh = ESP.getMinFreeHeap();
  uint8_t flags = upFlags | (improvBleWindow() ? UPF_IMPROV_BLE : 0);
  uint32_t build = FW_BUILD, staged = upStaged, blocked = upBlocked;
  uint8_t v[UPDATE_STATUS_LEN] = {0};
  memcpy(&v[0], &build, 4);              // the ESP32 is little-endian, like the characteristic
  memcpy(&v[4], &staged, 4);
  memcpy(&v[8], &blocked, 4);
  v[12] = upState; v[13] = upProgress; v[14] = flags; v[15] = upBootInfo;
  memcpy(&v[16], &fh, 4);
  memcpy(&v[20], &mh, 4);
  const uint8_t* cur = updateCharacteristic.value();
  if(memcmp(v, cur, UPDATE_STATUS_KEY) != 0) updateCharacteristic.writeValue(v, UPDATE_STATUS_LEN);
}

// Call every loop()
void updateLoop(){
  // The machine wins: a check or download in progress gives way to any run
  if((upState == UP_CHECKING || upState == UP_DOWNLOADING)
  && (shot.brewing || remote.kind || paddleOn())) upAbort = true;

  improvSerialPoll();
  if(bleRpcReady){
    uint8_t n = bleRpc[1] + 2, sum = 0;
    for(int i = 0; i < n; i++) sum += bleRpc[i];
    if(sum == bleRpc[n]) improvRpc(2, bleRpc, n);
    else improvErrorChar.writeValue((uint8_t)IE_INVALID_RPC);
    bleRpcLen = 0;
    bleRpcReady = false;
  }
  if(provBy && provResult){           // Wi-Fi test finished
    bool ok = provResult == 1;
    if(provBy == 1){
      if(ok){
        improvSerialByte(1, IS_PROVISIONED);
        uint8_t r[8]; improvSerialSend(4, r, improvResponse(r, IC_WIFI, NULL, 0, false));
      }else{
        improvSerialByte(2, IE_UNABLE_TO_CONNECT);
        improvSerialByte(1, IS_AUTHORIZED);
      }
    }else{
      if(ok){
        improvBleState(IS_PROVISIONED);
        improvBleResult(IC_WIFI, NULL, 0);
      }else{
        improvErrorChar.writeValue((uint8_t)IE_UNABLE_TO_CONNECT);
        improvBleState(improvBleWindow() ? IS_AUTHORIZED : IS_AUTH_REQUIRED);
      }
    }
    provBy = 0;
    provResult = 0;
  }
  if(!improvBleWindow() && improvAdvData[0] == IS_AUTHORIZED) improvBleState(IS_AUTH_REQUIRED);

  markValidWhenHealthy();
  publishUpdateStatus();
}
