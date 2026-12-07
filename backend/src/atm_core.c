#define _CRT_SECURE_NO_WARNINGS
#include "atm.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- Minimal SHA-256 implementation ---------------- */

typedef struct {
    uint8_t data[64];
    uint32_t datalen;
    uint64_t bitlen;
    uint32_t state[8];
} Sha256Ctx;

#define ROTR32(a, b) (((a) >> (b)) | ((a) << (32 - (b))))
#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)       (ROTR32(x, 2) ^ ROTR32(x, 13) ^ ROTR32(x, 22))
#define EP1(x)       (ROTR32(x, 6) ^ ROTR32(x, 11) ^ ROTR32(x, 25))
#define SIG0(x)      (ROTR32(x, 7) ^ ROTR32(x, 18) ^ ((x) >> 3))
#define SIG1(x)      (ROTR32(x, 17) ^ ROTR32(x, 19) ^ ((x) >> 10))

static const uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void sha256_transform(Sha256Ctx *ctx, const uint8_t data[64]) {
    uint32_t m[64];
    uint32_t a, b, c, d, e, f, g, h;
    for (int i = 0, j = 0; i < 16; ++i, j += 4) {
        m[i] = ((uint32_t)data[j] << 24) | ((uint32_t)data[j + 1] << 16) |
               ((uint32_t)data[j + 2] << 8) | ((uint32_t)data[j + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        m[i] = SIG1(m[i - 2]) + m[i - 7] + SIG0(m[i - 15]) + m[i - 16];
    }
    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t t1 = h + EP1(e) + CH(e, f, g) + K256[i] + m[i];
        uint32_t t2 = EP0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final(Sha256Ctx *ctx, uint8_t hash[32]) {
    uint32_t i = ctx->datalen;
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;
        while (i < 56) ctx->data[i++] = 0x00;
    } else {
        ctx->data[i++] = 0x80;
        while (i < 64) ctx->data[i++] = 0x00;
        sha256_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }
    ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
    ctx->data[63] = (uint8_t)(ctx->bitlen);
    ctx->data[62] = (uint8_t)(ctx->bitlen >> 8);
    ctx->data[61] = (uint8_t)(ctx->bitlen >> 16);
    ctx->data[60] = (uint8_t)(ctx->bitlen >> 24);
    ctx->data[59] = (uint8_t)(ctx->bitlen >> 32);
    ctx->data[58] = (uint8_t)(ctx->bitlen >> 40);
    ctx->data[57] = (uint8_t)(ctx->bitlen >> 48);
    ctx->data[56] = (uint8_t)(ctx->bitlen >> 56);
    sha256_transform(ctx, ctx->data);

    for (i = 0; i < 4; ++i) {
        for (int j = 0; j < 8; ++j) {
            hash[i + j * 4] = (uint8_t)((ctx->state[j] >> (24 - i * 8)) & 0xffu);
        }
    }
}

void atm_hash_pin(const char *card_number, const char *pin, char out_hex[ATM_MAX_HASH_LEN]) {
    char material[128];
    snprintf(material, sizeof(material), "ATM-V1:%s:%s", card_number ? card_number : "", pin ? pin : "");

    Sha256Ctx ctx;
    uint8_t digest[32];
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)material, strlen(material));
    sha256_final(&ctx, digest);

    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0x0f];
        out_hex[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    out_hex[64] = '\0';
}

/* ---------------- Time & Format Helpers ---------------- */

static void safe_localtime(const time_t *t, struct tm *out_tm) {
    struct tm *res = localtime(t);
    if (res) {
        *out_tm = *res;
    } else {
        memset(out_tm, 0, sizeof(*out_tm));
    }
}

void atm_current_date_str(char out_date[ATM_MAX_DATE_LEN]) {
    time_t now = time(NULL);
    struct tm tm_now;
    safe_localtime(&now, &tm_now);
    strftime(out_date, ATM_MAX_DATE_LEN, "%Y-%m-%d", &tm_now);
}

void atm_current_timestamp_str(char out_ts[ATM_MAX_TIME_LEN]) {
    time_t now = time(NULL);
    struct tm tm_now;
    safe_localtime(&now, &tm_now);
    strftime(out_ts, ATM_MAX_TIME_LEN, "%Y-%m-%d %H:%M:%S", &tm_now);
}

void atm_mask_card(const char *card_number, char *out_masked, size_t out_cap) {
    if (!card_number || out_cap == 0) return;
    size_t len = strlen(card_number);
    if (len < 4) {
        snprintf(out_masked, out_cap, "****");
        return;
    }
    snprintf(out_masked, out_cap, "**** **** **** %s", card_number + (len - 4));
}

