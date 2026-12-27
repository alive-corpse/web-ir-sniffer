// Universal IR signal sniffer: serial output + WiFi web UI with code list
// First boot (or lost WiFi): open AP "IR-Sniffer-Setup" -> http://192.168.4.1
#include <algorithm>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <IRremoteESP8266.h>
#include <IRrecv.h>
#include <IRsend.h>
#include <IRutils.h>

const uint16_t kRecvPin = 14;            // D5 on Wemos / GPIO14
const uint8_t kEmitPin = 4;              // D2 on Wemos / GPIO4
const char kApName[] = "IR-Sniffer-Setup";
const uint8_t kTolerancePercent = 20;
const uint32_t kCredsMagic = 0x49525746UL;

IRrecv recv(kRecvPin);
IRsend emitter(kEmitPin);
decode_results results;

// ---------- IR code history ----------
const uint8_t kHistorySize = 48;
int64_t entryWallMs(uint32_t ts);

struct IRCodeEntry {
  uint32_t ts;
  decode_type_t type;
  uint16_t bits;
  uint64_t value;
  uint32_t repeats;
};

IRCodeEntry history[kHistorySize];
char comments[kHistorySize][48];
static IRCodeEntry tmpH[kHistorySize];
static char tmpC[kHistorySize][48];
uint8_t histHead = 0;
uint8_t histCount = 0;
bool browserSynced = false;
int64_t syncEpochMs = 0;
uint32_t syncMillis = 0;
int32_t tzOffsetMinutes = 0;
bool dedupAllCodes = false;

void historyAdd(const decode_results& r) {
  memset(comments[histHead], 0, sizeof(comments[histHead]));
  history[histHead].ts = millis();
  history[histHead].type = r.decode_type;
  history[histHead].bits = r.bits;
  history[histHead].value = r.value;
  history[histHead].repeats = 1;
  histHead = (uint8_t)((histHead + 1) % kHistorySize);
  if (histCount < kHistorySize) histCount++;
}

int64_t entryWallMs(uint32_t ts) {
  if (!browserSynced) return 0;
  int64_t w = syncEpochMs + (int64_t)(int32_t)(ts - syncMillis);
  return w > 0 ? w : 0;
}

bool sameCode(const IRCodeEntry& e, decode_type_t type, uint16_t bits, uint64_t value) {
  return (int)e.type == (int)type && e.bits == bits && e.value == value;
}

bool historyMergeDuplicate(const decode_results& r) {
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  char chosen[sizeof(comments[0])];
  memset(chosen, 0, sizeof(chosen));
  bool matched = false;
  uint32_t sumR = 0;
  uint8_t n = 0;
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((oldest + i) % kHistorySize);
    if (sameCode(history[idx], r.decode_type, r.bits, r.value)) {
      matched = true;
      sumR += history[idx].repeats;
      if (comments[idx][0] != 0) strncpy(chosen, comments[idx], sizeof(chosen));
      continue;
    }
    tmpH[n] = history[idx];
    memcpy(tmpC[n], comments[idx], sizeof(comments[idx]));
    n++;
  }
  if (!matched) return false;
  chosen[sizeof(chosen) - 1] = 0;
  tmpH[n].ts = millis();
  tmpH[n].type = r.decode_type;
  tmpH[n].bits = r.bits;
  tmpH[n].value = r.value;
  tmpH[n].repeats = sumR + 1;
  memcpy(tmpC[n], chosen, sizeof(chosen));
  n++;
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpH[i];
    memcpy(comments[i], tmpC[i], sizeof(comments[i]));
  }
  histHead = (uint8_t)(n % kHistorySize);
  histCount = n;
  return true;
}

