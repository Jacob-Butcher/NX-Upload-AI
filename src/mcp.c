/* SPDX-License-Identifier: MIT
 * NX Uploader AI - MCP protocol and tool implementations
 */
// mcp.c
//
// Stateless MCP server over HTTP/1.1 (Streamable HTTP, JSON-RPC 2.0).
// Supports initialize, tools/list and tools/call. Dependencies are limited
// to libc plus fileman/config from NX Uploader, so the whole protocol and
// every file tool can be exercised by the host test suite.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include "mcp.h"
#include "config.h"
#include "fileman.h"

/* ------------------------------------------------------------------ */
/* Output buffer                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char  *p;
    size_t len;
    size_t cap;
} OutBuf;

static void ob_init(OutBuf *o, char *buf, size_t cap){
    o->p = buf;
    o->cap = cap;
    o->len = 0;
    if (cap) buf[0] = 0;
}

static void ob_put(OutBuf *o, const char *s, size_t n){
    if (!o->p || !o->cap) return;
    if (n > o->cap - 1 - o->len) n = o->cap - 1 - o->len;
    if (n == 0) return;
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}

static void ob_puts(OutBuf *o, const char *s){
    if (s) ob_put(o, s, strlen(s));
}

static void ob_printf(OutBuf *o, const char *fmt, ...){
    if (!o->p || !o->cap || o->len >= o->cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->p + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (n > 0){
        size_t add = (size_t)n;
        if (add > o->cap - 1 - o->len) add = o->cap - 1 - o->len;
        o->len += add;
        o->p[o->len] = 0;
    }
}

// Appends a NUL-terminated C string as a quoted JSON string.
static void ob_json_str(OutBuf *o, const char *s){
    if (!s) s = "";
    ob_puts(o, "\"");
    for (const unsigned char *p = (const unsigned char*)s; *p; p++){
        char esc[8];
        switch (*p){
            case '"':  ob_puts(o, "\\\""); break;
            case '\\': ob_puts(o, "\\\\"); break;
            case '\b': ob_puts(o, "\\b");  break;
            case '\f': ob_puts(o, "\\f");  break;
            case '\n': ob_puts(o, "\\n");  break;
            case '\r': ob_puts(o, "\\r");  break;
            case '\t': ob_puts(o, "\\t");  break;
            default:
                if (*p < 0x20){
                    snprintf(esc, sizeof(esc), "\\u%04x", *p);
                    ob_puts(o, esc);
                } else {
                    ob_put(o, (const char*)p, 1);
                }
                break;
        }
    }
    ob_puts(o, "\"");
}

/* ------------------------------------------------------------------ */
/* Minimal JSON reader (top-level member lookup + value skipping)      */
/* ------------------------------------------------------------------ */

