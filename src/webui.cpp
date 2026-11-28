#include "webui.h"
#include "model.h"
#include "net.h"
#include <WebServer.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include "led.h"
#include "bambuddy.h"

extern QueueSnap g_queue;   // main.cpp

static WebServer *web = nullptr;
static Requests *pending = nullptr;   // the loop pass's Requests while handleClient runs

static const char PAGE[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>bambuddyBoard</title>
<style>
:root{color-scheme:dark;--bg:#141413;--card:#22221f;--text:#eee;--muted:#999;--green:#00ae42;--amber:#ef9f27}
body{margin:0;background:var(--bg);color:var(--text);font:16px system-ui,sans-serif}
main{max-width:520px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:4px 0 2px}.sub{color:var(--muted);font-size:13px;margin-bottom:16px}
.card{background:var(--card);border-radius:10px;padding:14px 16px;margin-bottom:12px}
.row{display:flex;align-items:center;justify-content:space-between;gap:12px;padding:8px 0}
.row+.row{border-top:1px solid #333}
label{flex:1}small{display:block;color:var(--muted);font-size:12px}
input[type=range]{width:150px;accent-color:var(--green)}
select{background:#333;color:var(--text);border:0;border-radius:6px;padding:6px 8px;font:inherit}
.val{min-width:3.2em;text-align:right;color:var(--muted);font-variant-numeric:tabular-nums}
.p{display:flex;justify-content:space-between;padding:4px 0;font-size:14px}
.wait{color:var(--amber);font-weight:600}
.ign{padding:2px 8px;font-size:12px;margin-left:4px}
.btns{display:flex;flex-wrap:wrap;gap:8px;padding-bottom:6px}
button{background:#333;color:var(--text);border:0;border-radius:6px;padding:8px 12px;font:inherit}
button:active{background:var(--green)}
#msg{height:18px;font-size:13px;color:var(--muted)}
</style></head><body><main>
<h1>bambuddyBoard</h1><div class="sub" id="sub">loading...</div>
<div class="card">
<div class="row"><label>Brightness</label><input type="range" id="brightness" min="4" max="255"><span class="val" id="brightness_v"></span></div>
<div class="row"><label>Screen orientation</label><select id="rot">
<option value="0">Portrait</option><option value="1">Landscape</option>
<option value="2">Portrait, flipped</option><option value="3">Landscape, flipped</option></select></div>
<div class="row"><label>Dim after<small>no touches for this long</small></label><select id="dim"></select></div>
<div class="row"><label>Screen off after<small>stays dimmed while a plate waits</small></label><select id="off"></select></div>
</div>
<div class="card">
<div class="row"><label>LED<small>blinks amber until a waiting plate's tile is tapped</small></label><select id="led">
<option value="status">On</option><option value="off">Off</option></select></div>
<div class="row"><label>LED level<small>the blue "can't reach Bambuddy" pulse; alerts are always full</small></label><input type="range" id="ledlvl" min="0" max="255"><span class="val" id="ledlvl_v"></span></div>
</div>
<div class="card"><div class="row"><label>Test the LED<small>look at the back of the board</small></label></div>
<div class="btns"><button data-t="new">Plate waiting</button><button data-t="two">Two waiting</button>
<button data-t="hms">Printer notice</button><button data-t="cleared">Cleared</button><button data-t="failed">Clear failed</button><button data-t="offline">Offline</button></div></div>
<div class="card" id="printers"></div>
<div class="card" id="queue"></div>
<div id="msg"></div>
</main><script>
const T=[[0,'Never'],[30,'30 s'],[60,'1 min'],[120,'2 min'],[300,'5 min'],[600,'10 min'],[1800,'30 min'],[3600,'1 hour'],[7200,'2 hours']];
const $=id=>document.getElementById(id);
function opts(sel,v){sel.innerHTML='';let seen=false;for(const [s,t] of T){const o=new Option(t,s);if(s==v)seen=true;sel.add(o)}
 if(!seen)sel.add(new Option(v+' s',v));sel.value=v}
function show(c){$('brightness').value=c.brightness;$('brightness_v').textContent=c.brightness;$('rot').value=c.rot;
 opts($('dim'),c.dim);opts($('off'),c.off);$('led').value=c.led;$('ledlvl').value=c.ledlvl;$('ledlvl_v').textContent=c.ledlvl}
function esc(s){return String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
function printers(list){$('printers').innerHTML=list.length?list.map((p,i)=>'<div class="p"><span>'+esc(p.name)+
 (p.hms?'<small style="color:'+(p.hmsIgnored?'var(--muted)':p.hmsSeverity<=2?'#e24b4a':'var(--amber)')+'">'+(p.hmsIgnored?'ignored: ':'')+esc(p.hms)+(p.hmsCount>1?' (+'+(p.hmsCount-1)+' more)':'')+
 ' <button class="ign" data-i="'+i+'" data-id="'+p.id+'" data-k="'+p.hmsKey+'" data-g="'+(p.hmsIgnored?0:1)+'">'+(p.hmsIgnored?'Show':'Ignore')+'</button></small>':'')+'</span><span'+
 (p.alert?' class="wait">waiting for a clear':'>'+(p.state?esc(p.state.toLowerCase())+(p.progress>=0&&p.state=='RUNNING'?' '+p.progress+'%':''):'no status'))+'</span></div>').join(''):'<div class="p">no printers yet</div>'}
function queue(q){$('queue').innerHTML='<div class="p"><b>Queue</b><span>'+(q.have?q.total+' job'+(q.total==1?'':'s')+(q.ok?'':', old'):'not fetched yet')+'</span></div>'+
 q.jobs.map(j=>'<div class="p"><span>'+esc(j.name)+'<small>'+esc(j.printer)+'</small></span><span'+(j.printing?' style="color:var(--green)">printing':'>waiting')+'</span></div>').join('')}
async function load(){try{const s=await (await fetch('/api/state')).json();show(s.cfg);printers(s.printers);queue(s.queue);
 $('sub').textContent='firmware '+s.fw+' · '+s.ip}catch(e){$('sub').textContent='board not answering'}}
let t=null;
async function send(o){$('msg').textContent='saving...';try{const r=await fetch('/api/settings',{method:'POST',
 headers:{'Content-Type':'application/json'},body:JSON.stringify(o)});if(!r.ok)throw new Error(await r.text());
 show(await r.json());$('msg').textContent='saved'}catch(e){$('msg').textContent='not saved: '+e.message}}
for(const id of ['brightness','ledlvl'])$(id).oninput=()=>{$(id+'_v').textContent=$(id).value;clearTimeout(t);
 t=setTimeout(()=>send({[id]:+$(id).value}),250)};
for(const id of ['rot','dim','off'])$(id).onchange=()=>send({[id]:+$(id).value});
$('led').onchange=()=>send({led:$('led').value});
for(const b of document.querySelectorAll('[data-t]'))b.onclick=async()=>{$('msg').textContent='testing...';
 try{const r=await fetch('/api/test',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({led:b.dataset.t})});
 $('msg').textContent=await r.text()}catch(e){$('msg').textContent='board not answering'}};
$('printers').onclick=async e=>{const b=e.target.closest('.ign');if(!b)return;$('msg').textContent='...';
 try{const r=await fetch('/api/hms',{method:'POST',headers:{'Content-Type':'application/json'},
 body:JSON.stringify({slot:+b.dataset.i,id:+b.dataset.id,key:+b.dataset.k,ignore:b.dataset.g=='1'})});$('msg').textContent=await r.text();
 const s=await (await fetch('/api/state')).json();printers(s.printers)}catch(e){$('msg').textContent='board not answering'}};
load();setInterval(()=>{if(!document.hidden)fetch('/api/state').then(r=>r.json()).then(s=>{printers(s.printers);queue(s.queue)}).catch(()=>{})},5000);
</script></body></html>)HTML";

static void sendJson(int code, JsonDocument &d) {
  String s;
  serializeJson(d, s);
  web->sendHeader("Cache-Control", "no-store");
  web->send(code, "application/json", s);
}

static void cfgInto(JsonObject o) {
  const Settings &s = g_settings;
  o["brightness"] = s.brightness;
  o["rot"] = s.rot;
  o["dim"] = s.dim;
  o["off"] = s.off;
  o["led"] = s.led == LedMode::Off ? "off" : "status";
  o["ledlvl"] = s.ledLevel;
}

static void handleState() {
  JsonDocument d;
  cfgInto(d["cfg"].to<JsonObject>());
  d["fw"] = FW_VERSION;
  d["ip"] = netLocalIp();
  JsonArray list = d["printers"].to<JsonArray>();
  for (int i = 0; i < g_printerCount; i++) {
    const Printer &p = g_printers[i];
    JsonObject o = list.add<JsonObject>();
    o["id"] = p.id;
    o["name"] = p.name;
    o["alert"] = p.alert;
    if (p.fresh()) {
      o["state"] = p.state;
      o["progress"] = p.progress;
      if (p.hmsCount) {
        o["hms"] = p.hms;
        o["hmsCount"] = p.hmsCount;
        o["hmsSeverity"] = p.hmsSeverity;
        o["hmsKey"] = p.hmsKey();
        o["hmsIgnored"] = !p.hmsShown();
      }
    }
    if (p.have) {   // what the Detail screen shows (the last status, even a stale one)
      const PrinterInfo &f = p.info;
      o["job"] = f.job;
      o["layer"] = f.layer;
      o["layers"] = f.layers;
      o["nozzle"] = f.nozzle;
      o["bed"] = f.bed;
      o["ams"] = f.amsCount;
      o["trayNow"] = f.trayNow;
      o["jobSlots"] = f.jobSlots;
      JsonArray tr = o["trays"].to<JsonArray>();   // A1-A4, Ext: "" empty, else "TYPE #RRGGBB"
      for (int k = 0; k < TRAY_SLOTS; k++) {
        const Tray &t = f.trays[k];
        char s[32] = "";
        if (t.loaded && t.hasColor)
          snprintf(s, sizeof s, "%s #%02X%02X%02X", t.type, (t.color >> 11) * 255 / 31,
                   ((t.color >> 5) & 63) * 255 / 63, (t.color & 31) * 255 / 31);
        else if (t.loaded) snprintf(s, sizeof s, "%s ?", t.type);
        tr.add(s);
      }
    }
  }
  JsonObject q = d["queue"].to<JsonObject>();
  q["have"] = g_queue.have;
  q["ok"] = g_queue.ok;
  q["total"] = g_queue.total;
  JsonArray jobs = q["jobs"].to<JsonArray>();
  for (int i = 0; i < g_queue.count; i++) {
    const QueueJob &j = g_queue.jobs[i];
    JsonObject o = jobs.add<JsonObject>();
    o["name"] = j.name;
    o["printer"] = j.printer;
    o["printing"] = j.printing;
  }
  sendJson(200, d);
}

// The Host header must be the board's own address: a page from somewhere else that got a
// browser to talk to the board (DNS rebinding) carries its own name there.
static bool hostOk() {
  String host = web->hostHeader();
  const int colon = host.indexOf(':');
  if (colon >= 0) host = host.substring(0, colon);
  if (host == WiFi.localIP().toString()) return true;
  web->send(403, "text/plain", "use the board's IP address");
  return false;
}

static void handleSettings() {
  if (!hostOk()) return;
  // JSON only: a plain HTML form on another site can't send this content type, and a
  // script would need a CORS preflight, which this server never answers.
  if (!web->header("Content-Type").startsWith("application/json")) {
    web->send(415, "text/plain", "JSON only");
    return;
  }
  JsonDocument in;
  if (deserializeJson(in, web->arg("plain")) || !in.is<JsonObject>()) {
    web->send(400, "text/plain", "bad json");
    return;
  }
  if (!pending) { web->send(503, "text/plain", "busy"); return; }
  protocolApplyConfig(in.as<JsonObjectConst>(), *pending);   // main.cpp applies and saves it
  JsonDocument out;
  cfgInto(out.to<JsonObject>());
  sendJson(200, out);
}

// LED test patterns; nothing about the printers changes.
static void handleTest() {
  if (!hostOk()) return;
  if (!web->header("Content-Type").startsWith("application/json")) {
    web->send(415, "text/plain", "JSON only");
    return;
  }
  JsonDocument in;
  deserializeJson(in, web->arg("plain"));
  const char *t = in["led"] | "";
  if (!strcmp(t, "new")) { ledBlink(255, 110, 0, 10, 70, 70); ledTest(1, false, 9000); }
  else if (!strcmp(t, "two")) ledTest(2, false, 8000);
  else if (!strcmp(t, "cleared")) ledBlink(0, 255, 60, 3, 150, 150);
  else if (!strcmp(t, "failed")) ledBlink(255, 0, 0, 3, 400, 250);
  else if (!strcmp(t, "offline")) ledTest(0, true, 8000);
  else if (!strcmp(t, "hms")) {   // the first tile, from its next status (a few seconds)
    g_hmsDemoUntil = (millis() + 20000) | 1;
    web->send(200, "text/plain", "a test notice on the first printer's tile for 20 s");
    return;
  }
  else { web->send(400, "text/plain", "unknown test"); return; }
  web->send(200, "text/plain", g_settings.led == LedMode::Off ? "LED is off: turn it on above to see the test"
                                                               : "playing on the LED");
}

// Ignore a printer's notification on the board, or show it again. Bambuddy keeps it either way.
static void handleHms() {
  if (!hostOk()) return;
  if (!web->header("Content-Type").startsWith("application/json")) {
    web->send(415, "text/plain", "JSON only");
    return;
  }
  JsonDocument in;
  if (deserializeJson(in, web->arg("plain")) || !in["slot"].is<int>() || !in["id"].is<int16_t>() ||
      !in["key"].is<uint32_t>()) {
    web->send(400, "text/plain", "bad json");
    return;
  }
  const bool ignore = in["ignore"] | true;
  if (!hmsSetIgnored(in["slot"].as<int>(), in["id"].as<int16_t>(), in["key"].as<uint32_t>(), ignore)) {
    web->send(409, "text/plain", "that notice changed or went away");
    return;
  }
  web->send(200, "text/plain", ignore ? "ignored on the board until it changes" : "shown again");
}

void webuiStart() {
  if (web) return;
  web = new WebServer(80);
  static const char *headers[] = {"Content-Type"};
  web->collectHeaders(headers, 1);
  web->on("/", HTTP_GET, []() {
    if (!hostOk()) return;
    web->sendHeader("Cache-Control", "no-store");
    web->send_P(200, "text/html; charset=utf-8", PAGE);
  });
  web->on("/api/state", HTTP_GET, []() { if (hostOk()) handleState(); });
  web->on("/api/settings", HTTP_POST, handleSettings);
  web->on("/api/test", HTTP_POST, handleTest);
  web->on("/api/hms", HTTP_POST, handleHms);
  web->onNotFound([]() { web->send(404, "text/plain", "not found"); });
  web->begin();
}

void webuiStop() {
  if (!web) return;
  web->stop();
  delete web;
  web = nullptr;
}

void webuiLoop(Requests &req) {
  if (!web) return;
  pending = &req;
  web->handleClient();
  pending = nullptr;
}