void historyCollapseDuplicates() {
  if (histCount < 2) return;
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  uint8_t before = histCount;
  uint8_t n = 0;
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((oldest + i) % kHistorySize);
    bool keeper = true;
    for (uint8_t j = (uint8_t)(i + 1); j < histCount; j++) {
      uint8_t k2 = (uint8_t)((oldest + j) % kHistorySize);
      if (sameCode(history[k2], history[idx].type, history[idx].bits, history[idx].value)) {
        keeper = false;
        break;
      }
    }
    if (!keeper) continue;
    char chosen[sizeof(comments[0])];
    memset(chosen, 0, sizeof(chosen));
    uint32_t sumR = 0;
    for (uint8_t j = 0; j < histCount; j++) {
      uint8_t k2 = (uint8_t)((oldest + j) % kHistorySize);
      if (!sameCode(history[k2], history[idx].type, history[idx].bits, history[idx].value)) continue;
      sumR += history[k2].repeats;
      if (comments[k2][0] != 0) strncpy(chosen, comments[k2], sizeof(comments[k2]));
    }
    chosen[sizeof(chosen) - 1] = 0;
    tmpH[n] = history[idx];
    tmpH[n].repeats = sumR;
    memcpy(tmpC[n], chosen, sizeof(chosen));
    n++;
  }
  if (n == before) return;
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpH[i];
    memcpy(comments[i], tmpC[i], sizeof(comments[i]));
  }
  histHead = (uint8_t)(n % kHistorySize);
  histCount = n;
  Serial.printf("[WEB] Duplicate codes merged: %u -> %u entries.\n", (unsigned)before, (unsigned)n);
}

// ---------- List ordering ----------
int gSortField = 0; // 0 = manual, 1 = date, 2 = comment, 3 = repeats
int gSortDir = 1;   // 1 = asc, -1 = desc
static uint8_t orderIdx[kHistorySize];