static const char *j_ws(const char *p){
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int hexval(char c){
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int append_utf8(char *out, size_t cap, size_t *len, uint32_t cp){
    char tmp[4];
    size_t n = 0;
    if (cp < 0x80){
        tmp[n++] = (char)cp;
    } else if (cp < 0x800){
        tmp[n++] = (char)(0xC0 | (cp >> 6));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000){
        tmp[n++] = (char)(0xE0 | (cp >> 12));
        tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        tmp[n++] = (char)(0xF0 | (cp >> 18));
        tmp[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    }
    if (*len + n >= cap) return -1;
    memcpy(out + *len, tmp, n);
    *len += n;
    return 0;
}

// Parses a JSON string starting at p (which must point at '"').
// Returns pointer just past the closing quote, or NULL on error.
static const char *j_parse_str(const char *p, char *out, size_t cap){
    if (!p || *p != '"' || !out || cap == 0) return NULL;
    p++;
    size_t len = 0;
    while (*p && *p != '"'){
        if (*p == '\\'){
            p++;
            char c = *p;
            if (!c) return NULL;
            char simple = 0;
            switch (c){
                case '"':  simple = '"';  break;
                case '\\': simple = '\\'; break;
                case '/':  simple = '/';  break;
                case 'b':  simple = '\b'; break;
                case 'f':  simple = '\f'; break;
                case 'n':  simple = '\n'; break;
                case 'r':  simple = '\r'; break;
                case 't':  simple = '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; i++){
                        int h = hexval(p[1 + i]);
                        if (h < 0) return NULL;
                        cp = (cp << 4) | (uint32_t)h;
                    }
                    p += 4;
                    // Combine UTF-16 surrogate pairs when present.
                    if (cp >= 0xD800 && cp <= 0xDBFF &&
                        p[1] == '\\' && p[2] == 'u'){
                        uint32_t lo = 0;
                        for (int i = 0; i < 4; i++){
                            int h = hexval(p[3 + i]);
                            if (h < 0) return NULL;
                            lo = (lo << 4) | (uint32_t)h;
                        }
                        if (lo >= 0xDC00 && lo <= 0xDFFF){
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    if (append_utf8(out, cap, &len, cp) != 0) return NULL;
                    p++;
                    continue;
                }
                default: return NULL;
            }
            if (len + 1 >= cap) return NULL;
            out[len++] = simple;
            p++;
        } else {
            if ((unsigned char)*p < 0x20) return NULL;
            if (len + 1 >= cap) return NULL;
            out[len++] = *p++;
        }
    }
    if (*p != '"') return NULL;
    out[len] = 0;
    return p + 1;
}

// Validates and skips a JSON string without decoding it into a buffer.
static const char *j_skip_string(const char *p){
    if (!p || *p != '"') return NULL;
    p++;
    while (*p && *p != '"'){
        if (*p == '\\'){
            p++;
            if (!*p) return NULL;
            if (*p == 'u'){
                for (int i = 1; i <= 4; i++){
                    if (hexval(p[i]) < 0) return NULL;
                }
                p += 4;
            }
        }
        p++;
    }
    return (*p == '"') ? p + 1 : NULL;
}

static const char *j_skip_value(const char *p){
    p = j_ws(p);
    if (!*p) return NULL;
    if (*p == '"') return j_skip_string(p);
    if (*p == '{' || *p == '['){
        char close = (*p == '{') ? '}' : ']';
        int depth = 0;
        while (*p){
            if (*p == '"'){
                p = j_skip_string(p);
                if (!p) return NULL;
                continue;
            }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']'){
                depth--;
                if (depth == 0) return (*p == close) ? p + 1 : NULL;
                if (depth < 0) return NULL;
            }
            p++;
        }
        return NULL;
    }
    // number, true, false, null
    const char *start = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return (p > start) ? p : NULL;
}

// p points at '{' of an object. Returns pointer to the value of `key`
// (not NUL-terminated), or NULL.
static const char *j_find_key(const char *p, const char *key){
    if (!p || *p != '{') return NULL;
    p = j_ws(p + 1);
    char kbuf[128];
    while (*p && *p != '}'){
        if (*p != '"') return NULL;
        p = j_parse_str(p, kbuf, sizeof(kbuf));
        if (!p) return NULL;   // keys longer than kbuf are not used by MCP
        p = j_ws(p);
        if (*p != ':') return NULL;
        p = j_ws(p + 1);
        const char *val = p;
        const char *next = j_skip_value(val);
        if (!next) return NULL;
        if (strcmp(kbuf, key) == 0) return val;
        p = j_ws(next);
        if (*p == ','){ p = j_ws(p + 1); continue; }
        return NULL;
    }
    return NULL;
}

static int j_get_str(const char *val, char *out, size_t cap){
    if (!val || *val != '"') return -1;
    return j_parse_str(val, out, cap) ? 0 : -1;
}

static int j_get_int(const char *val, long long *out){
    if (!val) return -1;
    char *end = NULL;
    long long v = strtoll(val, &end, 10);
    if (end == val) return -1;
    *out = v;
    return 0;
}

static int j_get_bool(const char *val, int *out){
    if (!val) return -1;
    if (!strncmp(val, "true", 4)){ *out = 1; return 0; }
    if (!strncmp(val, "false", 5)){ *out = 0; return 0; }
    return -1;
}

// Copies the raw JSON token for "id" (number or quoted string).
static void j_copy_id(const char *root, OutBuf *o){
    const char *id = j_find_key(root, "id");
    if (!id) return;
    const char *end = j_skip_value(id);
    if (!end) return;
    while (id < end) ob_put(o, id++, 1);
}

/* ------------------------------------------------------------------ */
/* Base64                                                             */
/* ------------------------------------------------------------------ */

static void b64_encode(const unsigned char *in, size_t len, OutBuf *o){
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < len; i += 3){
        unsigned n = (unsigned)in[i] << 16;
        if (i + 1 < len) n |= (unsigned)in[i+1] << 8;
        if (i + 2 < len) n |= (unsigned)in[i+2];
        char c[4] = {
            tbl[(n >> 18) & 63],
            tbl[(n >> 12) & 63],
            (i + 1 < len) ? tbl[(n >> 6) & 63] : '=',
            (i + 2 < len) ? tbl[n & 63] : '='
        };
        ob_put(o, c, 4);
    }
}

/* ------------------------------------------------------------------ */
/* Tool catalog                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    const char *desc;
    const char *schema;   // inputSchema object JSON
} ToolDef;

static const ToolDef TOOLS[] = {
    { "status",
      "Report server address, SD card space, auth mode and upload count.",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "list_directory",
      "List entries in a directory under the configured sandbox root. path is relative to sdmc:/; empty means root.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Relative directory path\"}}}" },
    { "read_file",
      "Read a text file from the SD card. Use offset/length or tail to read a slice (max 24576 bytes).",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"},\"tail\":{\"type\":\"integer\"}},\"required\":[\"path\"]}" },
    { "write_file",
      "Write UTF-8 text to a file on the SD card, creating parent directories as needed.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}" },
    { "make_directory",
      "Create a directory (and missing parents) under the sandbox root.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}" },
    { "delete_path",
      "Delete a file, or a directory tree when recursive=true. Requires allow_delete=1; protected paths (atmosphere, Nintendo, ...) are always refused.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"recursive\":{\"type\":\"boolean\",\"description\":\"Required true to delete a directory and its contents\"}},\"required\":[\"path\"]}" },
    { "move_file",
      "Rename or move a file/directory; replaces an existing destination file.",
      "{\"type\":\"object\",\"properties\":{\"from\":{\"type\":\"string\"},\"to\":{\"type\":\"string\"}},\"required\":[\"from\",\"to\"]}" },
    { "verify_nro",
      "Check that a .nro file has a valid NRO0 header and matching size.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}" },
    { "download_nro",
      "Download a .nro from a plain http:// LAN address onto the SD card and verify it; on failure the partial file is removed.",
      "{\"type\":\"object\",\"properties\":{\"url\":{\"type\":\"string\"},\"path\":{\"type\":\"string\"}},\"required\":[\"url\",\"path\"]}" },
    { "restart_into_nro",
      "Set the next NRO to launch via hbmenu's next-load and stop this server. Requires confirm=true and a verified NRO path.",
      "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"confirm\":{\"type\":\"boolean\"}},\"required\":[\"path\",\"confirm\"]}" },
    { "screenshot",
      "Capture the console screen as a JPEG image (requires caps:sc; may fail in restricted applet mode).",
      "{\"type\":\"object\",\"properties\":{}}" },
    { "check_write",
      "Poll a queued write confirmation created while the AI write mode is set to ASK. Pass the token returned earlier; when the user approves on the Switch screen or web page, the queued operation runs and its normal result is returned.",
      "{\"type\":\"object\",\"properties\":{\"token\":{\"type\":\"string\"}},\"required\":[\"token\"]}" },
};

#define TOOL_COUNT (sizeof(TOOLS) / sizeof(TOOLS[0]))

// Wraps a plain text result into a JSON-RPC response.
static void reply_text(const char *root, OutBuf *o, const char *text, int is_error){
    ob_puts(o, "{\"jsonrpc\":\"2.0\",\"id\":");
    j_copy_id(root, o);
    ob_printf(o, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
    ob_json_str(o, text);
    ob_printf(o, "}],\"isError\":%s}}", is_error ? "true" : "false");
}

static void reply_image(const char *root, OutBuf *o,
                        const unsigned char *jpeg, size_t len){
    ob_puts(o, "{\"jsonrpc\":\"2.0\",\"id\":");
    j_copy_id(root, o);
    ob_puts(o, ",\"result\":{\"content\":[{\"type\":\"image\",\"data\":\"");
    b64_encode(jpeg, len, o);
    ob_puts(o, "\",\"mimeType\":\"image/jpeg\"}],\"isError\":false}}");
}

static void reply_rpc_error(OutBuf *o, int code, const char *msg){
    ob_printf(o, "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":%d,\"message\":",
              code);
    ob_json_str(o, msg);
    ob_puts(o, "}}");
}

/* ------------------------------------------------------------------ */
/* NRO verification                                                   */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Shared write guards                                                */
/* ------------------------------------------------------------------ */

static int effective_mode(void);   // defined in the AI gate section below

// MCP paths are stricter than the browser's: reject ".." segments outright
// so an AI agent cannot accidentally write to the root of the sandbox.
int mcp_safe_rel(const char *rel){
    if (!rel || !rel[0]) return 0;
    if (rel[0] == '/' || strchr(rel, '\\') || strchr(rel, ':')) return 0;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", rel);
    char *save = NULL;
    for (char *tok = strtok_r(buf, "/", &save); tok; tok = strtok_r(NULL, "/", &save)){
        if (!strcmp(tok, "..")) return 0;
    }
    return 1;
}

// True when s contains bytes outside ASCII. The Switch fs driver treats
// file names as CP932, so non-ASCII names (Chinese etc.) cannot be stored
// reliably: creation may fail, or the file exists but never shows up in
// a directory listing. Every write tool rejects them up front.
static int has_non_ascii(const char *s){
    for (const unsigned char *q = (const unsigned char *)s; *q; q++){
        if (*q >= 0x80) return 1;
    }
    return 0;
}

// Returns 1 when rel falls under a protected prefix from cfg_protect.
// Matching is case-insensitive and segment-aware: "Nintendo" protects
// "Nintendo/Album" but not "NintendoFan".
static int mcp_path_protected(const char *rel){
    if (!cfg_protect[0]) return 0;
    char reln[512];
    snprintf(reln, sizeof(reln), "%s", rel);
    for (char *p = reln; *p; p++) *p = (char)tolower((unsigned char)*p);
    size_t rlen = strlen(reln);
    while (rlen > 1 && reln[rlen-1] == '/') reln[--rlen] = 0;

    char list[512];
    snprintf(list, sizeof(list), "%s", cfg_protect);
    char *save = NULL;
    for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)){
        while (*tok == ' ' || *tok == '\t') tok++;
        char pre[256];
        snprintf(pre, sizeof(pre), "%s", tok);
        size_t plen = strlen(pre);
        while (plen > 0 && (pre[plen-1] == ' ' || pre[plen-1] == '\t' || pre[plen-1] == '/'))
            pre[--plen] = 0;
        if (plen == 0) continue;
        for (char *p = pre; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (strncmp(reln, pre, plen) == 0 &&
            (reln[plen] == 0 || reln[plen] == '/'))
            return 1;
    }
    return 0;
}

