#define _CRT_SECURE_NO_WARNINGS
#include "atm.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define INVALID_SOCK INVALID_SOCKET
#define CLOSE_SOCK(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define INVALID_SOCK (-1)
#define CLOSE_SOCK(s) close(s)
#endif

#define REQ_BUF_SIZE  65536
#define RESP_BUF_SIZE 262144

typedef struct {
    char method[16];
    char path[256];
    char query[256];
    char auth_token[ATM_MAX_TOKEN_LEN];
    char admin_pin[32];
    char body[REQ_BUF_SIZE];
    size_t body_len;
} HttpRequest;

static int str_casecmp_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = (unsigned char)tolower((unsigned char)a[i]);
        unsigned char cb = (unsigned char)tolower((unsigned char)b[i]);
        if (ca != cb) return (int)ca - (int)cb;
        if (ca == '\0') return 0;
    }
    return 0;
}

static const char *str_casestr_local(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return hay;
    for (; *hay; ++hay) {
        if (str_casecmp_n(hay, needle, nlen) == 0) return hay;
    }
    return NULL;
}

/* ---------------- JSON Helpers ---------------- */

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    if (!src || cap == 0) {
        if (cap > 0) dst[0] = '\0';
        return;
    }
    for (size_t i = 0; src[i] != '\0' && j + 6 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            dst[j++] = '\\'; dst[j++] = 'n';
        } else if (c == '\r') {
            dst[j++] = '\\'; dst[j++] = 'r';
        } else if (c == '\t') {
            dst[j++] = '\\'; dst[j++] = 't';
        } else if (c < 0x20) {
            continue;
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static const char *find_json_value(const char *json, const char *key) {
    if (!json || !key) return NULL;
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char *after = p + strlen(pat);
        while (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n') after++;
        if (*after == ':') {
            after++;
            while (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n') after++;
            return after;
        }
        p = after;
    }
    return NULL;
}

static int json_get_string(const char *json, const char *key, char *out, size_t cap) {
    const char *v = find_json_value(json, key);
    if (!v || *v != '"') return 0;
    v++;
    size_t i = 0;
    while (*v && *v != '"' && i + 1 < cap) {
        if (*v == '\\' && *(v + 1)) {
            v++;
            if (*v == 'n') out[i++] = '\n';
            else if (*v == 'r') out[i++] = '\r';
            else if (*v == 't') out[i++] = '\t';
            else out[i++] = *v;
            v++;
        } else {
            out[i++] = *v++;
        }
    }
    out[i] = '\0';
    return 1;
}

static int json_get_int64(const char *json, const char *key, int64_t *out) {
    const char *v = find_json_value(json, key);
    if (!v) return 0;
    if (*v == '"') v++;
    if (!isdigit((unsigned char)*v) && *v != '-') return 0;
    char *endptr = NULL;
    long long val = strtoll(v, &endptr, 10);
    if (endptr == v) return 0;
    *out = (int64_t)val;
    return 1;
}

static int json_get_int(const char *json, const char *key, int *out) {
    int64_t tmp = 0;
    if (!json_get_int64(json, key, &tmp)) return 0;
    *out = (int)tmp;
    return 1;
}

static int json_get_bool(const char *json, const char *key, int *out) {
    const char *v = find_json_value(json, key);
    if (!v) return 0;
    if (strncmp(v, "true", 4) == 0 || *v == '1') {
        *out = 1;
        return 1;
    }
    if (strncmp(v, "false", 5) == 0 || *v == '0') {
        *out = 0;
        return 1;
    }
    return 0;
}

/* ---------------- HTTP Response Helpers ---------------- */

static void send_all(socket_t sock, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = send(sock, data + sent, (int)(len - sent), 0);
#else
        ssize_t n = send(sock, data + sent, len - sent, 0);
#endif
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void send_response(socket_t sock, int status_code, const char *status_text,
                          const char *content_type, const char *body, size_t body_len) {
    char header[512];
    int hlen = snprintf(
        header, sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %lu\r\n"
        "Cache-Control: no-store\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Headers: Content-Type, Authorization, X-Admin-Pin\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Connection: close\r\n\r\n",
        status_code, status_text, content_type, (unsigned long)body_len
    );
    send_all(sock, header, (size_t)hlen);
    if (body && body_len > 0) {
        send_all(sock, body, body_len);
    }
}

static void send_json(socket_t sock, int status_code, const char *status_text, const char *json) {
    send_response(sock, status_code, status_text, "application/json; charset=utf-8", json, strlen(json));
}

static int http_code_for_status(AtmStatus st) {
    switch (st) {
        case ATM_OK: return 200;
        case ATM_ERR_INVALID_INPUT: return 400;
        case ATM_ERR_AUTH: return 401;
        case ATM_ERR_LOCKED: return 403;
        case ATM_ERR_NOT_FOUND: return 404;
        case ATM_ERR_DUPLICATE: return 409;
        case ATM_ERR_INSUFFICIENT_FUNDS:
        case ATM_ERR_DAILY_LIMIT:
        case ATM_ERR_ATM_CASH:
        case ATM_ERR_DENOMINATION:
            return 422;
        default:
            return 500;
    }
}

static const char *http_text_for_code(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 422: return "Unprocessable Entity";
        default: return "Internal Server Error";
    }
}

static void send_error_status(socket_t sock, AtmStatus st, const char *override_msg) {
    char esc[256];
    char body[512];
    const char *msg = override_msg ? override_msg : atm_status_message(st);
    json_escape(msg, esc, sizeof(esc));
    int code = http_code_for_status(st);
    snprintf(body, sizeof(body), "{\"ok\":false,\"code\":%d,\"error\":\"%s\"}", (int)st, esc);
    send_json(sock, code, http_text_for_code(code), body);
}

/* ---------------- Serialization Helpers ---------------- */

static const char *i64_to_str(int64_t val, char buf[32]) {
    char tmp[32];
    int neg = (val < 0);
    uint64_t u = neg ? (uint64_t)(-(val + 1)) + 1ULL : (uint64_t)val;
    int pos = 0;
    do {
        tmp[pos++] = (char)('0' + (u % 10ULL));
        u /= 10ULL;
    } while (u > 0 && pos < 30);
    int out = 0;
    if (neg) buf[out++] = '-';
    while (pos > 0) buf[out++] = tmp[--pos];
    buf[out] = '\0';
    return buf;
}

static int append_account_json(char *buf, size_t cap, size_t off, const AtmAccount *acc) {
    char esc_name[128], esc_type[64], masked[48];
    char esc_phone[64], esc_email[128], esc_vill[96], esc_dist[96], esc_state[96];
    char s_bal[32], s_lim[32], s_wd[32], s_rem[32];
    json_escape(acc->holder_name, esc_name, sizeof(esc_name));
    json_escape(acc->account_type, esc_type, sizeof(esc_type));
    json_escape(acc->phone, esc_phone, sizeof(esc_phone));
    json_escape(acc->email, esc_email, sizeof(esc_email));
    json_escape(acc->vill, esc_vill, sizeof(esc_vill));
    json_escape(acc->dist, esc_dist, sizeof(esc_dist));
    json_escape(acc->state, esc_state, sizeof(esc_state));
    atm_mask_card(acc->card_number, masked, sizeof(masked));

    int64_t remaining_limit = acc->daily_limit_cents - acc->daily_withdrawn_cents;
    if (remaining_limit < 0) remaining_limit = 0;

    return snprintf(
        buf + off, cap - off,
        "{\"id\":%d,\"card_number\":\"%s\",\"masked_card\":\"%s\",\"account_number\":\"%s\","
        "\"holder_name\":\"%s\",\"account_type\":\"%s\","
        "\"phone\":\"%s\",\"email\":\"%s\",\"vill\":\"%s\",\"dist\":\"%s\",\"state\":\"%s\","
        "\"balance_cents\":%s,\"daily_limit_cents\":%s,\"daily_withdrawn_cents\":%s,"
        "\"daily_remaining_cents\":%s,\"failed_attempts\":%d,\"is_locked\":%s,\"created_at\":\"%s\"}",
        acc->id, acc->card_number, masked, acc->account_number,
        esc_name, esc_type,
        esc_phone, esc_email, esc_vill, esc_dist, esc_state,
        i64_to_str(acc->balance_cents, s_bal),
        i64_to_str(acc->daily_limit_cents, s_lim),
        i64_to_str(acc->daily_withdrawn_cents, s_wd),
        i64_to_str(remaining_limit, s_rem),
        acc->failed_attempts, acc->is_locked ? "true" : "false", acc->created_at
    );
}

static int append_admin_profile_json(char *buf, size_t cap, size_t off, const AtmAdminProfile *p) {
    char esc_name[128], esc_pos[128], esc_vill[96], esc_dist[96], esc_state[96], esc_phone[64], esc_email[128];
    json_escape(p->admin_name, esc_name, sizeof(esc_name));
    json_escape(p->position, esc_pos, sizeof(esc_pos));
    json_escape(p->vill, esc_vill, sizeof(esc_vill));
    json_escape(p->dist, esc_dist, sizeof(esc_dist));
    json_escape(p->state, esc_state, sizeof(esc_state));
    json_escape(p->phone, esc_phone, sizeof(esc_phone));
    json_escape(p->email, esc_email, sizeof(esc_email));
    return snprintf(
        buf + off, cap - off,
        "{\"admin_name\":\"%s\",\"position\":\"%s\",\"vill\":\"%s\",\"dist\":\"%s\","
        "\"state\":\"%s\",\"phone\":\"%s\",\"email\":\"%s\",\"updated_at\":\"%s\"}",
        esc_name, esc_pos, esc_vill, esc_dist, esc_state, esc_phone, esc_email, p->updated_at
    );
}

static int append_tx_json(char *buf, size_t cap, size_t off, const AtmTransaction *tx) {
    char esc_note[256], esc_holder[128], masked[48];
    char s_amt[32], s_bal[32];
    json_escape(tx->note, esc_note, sizeof(esc_note));
    json_escape(tx->holder_name, esc_holder, sizeof(esc_holder));
    if (tx->card_number[0]) atm_mask_card(tx->card_number, masked, sizeof(masked));
    else masked[0] = '\0';

    return snprintf(
        buf + off, cap - off,
        "{\"id\":%d,\"account_id\":%d,\"tx_ref\":\"%s\",\"tx_type\":\"%s\","
        "\"amount_cents\":%s,\"balance_after_cents\":%s,"
        "\"counterparty_account\":\"%s\",\"denominations\":%s,"
        "\"note\":\"%s\",\"created_at\":\"%s\",\"holder_name\":\"%s\",\"masked_card\":\"%s\"}",
        tx->id, tx->account_id, tx->tx_ref, tx->tx_type,
        i64_to_str(tx->amount_cents, s_amt),
        i64_to_str(tx->balance_after_cents, s_bal),
        tx->counterparty_account, tx->denomination_json[0] ? tx->denomination_json : "{}",
        esc_note, tx->created_at, esc_holder, masked
    );
}

static int append_cassette_json(char *buf, size_t cap, size_t off, const AtmCassette *cas) {
    char s_tot[32];
    return snprintf(
        buf + off, cap - off,
        "{\"total_cents\":%s,\"bills\":{\"100\":%d,\"50\":%d,\"20\":%d,\"10\":%d},\"updated_at\":\"%s\"}",
        i64_to_str(cas->total_cents, s_tot),
        cas->bills.count_100, cas->bills.count_50, cas->bills.count_20, cas->bills.count_10,
        cas->updated_at
    );
}

/* ---------------- Static File Serving ---------------- */

static const char *mime_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcmp(dot, ".html") == 0) return "text/html; charset=utf-8";
    if (strcmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(dot, ".js") == 0) return "application/javascript; charset=utf-8";
    if (strcmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcmp(dot, ".png") == 0) return "image/png";
    if (strcmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    return "text/plain; charset=utf-8";
}

static void serve_static_file(socket_t sock, const char *frontend_dir, const char *url_path) {
    const char *rel = (strcmp(url_path, "/") == 0) ? "/index.html" : url_path;
    if (strstr(rel, "..") != NULL) {
        send_response(sock, 403, "Forbidden", "text/plain", "Forbidden", 9);
        return;
    }

    char full_path[512];
    snprintf(full_path, sizeof(full_path), "%s%s", frontend_dir, rel);

    FILE *fp = fopen(full_path, "rb");
    if (!fp) {
        send_response(sock, 404, "Not Found", "text/plain", "Not Found", 9);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0 || sz > 2 * 1024 * 1024) {
        fclose(fp);
        send_response(sock, 500, "Internal Server Error", "text/plain", "Read error", 10);
        return;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        send_response(sock, 500, "Internal Server Error", "text/plain", "OOM", 3);
        return;
    }
    size_t read_n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);

    send_response(sock, 200, "OK", mime_for_path(rel), buf, read_n);
    free(buf);
}

