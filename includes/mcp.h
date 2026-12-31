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

// Pending write confirmation, for UI display and the web endpoint.
// state: 0 = none, 1 = waiting, 2 = approved (not yet executed), 3 = denied.
int         mcpui_pending_state(void);
const char *mcpui_pending_display(void);   // "write_file /switch/x.nro" or ""
const char *mcpui_pending_token(void);

// Resolve the pending write (NULL token = the current one).
void mcpui_approve(const char *token);
void mcpui_deny(const char *token);
