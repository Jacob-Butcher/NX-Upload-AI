/* SPDX-License-Identifier: MIT
 * NX Uploader AI - console-specific hooks for the MCP module
 */
// mcp_platform.c
//
// Implements the five platform hooks declared in mcp.h using libnx:
// storage metrics, JPEG screen capture (caps:sc), plain-HTTP LAN download,
// hbmenu next-load, and clean shutdown.

#include <switch.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "app_state.h"
#include "net_info.h"
#include "storage.h"
#include "mcp.h"

#define DOWNLOAD_CHUNK   (16 * 1024)
#define DOWNLOAD_MAX     (256LL * 1024 * 1024)
#define DOWNLOAD_TIMEOUT 20

void nxu_get_storage(long long *free_out, long long *total_out){
    if (free_out) *free_out = storage_free_bytes();
    if (total_out) *total_out = storage_total_bytes();
}

int nxu_screenshot_jpeg(unsigned char *buf, size_t cap, size_t *out_len){
    if (!buf || !out_len || cap < 1024) return -1;
    u64 jpeg_size = 0;
    Result rc = capsscInitialize();
    if (R_FAILED(rc)) return -1;
    rc = capsscCaptureJpegScreenShot(&jpeg_size, buf, cap,
                                     ViLayerStack_Screenshot, 2000000000LL);
    capsscExit();
    if (R_FAILED(rc) || jpeg_size == 0 || jpeg_size > cap) return -1;
    *out_len = (size_t)jpeg_size;
    return 0;
}

// Splits "http://host[:port]/path" into components.
static int parse_http_url(const char *url, char *host, size_t host_sz,
                          int *port, char *path, size_t path_sz){
    if (strncmp(url, "http://", 7) != 0) return -1;
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    const char *end = slash ? slash : p + strlen(p);
    size_t hlen = (size_t)(end - p);
    if (hlen == 0 || hlen >= host_sz) return -1;

    *port = 80;
    // Strip optional userinfo (not supported).
    const char *at = memchr(p, '@', hlen);
    if (at) p = at + 1, hlen = (size_t)(end - p);

    const char *colon = memchr(p, ':', hlen);
    if (colon){
        size_t name_len = (size_t)(colon - p);
        if (name_len == 0 || name_len >= host_sz) return -1;
        memcpy(host, p, name_len);
        host[name_len] = 0;
        int pr = atoi(colon + 1);
        if (pr <= 0 || pr > 65535) return -1;
        *port = pr;
    } else {
        memcpy(host, p, hlen);
        host[hlen] = 0;
    }
    snprintf(path, path_sz, "%s", slash ? slash : "/");
    return 0;
}

// Case-insensitive substring search (newlib lacks strcasestr).
static const char *find_ci(const char *hay, const char *needle){
    size_t n = strlen(needle);
    if (!n) return hay;
    for (const char *p = hay; *p; p++){
        if (strncasecmp(p, needle, n) == 0) return p;
    }
    return NULL;
}