/* ---------------- HTTP Request Parsing ---------------- */

static int read_http_request(socket_t sock, HttpRequest *req) {
    memset(req, 0, sizeof(*req));
    char raw[REQ_BUF_SIZE];
    size_t total = 0;
    const char *hdr_end = NULL;

    while (total < sizeof(raw) - 1) {
#ifdef _WIN32
        int n = recv(sock, raw + total, (int)(sizeof(raw) - 1 - total), 0);
#else
        ssize_t n = recv(sock, raw + total, sizeof(raw) - 1 - total, 0);
#endif
        if (n <= 0) break;
        total += (size_t)n;
        raw[total] = '\0';
        hdr_end = strstr(raw, "\r\n\r\n");
        if (hdr_end) break;
    }
    if (!hdr_end) return 0;

    size_t hdr_len = (size_t)(hdr_end - raw) + 4;
    size_t content_len = 0;
    const char *cl = str_casestr_local(raw, "\r\nContent-Length:");
    if (cl && cl < hdr_end) {
        cl += strlen("\r\nContent-Length:");
        while (*cl == ' ' || *cl == '\t') cl++;
        content_len = (size_t)strtoul(cl, NULL, 10);
    }
    if (content_len > REQ_BUF_SIZE - 1) content_len = REQ_BUF_SIZE - 1;

    while (total - hdr_len < content_len && total < sizeof(raw) - 1) {
#ifdef _WIN32
        int n = recv(sock, raw + total, (int)(sizeof(raw) - 1 - total), 0);
#else
        ssize_t n = recv(sock, raw + total, sizeof(raw) - 1 - total, 0);
#endif
        if (n <= 0) break;
        total += (size_t)n;
    }
    raw[total] = '\0';

    /* Parse request line */
    char uri[512] = {0};
    if (sscanf(raw, "%15s %511s", req->method, uri) != 2) return 0;

    char *q = strchr(uri, '?');
    if (q) {
        *q = '\0';
        snprintf(req->query, sizeof(req->query), "%s", q + 1);
    }
    snprintf(req->path, sizeof(req->path), "%s", uri);

    /* Extract Authorization: Bearer <token> */
    const char *auth = str_casestr_local(raw, "\r\nAuthorization:");
    if (auth && auth < hdr_end) {
        auth += strlen("\r\nAuthorization:");
        while (*auth == ' ' || *auth == '\t') auth++;
        if (str_casecmp_n(auth, "Bearer ", 7) == 0) {
            auth += 7;
            while (*auth == ' ') auth++;
        }
        size_t i = 0;
        while (*auth && *auth != '\r' && *auth != '\n' && i + 1 < sizeof(req->auth_token)) {
            req->auth_token[i++] = *auth++;
        }
        req->auth_token[i] = '\0';
    }

    /* Extract X-Admin-Pin */
    const char *adm = str_casestr_local(raw, "\r\nX-Admin-Pin:");
    if (adm && adm < hdr_end) {
        adm += strlen("\r\nX-Admin-Pin:");
        while (*adm == ' ' || *adm == '\t') adm++;
        size_t i = 0;
        while (*adm && *adm != '\r' && *adm != '\n' && i + 1 < sizeof(req->admin_pin)) {
            req->admin_pin[i++] = *adm++;
        }
        req->admin_pin[i] = '\0';
    }

    size_t avail = (total > hdr_len) ? (total - hdr_len) : 0;
    if (avail > content_len && content_len > 0) avail = content_len;
    memcpy(req->body, raw + hdr_len, avail);
    req->body[avail] = '\0';
    req->body_len = avail;
    return 1;
}