// Shared guard for hard protections that never soften: global read-only
// mode and the protected path list. Applies to every write channel (MCP
// tools, browser uploads, curl -T); softer gates (AI mode) live in
// mcp_gate / mcp_http_gate.
int mcp_hard_blocked(const char *rel, char *msg, size_t msgsz){
    if (cfg_read_only){
        snprintf(msg, msgsz, "read-only mode is enabled (read_only=1)");
        return 1;
    }
    if (mcp_path_protected(rel)){
        snprintf(msg, msgsz,
                 "path is protected by cfg_protect; remove it from the protect list to allow");
        return 1;
    }
    return 0;
}

// HTTP write gate: FREE -> direct, ASK -> stage and confirm, RO -> refuse.
int mcp_http_gate(const char *rel, char *reason, size_t rsz){
    if (!mcp_safe_rel(rel)){
        snprintf(reason, rsz, "path escapes root");
        return 2;
    }
    char why[160];
    if (mcp_hard_blocked(rel, why, sizeof(why))){
        snprintf(reason, rsz, "%s", why);
        return 2;
    }
    int mode = effective_mode();
    if (mode == MCP_RW_RO){
        snprintf(reason, rsz,
                 "AI 权限为只读模式：写入已锁定。按 Y 切换到「确认后执行」或「自由写入」后再试。"
                 "(AI mode is read-only)");
        return 2;
    }
    if (mode == MCP_RW_ASK){
        snprintf(reason, rsz,
                 "已暂存待确认：请在 Switch 屏幕上按 A 允许或 X 拒绝（%d 秒内有效）。"
                 "(staged for confirmation)", MCP_PENDING_TTL);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* AI write gate: FREE / ASK / RO with a one-slot confirmation queue   */
/* ------------------------------------------------------------------ */

#define PENDING_TTL MCP_PENDING_TTL   // seconds an unapproved write stays queued

static volatile int s_rw_mode = -1;  // -1 = not yet initialized from config
static char  *s_pend_args = NULL; // queued arguments JSON
static char   s_pend_tool[64];
static char   s_pend_token[40];
static char   s_pend_disp[240];
static volatile int s_pend_state = 0; // 0 none, 1 waiting, 2 approved, 3 denied, 4 executed
static unsigned s_pend_seq = 0;
static time_t s_pend_time  = 0;
static char  *s_pend_result = NULL;   // cached response of an executed write
static unsigned s_order = 0;          // global arrival order of pending ops
static unsigned s_pend_order = 0;

static int effective_mode(void){
    if (s_rw_mode < 0)
        s_rw_mode = cfg_mcp_mode;   // 0 free, 1 ask first (default), 2 read-only
    return s_rw_mode;
}

static void mcpui_clear(void){
    free(s_pend_args);
    s_pend_args = NULL;
    free(s_pend_result);
    s_pend_result = NULL;
    s_pend_state = 0;
    s_pend_disp[0] = 0;
    s_pend_token[0] = 0;
}

// Returns the text of an executed queued write under the caller's JSON-RPC
// id, then releases the cached result.
static void emit_pend_result(const char *root, OutBuf *o){
    if (s_pend_result){
        const char *frag = strstr(s_pend_result, ",\"result\":");
        if (!frag) frag = strstr(s_pend_result, ",\"error\":");
        if (frag){
            ob_puts(o, "{\"jsonrpc\":\"2.0\",\"id\":");
            j_copy_id(root, o);
            ob_puts(o, frag);   // includes the closing braces
        } else {
            reply_text(root, o, "queued operation finished", 0);
        }
    } else {
        reply_text(root, o, "queued operation finished", 0);
    }
    mcpui_clear();
}

int mcpui_pending_remaining(void){
    if (s_pend_state != 1) return 0;
    long long left = (long long)PENDING_TTL - (long long)(time(NULL) - s_pend_time);
    return left > 0 ? (int)left : 0;
}

// 0 = proceed, 1 = queued for confirmation (reply written), 2 = refused.
static int mcp_gate(OutBuf *o, const char *root, const char *tool,
                    const char *path, const char *args, int confirmed){
    if (confirmed) return 0;
    int mode = effective_mode();
    if (mode == MCP_RW_RO){
        reply_text(root, o,
                   "AI write access is disabled (AI mode: read-only); "
                   "ask the user to switch the AI write mode on the Switch screen or web page", 1);
        return 2;
    }
    if (mode == MCP_RW_ASK){
        // A retry of the exact same call must never dead-end on "busy":
        // while waiting -> same token; once approved -> run it now;
        // already executed -> return the cached result.
        if ((s_pend_state == 1 || s_pend_state == 2 || s_pend_state == 4) &&
            s_pend_args && strcmp(s_pend_tool, tool) == 0 &&
            strcmp(s_pend_args, args ? args : "{}") == 0){
            if (s_pend_state == 1){
                char buf[400];
                snprintf(buf, sizeof(buf),
                    "{\"requires_confirmation\":true,\"token\":\"%s\",\"tool\":\"%s\","
                    "\"state\":\"waiting\",\"remaining_seconds\":%d,"
                    "\"message\":\"This exact request is already queued. Approve it on the "
                    "Switch screen (A) or the web page; do NOT resend. Poll check_write with "
                    "this token for the result (expires in %d seconds).\"}",
                    s_pend_token, tool, mcpui_pending_remaining(), MCP_PENDING_TTL);
                reply_text(root, o, buf, 0);
                return 1;
            }
            if (s_pend_state == 2){
                // Approved while the tick did not run yet: execute directly.
                mcpui_clear();
                return 0;
            }
            emit_pend_result(root, o);
            return 2;
        }
        // Finished (4) or previously denied (3) slots are reusable.
        if (s_pend_state == 3 || s_pend_state == 4) mcpui_clear();
        if (s_pend_state != 0){
            char msg[240];
            snprintf(msg, sizeof(msg),
                "another write is awaiting confirmation (remaining %d s); approve or deny it "
                "on the Switch screen first, then retry", mcpui_pending_remaining());
            reply_text(root, o, msg, 1);
            return 2;
        }
        s_pend_seq++;
        snprintf(s_pend_token, sizeof(s_pend_token), "%08x",
                 (unsigned)(s_pend_seq * 2654435761u));
        free(s_pend_args);
        s_pend_args = strdup(args ? args : "{}");
        snprintf(s_pend_tool, sizeof(s_pend_tool), "%s", tool);
        snprintf(s_pend_disp, sizeof(s_pend_disp), "%s %s", tool,
                 path[0] ? path : "(no path)");
        s_pend_state = 1;
        s_pend_time = time(NULL);
        s_pend_order = ++s_order;
        char buf[400];
        snprintf(buf, sizeof(buf),
                 "{\"requires_confirmation\":true,\"token\":\"%s\",\"tool\":\"%s\","
                 "\"remaining_seconds\":%d,"
                 "\"message\":\"Queued. The user must approve it on the Switch screen "
                 "(A) or web page; the result is ready after approval via check_write with "
                 "this token (it also runs immediately on approval). Expires after %d seconds. "
                 "Do not resend the request while waiting.\"}",
                 s_pend_token, tool, PENDING_TTL, PENDING_TTL);
        reply_text(root, o, buf, 0);
        return 1;
    }
    return 0;
}

/* ---- HTTP staged-upload slot ---- */

static char  *s_http_pairs = NULL;  // JSON array of {"tmp":rel,"dest":rel}
static char   s_http_token[40];
static char   s_http_disp[240];
static volatile int s_http_state = 0; // 0 none, 1 waiting, 2 approved, 3 denied
static unsigned s_http_seq = 0;
static time_t s_http_time = 0;
static unsigned s_http_order = 0;

int mcpui_get_mode(void){ return effective_mode(); }

void mcpui_set_mode(int mode){
    if (mode >= MCP_RW_FREE && mode <= MCP_RW_RO) s_rw_mode = mode;
}

int mcpui_pending_state(void){ return s_pend_state; }

const char *mcpui_pending_display(void){
    return s_pend_state ? s_pend_disp : "";
}

const char *mcpui_pending_token(void){ return s_pend_token; }

void mcpui_approve(const char *token){
    if (token && token[0]){
        if (s_pend_state == 1 && strcmp(token, s_pend_token) == 0)
            s_pend_state = 2;
        if (s_http_state == 1 && strcmp(token, s_http_token) == 0)
            s_http_state = 2;
        return;
    }
    // A / Allow without a token: only the card that is actually on screen.
    int prim = mcpui_pending_primary();
    if (prim == 1)      s_pend_state = 2;
    else if (prim == 2) s_http_state = 2;
}

void mcpui_deny(const char *token){
    if (token && token[0]){
        if ((s_pend_state == 1 || s_pend_state == 2) &&
            strcmp(token, s_pend_token) == 0)
            s_pend_state = 3;
        if (s_http_state == 1 && strcmp(token, s_http_token) == 0)
            s_http_state = 3;
        return;
    }
    int prim = mcpui_pending_primary();
    if (prim == 1)      s_pend_state = 3;
    else if (prim == 2) s_http_state = 3;
}

/* ------------------------------------------------------------------ */
/* HTTP staged-upload: queue + executor                               */
/* ------------------------------------------------------------------ */

int mcpui_http_pending_remaining(void){
    if (s_http_state != 1) return 0;
    long long left = (long long)PENDING_TTL - (long long)(time(NULL) - s_http_time);
    return left > 0 ? (int)left : 0;
}

int mcpui_pending_primary(void){
    int m = (s_pend_state == 1), h = (s_http_state == 1);
    if (m && h) return (s_pend_order <= s_http_order) ? 1 : 2;
    if (m) return 1;
    if (h) return 2;
    return 0;
}

int mcpui_http_pending_create(const char *desc, const char *pairs_json,
                              char *token_out, size_t token_sz){
    if (s_http_state != 0) return -1;
    s_http_seq++;
    snprintf(s_http_token, sizeof(s_http_token), "%08x",
             (unsigned)(s_http_seq * 2246822519u));
    free(s_http_pairs);
    s_http_pairs = strdup(pairs_json ? pairs_json : "[]");
    snprintf(s_http_disp, sizeof(s_http_disp), "%s", desc);
    s_http_state = 1;
    s_http_time = time(NULL);
    s_http_order = ++s_order;
    if (token_out && token_sz) snprintf(token_out, token_sz, "%s", s_http_token);
    return 0;
}

int mcpui_http_pending_state(void){ return s_http_state; }
const char *mcpui_http_pending_display(void){
    return s_http_state ? s_http_disp : "";
}
const char *mcpui_http_pending_token(void){ return s_http_token; }

// Iterates a JSON array: given a pointer to the current position (start
// with the '['), yields the next element span. Returns the position to
// continue from, or NULL when the array ends.
static const char *j_array_next(const char *p, const char **elem){
    p = j_ws(p);
    if (!p) return NULL;
    if (*p == ','){ p = j_ws(p + 1); }
    else if (*p == '['){ p = j_ws(p + 1); }
    else if (*p == ']') return NULL;
    else return NULL;
    if (*p == ']') return NULL;
    const char *start = p;
    const char *end = j_skip_value(p);
    if (!end) return NULL;
    *elem = start;
    return end;
}

// Applies the staged moves (approved=1) or deletes the staging files.
// Paths in pairs_json are relative to cfg_root and were sandbox-checked
// by the HTTP layer before staging.
static void http_resolve(int approved){
    char *pairs = s_http_pairs;
    s_http_pairs = NULL;
    s_http_state = 0;
    s_http_disp[0] = 0;
    s_http_token[0] = 0;
    if (!pairs) return;

    const char *p = pairs;
    const char *elem;
    while ((p = j_array_next(p, &elem)) != NULL){
        char tmp[512] = "", dest[512] = "";
        j_get_str(j_find_key(elem, "tmp"), tmp, sizeof(tmp));
        j_get_str(j_find_key(elem, "dest"), dest, sizeof(dest));
        if (!tmp[0]) continue;
        if (approved && dest[0]){
            char rel_parent[512];
            snprintf(rel_parent, sizeof(rel_parent), "%s", dest);
            char *slash = strrchr(rel_parent, '/');
            if (slash){ *slash = 0; make_dirs(rel_parent); }
            rename_path(tmp, dest);
        } else {
            delete_path(tmp);
        }
    }
    // Everything staged has been moved or deleted; drop the staging
    // folder as a whole, including the per-upload subfolders and any
    // directory skeleton a folder upload created inside it. Otherwise
    // those empty folders accumulated forever.
    delete_path("switch/.nxu_pending");
    free(pairs);
}

void mcpui_http_tick(void){
    if (s_http_state == 2){
        http_resolve(1);
    } else if (s_http_state == 3){
        http_resolve(0);
    } else if (s_http_state == 1 && time(NULL) - s_http_time > PENDING_TTL){
        http_resolve(0);   // expired: destroy the staged files
    }
}

// Checks NRO magic and the header's declared load size.
// devkitPro/libnx NROs start with a 16-byte branch + "HOMEBREW" marker and
// place the NRO0 header at offset 0x10; plain NROs have it at offset 0.
// The header's size field is the mapped image size, which is usually smaller
// than the file size (NACP/icon/romfs follow), so it must not be compared
// for equality — only sanity-checked against the file length.
static int check_nro(const char *rel, char *full, size_t full_sz,
                     long long *size_out, char *reason, size_t reason_sz){
    long long size = 0;
    if (stat_file(rel, full, full_sz, &size) != 0){
        snprintf(reason, reason_sz, "file not found or not a regular file: %s", rel);
        return -1;
    }
    if (size < 4096){
        snprintf(reason, reason_sz, "file too small to be an NRO (%lld bytes)", size);
        return -1;
    }
    FILE *f = fopen(full, "rb");
    if (!f){
        snprintf(reason, reason_sz, "cannot open: %s", full);
        return -1;
    }
    unsigned char hdr[32];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    int off = -1;
    if (n >= 16 && memcmp(hdr, "NRO0", 4) == 0) off = 0;
    else if (n >= 32 && memcmp(hdr + 16, "NRO0", 4) == 0 &&
             memcmp(hdr + 8, "HOMEBREW", 8) == 0) off = 16;
    if (off < 0){
        snprintf(reason, reason_sz, "invalid NRO magic (expected NRO0 at 0x0 or 0x10)");
        return -1;
    }
    const unsigned char *p = hdr + off + 8;
    uint64_t declared = (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
                        ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
                        ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
                        ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
    if (declared < 0x1000 || declared > (uint64_t)size){
        snprintf(reason, reason_sz, "NRO header size (%llu) out of range for file (%lld)",
                 (unsigned long long)declared, size);
        return -1;
    }
    if (size_out) *size_out = size;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Tools                                                              */
/* ------------------------------------------------------------------ */

static void tool_status(const char *root, OutBuf *o, McpContext *ctx){
    if (ctx && ctx->get_storage){
        ctx->get_storage(&ctx->free_bytes, &ctx->total_bytes);
    }
    // cfg_protect goes into a JSON string literal; strip characters that
    // would break it (config values are simple path lists anyway).
    char prot[512];
    snprintf(prot, sizeof(prot), "%s", cfg_protect);
    for (char *p = prot; *p; p++){
        if (*p == '"' || *p == '\\') *p = '\'';
    }
    char buf[2048];
    snprintf(buf, sizeof(buf),
             "{\"ip\":\"%s\",\"port\":%d,\"mcp_endpoint\":\"http://%s:%d/mcp\","
             "\"running\":%s,\"uploads\":%d,\"free_bytes\":%lld,\"total_bytes\":%lld,"
             "\"root\":\"%s\",\"read_only\":%s,\"allow_delete\":%s,"
             "\"mcp_read_only\":%s,\"protected_paths\":\"%s\","
             "\"write_mode\":%d,\"pending_write\":%s,"
             "\"auth_enabled\":%s,\"mcp_enabled\":%s,\"protocol_version\":\"%s\"}",
             ctx && ctx->ip ? ctx->ip : "0.0.0.0",
             ctx ? ctx->port : 0,
             ctx && ctx->ip ? ctx->ip : "0.0.0.0",
             ctx ? ctx->port : 0,
             ctx && ctx->running ? "true" : "false",
             ctx ? ctx->uploads : 0,
             ctx ? ctx->free_bytes : -1LL,
             ctx ? ctx->total_bytes : -1LL,
             cfg_root,
             cfg_read_only ? "true" : "false",
             cfg_allow_delete ? "true" : "false",
             cfg_mcp_read_only ? "true" : "false",
             prot,
             mcpui_get_mode(),
             mcpui_pending_state() == 1 ? "true" : "false",
             cfg_auth_header[0] ? "true" : "false",
             ctx && ctx->mcp_enabled ? "true" : "false",
             MCP_PROTOCOL_VERSION);
    // Return as pretty-ish JSON text for the model.
    reply_text(root, o, buf, 0);
}

static void tool_list_directory(const char *root, const char *args, OutBuf *o){
    char path[512] = "";
    const char *v = j_find_key(args, "path");
    if (v && j_get_str(v, path, sizeof(path)) != 0){
        reply_text(root, o, "invalid 'path' argument", 1);
        return;
    }
    if (path[0] && !mcp_safe_rel(path)){
        reply_text(root, o, "path escapes root", 1);
        return;
    }
    char listing[LIST_BUF_SIZE];
    int n = list_dir(path, listing, sizeof(listing));
    if (n < 0){
        reply_text(root, o, "cannot list directory (does it exist?)", 1);
        return;
    }
    char *result = (char*)malloc(LIST_BUF_SIZE * 2);
    if (!result){
        reply_text(root, o, "out of memory", 1);
        return;
    }
    OutBuf r;
    ob_init(&r, result, LIST_BUF_SIZE * 2);
    ob_puts(&r, "[");
    int first = 1;
    char *p = listing;
    while (p && *p && p < listing + n){
        char *eol = strchr(p, '\n');
        if (eol) *eol = 0;
        char type = p[0];
        char *t1 = p[1] ? strchr(p + 1, '\t') : NULL;
        char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (type && t1 && t2){
            *t1 = 0; *t2 = 0;
            const char *name = t1 + 1;
            const char *size = t2 + 1;
            if (!first) ob_puts(&r, ",");
            first = 0;
            ob_puts(&r, "{\"name\":");
            ob_json_str(&r, name);
            ob_printf(&r, ",\"type\":\"%s\",\"size\":%s}",
                      type == 'D' ? "directory" : "file",
                      (type == 'D' || !*size) ? "0" : size);
        }
        p = eol ? eol + 1 : NULL;
    }
    ob_puts(&r, "]");
    reply_text(root, o, r.p, 0);
    free(result);
}

static void tool_read_file(const char *root, const char *args, OutBuf *o){
    char path[512] = "";
    const char *v = j_find_key(args, "path");
    if (!v || j_get_str(v, path, sizeof(path)) != 0 || !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    long long offset = 0, length = 8192, tail = 0;
    if ((v = j_find_key(args, "offset")) && j_get_int(v, &offset) != 0) offset = 0;
    if ((v = j_find_key(args, "length")) && j_get_int(v, &length) != 0) length = 8192;
    if ((v = j_find_key(args, "tail"))    && j_get_int(v, &tail) != 0) tail = 0;
    if (offset < 0) offset = 0;
    if (length <= 0) length = 8192;
    if (length > 24576) length = 24576;   // leave room for JSON escaping
    if (tail < 0) tail = 0;
    if (tail > 24576) tail = 24576;

    char full[768];
    long long size = 0;
    if (stat_file(path, full, sizeof(full), &size) != 0){
        reply_text(root, o, "file not found (or is a directory)", 1);
        return;
    }
    if (tail > 0){
        offset = size > tail ? size - tail : 0;
        length = size - offset;
    }
    if (offset >= size){
        reply_text(root, o, "", 0);
        return;
    }
    if (offset + length > size) length = size - offset;

    char *data = (char*)malloc((size_t)length + 1);
    if (!data){
        reply_text(root, o, "out of memory", 1);
        return;
    }
    FILE *f = fopen(full, "rb");
    if (!f){
        free(data);
        reply_text(root, o, "cannot open file", 1);
        return;
    }
    fseek(f, (long)offset, SEEK_SET);
    size_t got = fread(data, 1, (size_t)length, f);
    fclose(f);
    data[got] = 0;
    // Strip NUL bytes so the JSON text stays printable.
    for (size_t i = 0; i < got; i++) if (!data[i]) data[i] = ' ';
    reply_text(root, o, data, 0);
    free(data);
}

static void tool_write_file(const char *root, const char *args, OutBuf *o,
                            McpContext *ctx, int confirmed){
    (void)ctx;
    char path[512] = "";
    const char *v = j_find_key(args, "path");
    if (!v || j_get_str(v, path, sizeof(path)) != 0 || !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    if (has_non_ascii(path)){
        reply_text(root, o, "文件名含中文或非 ASCII 字符：Switch 系统按 CP932 处理文件名，无法可靠支持中文名，请改成英文或数字文件名", 1);
        return;
    }
    char why[160];
    if (mcp_hard_blocked(path, why, sizeof(why))){
        reply_text(root, o, why, 1);
        return;
    }
    if (mcp_gate(o, root, "write_file", path, args, confirmed) != 0) return;
    v = j_find_key(args, "content");
    if (!v || *v != '"'){
        reply_text(root, o, "missing or invalid 'content'", 1);
        return;
    }
    char *content = (char*)malloc(MCP_MAX_REQUEST);
    if (!content){
        reply_text(root, o, "out of memory", 1);
        return;
    }
    if (!j_parse_str(v, content, MCP_MAX_REQUEST)){
        free(content);
        reply_text(root, o, "invalid string in 'content'", 1);
        return;
    }
    // Resolve through the same sandbox as every other file tool.
    char full[768];
    if (resolve_path(path, full, sizeof(full)) != 0 ||
        strcmp(full, cfg_root) == 0){
        free(content);
        reply_text(root, o, "invalid path or path escapes root", 1);
        return;
    }
    struct stat st;
    if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)){
        free(content);
        reply_text(root, o, "target is a directory", 1);
        return;
    }
    // Ensure parent directories exist.
    char rel_parent[512];
    snprintf(rel_parent, sizeof(rel_parent), "%s", path);
    char *slash = strrchr(rel_parent, '/');
    if (slash){ *slash = 0; make_dirs(rel_parent); }

    FILE *f = fopen(full, "wb");
    if (!f){
        free(content);
        reply_text(root, o, "cannot create file", 1);
        return;
    }
    size_t len = strlen(content);
    size_t wrote = fwrite(content, 1, len, f);
    fclose(f);
    free(content);
    if (wrote != len){
        reply_text(root, o, "short write", 1);
        return;
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "wrote %zu bytes to %s", wrote, path);
    reply_text(root, o, msg, 0);
}

static void tool_make_directory(const char *root, const char *args, OutBuf *o,
                                McpContext *ctx, int confirmed){
    (void)ctx;
    char path[512] = "";
    const char *v = j_find_key(args, "path");
    if (!v || j_get_str(v, path, sizeof(path)) != 0 || !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    if (has_non_ascii(path)){
        reply_text(root, o, "文件夹名含中文或非 ASCII 字符：Switch 系统按 CP932 处理文件名，无法可靠支持中文名，请改成英文或数字名", 1);
        return;
    }
    char why[160];
    if (mcp_hard_blocked(path, why, sizeof(why))){
        reply_text(root, o, why, 1);
        return;
    }
    if (mcp_gate(o, root, "make_directory", path, args, confirmed) != 0) return;
    if (make_dirs(path) != 0){
        reply_text(root, o, "cannot create directory", 1);
        return;
    }
    reply_text(root, o, "directory created", 0);
}

static void tool_delete_path(const char *root, const char *args, OutBuf *o,
                             McpContext *ctx, int confirmed){
    (void)ctx;
    char path[512] = "";
    const char *v = j_find_key(args, "path");
    if (!v || j_get_str(v, path, sizeof(path)) != 0 || !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    char why[160];
    if (mcp_hard_blocked(path, why, sizeof(why))){
        reply_text(root, o, why, 1);
        return;
    }
    if (!cfg_allow_delete){
        reply_text(root, o, "delete is disabled (allow_delete=0)", 1);
        return;
    }
    if (mcp_gate(o, root, "delete_path", path, args, confirmed) != 0) return;
    // A directory tree needs the explicit recursive flag, so a bare
    // "delete this" cannot wipe a whole folder.
    char full[768];
    if (resolve_path(path, full, sizeof(full)) == 0){
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)){
            int recursive = 0;
            if (j_get_bool(j_find_key(args, "recursive"), &recursive) != 0 || !recursive){
                reply_text(root, o,
                           "target is a directory; pass recursive=true to delete it with all contents", 1);
                return;
            }
        }
    }
    if (delete_path(path) != 0){
        reply_text(root, o, "cannot delete path", 1);
        return;
    }
    reply_text(root, o, "deleted", 0);
}

static void tool_move_file(const char *root, const char *args, OutBuf *o,
                           McpContext *ctx, int confirmed){
    (void)ctx;
    char from[512] = "", to[512] = "";
    if (j_get_str(j_find_key(args, "from"), from, sizeof(from)) != 0 ||
        j_get_str(j_find_key(args, "to"), to, sizeof(to)) != 0 ||
        !mcp_safe_rel(from) || !mcp_safe_rel(to)){
        reply_text(root, o, "missing, invalid or escaping 'from'/'to'", 1);
        return;
    }
    char why[160];
    if (mcp_hard_blocked(from, why, sizeof(why)) ||
        mcp_hard_blocked(to, why, sizeof(why))){
        reply_text(root, o, why, 1);
        return;
    }
    if (has_non_ascii(to)){
        reply_text(root, o, "目标名含中文或非 ASCII 字符：Switch 系统按 CP932 处理文件名，无法可靠支持中文名，请改成英文或数字名", 1);
        return;
    }
    char disp[600];
    snprintf(disp, sizeof(disp), "%s -> %s", from, to);
    if (mcp_gate(o, root, "move_file", disp, args, confirmed) != 0) return;
    if (rename_path(from, to) != 0){
        reply_text(root, o, "cannot move path", 1);
        return;
    }
    reply_text(root, o, "moved", 0);
}

static void tool_verify_nro(const char *root, const char *args, OutBuf *o){
    char path[512] = "";
    if (j_get_str(j_find_key(args, "path"), path, sizeof(path)) != 0 ||
        !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    char full[768], reason[192];
    long long size = 0;
    if (check_nro(path, full, sizeof(full), &size, reason, sizeof(reason)) != 0){
        reply_text(root, o, reason, 1);
        return;
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "{\"valid\":true,\"path\":\"%s\",\"size\":%lld}", path, size);
    reply_text(root, o, msg, 0);
}

static void tool_download_nro(const char *root, const char *args, OutBuf *o,
                              McpContext *ctx, int confirmed){
    (void)ctx;
    char url[512] = "", path[512] = "";
    if (j_get_str(j_find_key(args, "url"), url, sizeof(url)) != 0 ||
        j_get_str(j_find_key(args, "path"), path, sizeof(path)) != 0 ||
        !mcp_safe_rel(path)){
        reply_text(root, o, "missing 'url' or invalid 'path'", 1);
        return;
    }
    char why[160];
    if (mcp_hard_blocked(path, why, sizeof(why))){
        reply_text(root, o, why, 1);
        return;
    }
    if (mcp_gate(o, root, "download_nro", path, args, confirmed) != 0) return;
    if (strncmp(url, "http://", 7) != 0){
        reply_text(root, o,
                   "only plain http:// LAN URLs are supported (no TLS in this NRO; "
                   "upload files with the web UI or curl -T instead)", 1);
        return;
    }
    if (!ctx || !ctx->download_http){
        reply_text(root, o, "download_nro is not available on this platform", 1);
        return;
    }
    // path must stay inside cfg_root and end in .nro
    size_t plen = strlen(path);
    if (plen < 5 || strcasecmp(path + plen - 4, ".nro") != 0){
        reply_text(root, o, "destination path must end in .nro", 1);
        return;
    }
    char rel_parent[512];
    snprintf(rel_parent, sizeof(rel_parent), "%s", path);
    char *slash = strrchr(rel_parent, '/');
    if (slash){ *slash = 0; if (make_dirs(rel_parent) != 0){
        reply_text(root, o, "cannot create destination directory", 1);
        return;
    }}
    char full[768];
    if (resolve_path(path, full, sizeof(full)) != 0 ||
        strcmp(full, cfg_root) == 0){
        reply_text(root, o, "invalid destination path", 1);
        return;
    }
    char err[256] = "";
    if (ctx->download_http(url, full, err, sizeof(err)) != 0){
        remove(full);
        reply_text(root, o, err[0] ? err : "download failed", 1);
        return;
    }
    char reason[192];
    long long size = 0;
    if (check_nro(path, full, sizeof(full), &size, reason, sizeof(reason)) != 0){
        remove(full);
        reply_text(root, o, reason, 1);
        return;
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "downloaded and verified %s (%lld bytes)", path, size);
    reply_text(root, o, msg, 0);
}

static void tool_restart_into_nro(const char *root, const char *args, OutBuf *o,
                                  McpContext *ctx){
    int confirm = 0;
    if (j_get_bool(j_find_key(args, "confirm"), &confirm) != 0 || !confirm){
        reply_text(root, o, "set confirm=true to allow restarting into another NRO", 1);
        return;
    }
    char path[512] = "";
    if (j_get_str(j_find_key(args, "path"), path, sizeof(path)) != 0 ||
        !mcp_safe_rel(path)){
        reply_text(root, o, "missing, invalid or escaping 'path'", 1);
        return;
    }
    size_t plen = strlen(path);
    if (plen < 5 || strcasecmp(path + plen - 4, ".nro") != 0){
        reply_text(root, o, "path must end in .nro", 1);
        return;
    }
    char full[768], reason[192];
    long long size = 0;
    if (check_nro(path, full, sizeof(full), &size, reason, sizeof(reason)) != 0){
        reply_text(root, o, reason, 1);
        return;
    }
    if (!ctx || !ctx->set_next_load || !ctx->request_exit){
        reply_text(root, o, "next-load is not available on this platform", 1);
        return;
    }
    ctx->set_next_load(full);
    char msg[256];
    snprintf(msg, sizeof(msg),
             "queued next load: %s (%lld bytes). Server is shutting down; "
             "hbmenu will launch the NRO after this app exits.", path, size);
    reply_text(root, o, msg, 0);
    ctx->request_exit();
}

static void tool_screenshot(const char *root, OutBuf *o, McpContext *ctx){
    if (!ctx || !ctx->screenshot_jpeg){
        reply_text(root, o, "screenshot is not available on this platform", 1);
        return;
    }
    unsigned char *jpeg = (unsigned char*)malloc(0x80000);
    if (!jpeg){
        reply_text(root, o, "out of memory", 1);
        return;
    }
    size_t len = 0;
    if (ctx->screenshot_jpeg(jpeg, 0x80000, &len) != 0 || len == 0){
        free(jpeg);
        reply_text(root, o,
                   "screenshot failed (caps:sc may be blocked in applet mode)", 1);
        return;
    }
    reply_image(root, o, jpeg, len);
    free(jpeg);
}

// Executes a write tool with the gate bypassed (the user has approved it).
static void execute_write_tool(const char *root, const char *tool,
                               const char *args, OutBuf *o, McpContext *ctx){
    if      (!strcmp(tool, "write_file"))      tool_write_file(root, args, o, ctx, 1);
    else if (!strcmp(tool, "make_directory"))  tool_make_directory(root, args, o, ctx, 1);
    else if (!strcmp(tool, "delete_path"))     tool_delete_path(root, args, o, ctx, 1);
    else if (!strcmp(tool, "move_file"))       tool_move_file(root, args, o, ctx, 1);
    else if (!strcmp(tool, "download_nro"))    tool_download_nro(root, args, o, ctx, 1);
    else reply_text(root, o, "queued tool no longer exists", 1);
}

// Runs an approved write as soon as the user presses A / Allow, caching the
// tool response so check_write (or an identical retried call) returns it.
void mcpui_pending_tick(McpContext *ctx){
    if (s_pend_state != 2) return;
    char *buf = malloc(MCP_MAX_RESPONSE);
    if (!buf) return;
    OutBuf o;
    ob_init(&o, buf, MCP_MAX_RESPONSE);
    char tooln[64];
    snprintf(tooln, sizeof(tooln), "%s", s_pend_tool);
    // keep s_pend_args so an identical retried call can be recognised
    char *queued = strdup(s_pend_args ? s_pend_args : "{}");
    if (!queued){ free(buf); return; }
    s_pend_state = 0;   // avoid re-entering the gate while executing
    execute_write_tool("{\"jsonrpc\":\"2.0\",\"id\":0}", tooln,
                       queued, &o, ctx);
    free(queued);
    free(s_pend_result);
    s_pend_result = buf;
    s_pend_state = 4;
    s_pend_time = time(NULL);
}

// Polls (and, once approved, executes) a queued write confirmation.
static void tool_check_write(const char *root, const char *args, OutBuf *o,
                             McpContext *ctx){
    char token[64] = "";
    if (j_get_str(j_find_key(args, "token"), token, sizeof(token)) != 0){
        reply_text(root, o, "missing 'token'", 1);
        return;
    }
    if (s_pend_state == 0 || strcmp(s_pend_token, token) != 0){
        reply_text(root, o, "unknown or expired token", 1);
        return;
    }
    if (s_pend_state == 4){
        // already executed right after approval; hand back the cached result
        emit_pend_result(root, o);
        return;
    }
    if (s_pend_state == 1){
        if (time(NULL) - s_pend_time > PENDING_TTL){
            mcpui_clear();
            reply_text(root, o, "{\"state\":\"expired\"}", 1);
            return;
        }
        char waitmsg[220];
        snprintf(waitmsg, sizeof(waitmsg),
                 "{\"state\":\"waiting\",\"remaining_seconds\":%d,"
                 "\"message\":\"The user has not decided yet; poll again in a few seconds.\"}",
                 mcpui_pending_remaining());
        reply_text(root, o, waitmsg, 0);
        return;
    }
    if (s_pend_state == 3){
        char denied[96];
        snprintf(denied, sizeof(denied), "{\"state\":\"denied\",\"tool\":\"%s\"}", s_pend_tool);
        mcpui_clear();
        reply_text(root, o, denied, 1);
        return;
    }
    // approved: run the queued operation and clear the slot first so a
    // nested write tool cannot see a busy queue.
    char tooln[64];
    snprintf(tooln, sizeof(tooln), "%s", s_pend_tool);
    char *queued = s_pend_args;
    s_pend_args = NULL;
    s_pend_state = 0;
    s_pend_disp[0] = 0;
    s_pend_token[0] = 0;
    execute_write_tool(root, tooln, queued ? queued : "{}", o, ctx);
    free(queued);
}

static void handle_tools_call(const char *root, OutBuf *o, McpContext *ctx){
    const char *args = j_find_key(root, "params");
    char empty_params[4] = "{}";
    if (!args || *args != '{') args = empty_params;

    char name[64] = "";
    if (j_get_str(j_find_key(args, "name"), name, sizeof(name)) != 0){
        reply_rpc_error(o, -32602, "missing or invalid 'name'");
        return;
    }
    const char *tool_args = j_find_key(args, "arguments");
    char empty_args[4] = "{}";
    if (!tool_args || *tool_args != '{') tool_args = empty_args;

    if      (!strcmp(name, "status"))            tool_status(root, o, ctx);
    else if (!strcmp(name, "list_directory"))    tool_list_directory(root, tool_args, o);
    else if (!strcmp(name, "read_file"))         tool_read_file(root, tool_args, o);
    else if (!strcmp(name, "write_file"))        tool_write_file(root, tool_args, o, ctx, 0);
    else if (!strcmp(name, "make_directory"))    tool_make_directory(root, tool_args, o, ctx, 0);
    else if (!strcmp(name, "delete_path"))       tool_delete_path(root, tool_args, o, ctx, 0);
    else if (!strcmp(name, "move_file"))         tool_move_file(root, tool_args, o, ctx, 0);
    else if (!strcmp(name, "verify_nro"))        tool_verify_nro(root, tool_args, o);
    else if (!strcmp(name, "download_nro"))      tool_download_nro(root, tool_args, o, ctx, 0);
    else if (!strcmp(name, "restart_into_nro"))  tool_restart_into_nro(root, tool_args, o, ctx);
    else if (!strcmp(name, "screenshot"))        tool_screenshot(root, o, ctx);
    else if (!strcmp(name, "check_write"))       tool_check_write(root, tool_args, o, ctx);
    else {
        char msg[128];
        snprintf(msg, sizeof(msg), "unknown tool: %s", name);
        reply_rpc_error(o, -32602, msg);
    }
}

/* ------------------------------------------------------------------ */
/* Entry point                                                        */
/* ------------------------------------------------------------------ */

int mcp_handle(const char *request, size_t req_len,
               char *out, size_t out_sz, McpContext *ctx){
    OutBuf o;
    ob_init(&o, out, out_sz);
    if (!request || req_len == 0 || req_len > MCP_MAX_REQUEST){
        reply_rpc_error(&o, -32700, "empty or oversized request");
        return 400;
    }
    // Basic structural validation: must be a JSON object.
    const char *root = j_ws(request);
    if (*root != '{'){
        reply_rpc_error(&o, -32700, "parse error");
        return 400;
    }
    const char *end = j_skip_value(root);
    if (!end){
        reply_rpc_error(&o, -32700, "parse error");
        return 400;
    }

    const char *method_v = j_find_key(root, "method");
    char method[64] = "";
    if (j_get_str(method_v, method, sizeof(method)) != 0){
        reply_rpc_error(&o, -32600, "invalid request: missing method");
        return 400;
    }

    const char *id = j_find_key(root, "id");
    int is_notification = (id == NULL);

    if (!strcmp(method, "notifications/initialized") ||
        !strcmp(method, "notifications/cancelled")){
        return 202;   // no response body
    }

    if (is_notification){
        return 202;
    }

    if (!strcmp(method, "initialize")){
        ob_puts(&o, "{\"jsonrpc\":\"2.0\",\"id\":");
        j_copy_id(root, &o);
        ob_printf(&o,
            ",\"result\":{\"protocolVersion\":\"%s\","
            "\"capabilities\":{\"tools\":{\"listChanged\":false}},"
            "\"serverInfo\":{\"name\":\"%s\",\"version\":\"%s\"}}}",
            MCP_PROTOCOL_VERSION, MCP_SERVER_NAME, MCP_SERVER_VERSION);
        return 200;
    }

    if (!strcmp(method, "ping")){
        ob_puts(&o, "{\"jsonrpc\":\"2.0\",\"id\":");
        j_copy_id(root, &o);
        ob_puts(&o, ",\"result\":{}}");
        return 200;
    }

    if (!strcmp(method, "tools/list")){
        ob_puts(&o, "{\"jsonrpc\":\"2.0\",\"id\":");
        j_copy_id(root, &o);
        ob_puts(&o, ",\"result\":{\"tools\":[");
        for (size_t i = 0; i < TOOL_COUNT; i++){
            if (i) ob_puts(&o, ",");
            ob_puts(&o, "{\"name\":");
            ob_json_str(&o, TOOLS[i].name);
            ob_puts(&o, ",\"description\":");
            ob_json_str(&o, TOOLS[i].desc);
            ob_puts(&o, ",\"inputSchema\":");
            ob_puts(&o, TOOLS[i].schema);
            ob_puts(&o, "}");
        }
        ob_puts(&o, "]}}");
        return 200;
    }

    if (!strcmp(method, "tools/call")){
        handle_tools_call(root, &o, ctx);
        return 200;
    }

    char msg[128];
    snprintf(msg, sizeof(msg), "method not found: %s", method);
    reply_rpc_error(&o, -32601, msg);
    return 200;
}
