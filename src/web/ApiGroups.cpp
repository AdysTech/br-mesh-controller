// ============================================================================
//  API routes — group management + group-level control (see ApiGroups.h).
//
//  All control goes through the MeshController public surface (the one seam —
//  BRIDGE_PLAN §7/§8): this file never touches BLE or the codec.
// ============================================================================
#include "ApiGroups.h"

#include <Arduino.h>
#include <cstring>
#include <cstdlib>
#include "WebLog.h"   // leveled logger (P2.11)

#include "config.h"
#include "MeshController.h"
#include "ApiHttp.h"

extern MeshController g_mesh;

// ----------------------------------------------------------------------------
//  {rgb:[r,g,b]} — pull the three ints between the first '[' after "rgb" and its
//  closing ']'. Returns false when the field is absent or malformed. (Same shape
//  as the per-light parseRgb in ApiLights.cpp.)
// ----------------------------------------------------------------------------
static bool parseRgb(const String &body, uint8_t &r, uint8_t &g, uint8_t &b) {
  size_t p = body.indexOf("\"rgb\"");
  if (p == -1) return false;
  p = body.indexOf('[', p);
  if (p == -1) return false;
  p++;

  int vals[3] = { 0, 0, 0 };
  int i = 0;
  int cur = 0;
  bool any = false;
  for (size_t len = body.length(); p < len; p++) {
    char c = body[p];
    if (c >= '0' && c <= '9') { cur = cur * 10 + (c - '0'); any = true; }
    else if (c == ',' && i < 2) { if (!any) return false; vals[i++] = cur; cur = 0; any = false; }
    else if (c == ']') { if (!any || i != 2) return false; vals[2] = cur; break; }
    else if (!(c == ' ' || c == '\t')) return false;
  }
  if (i != 2) return false;
  for (int k = 0; k < 3; k++) if (vals[k] < 0 || vals[k] > 255) return false;
  r = (uint8_t)vals[0]; g = (uint8_t)vals[1]; b = (uint8_t)vals[2];
  return true;
}

// ----------------------------------------------------------------------------
//  GET /api/groups — every group with its name, believed state, and members
//  (membership is derived: the registered lights whose gid matches).
// ----------------------------------------------------------------------------
static esp_err_t apiGroupsGetHandler(httpd_req_t *req) {
  const std::map<uint8_t, GroupInfo> &groups = g_mesh.groups();
  cJSON *arr = cJSON_CreateArray();
  if (!arr) { apiSendError(req, 500, "groups build failed"); return ESP_FAIL; }

  for (const auto &kv : groups)
  {
    if (kv.first == 0) continue;   // gid 0 = "unassigned", not a listed group
    const GroupInfo &g = kv.second;
    cJSON *o = cJSON_CreateObject();
    if (!o) { cJSON_Delete(arr); apiSendError(req, 500, "groups build failed"); return ESP_FAIL; }
    cJSON_AddNumberToObject(o, "gid", kv.first);
    cJSON_AddStringToObject(o, "name", g.name.c_str());
    cJSON_AddBoolToObject(o, "on", g.on);
    cJSON_AddNumberToObject(o, "brightness", g.brightness);
    cJSON *rgb = cJSON_CreateArray();
    cJSON_AddItemToArray(rgb, cJSON_CreateNumber(g.rgbR));
    cJSON_AddItemToArray(rgb, cJSON_CreateNumber(g.rgbG));
    cJSON_AddItemToArray(rgb, cJSON_CreateNumber(g.rgbB));
    cJSON_AddItemToObject(o, "rgb", rgb);
    cJSON_AddNumberToObject(o, "ct", g.ct);
    cJSON_AddNumberToObject(o, "mode", g.colorMode);
    std::vector<uint8_t> members;
    g_mesh.groupMembers(kv.first, members);
    cJSON *mem = cJSON_CreateArray();
    for (uint8_t m : members)
      cJSON_AddItemToArray(mem, cJSON_CreateNumber(m));
    cJSON_AddItemToObject(o, "members", mem);
    cJSON_AddItemToArray(arr, o);
  }
  apiSendCJson(req, 200, arr);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
//  POST /api/groups  {"name":"..."} — create a named group, allocate a free gid.
// ----------------------------------------------------------------------------
static esp_err_t apiGroupsPostHandler(httpd_req_t *req) {
  if (!g_mesh.started()) { apiSendError(req, 503, "engine offline (provisioning mode)"); return ESP_FAIL; }

  std::string name = apiJsonString(apiReadBody(req, 256), "name");
  if (name.size() > 32) name.resize(32);

  uint8_t gid = 0;
  if (!g_mesh.groupCreate(name, gid)) {
    apiSendError(req, 500, "could not create group (no free gid?)");
    return ESP_FAIL;
  }
  std::string actual = g_mesh.groups().at(gid).name;
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "group build failed"); return ESP_FAIL; }
  cJSON_AddNumberToObject(o, "gid", gid);
  cJSON_AddStringToObject(o, "name", actual.c_str());
  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
