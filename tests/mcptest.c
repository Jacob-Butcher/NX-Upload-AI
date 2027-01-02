/* Host-side tests for the MCP protocol and file tools. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "mcp.h"
#include "config.h"

static char out[MCP_MAX_RESPONSE];
static int  next_load_called = 0;
static int  exit_called = 0;
static char next_load_path[512];
static char last_download_url[512];

static void test_storage(long long *f, long long *t){
    *f = 123456789LL;
    *t = 987654321LL;
}

static int test_screenshot(unsigned char *buf, size_t cap, size_t *len){
    static const unsigned char jpeg[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9 };
    if (cap < sizeof(jpeg)) return -1;
    memcpy(buf, jpeg, sizeof(jpeg));
    *len = sizeof(jpeg);
    return 0;
}

static int test_download(const char *url, const char *dest, char *err, size_t errsz){
    snprintf(last_download_url, sizeof(last_download_url), "%s", url);
    FILE *f = fopen(dest, "wb");
    if (!f){
        snprintf(err, errsz, "cannot open %s", dest);
        return -1;
    }
    unsigned char nro[4096];
    memset(nro, 0, sizeof(nro));
    memcpy(nro + 8, "HOMEBREW", 8);
    memcpy(nro + 16, "NRO0", 4);
    nro[24] = (unsigned char)(sizeof(nro) & 0xFF);
    nro[25] = (unsigned char)((sizeof(nro) >> 8) & 0xFF);
    nro[26] = (unsigned char)((sizeof(nro) >> 16) & 0xFF);
    nro[27] = (unsigned char)((sizeof(nro) >> 24) & 0xFF);
    fwrite(nro, 1, sizeof(nro), f);
    fclose(f);
    return 0;
}

static void test_next_load(const char *path){
    next_load_called = 1;
    snprintf(next_load_path, sizeof(next_load_path), "%s", path);
}

static void test_exit(void){ exit_called = 1; }

static McpContext make_ctx(void){
    McpContext c;
    memset(&c, 0, sizeof(c));
    c.ip = "192.168.1.42";
    c.port = 8080;
    c.running = 1;
    c.uploads = 3;
    c.mcp_enabled = 1;
    c.get_storage = test_storage;
    c.screenshot_jpeg = test_screenshot;
    c.download_http = test_download;
    c.set_next_load = test_next_load;
    c.request_exit = test_exit;
    return c;
}

static int failures = 0;
#define CHECK(cond, msg) do { \
    int _ok = (cond); \
    printf("%s: %s\n", _ok ? "PASS" : "FAIL", msg); \
    if (!_ok){ failures++; if (!_ok) printf("    response: %.300s\n", out); } \
} while (0)

static int call(const char *req, McpContext *ctx){
    out[0] = 0;
    int status = mcp_handle(req, strlen(req), out, sizeof(out), ctx);
    if (status == 200 && out[0] == 0){ printf("FAIL: empty 200 response\n"); failures++; }
    return status;
}

int main(void){
    system("rm -rf sdmc: && mkdir -p 'sdmc:/switch'");
    McpContext ctx = make_ctx();
    // The shipped default is read-only; the tests below exercise writes,
    // so start in FREE mode and switch back where needed.
    mcpui_set_mode(MCP_RW_FREE);

    // initialize
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", &ctx) == 200
          && strstr(out, "\"protocolVersion\":\"2025-03-26\"")
          && strstr(out, "\"serverInfo\":{\"name\":\"nx-uploader-ai\"")
          && strstr(out, "\"id\":1"), "initialize");

    // notification
    CHECK(call("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}", &ctx) == 202,
          "notification returns 202");

    // tools/list
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}", &ctx) == 200
          && strstr(out, "\"name\":\"status\"")
          && strstr(out, "\"name\":\"list_directory\"")
          && strstr(out, "\"name\":\"download_nro\"")
          && strstr(out, "\"name\":\"restart_into_nro\"")
          && strstr(out, "\"name\":\"screenshot\""), "tools/list includes all tools");

    // status
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"status\",\"arguments\":{}}}", &ctx) == 200
          && strstr(out, "192.168.1.42")
          && strstr(out, "123456789")
          && strstr(out, "\\\"mcp_enabled\\\":true"), "status tool");

    // make_directory + write_file + read_file + list_directory
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"make_directory\",\"arguments\":{\"path\":\"switch/ai\"}}}", &ctx) == 200
          && strstr(out, "directory created"), "make_directory");

    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/hello.txt\","
               "\"content\":\"hello\\nworld \\\"quoted\\\"\"}}}", &ctx) == 200
          && strstr(out, "wrote"), "write_file with JSON escapes");

    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"read_file\",\"arguments\":{\"path\":\"switch/ai/hello.txt\"}}}", &ctx) == 200
          && strstr(out, "hello\\nworld"), "read_file");

    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"list_directory\",\"arguments\":{\"path\":\"switch/ai\"}}}", &ctx) == 200
          && strstr(out, "hello.txt"), "list_directory");

    // move_file + delete_path
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"move_file\",\"arguments\":{\"from\":\"switch/ai/hello.txt\","
               "\"to\":\"switch/ai/moved.txt\"}}}", &ctx) == 200
          && strstr(out, "moved"), "move_file");

    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"delete_path\",\"arguments\":{\"path\":\"switch/ai/moved.txt\"}}}", &ctx) == 200
          && strstr(out, "deleted"), "delete_path");

    // path traversal must be rejected
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"../escape.txt\","
               "\"content\":\"bad\"}}}", &ctx) == 200
          && strstr(out, "\"isError\":true"), "path traversal rejected");

    // protected paths (default list) must be refused for writes
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"atmosphere/contents/x.cfg\","
               "\"content\":\"bad\"}}}", &ctx) == 200
          && strstr(out, "protected"), "write to atmosphere/ refused");
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"delete_path\",\"arguments\":{\"path\":\"Nintendo/Album/x.jpg\"}}}", &ctx) == 200
          && strstr(out, "protected"), "delete in Nintendo/ refused");
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"move_file\",\"arguments\":{\"from\":\"switch/a.nro\","
               "\"to\":\"bootloader/x.nro\"}}}", &ctx) == 200
          && strstr(out, "protected"), "move into bootloader/ refused");

    // directory delete without recursive must be refused
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"delete_path\",\"arguments\":{\"path\":\"switch/ai\"}}}", &ctx) == 200
          && strstr(out, "recursive=true"), "directory delete requires recursive=true");

    // AI write gate: RO mode refuses, ASK mode queues until approved
    mcpui_set_mode(MCP_RW_RO);
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/ro.txt\","
               "\"content\":\"bad\"}}}", &ctx) == 200
          && strstr(out, "AI mode: read-only"), "AI read-only blocks write_file");

    mcpui_set_mode(MCP_RW_ASK);
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/approved.txt\","
               "\"content\":\"hello gate\"}}}", &ctx) == 200
          && strstr(out, "\\\"requires_confirmation\\\":true")
          && mcpui_pending_state() == 1, "ASK mode queues write_file");
    {
        // poll with a wrong token must not leak or execute anything
        CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
                   "\"params\":{\"name\":\"check_write\",\"arguments\":{\"token\":"
                   "\"00000000\"}}}", &ctx) == 200
              && strstr(out, "unknown or expired token")
              && mcpui_pending_state() == 1, "check_write rejects wrong token");

        // extract the confirmation token from the reply text
        char token[16] = {0};
        const char *t = strstr(out, "\\\"token\\\":\\\"");
        if (t) memcpy(token, t + 12, 8);

        // user approves on the Switch screen / web page
        mcpui_approve(token);
        CHECK(mcpui_pending_state() == 2, "approval recorded");

        // the approved write executes with its real token
        char req[320];
        snprintf(req, sizeof(req),
                 "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
                 "\"params\":{\"name\":\"check_write\",\"arguments\":{\"token\":\"%.8s\"}}}",
                 mcpui_pending_token());
        call(req, &ctx);
        CHECK(strstr(out, "wrote") != NULL && mcpui_pending_state() == 0,
              "approved write executes");

        // deny flow with a fresh queued write
        CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
                   "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/denied.txt\","
                   "\"content\":\"nope\"}}}", &ctx) == 200
              && strstr(out, "requires_confirmation"), "second write queued");
        char token2[16] = {0};
        const char *t2 = strstr(out, "\\\"token\\\":\\\"");
        if (t2) memcpy(token2, t2 + 12, 8);
        mcpui_deny(token2);
        snprintf(req, sizeof(req),
                 "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
                 "\"params\":{\"name\":\"check_write\",\"arguments\":{\"token\":\"%.8s\"}}}",
                 mcpui_pending_token());
        call(req, &ctx);
        CHECK(strstr(out, "denied") != NULL && mcpui_pending_state() == 0,
              "denied write refuses execution");
    }

    mcpui_set_mode(MCP_RW_FREE);
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/ro.txt\","
               "\"content\":\"ok now\"}}}", &ctx) == 200
          && strstr(out, "wrote"), "FREE mode writes directly");

    // ASK: idempotent retries, auto-execute after approval, primary-only A
    {
        const char *req_auto =
            "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\","
            "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/auto.txt\","
            "\"content\":\"auto gate\"}}}";
        mcpui_set_mode(MCP_RW_ASK);
        CHECK(call(req_auto, &ctx) == 200
              && strstr(out, "\\\"requires_confirmation\\\":true")
              && strstr(out, "\\\"remaining_seconds\\\":"),
              "ASK queues write with remaining_seconds");
        char tok[16] = {0};
        const char *t = strstr(out, "\\\"token\\\":\\\"");
        if (t) memcpy(tok, t + 12, 8);

        // retrying the exact same call while waiting reuses the token
        CHECK(call(req_auto, &ctx) == 200
              && strstr(out, "already queued")
              && strstr(out, tok) && mcpui_pending_state() == 1,
              "identical retry reuses waiting token instead of busy");

        // approval without token approves the card, server loop runs it
        mcpui_approve(NULL);
        CHECK(mcpui_pending_state() == 2, "approve(NULL) approves the MCP card");
        mcpui_pending_tick(&ctx);
        CHECK(mcpui_pending_state() == 4, "approved write executes on tick");
        {
            FILE *f = fopen("sdmc:/switch/ai/auto.txt", "rb");
            CHECK(f != NULL, "ticked write landed on disk");
            if (f){
                char b[16] = {0};
                fread(b, 1, 9, f);
                fclose(f);
                CHECK(strcmp(b, "auto gate") == 0, "ticked write content matches");
            }
        }

        // check_write returns the cached result without re-running
        {
            char req[240];
            snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"tools/call\","
                     "\"params\":{\"name\":\"check_write\",\"arguments\":{\"token\":\"%.8s\"}}}",
                     tok);
            CHECK(call(req, &ctx) == 200 && strstr(out, "wrote")
                  && !strstr(out, "requires_confirmation")
                  && mcpui_pending_state() == 0,
                  "check_write returns cached result after tick");
        }

        // same flow again, but fetched by retrying the write itself
        CHECK(call(req_auto, &ctx) == 200 && strstr(out, "requires_confirmation"),
              "same write can be queued again");
        mcpui_approve(NULL);
        mcpui_pending_tick(&ctx);
        CHECK(mcpui_pending_state() == 4, "second approval executes on tick");
        CHECK(call(req_auto, &ctx) == 200 && strstr(out, "wrote")
              && mcpui_pending_state() == 0,
              "retry after execution returns cached result");

        // two pending cards: only the one shown first is approved by A
        {
            system("mkdir -p 'sdmc:/switch/.nxu_pending'");
            char htok[40];
            CHECK(mcpui_http_pending_create("上传 primary test",
                  "[{\"tmp\":\"switch/.nxu_pending/primary_absent.bin\","
                  "\"dest\":\"switch/ai/primary.bin\"}]",
                  htok, sizeof(htok)) == 0, "http upload queued first");
            CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":14,\"method\":\"tools/call\","
                       "\"params\":{\"name\":\"write_file\",\"arguments\":{"
                       "\"path\":\"switch/ai/auto2.txt\",\"content\":\"two\"}}}", &ctx) == 200
                  && strstr(out, "requires_confirmation"), "MCP write queued second");
            char tok2[16] = {0};
            const char *t2 = strstr(out, "\\\"token\\\":\\\"");
            if (t2) memcpy(tok2, t2 + 12, 8);
            CHECK(mcpui_pending_primary() == 2, "earlier HTTP upload is the primary card");
            mcpui_approve(NULL);
            CHECK(mcpui_http_pending_state() == 2 && mcpui_pending_state() == 1,
                  "A approves only the primary card");
            mcpui_http_tick();   // resolves approved upload and clears the slot
            CHECK(mcpui_http_pending_state() == 0 && mcpui_pending_primary() == 1,
                  "MCP write becomes primary after upload resolves");
            mcpui_deny(NULL);
            CHECK(mcpui_pending_state() == 3, "X denies the remaining MCP card");
            char req[240];
            snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"id\":15,\"method\":\"tools/call\","
                     "\"params\":{\"name\":\"check_write\",\"arguments\":{\"token\":\"%.8s\"}}}",
                     tok2);
            CHECK(call(req, &ctx) == 200 && strstr(out, "denied")
                  && mcpui_pending_state() == 0, "denied card reports denied");
        }
    }

    // HTTP write gate (used by PUT /files and multipart staging)
    {
        char reason[192];
        mcpui_set_mode(MCP_RW_RO);
        CHECK(mcp_http_gate("switch/x.txt", reason, sizeof(reason)) == 2,
              "http gate RO refuses");
        mcpui_set_mode(MCP_RW_ASK);
        CHECK(mcp_http_gate("switch/x.txt", reason, sizeof(reason)) == 1,
              "http gate ASK stages for confirmation");
        CHECK(mcp_http_gate("atmosphere/contents/x.cfg", reason, sizeof(reason)) == 2,
              "http gate protects atmosphere even in ASK");
        mcpui_set_mode(MCP_RW_FREE);
        CHECK(mcp_http_gate("switch/x.txt", reason, sizeof(reason)) == 0,
              "http gate FREE allows");
        CHECK(mcp_http_gate("../evil", reason, sizeof(reason)) == 2,
              "http gate refuses traversal");
    }

    // staged HTTP upload slot: queue -> approve -> executor moves the file
    {
        system("mkdir -p 'sdmc:/switch/.nxu_pending'");
        FILE *f = fopen("sdmc:/switch/.nxu_pending/test_stage.bin", "wb");
        fwrite("STAGED", 1, 6, f);
        fclose(f);
        char token[40];
        CHECK(mcpui_http_pending_create("上传 test_stage.bin",
              "[{\"tmp\":\"switch/.nxu_pending/test_stage.bin\",\"dest\":\"switch/ai/staged.bin\"}]",
              token, sizeof(token)) == 0, "http pending queued");
        CHECK(mcpui_http_pending_state() == 1, "http pending waiting");
        mcpui_approve(token);
        CHECK(mcpui_http_pending_state() == 2, "http pending approved");
        mcpui_http_tick();
        CHECK(mcpui_http_pending_state() == 0, "http pending cleared after tick");
        FILE *g = fopen("sdmc:/switch/ai/staged.bin", "rb");
        CHECK(g != NULL, "staged file moved to destination");
        if (g){
            char cbuf[8] = {0};
            fread(cbuf, 1, 6, g);
            fclose(g);
            CHECK(strcmp(cbuf, "STAGED") == 0, "staged content intact");
        }

        // deny path destroys the staged file. The staging folder itself is
        // dropped after each resolution, so recreate it before staging.
        mkdir("sdmc:/switch/.nxu_pending", 0777);
        f = fopen("sdmc:/switch/.nxu_pending/test_stage2.bin", "wb");
        fwrite("BYE", 1, 3, f);
        fclose(f);
        CHECK(mcpui_http_pending_create("上传 2",
              "[{\"tmp\":\"switch/.nxu_pending/test_stage2.bin\",\"dest\":\"switch/ai/no.bin\"}]",
              token, sizeof(token)) == 0, "second http pending queued");
        mcpui_deny(token);
        mcpui_http_tick();
        g = fopen("sdmc:/switch/.nxu_pending/test_stage2.bin", "rb");
        CHECK(g == NULL, "denied staged file destroyed");
        g = fopen("sdmc:/switch/ai/no.bin", "rb");
        CHECK(g == NULL, "denied upload never reached destination");
    }

    // read-only mode
    cfg_read_only = 1;
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"write_file\",\"arguments\":{\"path\":\"switch/ai/x.txt\","
               "\"content\":\"bad\"}}}", &ctx) == 200
          && strstr(out, "read-only"), "read_only blocks write_file");
    cfg_read_only = 0;

    // verify_nro with a handcrafted NRO0 header
    {
        FILE *f = fopen("sdmc:/switch/ai/fake.nro", "wb");
        if (!f){ printf("FAIL: cannot create fake.nro\n"); failures++; return 1; }
        unsigned char hdr[4096];
        memset(hdr, 0, sizeof(hdr));
        memcpy(hdr + 8, "HOMEBREW", 8);
        memcpy(hdr + 16, "NRO0", 4);
        hdr[24] = (unsigned char)(sizeof(hdr) & 0xFF);
        hdr[25] = (unsigned char)((sizeof(hdr) >> 8) & 0xFF);
        fwrite(hdr, 1, sizeof(hdr), f);
        fclose(f);
        f = fopen("sdmc:/switch/ai/garbage.nro", "wb");
        memset(hdr, 0x41, sizeof(hdr));
        fwrite(hdr, 1, sizeof(hdr), f);
        fclose(f);
    }
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"verify_nro\",\"arguments\":{\"path\":\"switch/ai/fake.nro\"}}}", &ctx) == 200
          && strstr(out, "\\\"valid\\\":true"), "verify_nro accepts libnx-style NRO");
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"verify_nro\",\"arguments\":{\"path\":\"switch/ai/garbage.nro\"}}}", &ctx) == 200
          && strstr(out, "invalid NRO magic"), "verify_nro rejects garbage");

    // download_nro rejects https
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"download_nro\",\"arguments\":{"
               "\"url\":\"https://example.com/a.nro\",\"path\":\"switch/ai/a.nro\"}}}", &ctx) == 200
          && strstr(out, "only plain http"), "download_nro rejects https");

    // download_nro happy path
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":14,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"download_nro\",\"arguments\":{"
               "\"url\":\"http://192.168.1.2:8000/new.nro\",\"path\":\"switch/ai/new.nro\"}}}", &ctx) == 200
          && strstr(out, "downloaded and verified")
          && strcmp(last_download_url, "http://192.168.1.2:8000/new.nro") == 0,
          "download_nro downloads and verifies");

    // restart_into_nro requires confirm
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":15,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"restart_into_nro\",\"arguments\":{"
               "\"path\":\"switch/ai/new.nro\",\"confirm\":false}}}", &ctx) == 200
          && strstr(out, "confirm=true") && !next_load_called,
          "restart_into_nro requires confirm=true");

    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":16,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"restart_into_nro\",\"arguments\":{"
               "\"path\":\"switch/ai/new.nro\",\"confirm\":true}}}", &ctx) == 200
          && strstr(out, "queued next load") && next_load_called && exit_called
          && strstr(next_load_path, "sdmc:/switch/ai/new.nro"),
          "restart_into_nro sets next load and requests exit");

    // screenshot returns image content with base64
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":17,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"screenshot\",\"arguments\":{}}}", &ctx) == 200
          && strstr(out, "\"type\":\"image\"")
          && strstr(out, "/9j/"), "screenshot tool returns base64 JPEG");

    // error paths
    CHECK(call("not json", &ctx) == 400 && strstr(out, "-32700"), "parse error -32700");
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":18,\"method\":\"bogus\"}", &ctx) == 200
          && strstr(out, "-32601"), "method not found -32601");
    CHECK(call("{\"jsonrpc\":\"2.0\",\"id\":19,\"method\":\"tools/call\","
               "\"params\":{\"name\":\"no_such_tool\",\"arguments\":{}}}", &ctx) == 200
          && strstr(out, "unknown tool"), "unknown tool error");

    system("rm -rf sdmc:");
    printf("\n%s (%d failures)\n", failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED", failures);
    return failures ? 1 : 0;
}