int atm_is_valid_pin_format(const char *pin) {
    if (!pin || strlen(pin) != 4) return 0;
    for (int i = 0; i < 4; ++i) {
        if (!isdigit((unsigned char)pin[i])) return 0;
    }
    return 1;
}

int atm_is_valid_card_format(const char *card_number) {
    if (!card_number) return 0;
    size_t len = strlen(card_number);
    if (len < 12 || len > 19) return 0;
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)card_number[i])) return 0;
    }
    return 1;
}

int64_t atm_bills_total_cents(const AtmBills *bills) {
    if (!bills) return 0;
    return (int64_t)bills->count_100 * 10000LL +
           (int64_t)bills->count_50  * 5000LL +
           (int64_t)bills->count_20  * 2000LL +
           (int64_t)bills->count_10  * 1000LL;
}

void atm_bills_to_json(const AtmBills *bills, char out_json[ATM_MAX_DENOM_JSON]) {
    if (!bills) {
        snprintf(out_json, ATM_MAX_DENOM_JSON, "{}");
        return;
    }
    snprintf(out_json, ATM_MAX_DENOM_JSON,
             "{\"100\":%d,\"50\":%d,\"20\":%d,\"10\":%d}",
             bills->count_100, bills->count_50, bills->count_20, bills->count_10);
}

/*
 * Exact minimum-bill dispensing solver with branch-and-bound pruning.
 * Denominations in $10 units: 10 ($100), 5 ($50), 2 ($20), 1 ($10).
 */
AtmStatus atm_calc_dispense_plan(int64_t amount_cents, const AtmBills *available, AtmBills *out_plan) {
    if (!available || !out_plan) return ATM_ERR_INVALID_INPUT;
    if (amount_cents <= 0 || (amount_cents % 1000LL) != 0) {
        return ATM_ERR_DENOMINATION;
    }
    int64_t total_avail = atm_bills_total_cents(available);
    if (amount_cents > total_avail) {
        return ATM_ERR_ATM_CASH;
    }

    int64_t units = amount_cents / 1000LL;
    int max_100 = (int)((units / 10LL) < available->count_100 ? (units / 10LL) : available->count_100);

    int found = 0;
    int best_total = 0x7fffffff;
    AtmBills best = {0, 0, 0, 0};

    for (int n100 = max_100; n100 >= 0; --n100) {
        int64_t rem100 = units - (int64_t)n100 * 10LL;
        int64_t min_rest_100 = (rem100 + 4LL) / 5LL; /* ceil(rem100 / 5) since $50 is next largest */
        if (found && (int64_t)n100 + min_rest_100 >= best_total) {
            break;
        }

        int max_50 = (int)((rem100 / 5LL) < available->count_50 ? (rem100 / 5LL) : available->count_50);
        for (int n50 = max_50; n50 >= 0; --n50) {
            int64_t rem50 = rem100 - (int64_t)n50 * 5LL;
            int64_t min_rest_50 = (rem50 + 1LL) / 2LL; /* ceil(rem50 / 2) since $20 is next largest */
            if (found && (int64_t)n100 + (int64_t)n50 + min_rest_50 >= best_total) {
                break;
            }

            int n20 = (int)((rem50 / 2LL) < available->count_20 ? (rem50 / 2LL) : available->count_20);
            int64_t rem20 = rem50 - (int64_t)n20 * 2LL;
            if (rem20 <= available->count_10) {
                int n10 = (int)rem20;
                int total_bills = n100 + n50 + n20 + n10;
                if (!found || total_bills < best_total) {
                    found = 1;
                    best_total = total_bills;
                    best.count_100 = n100;
                    best.count_50 = n50;
                    best.count_20 = n20;
                    best.count_10 = n10;
                }
            }
        }
    }

    if (!found) {
        return ATM_ERR_DENOMINATION;
    }
    *out_plan = best;
    return ATM_OK;
}

const char *atm_status_message(AtmStatus status) {
    switch (status) {
        case ATM_OK: return "Success";
        case ATM_ERR_DB: return "Database error";
        case ATM_ERR_NOT_FOUND: return "Account or card not found";
        case ATM_ERR_INVALID_INPUT: return "Invalid input parameters";
        case ATM_ERR_AUTH: return "Invalid PIN or session expired";
        case ATM_ERR_LOCKED: return "Card is locked due to too many failed PIN attempts";
        case ATM_ERR_INSUFFICIENT_FUNDS: return "Insufficient account balance";
        case ATM_ERR_DAILY_LIMIT: return "Daily withdrawal limit exceeded";
        case ATM_ERR_ATM_CASH: return "ATM cash cassette has insufficient funds";
        case ATM_ERR_DENOMINATION: return "Amount cannot be dispensed with available ATM bill denominations ($100, $50, $20, $10)";
        case ATM_ERR_DUPLICATE: return "Card number or account number already exists";
        default: return "Unknown error";
    }
}
