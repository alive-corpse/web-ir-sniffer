// Universal IR signal sniffer: serial output + WiFi web UI with code list
// First boot (or lost WiFi): open AP "IR-Sniffer-Setup" -> http://192.168.4.1
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <IRremoteESP8266.h>
#include <IRrecv.h>
#include <IRutils.h>

const uint16_t kRecvPin = 14;            // D5 on Wemos / GPIO14
const char kApName[] = "IR-Sniffer-Setup";
const uint8_t kTolerancePercent = 20;
const bool kFilterUnknown = true;
const uint32_t kCredsMagic = 0x49525746UL;

IRrecv recv(kRecvPin);
decode_results results;

// ---------- IR code history ----------
const uint8_t kHistorySize = 48;

struct IRCodeEntry {
  uint32_t ts;
  decode_type_t type;
  uint16_t bits;
  uint64_t value;
};

IRCodeEntry history[kHistorySize];
char comments[kHistorySize][48];
uint8_t histHead = 0;
uint8_t histCount = 0;

void historyAdd(const decode_results& r) {
  memset(comments[histHead], 0, sizeof(comments[histHead]));
  history[histHead].ts = millis();
  history[histHead].type = r.decode_type;
  history[histHead].bits = r.bits;
  history[histHead].value = r.value;
  histHead = (uint8_t)((histHead + 1) % kHistorySize);
  if (histCount < kHistorySize) histCount++;
}

// ---------- WiFi credentials storage ----------
struct WifiCreds {
  uint32_t magic;
  char ssid[33];
  char pass[65];
};
WifiCreds creds;

void loadCreds() {
  EEPROM.get(0, creds);
  if (creds.magic != kCredsMagic) memset(&creds, 0, sizeof(creds));
}

void saveCreds(const String& ssid, const String& pass) {
  snprintf(creds.ssid, sizeof(creds.ssid), "%s", ssid.c_str());
  snprintf(creds.pass, sizeof(creds.pass), "%s", pass.c_str());
  creds.magic = kCredsMagic;
  EEPROM.put(0, creds);
  EEPROM.commit();
}

void clearCreds() {
  memset(&creds, 0, sizeof(creds));
  EEPROM.put(0, creds);
  EEPROM.commit();
}

// ---------- Web state ----------
enum WebMode { WEB_PORTAL, WEB_STA };
WebMode webMode = WEB_PORTAL;

ESP8266WebServer server(80);
DNSServer dns;
uint32_t lastReconnectTry = 0;
uint8_t reconnectFails = 0;

void startPortal() {
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(kApName);
  dns.start(53, "*", WiFi.softAPIP());
  webMode = WEB_PORTAL;
  Serial.println(F("[WEB] Setup portal: join WiFi 'IR-Sniffer-Setup', open http://192.168.4.1"));
}

void stopPortal() {
  dns.stop();
  WiFi.softAPdisconnect(false);
}

