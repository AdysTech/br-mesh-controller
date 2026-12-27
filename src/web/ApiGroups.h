#pragma once
// ============================================================================
//  API routes — group management + group-level control (Phase 1).
//
//  esp_http_server has no path parameters, so the group id is a query
//  parameter: /api/group?g=1  (the plan's /api/group/{gid}).
//
//    GET    /api/groups                     list groups (+ members, believed state)
//    POST   /api/groups                     {"name":"..."}  create → {gid,name}
//    POST   /api/group?g=<gid>              {on|brightness|rgb|ct}  group control (1 frame)
//    PATCH  /api/group?g=<gid>              {"name":"..."}  rename
//    DELETE /api/group?g=<gid>              delete (unassigns members on air)
//    POST   /api/group/assign?g=<gid>&n=<light>  assign (g=0 = unassign)
//
//  All ops go through the MeshController group surface (the one seam) — this file
//  never touches BLE or the codec.
// ============================================================================
#include <esp_http_server.h>

bool registerGroupRoutes(httpd_handle_t srv);