uint8_t buildOrder() {
  for (uint8_t i = 0; i < histCount; i++) {
    orderIdx[i] = (uint8_t)((histHead + kHistorySize - 1 - i) % kHistorySize);
  }
  if (gSortField == 0 || histCount < 2) return histCount;
  std::stable_sort(orderIdx, orderIdx + histCount, [](uint8_t a, uint8_t b) {
    if (gSortField == 2) {
      // commented entries stay above empty ones in both directions
      bool ea = comments[a][0] == 0;
      bool eb = comments[b][0] == 0;
      if (ea != eb) return !ea;
      if (ea) return false;
      int c = strcmp(comments[a], comments[b]);
      return gSortDir > 0 ? c < 0 : c > 0;
    }
    int cmp = 0;
    if (gSortField == 1) {
      cmp = history[a].ts < history[b].ts ? -1 : (history[a].ts > history[b].ts);
    } else {
      cmp = history[a].repeats < history[b].repeats ? -1 : (history[a].repeats > history[b].repeats);
    }
    return cmp < 0;
  });
  if (gSortDir < 0 && gSortField != 2) std::reverse(orderIdx, orderIdx + histCount);
  return histCount;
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

// ---------- App flags storage ----------
const uint16_t kFlagsAddr = 104;
const uint32_t kFlagsMagic = 0x464C4147UL;

struct AppFlags {
  uint32_t magic;
  bool emitterOn;
};
AppFlags flags;

void loadFlags() {
  EEPROM.get(kFlagsAddr, flags);
  if (flags.magic != kFlagsMagic) memset(&flags, 0, sizeof(flags));
}

void saveFlags() {
  EEPROM.put(kFlagsAddr, flags);
  EEPROM.commit();
}

// ---------- Web state ----------
enum WebMode { WEB_PORTAL, WEB_STA };
WebMode webMode = WEB_PORTAL;

ESP8266WebServer server(80);
DNSServer dns;
uint32_t lastReconnectTry = 0;
uint8_t reconnectFails = 0;
bool acceptAllCodes = false;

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
<title>WEB IR Sniffer</title>
<style>
body{font-family:system-ui,sans-serif;max-width:760px;margin:14px auto;padding:0 12px;background:#111;color:#eee;min-height:calc(100vh - 28px);box-sizing:border-box;display:flex;flex-direction:column}
#topbar{position:sticky;top:0;z-index:20;background:#111}
header{display:flex;align-items:baseline;gap:10px;flex-wrap:wrap;margin-bottom:8px}
#controls{display:flex;justify-content:space-between;align-items:flex-start;gap:10px;flex-wrap:wrap;margin-bottom:10px}
h1{font-size:1.15em;margin:0}
#ip{color:#8ab4f8;font-size:.85em}
.btns{display:flex;gap:6px;flex-wrap:wrap}
button{width:34px;height:34px;padding:0;border-radius:6px;border:1px solid #444;background:#1e1e1e;color:#eee;cursor:pointer;display:inline-flex;align-items:center;justify-content:center}
button svg{width:18px;height:18px;stroke:currentColor;fill:none;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#list{flex:1 0 auto}
.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;padding:6px 4px;border-bottom:1px solid #262626;font-family:ui-monospace,Consolas,monospace;font-size:14px}
#list .row{cursor:grab}
.dragging{opacity:.35}
.t{color:#777;min-width:56px}
.p{color:#ffd479;min-width:70px}
.b{color:#777;min-width:38px}
.n{color:#8ab4f8;min-width:30px}
.v{flex:1;color:#9ef09e;word-break:break-all;min-width:120px}
.cmt{flex:1 1 150px;min-width:130px;background:#1a1a1a;border:1px solid #383838;color:#ffd479;font-family:inherit;font-size:13px;padding:5px 6px;border-radius:4px}
.empty{color:#777;padding:16px;text-align:center}
.checks{display:flex;flex-direction:column;gap:4px;margin-left:auto;align-items:flex-start}
.crow{display:flex;gap:12px;flex-wrap:wrap;align-items:center}
#sortField{height:34px;background:#1e1e1e;color:#eee;border:1px solid #444;border-radius:6px;font-size:.85em;padding:0 4px}
button:disabled{opacity:.4;cursor:default}
#sortDir.desc svg{transform:rotate(180deg)}
.sw{display:inline-flex;align-items:center;gap:6px;font-size:.85em;color:#9aa;cursor:pointer}
#accAll,#dedup,#emitOn{width:16px;height:16px;accent-color:#2d6cdf;margin:0}
#toast{position:fixed;left:50%;bottom:18px;transform:translateX(-50%);background:#2d6cdf;color:#fff;padding:6px 14px;border-radius:6px;display:none;font-size:14px;z-index:5}
footer{color:#777;font-size:.72em;text-align:center;margin:18px 0 6px}
footer a{color:#8ab4f8;text-decoration:none}
</style>
</head>
<body>
<div id="topbar">
<header>
  <h1>WEB IR Sniffer</h1><span id="ip"></span>
</header>
<div id="controls">
  <div class="btns">
    <button title="Copy all" onclick="copyAll()"><svg viewBox="0 0 24 24"><rect x="9" y="9" width="11" height="11" rx="2"/><path d="M5 15V6a2 2 0 0 1 2-2h9"/></svg></button>
    <button title="Download file" onclick="downloadFile()"><svg viewBox="0 0 24 24"><path d="M12 4v11m0 0l-4.5-4.5M12 15l4.5-4.5M5 20h14"/></svg></button>
    <button title="Clear list" onclick="clearList()"><svg viewBox="0 0 24 24"><path d="M4 7h16M9 7V4h6v3M6.5 7l1 13h9l1-13M10 11v6M14 11v6"/></svg></button>
    <button title="Delete codes without comments" onclick="clearNoCmt()"><svg viewBox="0 0 24 24"><path d="M4 5h16l-6.5 7.5V19l-3 2v-8.5z"/></svg></button>
    <button title="Change WiFi" onclick="resetWifi()"><svg viewBox="0 0 24 24"><path d="M2.5 9.5a14 14 0 0 1 19 0M5.5 13a9.5 9.5 0 0 1 13 0M8.5 16.5a5 5 0 0 1 7 0"/><circle cx="12" cy="19.5" r="1"/></svg></button>
  </div>
  <div class="checks">
    <div class="crow">
      <label class="sw"><input type="checkbox" id="accAll" onchange="setAccAll(this.checked)"><span>accept all codes (incl. unknown)</span></label>
    </div>
    <div class="crow">
      <label class="sw"><input type="checkbox" id="dedup" onchange="setDedup(this.checked)"><span>update duplicates on repeat</span></label>
      <label class="sw"><input type="checkbox" id="emitOn" onchange="setEmit(this.checked)"><span>emit via IR LED</span></label>
    </div>
    <div class="crow">
      <select id="sortField" onchange="setSort()">
        <option value="">manual order</option>
        <option value="date">date</option>
        <option value="comment">comment</option>
        <option value="repeats" id="optRep" disabled>repeats</option>
      </select>
      <button id="sortDir" title="Toggle sort direction" onclick="toggleSortDir()" disabled><svg viewBox="0 0 24 24"><path d="M12 19V5m0 0l-5 5m5-5l5 5"/></svg></button>
    </div>
  </div>
</div>
</div>
<div id="list"><div class="empty">Waiting for signals...</div></div>
<footer>&copy; Evgeniy Shumilov &middot; <a href="https://github.com/alive-corpse/web-ir-sniffer">GitHub</a></footer>
<div id="toast"></div>
<script>
var lastJson='',lastData=null;
var sortField='',sortDir=1;
var accAllPending=false,dedupPending=false,emitPending=false;
var I_COPY='<svg viewBox="0 0 24 24"><rect x="9" y="9" width="11" height="11" rx="2"/><path d="M5 15V6a2 2 0 0 1 2-2h9"/></svg>';
var I_X='<svg viewBox="0 0 24 24"><path d="M6 6l12 12M18 6L6 18"/></svg>';
var I_EMIT='<svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="3.5"/><path d="M12 4.5V7M12 17v2.5M4.5 12H7M17 12h2.5M6.7 6.7l1.8 1.8M15.5 15.5l1.8 1.8M17.3 6.7l-1.8 1.8M8.5 15.5l-1.8 1.8"/></svg>';
function fmtSec(s){var h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;return (h?h+':':'')+(m<10&&h?'0':'')+m+':'+(x<10?'0':'')+x;}
function pad2(x){return (x<10?'0':'')+x;}
function fmtTime(c){if(c.w&&c.w>0){var d=new Date(c.w);return pad2(d.getHours())+':'+pad2(d.getMinutes())+':'+pad2(d.getSeconds());}return fmtSec(Math.floor(c.t/1000));}
function esc(s){return String(s).replace(/[&<>"]/g,function(c){return {'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c];});}
async function poll(){
  try{
    var r=await fetch('/codes?now='+Date.now()+'&tz='+(-new Date().getTimezoneOffset())+(sortField?'&sort='+sortField+'&dir='+sortDir:''));
    var txt=await r.text();
    if(txt===lastJson)return;
    var ae=document.activeElement;
    if(ae&&ae.classList&&ae.classList.contains('cmt'))return;
    lastJson=txt;
    var j=JSON.parse(txt);lastData=j;
    if(typeof j.acceptAll==='boolean'){var a=document.getElementById('accAll');if(a&&a.checked!==j.acceptAll&&!accAllPending)a.checked=j.acceptAll;}
    if(typeof j.dedup==='boolean'){var d=document.getElementById('dedup');if(d&&d.checked!==j.dedup&&!dedupPending)d.checked=j.dedup;}
    if(typeof j.emitter==='boolean'){var em=document.getElementById('emitOn');if(em&&em.checked!==j.emitter&&!emitPending)em.checked=j.emitter;}
    var repOpt=document.getElementById('optRep');
    if(repOpt){repOpt.disabled=!j.dedup;if(!j.dedup&&sortField==='repeats'){sortField='';document.getElementById('sortField').value='';lastJson='';}}
    document.getElementById('sortDir').disabled=!sortField;
    document.getElementById('ip').textContent='http://'+j.ip;
    var list=document.getElementById('list');
    if(!j.codes.length){list.innerHTML='<div class="empty">Waiting for signals...</div>';return;}
    var html='';
    for(var i=0;i<j.codes.length;i++){
      var c=j.codes[i];
      html+='<div class="row" draggable="'+(sortField===''?'true':'false')+'" data-t="'+c.t+'" ondragstart="dStart(event,this)" ondragover="dOver(event,this)" ondrop="event.preventDefault()" ondragend="dEnd()"><span class="t">'+fmtTime(c)+'</span><span class="p">'+esc(c.p)+'</span><span class="b">'+c.b+'b</span>'+(j.dedup?'<span class="n" title="times received">\u00D7'+(c.n||1)+'</span>':'')+'<span class="v">'+esc(c.v)+'</span>'
        +'<input class="cmt" maxlength="15" placeholder="comment" value="'+esc(c.c||'')+'" onchange="saveCmt('+c.t+',this)">'
        +(j.emitter?'<button title="Send via IR LED" onclick="emitCode('+c.t+')">'+I_EMIT+'</button>':'')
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
async function setAccAll(on){
  accAllPending=true;
  try{await fetch('/settings',{method:'POST',body:new URLSearchParams({accept:on?'1':'0'})});}catch(e){}
  accAllPending=false;lastJson='';
}
async function setDedup(on){
  dedupPending=true;
  try{await fetch('/settings',{method:'POST',body:new URLSearchParams({dedup:on?'1':'0'})});}catch(e){}
  dedupPending=false;lastJson='';
}
async function setEmit(on){
  emitPending=true;
  try{await fetch('/settings',{method:'POST',body:new URLSearchParams({emit:on?'1':'0'})});}catch(e){}
  emitPending=false;lastJson='';
}
function setSort(){sortField=document.getElementById('sortField').value;lastJson='';}
function toggleSortDir(){if(!sortField)return;sortDir=-sortDir;document.getElementById('sortDir').classList.toggle('desc',sortDir<0);lastJson='';}
async function emitCode(t){
  try{var r=await fetch('/emit',{method:'POST',body:new URLSearchParams({t:String(t)})});var j=await r.json();toast(j.ok?'Signal sent':'Send failed');}catch(e){toast('Send failed');}
}
var dragEl=null;
function dStart(ev,el){dragEl=el;el.classList.add('dragging');try{ev.dataTransfer.effectAllowed='move';}catch(e){}}
function dOver(ev,el){
  if(!dragEl||el===dragEl)return;
  ev.preventDefault();
  var r=el.getBoundingClientRect();
  if((ev.clientY-r.top)>r.height/2)el.parentNode.insertBefore(dragEl,el.nextSibling);
  else el.parentNode.insertBefore(dragEl,el);
}
function dEnd(){
  if(!dragEl)return;
  dragEl.classList.remove('dragging');
  dragEl=null;
  saveOrder();
}
async function saveOrder(){
  var rows=document.querySelectorAll('#list .row'),ids=[];
  for(var i=0;i<rows.length;i++)ids.push(rows[i].getAttribute('data-t'));
  if(!ids.length)return;
  try{await fetch('/reorder',{method:'POST',body:new URLSearchParams({order:ids.join(',')})});lastJson='';toast('Order saved');}catch(e){}
}
function mdEsc(s){return String(s).replace(/\|/g,'\\|');}
function fmtRow(c){return '| '+c.p+' | '+c.b+' | '+c.v+' | '+mdEsc(c.c||'')+' |';}
async function copyAll(){
  if(!lastData||!lastData.codes.length){toast('Empty list');return;}
  var lines=['# IR Sniffer export','','| Protocol | Bits | Value | Comment |','| --- | --- | --- | --- |'];
  for(var i=0;i<lastData.codes.length;i++)lines.push(fmtRow(lastData.codes[i]));
  cpText(lines.join('\n'));
}
function downloadFile(){window.location.href='/export'+(sortField?'?sort='+sortField+'&dir='+sortDir:'');}
async function clearList(){
  if(!confirm('Clear the code list and all comments?'))return;
  try{await fetch('/clear',{method:'POST'});lastJson='';}catch(e){}
}
async function clearNoCmt(){
  if(!confirm('Delete all codes WITHOUT comments? Commented entries are kept.'))return;
  try{var r=await fetch('/clear-uncommented',{method:'POST'});var j=await r.json();toast('Removed '+j.removed+', kept '+j.kept);}catch(e){}
  lastJson='';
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
  server.sendHeader("Cache-Control", "no-store");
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

void readSortArgs() {
  String sfArg = server.arg("sort");
  gSortField = (sfArg == "date") ? 1 : ((sfArg == "comment") ? 2 : ((sfArg == "repeats") ? 3 : 0));
  gSortDir = (server.arg("dir") == "-1") ? -1 : 1;
}

void handleCodes() {
  String nowArg = server.arg("now");
  if (nowArg.length() > 0) {
    int64_t nowMs = strtoll(nowArg.c_str(), nullptr, 10);
    if (nowMs > 100000000000LL && nowMs < 4000000000000LL) {
      syncEpochMs = nowMs;
      syncMillis = millis();
      browserSynced = true;
    }
  }
  String tzArg = server.arg("tz");
  if (tzArg.length() > 0) {
    int32_t tz = (int32_t)strtol(tzArg.c_str(), nullptr, 10);
    if (tz >= -840 && tz <= 900) tzOffsetMinutes = tz;
  }
  readSortArgs();
  static String out;
  out = "";
  out.reserve(7168);
  char hexval[24];
  char wbuf[24];
  out += "{\"ip\":\"";
  out += WiFi.localIP().toString();
  out += "\",\"acceptAll\":";
  out += acceptAllCodes ? "true" : "false";
    out += ",\"dedup\":";
    out += dedupAllCodes ? "true" : "false";
    out += ",\"emitter\":";
    out += flags.emitterOn ? "true" : "false";
    out += ",\"codes\":[";
  uint8_t nOrd = buildOrder();
  bool first = true;
  for (uint8_t i = 0; i < nOrd; i++) {
    uint8_t idx = orderIdx[i];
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
    out += '"';
    snprintf(wbuf, sizeof(wbuf), ",\"w\":%lld", (long long)entryWallMs(e.ts));
    out += wbuf;
    out += ",\"n\":";
    out += String((unsigned long)e.repeats);
    out += '}';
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

void handleClearUncommented() {
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  uint8_t n = 0;
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((oldest + i) % kHistorySize);
    if (comments[idx][0] == 0) continue;
    tmpH[n] = history[idx];
    memcpy(tmpC[n], comments[idx], sizeof(comments[idx]));
    n++;
  }
  uint8_t removed = (uint8_t)(histCount - n);
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpH[i];
    memcpy(comments[i], tmpC[i], sizeof(comments[i]));
  }
  histHead = (uint8_t)(n % kHistorySize);
  histCount = n;
  Serial.printf("[WEB] Cleared %u entries without comments (%u kept).\n",
                (unsigned)removed, (unsigned)n);
  char resp[64];
  snprintf(resp, sizeof(resp), "{\"ok\":true,\"kept\":%u,\"removed\":%u}",
           (unsigned)n, (unsigned)removed);
  server.send(200, "application/json", resp);
}

void handleExport() {
  readSortArgs();
  String out;
  out.reserve(3072);
  out += "# IR Sniffer export\n\n";
  out += "| Protocol | Bits | Value | Comment |\n";
  out += "| --- | --- | --- | --- |\n";
  char hexval[24];
  uint8_t nOrd = buildOrder();
  for (uint8_t i = 0; i < nOrd; i++) {
    uint8_t idx = orderIdx[i];
    const IRCodeEntry& e = history[idx];
    snprintf(hexval, sizeof(hexval), "0x%llX", (unsigned long long)e.value);
    String cmt(comments[idx]);
    cmt.replace("|", "\\|");
    out += "| ";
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
  uint8_t n = 0;
  bool found = false;
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((oldest + i) % kHistorySize);
    if (!found && history[idx].ts == ts) {
      found = true;
      continue;
    }
    tmpH[n] = history[idx];
    memcpy(tmpC[n], comments[idx], sizeof(comments[idx]));
    n++;
  }
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpH[i];
    memcpy(comments[i], tmpC[i], sizeof(comments[i]));
  }
  histHead = (uint8_t)(n % kHistorySize);
  histCount = n;
  server.send(200, "application/json", found ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"code not found\"}");
}

void handleEmit() {
  if (!flags.emitterOn) {
    server.send(200, "application/json", "{\"ok\":false,\"error\":\"emitter disabled\"}");
    return;
  }
  uint32_t ts = (uint32_t)strtoul(server.arg("t").c_str(), nullptr, 10);
  for (uint8_t i = 0; i < histCount; i++) {
    uint8_t idx = (uint8_t)((histHead + kHistorySize - 1 - i) % kHistorySize);
    if (history[idx].ts != ts) continue;
    const IRCodeEntry& e = history[idx];
    Serial.printf("[EMIT] %s | Bits: %u | Value: 0x%llX\n", typeToString(e.type).c_str(),
                  (unsigned)e.bits, (unsigned long long)e.value);
    bool ok = emitter.send(e.type, e.value, e.bits);
    server.send(200, "application/json",
                ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"protocol not supported\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":false,\"error\":\"code not found\"}");
}

void handleReorder() {
  String a = server.arg("order");
  uint32_t wanted[kHistorySize];
  uint8_t nWant = 0;
  bool malformed = false;
  uint32_t acc = 0;
  bool inNum = false;
  for (int i = 0; i <= (int)a.length(); i++) {
    char ch = (i < (int)a.length()) ? a.charAt(i) : ',';
    if (ch >= '0' && ch <= '9') {
      acc = acc * 10 + (uint32_t)(ch - '0');
      inNum = true;
    } else if (inNum) {
      if (nWant < kHistorySize) wanted[nWant++] = acc;
      acc = 0;
      inNum = false;
    }
  }
  bool used[kHistorySize] = {};
  uint8_t n = 0;
  uint8_t oldest = (uint8_t)((histHead + kHistorySize - histCount) % kHistorySize);
  for (uint8_t i = 0; i < nWant && !malformed; i++) {
    bool found = false;
    for (uint8_t k = 0; k < histCount; k++) {
      uint8_t idx = (uint8_t)((oldest + k) % kHistorySize);
      if (!used[idx] && history[idx].ts == wanted[i]) {
        used[idx] = true;
        tmpH[n] = history[idx];
        memcpy(tmpC[n], comments[idx], sizeof(comments[idx]));
        n++;
        found = true;
        break;
      }
    }
    if (!found) malformed = true;
  }
  if (malformed || n != nWant || n == 0) {
    server.send(200, "application/json", "{\"ok\":false,\"error\":\"invalid order\"}");
    return;
  }
  // wanted[0] is the top row; ring slot n-1 is displayed first (top)
  for (uint8_t i = 0; i < n; i++) {
    history[i] = tmpH[n - 1 - i];
    memcpy(comments[i], tmpC[n - 1 - i], sizeof(comments[i]));
  }
  histHead = (uint8_t)(n % kHistorySize);
  histCount = n;
  Serial.println(F("[WEB] Code list reordered."));
  server.send(200, "application/json", "{\"ok\":true}");
}

void sendSettingsJson() {
  String out = "{\"acceptAll\":";
  out += acceptAllCodes ? "true" : "false";
  out += ",\"dedup\":";
  out += dedupAllCodes ? "true" : "false";
  out += ",\"emitter\":";
  out += flags.emitterOn ? "true" : "false";
  out += "}";
  server.send(200, "application/json", out);
}

void handleSettingsGet() {
  sendSettingsJson();
}

void handleSettingsPost() {
  if (server.hasArg("accept")) {
    bool next = (server.arg("accept") == "1" || server.arg("accept") == "true");
    if (next != acceptAllCodes) {
      Serial.printf("[WEB] Accept-all mode %s\n", next ? "ON" : "OFF");
      acceptAllCodes = next;
    }
  }
  if (server.hasArg("dedup")) {
    bool next = (server.arg("dedup") == "1" || server.arg("dedup") == "true");
    if (next != dedupAllCodes) {
      Serial.printf("[WEB] Dedup mode %s\n", next ? "ON" : "OFF");
      dedupAllCodes = next;
      if (next) historyCollapseDuplicates();
    }
  }
  if (server.hasArg("emit")) {
    bool next = (server.arg("emit") == "1" || server.arg("emit") == "true");
    if (next != flags.emitterOn) {
      Serial.printf("[WEB] IR emitter %s\n", next ? "ON" : "OFF");
      flags.emitterOn = next;
      saveFlags();
    }
  }
  sendSettingsJson();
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
  if (results.decode_type == NEC && results.value == 0xFFFFFFFFFFFFFFFFULL) {
    recv.resume();
    return;
  }
  if (!acceptAllCodes) {
    if (results.bits == 0 || results.decode_type == UNKNOWN) {
      recv.resume();
      return;
    }
  }

  uint32_t now = millis();
  bool duplicate = ((int)results.decode_type == lastType) &&
                   ((uint64_t)results.value == lastValue) &&
                   (now - lastMs < 500);
  if (dedupAllCodes && !duplicate) {
    if (historyMergeDuplicate(results)) {
      recv.resume();
      return;
    }
  }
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
  loadFlags();

  recv.setTolerance(kTolerancePercent);
  recv.enableIRIn();
  emitter.begin();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/networks", HTTP_GET, handleNetworks);
  server.on("/connect", HTTP_ANY, handleConnect);
  server.on("/codes", HTTP_GET, handleCodes);
  server.on("/comment", HTTP_ANY, handleComment);
  server.on("/delete", HTTP_ANY, handleDelete);
  server.on("/emit", HTTP_ANY, handleEmit);
  server.on("/reorder", HTTP_ANY, handleReorder);
  server.on("/settings", HTTP_GET, handleSettingsGet);
  server.on("/settings", HTTP_POST, handleSettingsPost);
  server.on("/clear", HTTP_ANY, handleClear);
  server.on("/clear-uncommented", HTTP_ANY, handleClearUncommented);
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