// ---------- Web pages ----------
const char PORTAL_PAGE[] PROGMEM = R"rawliteral(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>IR Sniffer - WiFi setup</title>
<style>
body{font-family:system-ui,sans-serif;max-width:480px;margin:24px auto;padding:0 12px;background:#111;color:#eee}
h2{font-size:1.15em;margin:0 0 8px}
small{color:#9aa}
select,input{width:100%;box-sizing:border-box;padding:10px;margin:6px 0;font-size:16px;border-radius:6px;border:1px solid #444;background:#1e1e1e;color:#eee}
button{width:46px;height:46px;padding:0;margin:6px 0;border-radius:8px;background:#2d6cdf;border:none;cursor:pointer;color:#fff;display:inline-flex;align-items:center;justify-content:center}
button svg{width:22px;height:22px;stroke:#fff;fill:none;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#msg{min-height:1.4em;white-space:pre-wrap;color:#9ef09e}
</style>
</head>
<body>
<h2>IR Sniffer &mdash; WiFi setup</h2>
<small>1. Pick a network. 2. Enter the password (leave empty for open networks). 3. Tap Connect.</small>
<button title="Scan networks" onclick="loadNets()" id="scanBtn"><svg viewBox="0 0 24 24"><circle cx="10.5" cy="10.5" r="6.5"/><path d="M15.5 15.5L21 21"/></svg></button>
<select id="ssid" size="8"></select>
<input id="pass" type="password" placeholder="Network password" autocomplete="off">
<button title="Connect" onclick="doConnect()" id="goBtn"><svg viewBox="0 0 24 24"><path d="M5 13l4 4L19 7"/></svg></button>
<p id="msg"></p>
<script>
var msgEl=document.getElementById('msg');
function setMsg(t){msgEl.textContent=t;}
async function loadNets(){
  document.getElementById('scanBtn').disabled=true;
  setMsg('Scanning...');
  try{
    var r=await fetch('/networks');
    var list=await r.json();
    var sel=document.getElementById('ssid');
    sel.innerHTML='';
    if(!list.length){
      var o=document.createElement('option');o.textContent='No networks found';sel.appendChild(o);
      setMsg('');return;
    }
    for(var i=0;i<list.length;i++){
      var o=document.createElement('option');
      o.value=list[i].s;o.textContent=list[i].s+'  ('+list[i].r+' dBm)';
      sel.appendChild(o);
    }
    setMsg('Networks found: '+list.length);
  }catch(e){setMsg('Scan error: '+e);}
  document.getElementById('scanBtn').disabled=false;
}
async function doConnect(){
  var ssid=document.getElementById('ssid').value;
  var pass=document.getElementById('pass').value;
  if(!ssid){setMsg('Pick a network first');return;}
  document.getElementById('goBtn').disabled=true;
  setMsg('Connecting to "'+ssid+'"... (up to 15 s)');
  try{
    var body=new URLSearchParams({ssid:ssid,pass:pass});
    var r=await fetch('/connect',{method:'POST',body:body});
    var j=await r.json();
    if(j.ok){setMsg('Done! Device address: http://'+j.ip+'\nJoin this Wi-Fi network on your phone/PC and open the address in a browser.');}
    else{setMsg('Error: '+(j.error||'unknown'));}
  }catch(e){setMsg('Connection error: '+e);}
  document.getElementById('goBtn').disabled=false;
}
loadNets();
</script>
</body>
</html>
)rawliteral";

const char STA_PAGE[] PROGMEM = R"rawliteral(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>IR Sniffer</title>
<style>
body{font-family:system-ui,sans-serif;max-width:760px;margin:14px auto;padding:0 12px;background:#111;color:#eee}
header{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;margin-bottom:8px}
h1{font-size:1.15em;margin:0}
#ip{color:#8ab4f8;font-size:.85em}
.btns{display:flex;gap:6px;flex-wrap:wrap}
button{width:34px;height:34px;padding:0;border-radius:6px;border:1px solid #444;background:#1e1e1e;color:#eee;cursor:pointer;display:inline-flex;align-items:center;justify-content:center}
button svg{width:18px;height:18px;stroke:currentColor;fill:none;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;padding:6px 4px;border-bottom:1px solid #262626;font-family:ui-monospace,Consolas,monospace;font-size:14px}
.t{color:#777;min-width:56px}
.p{color:#ffd479;min-width:70px}
.b{color:#777;min-width:38px}
.v{flex:1;color:#9ef09e;word-break:break-all;min-width:120px}
.cmt{flex:1 1 150px;min-width:130px;background:#1a1a1a;border:1px solid #383838;color:#ffd479;font-family:inherit;font-size:13px;padding:5px 6px;border-radius:4px}
.empty{color:#777;padding:16px;text-align:center}
#toast{position:fixed;left:50%;bottom:18px;transform:translateX(-50%);background:#2d6cdf;color:#fff;padding:6px 14px;border-radius:6px;display:none;font-size:14px;z-index:5}
</style>
</head>
<body>
<header>
  <div><h1>IR Sniffer &mdash; received codes</h1><span id="ip"></span></div>
  <div class="btns">
    <button title="Copy all" onclick="copyAll()"><svg viewBox="0 0 24 24"><rect x="9" y="9" width="11" height="11" rx="2"/><path d="M5 15V6a2 2 0 0 1 2-2h9"/></svg></button>
    <button title="Download file" onclick="downloadFile()"><svg viewBox="0 0 24 24"><path d="M12 4v11m0 0l-4.5-4.5M12 15l4.5-4.5M5 20h14"/></svg></button>
    <button title="Clear list" onclick="clearList()"><svg viewBox="0 0 24 24"><path d="M4 7h16M9 7V4h6v3M6.5 7l1 13h9l1-13M10 11v6M14 11v6"/></svg></button>
    <button title="Change WiFi" onclick="resetWifi()"><svg viewBox="0 0 24 24"><path d="M2.5 9.5a14 14 0 0 1 19 0M5.5 13a9.5 9.5 0 0 1 13 0M8.5 16.5a5 5 0 0 1 7 0"/><circle cx="12" cy="19.5" r="1"/></svg></button>
  </div>
</header>
<div id="list"><div class="empty">Waiting for signals...</div></div>
<div id="toast"></div>
<script>
var lastJson='',lastData=null;
var I_COPY='<svg viewBox="0 0 24 24"><rect x="9" y="9" width="11" height="11" rx="2"/><path d="M5 15V6a2 2 0 0 1 2-2h9"/></svg>';
var I_X='<svg viewBox="0 0 24 24"><path d="M6 6l12 12M18 6L6 18"/></svg>';
function fmtSec(s){var h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;return (h?h+':':'')+(m<10&&h?'0':'')+m+':'+(x<10?'0':'')+x;}
function esc(s){return String(s).replace(/[&<>"]/g,function(c){return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c];});}
async function poll(){
  try{
    var r=await fetch('/codes');
    var txt=await r.text();
    if(txt===lastJson)return;
    var ae=document.activeElement;
    if(ae&&ae.classList&&ae.classList.contains('cmt'))return;
    lastJson=txt;
    var j=JSON.parse(txt);lastData=j;
    document.getElementById('ip').textContent='http://'+j.ip;
    var list=document.getElementById('list');
    if(!j.codes.length){list.innerHTML='<div class="empty">Waiting for signals...</div>';return;}
    var html='';
    for(var i=0;i<j.codes.length;i++){
      var c=j.codes[i];
      html+='<div class="row"><span class="t">'+fmtSec(Math.floor(c.t/1000))+'</span><span class="p">'+esc(c.p)+'</span><span class="b">'+c.b+'b</span><span class="v">'+esc(c.v)+'</span>'
        +'<input class="cmt" maxlength="15" placeholder="comment" value="'+esc(c.c||'')+'" onchange="saveCmt('+c.t+',this)">'
        +'<button title="Copy" onclick="cp(\''+c.v+'\')">'+I_COPY+'</button>'
        +'<button title="Delete" onclick="delOne('+c.t+')">'+I_X+'</button></div>';
    }
    list.innerHTML=html;
  }catch(e){}
}
function saveCmt(t,el){
  var body=new URLSearchParams({t:String(t),c:el.value});
  fetch('/comment',{method:'POST',body:body}).then(function(){lastJson='';}).catch(function(){});
}
async function delOne(t){
  try{await fetch('/delete',{method:'POST',body:new URLSearchParams({t:String(t)})});}catch(e){}
  lastJson='';
}
function mdEsc(s){return String(s).replace(/\|/g,'\\|');}
function fmtRow(c){return '| '+fmtSec(Math.floor(c.t/1000))+' | '+c.p+' | '+c.b+' | '+c.v+' | '+mdEsc(c.c||'')+' |';}
async function copyAll(){
  if(!lastData||!lastData.codes.length){toast('Empty list');return;}
  var lines=['# IR Sniffer export','','| Time | Protocol | Bits | Value | Comment |','| --- | --- | --- | --- | --- |'];
  for(var i=0;i<lastData.codes.length;i++)lines.push(fmtRow(lastData.codes[i]));
  cpText(lines.join('\n'));
}
function downloadFile(){window.location.href='/export';}
async function clearList(){
  if(!confirm('Clear the code list and all comments?'))return;
  try{await fetch('/clear',{method:'POST'});lastJson='';}catch(e){}
}
function toast(t){var el=document.getElementById('toast');el.textContent=t;el.style.display='block';clearTimeout(el._h);el._h=setTimeout(function(){el.style.display='none';},1400);}
function cpText(t){
  if(navigator.clipboard&&window.isSecureContext){navigator.clipboard.writeText(t).then(function(){toast('Copied '+t.length+' chars.');});return;}
  var ta=document.createElement('textarea');ta.value=t;ta.style.position='fixed';ta.style.opacity='0';document.body.appendChild(ta);ta.select();try{document.execCommand('copy');}catch(e){}ta.remove();toast('Copied '+t.length+' chars.');
}
function cp(t){cpText(t);}
async function resetWifi(){
  if(!confirm('Reset WiFi settings and reboot the device?'))return;
  try{await fetch('/wifi/reset');}catch(e){}
  document.body.innerHTML='<h3>WiFi settings cleared.</h3><p>The device is rebooting. Join the IR-Sniffer-Setup network and open http://192.168.4.1</p>';
}
poll();setInterval(poll,1000);
</script>
</body>
</html>
)rawliteral";

// ---------- HTTP handlers ----------
void handleRoot() {
  if (webMode == WEB_PORTAL) {
    server.send(200, "text/html", PORTAL_PAGE);
  } else {
    server.send(200, "text/html", STA_PAGE);
  }
}

void jsonAppendEscaped(String& out, const String& s) {
  for (uint16_t i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if ((uint8_t)c >= 0x20) {
      out += c;
    }
  }
}

void handleNetworks() {
  int8_t n = WiFi.scanNetworks();
  static char seen[20][33];
  uint8_t seenCount = 0;
  String out;
  out.reserve(1024);
  out += '[';
  bool first = true;
  for (int8_t i = 0; i < n && seenCount < 20; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    bool dup = false;
    for (uint8_t k = 0; k < seenCount; k++) {
      if (strcmp(seen[k], ssid.c_str()) == 0) { dup = true; break; }
    }
    if (dup) continue;
    strncpy(seen[seenCount], ssid.c_str(), 32);
    seen[seenCount][32] = 0;
    seenCount++;
    if (!first) out += ',';
    first = false;
    out += "{\"s\":\"";
    jsonAppendEscaped(out, ssid);
    out += "\",\"r\":";
    out += String((long)WiFi.RSSI(i));
    out += '}';
  }
  WiFi.scanDelete();
  out += ']';
  server.send(200, "application/json", out);
}

void handleConnect() {
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  if (ssid.length() == 0) {
    server.send(200, "application/json", "{\"ok\":false,\"error\":\"No network selected\"}");
    return;
  }
  Serial.printf("[WEB] Connecting to '%s'...\n", ssid.c_str());
  WiFi.begin(ssid.c_str(), pass.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    saveCreds(ssid, pass);
    String ip = WiFi.localIP().toString();
    Serial.printf("[WEB] Connected. Device address: http://%s\n", ip.c_str());
    String resp = "{\"ok\":true,\"ip\":\"";
    resp += ip;
    resp += "\"}";
    server.send(200, "application/json", resp);
    delay(1500);
    stopPortal();
    webMode = WEB_STA;
  } else {
    Serial.println(F("[WEB] Connection failed."));
    WiFi.disconnect();
    server.send(200, "application/json", "{\"ok\":false,\"error\":\"Connection failed. Check the password.\"}");
  }
}

void handleCodes() {
  static String out;
  out = "";
  out.reserve(4096);
  char hexval[24];
  out += "{\"ip\":\"";
  out += WiFi.localIP().toString();
  out += "\",\"codes\":[";
  bool first = true;
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((histHead + kHistorySize - 1 - i) % kHistorySize);
    const IRCodeEntry& e = history[idx];
    snprintf(hexval, sizeof(hexval), "0x%llX", (unsigned long long)e.value);
    if (!first) out += ',';
    first = false;
    out += "{\"t\":";
    out += String((unsigned long)e.ts);
    out += ",\"p\":\"";
    out += typeToString(e.type);
    out += "\",\"b\":";
    out += String((unsigned int)e.bits);
    out += ",\"v\":\"";
    out += hexval;
    out += "\",\"c\":\"";
    jsonAppendEscaped(out, String(comments[idx]));
    out += "\"}";
  }
  out += "]}";
  server.send(200, "application/json", out);
}

void handleComment() {
  uint32_t ts = (uint32_t)strtoul(server.arg("t").c_str(), nullptr, 10);
  String text = server.arg("c");
  if (text.length() > 47) text = text.substring(0, 47);
  String clean;
  clean.reserve(text.length());
  for (uint16_t i = 0; i < text.length(); i++) {
    char ch = text.charAt(i);
    if ((uint8_t)ch >= 0x20) clean += ch;
  }
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((histHead + kHistorySize - 1 - i) % kHistorySize);
    if (history[idx].ts == ts) {
      strncpy(comments[idx], clean.c_str(), sizeof(comments[idx]) - 1);
      comments[idx][sizeof(comments[idx]) - 1] = 0;
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
  }
  server.send(200, "application/json", "{\"ok\":false,\"error\":\"code not found\"}");
}

void handleClear() {
  histHead = 0;
  histCount = 0;
  memset(comments, 0, sizeof(comments));
  Serial.println(F("[WEB] Code history cleared."));
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleExport() {
  String out;
  out.reserve(3072);
  out += "# IR Sniffer export\n\n";
  out += "| Time | Protocol | Bits | Value | Comment |\n";
  out += "| --- | --- | --- | --- | --- |\n";
  char hexval[24];
  char tbuf[16];
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((histHead + kHistorySize - 1 - i) % kHistorySize);
    const IRCodeEntry& e = history[idx];
    snprintf(hexval, sizeof(hexval), "0x%llX", (unsigned long long)e.value);
    uint32_t secs = e.ts / 1000UL;
    uint32_t hh = secs / 3600UL;
    uint32_t mm = (secs % 3600UL) / 60UL;
    uint32_t ss = secs % 60UL;
    if (hh > 0) {
      snprintf(tbuf, sizeof(tbuf), "%u:%02u:%02u", (unsigned)hh, (unsigned)mm, (unsigned)ss);
    } else {
      snprintf(tbuf, sizeof(tbuf), "%u:%02u", (unsigned)mm, (unsigned)ss);
    }
    String cmt(comments[idx]);
    cmt.replace("|", "\\|");
    out += "| ";
    out += tbuf;
    out += " | ";
    out += typeToString(e.type);
    out += " | ";
    out += String((unsigned int)e.bits);
    out += " | ";
    out += hexval;
    out += " | ";
    out += cmt;
    out += " |\n";
  }
  server.sendHeader("Content-Disposition", "attachment; filename=ir-codes.md");
  server.send(200, "text/markdown; charset=utf-8", out);
}

void handleDelete() {
  uint32_t ts = (uint32_t)strtoul(server.arg("t").c_str(), nullptr, 10);
  static IRCodeEntry tmpHistory[kHistorySize];
  static char tmpComments[kHistorySize][48];
  uint8_t n = 0;
  bool found = false;
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((oldest + i) % kHistorySize);
    if (!found && history[idx].ts == ts) {
      found = true;
      continue;
    }
    tmpHistory[n] = history[idx];
    memcpy(tmpComments[n], comments[idx], sizeof(comments[idx]));
    n++;
  }
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpHistory[i];
    memcpy(comments[i], tmpComments[i], sizeof(comments[i]));
  }
  histHead = n;
  histCount = n;
  server.send(200, "application/json", found ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"code not found\"}");
}

void handleWifiReset() {
  Serial.println(F("[WEB] WiFi settings cleared, restarting..."));
  server.send(200, "text/html", "<!doctype html><meta charset='utf-8'><body style='font-family:sans-serif'><h3>WiFi settings cleared.</h3><p>The device is rebooting. Join the IR-Sniffer-Setup network and open http://192.168.4.1</p>");
  delay(800);
  clearCreds();
  ESP.restart();
}

void handleNotFound() {
  if (webMode == WEB_PORTAL) {
    server.send(200, "text/html", PORTAL_PAGE);
  } else {
    server.send(404, "text/plain", "Not found");
  }
}

// ---------- IR pipeline ----------
void handleIr() {
  static uint64_t lastValue = 0;
  static int lastType = -1;
  static uint32_t lastMs = 0;

  if (!recv.decode(&results)) return;
  if (results.bits == 0) {
    recv.resume();
    return;
  }
  if (kFilterUnknown && results.decode_type == UNKNOWN) {
    recv.resume();
    return;
  }

  uint32_t now = millis();
  bool duplicate = ((int)results.decode_type == lastType) &&
                   ((uint64_t)results.value == lastValue) &&
                   (now - lastMs < 500);
  if (!duplicate) {
    Serial.print(F("[IR] Protocol: "));
    Serial.print(typeToString(results.decode_type));
    Serial.print(F(" | Bits: "));
    Serial.print(results.bits);
    Serial.print(F(" | Value: 0x"));
    Serial.println(results.value, HEX);
    lastType = (int)results.decode_type;
    lastValue = results.value;
    lastMs = now;
    historyAdd(results);
  }
  recv.resume();
}

// ---------- WiFi resilience ----------
void staWatchdog() {
  if (webMode != WEB_STA) return;
  if (WiFi.status() == WL_CONNECTED) {
    reconnectFails = 0;
    return;
  }
  uint32_t now = millis();
  if (now - lastReconnectTry < 10000UL) return;
  lastReconnectTry = now;
  reconnectFails++;
  if (reconnectFails >= 5) {
    Serial.println(F("[WEB] WiFi lost, starting setup portal."));
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(kApName);
    dns.start(53, "*", WiFi.softAPIP());
    webMode = WEB_PORTAL;
  } else {
    Serial.println(F("[WEB] Reconnecting WiFi..."));
    WiFi.reconnect();
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("[BOOT] reset reason: %s\n", ESP.getResetReason().c_str());

  EEPROM.begin(128);
  loadCreds();

  recv.setTolerance(kTolerancePercent);
  recv.enableIRIn();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/networks", HTTP_GET, handleNetworks);
  server.on("/connect", HTTP_ANY, handleConnect);
  server.on("/codes", HTTP_GET, handleCodes);
  server.on("/comment", HTTP_ANY, handleComment);
  server.on("/delete", HTTP_ANY, handleDelete);
  server.on("/clear", HTTP_ANY, handleClear);
  server.on("/export", HTTP_GET, handleExport);
  server.on("/wifi/reset", HTTP_GET, handleWifiReset);
  server.onNotFound(handleNotFound);
  server.begin();

  if (creds.magic == kCredsMagic) {
    Serial.printf("[WEB] Connecting to saved network '%s'...\n", creds.ssid);
    WiFi.mode(WIFI_STA);
    WiFi.begin(creds.ssid, creds.pass);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
      delay(250);
    }
    if (WiFi.status() == WL_CONNECTED) {
      webMode = WEB_STA;
      Serial.printf("[WEB] Connected. Open http://%s\n", WiFi.localIP().toString().c_str());
    } else {
      WiFi.disconnect();
      startPortal();
    }
  } else {
    startPortal();
  }
}

void loop() {
  handleIr();
  if (webMode == WEB_PORTAL) dns.processNextRequest();
  server.handleClient();
  staWatchdog();
}