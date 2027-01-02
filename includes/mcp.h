/* SPDX-License-Identifier: MIT
 * NX Uploader AI - MCP (Model Context Protocol) over HTTP
 */
// mcp.h
//
// Stateless MCP endpoint (Streamable HTTP, JSON-RPC 2.0) exposed at
// POST /mcp. The protocol layer is pure C99 and has no libnx dependency so
// it can be unit-tested on the host; console-specific features (storage
// metrics, screenshot capture, LAN HTTP download, next NRO load) are
// supplied through function pointers in McpContext.
#pragma once

#include <stddef.h>

#define MCP_PROTOCOL_VERSION "2025-03-26"
#define MCP_SERVER_NAME      "nx-uploader-ai"
#define MCP_SERVER_VERSION   "1.0.0"

// Upper bound for a single JSON-RPC request body (text tools only; binary
// uploads still go through the streaming multipart endpoint at POST /).
#define MCP_MAX_REQUEST  (64 * 1024)
#define MCP_MAX_RESPONSE (256 * 1024)

typedef struct McpContext {
    // Runtime info displayed by the "status" tool.
    const char *ip;
    int         port;
    int         running;
    int         uploads;
    int         mcp_enabled;
    long long   free_bytes;
    long long   total_bytes;

    // Platform hooks. Any hook may be NULL; the corresponding tool then
    // returns a clear "unsupported" error instead of crashing.
    void (*get_storage)(long long *free_out, long long *total_out);
    int  (*screenshot_jpeg)(unsigned char *buf, size_t cap, size_t *out_len);
    int  (*download_http)(const char *url, const char *dest,
                          char *err, size_t errsz);
    void (*set_next_load)(const char *path);
    void (*request_exit)(void);
} McpContext;

// AI write gate modes (mcpui_get_mode / mcpui_set_mode).
#define MCP_RW_FREE 0   // writes execute immediately
#define MCP_RW_ASK  1   // writes are queued until the user approves them
#define MCP_RW_RO   2   // writes are refused outright

// Handles one JSON-RPC 2.0 request.
// Returns the HTTP status code to send: 200 for a response, 202 for a
// notification (out is empty), 400 for malformed requests.
int mcp_handle(const char *request, size_t req_len,
               char *out, size_t out_sz, McpContext *ctx);

// Console implementation of McpContext hooks (src/mcp_platform.c).
McpContext nxu_mcp_context(void);

/* ---- AI write gate, safe to call from any thread that also runs the
 * server loop (called from the server thread; reads of the mode/pending
 * display from the main loop are tolerated to be slightly stale) ---- */

// Current gate mode (MCP_RW_FREE / ASK / RO).
int   mcpui_get_mode(void);
void  mcpui_set_mode(int mode);

// Seconds an unapproved write/upload stays queued before it is discarded.
#define MCP_PENDING_TTL 300

// Pending write confirmation, for UI display and the web endpoint.
// state: 0 = none, 1 = waiting, 2 = approved (about to run),
//        3 = denied, 4 = executed (result cached for check_write).
int         mcpui_pending_state(void);
const char *mcpui_pending_display(void);   // "write_file /switch/x.nro" or ""
const char *mcpui_pending_token(void);

// Resolve the pending write (NULL token = whichever pending card the UI is
// showing: the MCP write or the staged HTTP upload, earliest first).
void mcpui_approve(const char *token);
void mcpui_deny(const char *token);

// Remaining seconds before an unapproved request expires (0 when none).
int  mcpui_pending_remaining(void);
int  mcpui_http_pending_remaining(void);
// Which confirmation the screen/web should show right now:
// 0 = none, 1 = MCP write, 2 = staged HTTP upload.
int  mcpui_pending_primary(void);
// Runs an approved MCP write as soon as the user presses A / Allow, caching
// the tool result so check_write (or a retried identical call) returns it.
// Call from the server loop. Safe to call when nothing is approved.
void mcpui_pending_tick(McpContext *ctx);

/* ---- Shared write guards (used by MCP tools AND the raw HTTP layer) ---- */

// 1 when rel is rejected by hard protections: global read_only=1 or a
// cfg_protect prefix match. Applies to every write channel.
int mcp_hard_blocked(const char *rel, char *msg, size_t msgsz);

// 1 when rel is a safe relative path (no leading '/', no "..", no '\\', no ':').
int mcp_safe_rel(const char *rel);

// HTTP write gate decision for a write with target rel:
//   0 = write directly (mode FREE)
//   1 = stage the write into switch/.nxu_pending/ and queue a confirmation
//   2 = refuse outright (AI mode is read-only)
// reason receives a human-readable Chinese message on 1/2.
int mcp_http_gate(const char *rel, char *reason, size_t rsz);

/* ---- HTTP upload pending slot (staged uploads awaiting A/X) ---- */

// Queues a staged upload. pairs_json is a JSON array of
// {"tmp":"<rel>","dest":"<rel>"} entries (paths relative to cfg_root).
// desc is shown on the Switch screen. Returns 0 on success, -1 if the
// slot is busy.
int  mcpui_http_pending_create(const char *desc, const char *pairs_json,
                               char *token_out, size_t token_sz);
int         mcpui_http_pending_state(void);      // 0 none, 1 waiting, 2 approved, 3 denied
const char *mcpui_http_pending_display(void);
const char *mcpui_http_pending_token(void);
// Must be called from the server thread periodically: executes approved
// moves, deletes denied/expired staging files (TTL MCP_PENDING_TTL).
void mcpui_http_tick(void);