static int parse_query_int(const char *query, const char *key, int default_val) {
    if (!query || !key) return default_val;
    char pat[64];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = strstr(query, pat);
    if (!p) return default_val;
    int v = atoi(p + strlen(pat));
    return v > 0 ? v : default_val;
}

/* ---------------- Route Dispatcher ---------------- */

static void handle_request(AtmContext *ctx, const char *frontend_dir, socket_t sock, const HttpRequest *req) {
    if (strcmp(req->method, "OPTIONS") == 0) {
        send_response(sock, 200, "OK", "text/plain", "", 0);
        return;
    }

    char *resp = (char *)malloc(RESP_BUF_SIZE);
    if (!resp) {
        send_error_status(sock, ATM_ERR_DB, "Out of memory");
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/health") == 0) {
        AtmCassette cas;
        AtmStatus st = atm_get_cassettes(ctx, &cas);
        if (st != ATM_OK) {
            send_error_status(sock, st, NULL);
        } else {
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"status\":\"ONLINE\",\"cassette\":");
            off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
            snprintf(resp + off, RESP_BUF_SIZE - off, "}");
            send_json(sock, 200, "OK", resp);
        }
        free(resp);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/demo-cards") == 0) {
        AtmAccount list[32];
        int count = 0;
        AtmStatus st = atm_list_demo_cards(ctx, list, 32, &count);
        if (st != ATM_OK) {
            send_error_status(sock, st, NULL);
        } else {
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"cards\":[");
            for (int i = 0; i < count; ++i) {
                if (i > 0) off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &list[i]);
            }
            snprintf(resp + off, RESP_BUF_SIZE - off, "]}");
            send_json(sock, 200, "OK", resp);
        }
        free(resp);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/auth/signin") == 0) {
        char identifier[ATM_MAX_CARD_LEN] = {0};
        char pin[16] = {0};
        if (!json_get_string(req->body, "identifier", identifier, sizeof(identifier)) ||
            !json_get_string(req->body, "pin", pin, sizeof(pin))) {
            send_error_status(sock, ATM_ERR_INVALID_INPUT, "Account/Card number and 4-digit PIN are required");
            free(resp);
            return;
        }
        char token[ATM_MAX_TOKEN_LEN] = {0};
        AtmAccount acc;
        int attempts_left = 0;
        AtmStatus st = atm_sign_in_account(ctx, identifier, pin, token, &acc, &attempts_left);
        if (st != ATM_OK) {
            char msg[160];
            if (st == ATM_ERR_AUTH) {
                snprintf(msg, sizeof(msg), "Incorrect PIN. %d attempt(s) remaining before card lock.", attempts_left);
            } else {
                snprintf(msg, sizeof(msg), "%s", atm_status_message(st));
            }
            send_error_status(sock, st, msg);
        } else {
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"session_token\":\"%s\",\"account\":", token);
            off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &acc);
            snprintf(resp + off, RESP_BUF_SIZE - off, "}");
            send_json(sock, 200, "OK", resp);
        }
        free(resp);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/insert-card") == 0) {
        char card[ATM_MAX_CARD_LEN] = {0};
        if (!json_get_string(req->body, "card_number", card, sizeof(card))) {
            send_error_status(sock, ATM_ERR_INVALID_INPUT, "card_number is required");
            free(resp);
            return;
        }
        AtmAccount acc;
        AtmStatus st = atm_insert_card(ctx, card, &acc);
        if (st != ATM_OK) {
            send_error_status(sock, st, NULL);
        } else {
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
            off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &acc);
            snprintf(resp + off, RESP_BUF_SIZE - off, "}");
            send_json(sock, 200, "OK", resp);
        }
        free(resp);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/verify-pin") == 0) {
        char card[ATM_MAX_CARD_LEN] = {0};
        char pin[16] = {0};
        if (!json_get_string(req->body, "card_number", card, sizeof(card)) ||
            !json_get_string(req->body, "pin", pin, sizeof(pin))) {
            send_error_status(sock, ATM_ERR_INVALID_INPUT, "card_number and 4-digit pin are required");
            free(resp);
            return;
        }
        char token[ATM_MAX_TOKEN_LEN] = {0};
        AtmAccount acc;
        int attempts_left = 0;
        AtmStatus st = atm_verify_pin(ctx, card, pin, token, &acc, &attempts_left);
        if (st != ATM_OK) {
            char msg[160];
            if (st == ATM_ERR_AUTH) {
                snprintf(msg, sizeof(msg), "Incorrect PIN. %d attempt(s) remaining before card lock.", attempts_left);
            } else {
                snprintf(msg, sizeof(msg), "%s", atm_status_message(st));
            }
            send_error_status(sock, st, msg);
        } else {
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"session_token\":\"%s\",\"account\":", token);
            off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &acc);
            snprintf(resp + off, RESP_BUF_SIZE - off, "}");
            send_json(sock, 200, "OK", resp);
        }
        free(resp);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/eject-card") == 0) {
        atm_eject_card(ctx, req->auth_token);
        send_json(sock, 200, "OK", "{\"ok\":true,\"message\":\"Card returned safely\"}");
        free(resp);
        return;
    }

    /* Authenticated customer endpoints */
    if (strncmp(req->path, "/api/atm/", 9) == 0) {
        AtmAccount session_acc;
        AtmStatus auth_st = atm_validate_session(ctx, req->auth_token, &session_acc);
        if (auth_st != ATM_OK) {
            send_error_status(sock, auth_st, NULL);
            free(resp);
            return;
        }

        if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/atm/account") == 0) {
            AtmCassette cas;
            atm_get_cassettes(ctx, &cas);
            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
            off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &session_acc);
            off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"cassette\":");
            off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
            snprintf(resp + off, RESP_BUF_SIZE - off, "}");
            send_json(sock, 200, "OK", resp);
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/balance-inquiry") == 0) {
            AtmTransaction tx;
            AtmStatus st = atm_log_balance_inquiry(ctx, session_acc.id, &tx);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &session_acc);
                off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"receipt\":");
                off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &tx);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/withdraw") == 0) {
            int64_t amount_cents = 0;
            int is_fast = 0;
            json_get_bool(req->body, "fast_cash", &is_fast);
            if (!json_get_int64(req->body, "amount_cents", &amount_cents)) {
                int64_t amount_dollars = 0;
                if (json_get_int64(req->body, "amount", &amount_dollars)) {
                    amount_cents = amount_dollars * 100LL;
                }
            }
            if (amount_cents <= 0) {
                send_error_status(sock, ATM_ERR_INVALID_INPUT, "Positive withdrawal amount is required");
            } else {
                AtmBills dispensed;
                AtmTransaction tx;
                AtmAccount updated;
                AtmStatus st = atm_withdraw(ctx, session_acc.id, amount_cents, is_fast, &dispensed, &tx, &updated);
                if (st != ATM_OK) {
                    send_error_status(sock, st, NULL);
                } else {
                    AtmCassette cas;
                    atm_get_cassettes(ctx, &cas);
                    size_t off = (size_t)snprintf(
                        resp, RESP_BUF_SIZE,
                        "{\"ok\":true,\"dispensed\":{\"100\":%d,\"50\":%d,\"20\":%d,\"10\":%d},\"account\":",
                        dispensed.count_100, dispensed.count_50, dispensed.count_20, dispensed.count_10
                    );
                    off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &updated);
                    off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"receipt\":");
                    off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &tx);
                    off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"cassette\":");
                    off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
                    snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                    send_json(sock, 200, "OK", resp);
                }
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/deposit") == 0) {
            AtmBills dep = {0, 0, 0, 0};
            json_get_int(req->body, "bill_100", &dep.count_100);
            json_get_int(req->body, "bill_50", &dep.count_50);
            json_get_int(req->body, "bill_20", &dep.count_20);
            json_get_int(req->body, "bill_10", &dep.count_10);

            AtmTransaction tx;
            AtmAccount updated;
            AtmStatus st = atm_deposit(ctx, session_acc.id, &dep, &tx, &updated);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                AtmCassette cas;
                atm_get_cassettes(ctx, &cas);
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &updated);
                off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"receipt\":");
                off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &tx);
                off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"cassette\":");
                off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/transfer") == 0) {
            char target[ATM_MAX_ACC_LEN] = {0};
            char note[ATM_MAX_NOTE_LEN] = {0};
            int64_t amount_cents = 0;
            json_get_string(req->body, "target_account", target, sizeof(target));
            json_get_string(req->body, "note", note, sizeof(note));
            if (!json_get_int64(req->body, "amount_cents", &amount_cents)) {
                int64_t amount_dollars = 0;
                if (json_get_int64(req->body, "amount", &amount_dollars)) {
                    amount_cents = amount_dollars * 100LL;
                }
            }

            AtmTransaction tx;
            AtmAccount updated;
            AtmStatus st = atm_transfer(ctx, session_acc.id, target, amount_cents, note, &tx, &updated);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &updated);
                off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"receipt\":");
                off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &tx);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/atm/change-pin") == 0) {
            char old_pin[16] = {0};
            char new_pin[16] = {0};
            json_get_string(req->body, "old_pin", old_pin, sizeof(old_pin));
            json_get_string(req->body, "new_pin", new_pin, sizeof(new_pin));

            AtmTransaction tx;
            AtmStatus st = atm_change_pin(ctx, session_acc.id, old_pin, new_pin, &tx);
            if (st != ATM_OK) {
                send_error_status(sock, st, st == ATM_ERR_AUTH ? "Current PIN is incorrect" : NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"receipt\":");
                off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &tx);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/atm/transactions") == 0) {
            int limit = parse_query_int(req->query, "limit", 15);
            if (limit > 50) limit = 50;
            AtmTransaction txs[50];
            int count = 0;
            AtmStatus st = atm_get_transactions(ctx, session_acc.id, limit, txs, &count);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"transactions\":[");
                for (int i = 0; i < count; ++i) {
                    if (i > 0) off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",");
                    off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &txs[i]);
                }
                snprintf(resp + off, RESP_BUF_SIZE - off, "]}");
                send_json(sock, 200, "OK", resp);
            }
        } else {
            send_error_status(sock, ATM_ERR_NOT_FOUND, "Unknown ATM endpoint");
        }
        free(resp);
        return;
    }

    /* Technician / Admin endpoints */
    if (strncmp(req->path, "/api/admin/", 11) == 0) {
        if (strcmp(req->admin_pin, ATM_ADMIN_PIN) != 0) {
            send_error_status(sock, ATM_ERR_AUTH, "Invalid Technician PIN");
            free(resp);
            return;
        }

        if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/admin/overview") == 0) {
            AtmCassette cas;
            AtmAdminProfile prof;
            AtmAccount accs[64];
            AtmTransaction txs[30];
            int acc_n = 0, tx_n = 0;
            atm_get_cassettes(ctx, &cas);
            atm_admin_get_profile(ctx, &prof);
            atm_admin_list_accounts(ctx, accs, 64, &acc_n);
            atm_admin_list_transactions(ctx, 25, txs, &tx_n);

            size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"admin_profile\":");
            off += (size_t)append_admin_profile_json(resp, RESP_BUF_SIZE, off, &prof);
            off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"cassette\":");
            off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
            off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",\"accounts\":[");
            for (int i = 0; i < acc_n; ++i) {
                if (i > 0) off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &accs[i]);
            }
            off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, "],\"transactions\":[");
            for (int i = 0; i < tx_n; ++i) {
                if (i > 0) off += (size_t)snprintf(resp + off, RESP_BUF_SIZE - off, ",");
                off += (size_t)append_tx_json(resp, RESP_BUF_SIZE, off, &txs[i]);
            }
            snprintf(resp + off, RESP_BUF_SIZE - off, "]}");
            send_json(sock, 200, "OK", resp);
        } else if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/admin/profile") == 0) {
            AtmAdminProfile prof;
            AtmStatus st = atm_admin_get_profile(ctx, &prof);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"admin_profile\":");
                off += (size_t)append_admin_profile_json(resp, RESP_BUF_SIZE, off, &prof);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/admin/profile") == 0) {
            AtmAdminProfile prof;
            memset(&prof, 0, sizeof(prof));
            json_get_string(req->body, "admin_name", prof.admin_name, sizeof(prof.admin_name));
            json_get_string(req->body, "position", prof.position, sizeof(prof.position));
            json_get_string(req->body, "vill", prof.vill, sizeof(prof.vill));
            json_get_string(req->body, "dist", prof.dist, sizeof(prof.dist));
            json_get_string(req->body, "state", prof.state, sizeof(prof.state));
            json_get_string(req->body, "phone", prof.phone, sizeof(prof.phone));
            json_get_string(req->body, "email", prof.email, sizeof(prof.email));

            AtmAdminProfile updated;
            AtmStatus st = atm_admin_update_profile(ctx, &prof, &updated);
            if (st != ATM_OK) {
                send_error_status(sock, st, "Admin name and position are required");
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"admin_profile\":");
                off += (size_t)append_admin_profile_json(resp, RESP_BUF_SIZE, off, &updated);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/admin/refill") == 0) {
            AtmBills add = {0, 0, 0, 0};
            json_get_int(req->body, "bill_100", &add.count_100);
            json_get_int(req->body, "bill_50", &add.count_50);
            json_get_int(req->body, "bill_20", &add.count_20);
            json_get_int(req->body, "bill_10", &add.count_10);

            AtmCassette cas;
            AtmStatus st = atm_admin_refill(ctx, &add, &cas);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"cassette\":");
                off += (size_t)append_cassette_json(resp, RESP_BUF_SIZE, off, &cas);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/admin/unlock-card") == 0) {
            char card[ATM_MAX_CARD_LEN] = {0};
            json_get_string(req->body, "card_number", card, sizeof(card));
            AtmAccount acc;
            AtmStatus st = atm_admin_unlock_card(ctx, card, &acc);
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &acc);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/admin/create-account") == 0) {
            char card[ATM_MAX_CARD_LEN] = {0};
            char acc_no[ATM_MAX_ACC_LEN] = {0};
            char name[ATM_MAX_NAME_LEN] = {0};
            char type[ATM_MAX_TYPE_LEN] = {0};
            char phone[ATM_MAX_PHONE_LEN] = {0};
            char email[ATM_MAX_EMAIL_LEN] = {0};
            char vill[ATM_MAX_LOC_LEN] = {0};
            char dist[ATM_MAX_LOC_LEN] = {0};
            char state_str[ATM_MAX_LOC_LEN] = {0};
            char pin[16] = {0};
            int64_t bal_cents = 0;
            int64_t lim_cents = 150000LL;

            json_get_string(req->body, "card_number", card, sizeof(card));
            json_get_string(req->body, "account_number", acc_no, sizeof(acc_no));
            json_get_string(req->body, "holder_name", name, sizeof(name));
            if (!json_get_string(req->body, "account_type", type, sizeof(type))) {
                snprintf(type, sizeof(type), "Savings");
            }
            json_get_string(req->body, "phone", phone, sizeof(phone));
            json_get_string(req->body, "email", email, sizeof(email));
            json_get_string(req->body, "vill", vill, sizeof(vill));
            json_get_string(req->body, "dist", dist, sizeof(dist));
            json_get_string(req->body, "state", state_str, sizeof(state_str));
            json_get_string(req->body, "pin", pin, sizeof(pin));
            if (!json_get_int64(req->body, "balance_cents", &bal_cents)) {
                int64_t bal_d = 0;
                if (json_get_int64(req->body, "balance", &bal_d)) bal_cents = bal_d * 100LL;
            }
            if (!json_get_int64(req->body, "daily_limit_cents", &lim_cents)) {
                int64_t lim_d = 0;
                if (json_get_int64(req->body, "daily_limit", &lim_d)) lim_cents = lim_d * 100LL;
            }

            AtmAccount created;
            AtmStatus st = atm_admin_create_account_full(
                ctx, card, acc_no, name, type, phone, email, vill, dist, state_str,
                pin, bal_cents, lim_cents, &created
            );
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &created);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/admin/update-account") == 0) {
            int acc_id = 0;
            char name[ATM_MAX_NAME_LEN] = {0};
            char type[ATM_MAX_TYPE_LEN] = {0};
            char phone[ATM_MAX_PHONE_LEN] = {0};
            char email[ATM_MAX_EMAIL_LEN] = {0};
            char vill[ATM_MAX_LOC_LEN] = {0};
            char dist[ATM_MAX_LOC_LEN] = {0};
            char state_str[ATM_MAX_LOC_LEN] = {0};
            char new_pin[16] = {0};
            int64_t bal_cents = 0;
            int64_t lim_cents = 150000LL;
            int is_locked = 0;

            json_get_int(req->body, "account_id", &acc_id);
            json_get_string(req->body, "holder_name", name, sizeof(name));
            if (!json_get_string(req->body, "account_type", type, sizeof(type))) {
                snprintf(type, sizeof(type), "Savings");
            }
            json_get_string(req->body, "phone", phone, sizeof(phone));
            json_get_string(req->body, "email", email, sizeof(email));
            json_get_string(req->body, "vill", vill, sizeof(vill));
            json_get_string(req->body, "dist", dist, sizeof(dist));
            json_get_string(req->body, "state", state_str, sizeof(state_str));
            json_get_string(req->body, "new_pin", new_pin, sizeof(new_pin));
            json_get_int64(req->body, "balance_cents", &bal_cents);
            json_get_int64(req->body, "daily_limit_cents", &lim_cents);
            json_get_bool(req->body, "is_locked", &is_locked);

            AtmAccount updated;
            AtmStatus st = atm_admin_update_account(
                ctx, acc_id, name, type, phone, email, vill, dist, state_str,
                bal_cents, lim_cents, is_locked, new_pin, &updated
            );
            if (st != ATM_OK) {
                send_error_status(sock, st, NULL);
            } else {
                size_t off = (size_t)snprintf(resp, RESP_BUF_SIZE, "{\"ok\":true,\"account\":");
                off += (size_t)append_account_json(resp, RESP_BUF_SIZE, off, &updated);
                snprintf(resp + off, RESP_BUF_SIZE - off, "}");
                send_json(sock, 200, "OK", resp);
            }
        } else {
            send_error_status(sock, ATM_ERR_NOT_FOUND, "Unknown admin endpoint");
        }
        free(resp);
        return;
    }

    free(resp);

    if (strcmp(req->method, "GET") == 0) {
        serve_static_file(sock, frontend_dir, req->path);
    } else {
        send_error_status(sock, ATM_ERR_NOT_FOUND, "Endpoint not found");
    }
}

int atm_run_http_server(AtmContext *ctx, int port, const char *frontend_dir) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed.\n");
        return 1;
    }
#endif

    socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCK) {
        fprintf(stderr, "Failed to create socket.\n");
        return 1;
    }

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "Failed to bind port %d.\n", port);
        CLOSE_SOCK(srv);
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

    if (listen(srv, 32) != 0) {
        fprintf(stderr, "Failed to listen on port %d.\n", port);
        CLOSE_SOCK(srv);
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

    printf("====================================================\n");
    printf("  ATM Simulation System (C11 + SQLite3)\n");
    printf("  URL: http://localhost:%d\n", port);
    printf("  Technician PIN: %s\n", ATM_ADMIN_PIN);
    printf("====================================================\n");
    fflush(stdout);

    for (;;) {
        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        socket_t cli = accept(srv, (struct sockaddr *)&cli_addr, &cli_len);
        if (cli == INVALID_SOCK) continue;

        HttpRequest *req = (HttpRequest *)malloc(sizeof(HttpRequest));
        if (req) {
            if (read_http_request(cli, req)) {
                handle_request(ctx, frontend_dir, cli, req);
            }
            free(req);
        }
        CLOSE_SOCK(cli);
    }

    CLOSE_SOCK(srv);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