static int send_all(int fd, const char *buf, size_t len){
    size_t sent = 0;
    while (sent < len){
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int connect_http(const char *host, int port, char *err, size_t errsz){
    struct hostent *he = gethostbyname(host);
    if (!he || !he->h_addr_list || !he->h_addr_list[0]){
        snprintf(err, errsz, "DNS lookup failed for %s", host);
        return -1;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0){
        snprintf(err, errsz, "socket() failed");
        return -1;
    }
    struct timeval tv = { .tv_sec = DOWNLOAD_TIMEOUT, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((u16)port);
    memcpy(&a.sin_addr, he->h_addr_list[0], sizeof(a.sin_addr));

    if (connect(s, (struct sockaddr*)&a, sizeof(a)) != 0){
        snprintf(err, errsz, "cannot connect to %s:%d", host, port);
        close(s);
        return -1;
    }
    return s;
}

int nxu_download_http(const char *url, const char *dest,
                      char *err, size_t errsz){
    char cur_url[512];
    snprintf(cur_url, sizeof(cur_url), "%s", url);

    for (int redirect = 0; redirect < 4; redirect++){
        char host[256] = "", path[512] = "/";
        int port = 80;
        if (parse_http_url(cur_url, host, sizeof(host), &port,
                           path, sizeof(path)) != 0){
            snprintf(err, errsz, "invalid http:// URL");
            return -1;
        }
        int s = connect_http(host, port, err, errsz);
        if (s < 0) return -1;

        char req[1024];
        int rl = snprintf(req, sizeof(req),
            "GET %s HTTP/1.1\r\n"
            "Host: %s\r\n"
            "User-Agent: NXUploaderAI/1.0\r\n"
            "Connection: close\r\n\r\n", path, host);
        if (send_all(s, req, (size_t)rl) != 0){
            snprintf(err, errsz, "cannot send HTTP request");
            close(s);
            return -1;
        }

        // Read response headers byte-by-byte into a small buffer.
        char hdr[4096];
        size_t hlen = 0;
        int completed = 0;
        while (hlen < sizeof(hdr) - 1){
            ssize_t n = recv(s, hdr + hlen, 1, 0);
            if (n <= 0) break;
            hlen++;
            hdr[hlen] = 0;
            if (hlen >= 4 && strcmp(hdr + hlen - 4, "\r\n\r\n") == 0){
                completed = 1;
                break;
            }
        }
        if (!completed){
            snprintf(err, errsz, "incomplete HTTP response headers");
            close(s);
            return -1;
        }

        int status = 0;
        sscanf(hdr, "HTTP/1.%*d %d", &status);
        if (status == 301 || status == 302 || status == 307 || status == 308){
            const char *loc = find_ci(hdr, "\r\nLocation:");
            if (loc){
                loc += 11;
                while (*loc == ' ' || *loc == '\t') loc++;
                const char *eol = strstr(loc, "\r\n");
                if (eol){
                    size_t n = (size_t)(eol - loc);
                    if (n >= sizeof(cur_url)) n = sizeof(cur_url) - 1;
                    memcpy(cur_url, loc, n);
                    cur_url[n] = 0;
                    close(s);
                    continue;
                }
            }
            snprintf(err, errsz, "redirect without Location");
            close(s);
            return -1;
        }
        if (status != 200){
            snprintf(err, errsz, "HTTP status %d", status);
            close(s);
            return -1;
        }

        long long clen = -1;
        const char *cl = find_ci(hdr, "\r\nContent-Length:");
        if (cl) clen = atoll(cl + 17);
        if (clen == 0 || clen > DOWNLOAD_MAX){
            snprintf(err, errsz, "invalid or oversized Content-Length");
            close(s);
            return -1;
        }

        FILE *f = fopen(dest, "wb");
        if (!f){
            snprintf(err, errsz, "cannot create %s", dest);
            close(s);
            return -1;
        }
        char *buf = (char*)malloc(DOWNLOAD_CHUNK);
        if (!buf){
            fclose(f);
            close(s);
            snprintf(err, errsz, "out of memory");
            return -1;
        }
        long long total = 0;
        int ok = 1;
        for (;;){
            size_t want = DOWNLOAD_CHUNK;
            if (clen > 0 && clen - total < (long long)want)
                want = (size_t)(clen - total);
            ssize_t n = recv(s, buf, want, 0);
            if (n <= 0){ ok = 0; break; }
            total += n;
            if (total > DOWNLOAD_MAX){ ok = 0; break; }
            if (fwrite(buf, 1, (size_t)n, f) != (size_t)n){ ok = 0; break; }
            if (clen > 0 && total >= clen) break;
        }
        free(buf);
        fclose(f);
        close(s);
        if (!ok){
            snprintf(err, errsz, "download interrupted after %lld bytes", total);
            return -1;
        }
        snprintf(g.status, sizeof(g.status), "AI downloaded %lld bytes", total);
        return 0;
    }
    snprintf(err, errsz, "too many redirects");
    return -1;
}

void nxu_set_next_load(const char *path){
    Result rc = envSetNextLoad(path, NULL);
    if (R_FAILED(rc))
        snprintf(g.status, sizeof(g.status), "envSetNextLoad failed 0x%x", (unsigned)rc);
    else
        snprintf(g.status, sizeof(g.status), "Next load: %s", path);
}

void nxu_request_exit(void){
    g.stop_requested = 1;
}

McpContext nxu_mcp_context(void){
    McpContext c;
    memset(&c, 0, sizeof(c));
    c.ip = g_ip;
    c.port = g.port;
    c.running = g.running;
    c.uploads = g.uploads;
    c.mcp_enabled = 1;
    c.free_bytes = g.free_bytes;
    c.total_bytes = -1;
    c.get_storage = nxu_get_storage;
    c.screenshot_jpeg = nxu_screenshot_jpeg;
    c.download_http = nxu_download_http;
    c.set_next_load = nxu_set_next_load;
    c.request_exit = nxu_request_exit;
    return c;
}