//  POST /api/group?g=<gid> — one control op per body (ONE group frame on air):
//    {"on":true|false} | {"brightness":0-127} | {"rgb":[r,g,b]} | {"ct":2700-6000}
// ----------------------------------------------------------------------------
static esp_err_t apiGroupPostHandler(httpd_req_t *req) {
  if (!g_mesh.started()) { apiSendError(req, 503, "engine offline (provisioning mode)"); return ESP_FAIL; }
  int gid = atoi(apiQuery(req, "g").c_str());
  if (gid < 1 || gid > 255) { apiSendError(req, 400, "missing group id — /api/group?g=<gid>"); return ESP_FAIL; }
  if (g_mesh.isScanning()) { apiSendError(req, 409, "a scan is running — wait for it to finish"); return ESP_FAIL; }

  String body = apiReadBody(req, 256);
  uint8_t r, g, b;
  int brightness = apiJsonInt(body, "brightness");
  int ct = apiJsonInt(body, "ct");

  bool ok;
  if (body.indexOf("\"on\"") != -1) {
    ok = g_mesh.groupState((uint8_t)gid, apiJsonBool(body, "on"));
  } else if (brightness >= 0) {
    ok = g_mesh.groupBrightness((uint8_t)gid, (uint8_t)(brightness > 127 ? 127 : brightness));
  } else if (parseRgb(body, r, g, b)) {
    ok = g_mesh.groupRgb((uint8_t)gid, r, g, b);
  } else if (ct >= 0) {
    ok = g_mesh.groupColorTemp((uint8_t)gid, (uint16_t)ct);
  } else {
    apiSendError(req, 400, "no op recognized — use {on}/{brightness}/{rgb}/{ct}");
    return ESP_FAIL;
  }

  if (!ok) { apiSendError(req, 500, "group control failed (offline/scanning?)"); return ESP_FAIL; }
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "group build failed"); return ESP_FAIL; }
  cJSON_AddBoolToObject(o, "sent", true);
  cJSON_AddNumberToObject(o, "gid", gid);
  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
//  PATCH /api/group?g=<gid>  {"name":"..."} — rename (FR-13 analog).
// ----------------------------------------------------------------------------
static esp_err_t apiGroupPatchHandler(httpd_req_t *req) {
  int gid = atoi(apiQuery(req, "g").c_str());
  if (gid < 1 || gid > 255) { apiSendError(req, 400, "missing group id — /api/group?g=<gid>"); return ESP_FAIL; }

  std::string name = apiJsonString(apiReadBody(req, 256), "name");
  if (name.empty()) { apiSendError(req, 400, "body must be {\"name\":\"...\"}"); return ESP_FAIL; }
  if (name.size() > 32) name.resize(32);

  if (!g_mesh.groupRename((uint8_t)gid, name)) {
    apiSendError(req, 404, "no such group (see /api/groups)");
    return ESP_FAIL;
  }
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "group build failed"); return ESP_FAIL; }
  cJSON_AddNumberToObject(o, "gid", gid);
  cJSON_AddStringToObject(o, "name", name.c_str());
  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
//  DELETE /api/group?g=<gid> — remove the group + return every member to the
//  default group (a 0x21 gid=1 one-shot per member on air). Idempotent for an
//  already-empty gid.
// ----------------------------------------------------------------------------
static esp_err_t apiGroupDeleteHandler(httpd_req_t *req) {
  int gid = atoi(apiQuery(req, "g").c_str());
  if (gid < 1 || gid > 255) { apiSendError(req, 400, "missing group id — /api/group?g=<gid>"); return ESP_FAIL; }

  g_mesh.groupDelete((uint8_t)gid);
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "group build failed"); return ESP_FAIL; }
  cJSON_AddNumberToObject(o, "gid", gid);
  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
//  POST /api/group/assign?g=<gid>&n=<light> — assign a light to a gid (a bulb
//  holds ONE gid; assigning overwrites the old). The UI keeps every light in a
//  group (gid 1 = default), so g is always a real group id.
// ----------------------------------------------------------------------------
static esp_err_t apiGroupAssignHandler(httpd_req_t *req) {
  if (!g_mesh.started()) { apiSendError(req, 503, "engine offline (provisioning mode)"); return ESP_FAIL; }
  int gid = atoi(apiQuery(req, "g").c_str());
  int num = atoi(apiQuery(req, "n").c_str());
  if (gid < 1 || gid > 255) { apiSendError(req, 400, "missing group id — /api/group/assign?g=<gid> (every light stays in a group; gid 1 = default)"); return ESP_FAIL; }
  if (num < 1) { apiSendError(req, 400, "missing light number — &n=<n>"); return ESP_FAIL; }
  if (g_mesh.isScanning()) { apiSendError(req, 409, "a scan is running — wait for it to finish"); return ESP_FAIL; }

  if (!g_mesh.assignGroup((uint8_t)num, (uint8_t)gid)) {
    apiSendError(req, 404, "no such light (see /api/lights)");
    return ESP_FAIL;
  }
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "group build failed"); return ESP_FAIL; }
  cJSON_AddBoolToObject(o, "assigned", true);
  cJSON_AddNumberToObject(o, "n", num);
  cJSON_AddNumberToObject(o, "gid", gid);
  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
bool registerGroupRoutes(httpd_handle_t srv) {
  httpd_uri_t u;
  memset(&u, 0, sizeof(u));
  u.uri = "/api/groups"; u.method = HTTP_GET; u.handler = apiGroupsGetHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  memset(&u, 0, sizeof(u));
  u.uri = "/api/groups"; u.method = HTTP_POST; u.handler = apiGroupsPostHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  memset(&u, 0, sizeof(u));
  u.uri = "/api/group"; u.method = HTTP_POST; u.handler = apiGroupPostHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  memset(&u, 0, sizeof(u));
  u.uri = "/api/group"; u.method = HTTP_PATCH; u.handler = apiGroupPatchHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  memset(&u, 0, sizeof(u));
  u.uri = "/api/group"; u.method = HTTP_DELETE; u.handler = apiGroupDeleteHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  memset(&u, 0, sizeof(u));
  u.uri = "/api/group/assign"; u.method = HTTP_POST; u.handler = apiGroupAssignHandler;
  if (httpd_register_uri_handler(srv, &u) != ESP_OK) return false;

  LOGD("web: + /api/groups, /api/group (POST/PATCH/DELETE ?g=), /api/group/assign");
  return true;
}
