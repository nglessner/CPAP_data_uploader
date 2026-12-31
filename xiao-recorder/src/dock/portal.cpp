#ifdef DOCK_DUMMY_BUS
#include "portal.h"

#include <Arduino.h>
#include <Preferences.h>
#include <atomic>
#include <esp_http_server.h>
#include "radio.h"

namespace dock {
namespace portal {
namespace {

httpd_handle_t server = nullptr;
std::atomic<bool> saved{false};

const char page[] = R"HTML(<!doctype html>
<meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Dock Wi-Fi</title>
<style>
body{font:17px system-ui;margin:2em auto;max-width:24em;padding:0 1em;color:#193341}
input,button{display:block;width:100%;box-sizing:border-box;margin:.4em 0 1em;padding:.7em;font:inherit;border:1px solid #839ba8;border-radius:.5em}
button{background:#116558;color:white} button:disabled{opacity:.55}
ul{list-style:none;padding:0} li{display:flex;align-items:center;justify-content:space-between;gap:1em;border-top:1px solid #ccd9dd;padding:.35em 0;overflow-wrap:anywhere;white-space:pre-wrap}
li button{width:auto;margin:0;background:white;color:#923525;padding:.4em .6em}
h2{font-size:1.1em;margin:1.6em 0 .5em} #status{font-weight:600}
</style>
<h1>Dock Wi-Fi</h1>
<p>Save a 2.4 GHz network or update its password. The dock tries the newest entry first. Saving closes setup.</p>
<form id="network" method="post">
<label>Network name<input id="ssid" maxlength="32" required autocapitalize="none" spellcheck="false"></label>
<label>Password<input type="password" id="password" minlength="8" maxlength="63" required></label>
<button>Save network</button></form><p role="status" id="status"></p>
<h2 id="heading">Saved networks</h2><ul id="list"></ul>
<script>
const byId = id => document.getElementById(id);
const form = byId('network'), message = byId('status');
function busy(value) {
  document.querySelectorAll('button').forEach(b => b.disabled = value);
}
async function refresh() {
  const result = await fetch('/networks', {cache:'no-store'});
  if (!result.ok) throw Error();
  const {names,limit} = await result.json();
  byId('heading').textContent = 'Saved networks (' + names.length + ' of ' + limit + ')';
  byId('list').replaceChildren();
  for (const name of names) {
    const row = document.createElement('li'), button = document.createElement('button');
    row.textContent = name;
    button.textContent = 'Forget';
    button.onclick = () => {
      if (confirm('Forget ' + name + '?')) change('/forget', {ssid:name});
    };
    row.append(button);
    byId('list').append(row);
  }
}
async function change(path, body) {
  busy(true);
  try {
    const result = await fetch(path, {method:'POST', headers:{'Content-Type':'application/json'},
      body:JSON.stringify(body)});
    if (result.ok && path === '/') {
      form.reset();
      message.textContent = 'Saved. For travel setup, power off before reconnecting the machine lead.';
      return;
    }
    if (result.ok) {
      await refresh();
      message.textContent = 'Network forgotten.';
    } else if (result.status === 409) {
      message.textContent = 'All five slots are full. Forget a network below, then save again.';
    } else {
      message.textContent = 'Could not save. Check the name (1–32 bytes) and password (8–63 bytes).';
    }
  } catch {
    message.textContent = 'Connection lost. Check the dock light before trying again.';
  }
  busy(false);
}
form.onsubmit = e => {
  e.preventDefault();
  return change('/', {ssid:byId('ssid').value, password:byId('password').value});
};
refresh().catch(() => message.textContent = 'Could not load saved networks. Reopen setup.');
</script>)HTML";

bool header(httpd_req_t* req, const char* name, const char* expected) {
    char value[48];
    return httpd_req_get_hdr_value_str(req, name, value, sizeof value) == ESP_OK &&
           !strcmp(value, expected);
}

bool readBlob(Preferences& prefs, Networks& out) {
    if (!prefs.isKey("network")) { out = {}; return true; }
    uint8_t blob[sizeof(Networks)];
    size_t bytes = prefs.getBytes("network", blob, sizeof blob);
    if (!bytes) return false;
    // A damaged record reads as an empty list. Refusing it would block
    // every later save while travelling.
    out.restore(blob, bytes);
    return true;
}

esp_err_t handle(httpd_req_t* req) {
    if (!radio::serving() || saved.load() || !header(req, "Host", "192.168.4.1")) return ESP_FAIL;
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    if (req->method == HTTP_GET) {
        if (!strcmp(req->uri, "/")) return httpd_resp_sendstr(req, page);
        Networks networks{};
        load(networks);
        JsonDocument doc;
        doc["limit"] = Networks::LIMIT;
        JsonArray names = doc["names"].to<JsonArray>();
        for (size_t i = 0; i < networks.count; ++i) names.add(networks.list[i].ssid);
        String json;
        serializeJson(doc, json);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, json.c_str());
    }

    char body[640];
    if (!header(req, "Origin", "http://192.168.4.1") ||
        !header(req, "Content-Type", "application/json") ||
        !req->content_len || req->content_len > sizeof body) return ESP_FAIL;
    size_t n = 0;
    while (n < req->content_len) {
        if (!radio::serving()) return ESP_FAIL;
        int got = httpd_req_recv(req, body + n, req->content_len - n);
        if (got <= 0) return ESP_FAIL;
        n += got;
    }
    bool forget = !strcmp(req->uri, "/forget");
    Network candidate{};
    if (forget) {
        JsonDocument doc;
        if (deserializeJson(doc, static_cast<const char*>(body), n, DeserializationOption::NestingLimit(1)) ||
            doc.size() != 1) return ESP_FAIL;
        JsonString name = doc["ssid"].as<JsonString>();
        if (!name || !name.size() || name.size() > 32 || strlen(name.c_str()) != name.size())
            return ESP_FAIL;
        memcpy(candidate.ssid, name.c_str(), name.size() + 1);
    } else if (!parseNetwork(body, n, candidate)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid network");
    }
    Preferences prefs;
    Networks networks{};
    if (!radio::serving() || !prefs.begin("dock-wifi", false) || !readBlob(prefs, networks))
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Read failed");
    if (forget) {
        if (!networks.forget(candidate.ssid))
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unknown network");
    } else if (!networks.save(candidate)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "Full");
    }
    if (!radio::serving() || prefs.putBytes("network", &networks, sizeof networks) != sizeof networks)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Save failed");
    prefs.end();
    if (forget) return httpd_resp_sendstr(req, "Forgotten");
    esp_err_t result = httpd_resp_sendstr(req, "Saved");
    // Let the phone receive the response. Only the HTTP task waits.
    vTaskDelay(pdMS_TO_TICKS(750));
    saved.store(true);
    return result;
}

}  // namespace

bool load(Networks& out) {
    out = {};
    Preferences prefs;
    return prefs.begin("dock-wifi", true) && readBlob(prefs, out);
}

bool start() {
    saved.store(false);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.task_priority = 2;
    config.recv_wait_timeout = config.send_wait_timeout = 2;
    config.lru_purge_enable = true;
    if (httpd_start(&server, &config) != ESP_OK) return false;
    httpd_uri_t route{};
    route.uri = "/";
    route.handler = handle;
    route.method = HTTP_GET;
    if (httpd_register_uri_handler(server, &route) != ESP_OK) return false;
    route.uri = "/networks";
    if (httpd_register_uri_handler(server, &route) != ESP_OK) return false;
    route.method = HTTP_POST;
    route.uri = "/forget";
    if (httpd_register_uri_handler(server, &route) != ESP_OK) return false;
    route.uri = "/";
    return httpd_register_uri_handler(server, &route) == ESP_OK;
}

bool finished() { return saved.load(); }

// The radio owner switches Wi-Fi off before waiting for a slow HTTP client.
void stop() {
    if (server) httpd_stop(server);
    server = nullptr;
}

}  // namespace portal
}  // namespace dock
#endif
