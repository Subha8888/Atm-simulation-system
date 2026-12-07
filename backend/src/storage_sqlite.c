#define _CRT_SECURE_NO_WARNINGS
#include "atm.h"
#include "sqlite3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct AtmContext {
    sqlite3 *db;
    unsigned long tx_seq;
};

static int exec_sql(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "[SQLite Error] %s\n", err ? err : sqlite3_errmsg(db));
        sqlite3_free(err);
    }
    return rc;
}

static void exec_ignore_error(sqlite3 *db, const char *sql) {
    char *err = NULL;
    sqlite3_exec(db, sql, NULL, NULL, &err);
    if (err) sqlite3_free(err);
}

static void generate_tx_ref(AtmContext *ctx, char out_ref[ATM_MAX_REF_LEN]) {
    time_t now = time(NULL);
    struct tm tm_now;
    struct tm *res = localtime(&now);
    if (res) tm_now = *res;
    else memset(&tm_now, 0, sizeof(tm_now));
    ctx->tx_seq++;
    snprintf(out_ref, ATM_MAX_REF_LEN, "ATM-%04d%02d%02d-%04lu%02d",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             ctx->tx_seq % 10000UL, (int)(rand() % 100));
}

static void generate_session_token(char out_token[ATM_MAX_TOKEN_LEN]) {
    static const char hex[] = "0123456789abcdef";
    unsigned long t = (unsigned long)time(NULL);
    for (int i = 0; i < 48; ++i) {
        unsigned r = (unsigned)rand() ^ (unsigned)(t >> ((i % 4) * 8));
        out_token[i] = hex[r & 0x0f];
    }
    out_token[48] = '\0';
}

static void copy_col_text(sqlite3_stmt *stmt, int col, char *dst, size_t cap) {
    const unsigned char *txt = sqlite3_column_text(stmt, col);
    if (!txt) {
        if (cap > 0) dst[0] = '\0';
        return;
    }
    snprintf(dst, cap, "%s", (const char *)txt);
}

#define ACCOUNT_SELECT_COLS \
    "id, card_number, account_number, holder_name, account_type, " \
    "phone, email, vill, dist, state, " \
    "balance_cents, daily_limit_cents, daily_withdrawn_cents, last_withdraw_date, " \
    "failed_attempts, is_locked, created_at"

static void fill_account_from_stmt(sqlite3_stmt *stmt, AtmAccount *acc) {
    memset(acc, 0, sizeof(*acc));
    acc->id = sqlite3_column_int(stmt, 0);
    copy_col_text(stmt, 1, acc->card_number, sizeof(acc->card_number));
    copy_col_text(stmt, 2, acc->account_number, sizeof(acc->account_number));
    copy_col_text(stmt, 3, acc->holder_name, sizeof(acc->holder_name));
    copy_col_text(stmt, 4, acc->account_type, sizeof(acc->account_type));
    copy_col_text(stmt, 5, acc->phone, sizeof(acc->phone));
    copy_col_text(stmt, 6, acc->email, sizeof(acc->email));
    copy_col_text(stmt, 7, acc->vill, sizeof(acc->vill));
    copy_col_text(stmt, 8, acc->dist, sizeof(acc->dist));
    copy_col_text(stmt, 9, acc->state, sizeof(acc->state));
    acc->balance_cents = sqlite3_column_int64(stmt, 10);
    acc->daily_limit_cents = sqlite3_column_int64(stmt, 11);
    acc->daily_withdrawn_cents = sqlite3_column_int64(stmt, 12);
    copy_col_text(stmt, 13, acc->last_withdraw_date, sizeof(acc->last_withdraw_date));
    acc->failed_attempts = sqlite3_column_int(stmt, 14);
    acc->is_locked = sqlite3_column_int(stmt, 15);
    copy_col_text(stmt, 16, acc->created_at, sizeof(acc->created_at));
}

static AtmStatus load_cassettes_internal(sqlite3 *db, AtmCassette *out) {
    const char *sql = "SELECT denomination_cents, bill_count, updated_at FROM cash_cassette;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return ATM_ERR_DB;
    }
    memset(out, 0, sizeof(*out));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int64_t denom = sqlite3_column_int64(stmt, 0);
        int cnt = sqlite3_column_int(stmt, 1);
        if (denom == 10000) out->bills.count_100 = cnt;
        else if (denom == 5000) out->bills.count_50 = cnt;
        else if (denom == 2000) out->bills.count_20 = cnt;
        else if (denom == 1000) out->bills.count_10 = cnt;
        copy_col_text(stmt, 2, out->updated_at, sizeof(out->updated_at));
    }
    sqlite3_finalize(stmt);
    out->total_cents = atm_bills_total_cents(&out->bills);
    return ATM_OK;
}

static AtmStatus insert_transaction_internal(AtmContext *ctx, int account_id, const char *tx_type,
                                             int64_t amount_cents, int64_t balance_after_cents,
                                             const char *counterparty, const char *denom_json,
                                             const char *note, AtmTransaction *out_tx) {
    char ref[ATM_MAX_REF_LEN];
    char ts[ATM_MAX_TIME_LEN];
    generate_tx_ref(ctx, ref);
    atm_current_timestamp_str(ts);

    const char *sql =
        "INSERT INTO transactions (account_id, tx_ref, tx_type, amount_cents, balance_after_cents, "
        "counterparty_account, denomination_json, note, created_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return ATM_ERR_DB;
    }
    sqlite3_bind_int(stmt, 1, account_id);
    sqlite3_bind_text(stmt, 2, ref, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, tx_type, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 4, amount_cents);
    sqlite3_bind_int64(stmt, 5, balance_after_cents);
    sqlite3_bind_text(stmt, 6, counterparty ? counterparty : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, denom_json ? denom_json : "{}", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, note ? note : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, ts, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return ATM_ERR_DB;

    if (out_tx) {
        memset(out_tx, 0, sizeof(*out_tx));
        out_tx->id = (int)sqlite3_last_insert_rowid(ctx->db);
        out_tx->account_id = account_id;
        snprintf(out_tx->tx_ref, sizeof(out_tx->tx_ref), "%s", ref);
        snprintf(out_tx->tx_type, sizeof(out_tx->tx_type), "%s", tx_type);
        out_tx->amount_cents = amount_cents;
        out_tx->balance_after_cents = balance_after_cents;
        snprintf(out_tx->counterparty_account, sizeof(out_tx->counterparty_account), "%s", counterparty ? counterparty : "");
        snprintf(out_tx->denomination_json, sizeof(out_tx->denomination_json), "%s", denom_json ? denom_json : "{}");
        snprintf(out_tx->note, sizeof(out_tx->note), "%s", note ? note : "");
        snprintf(out_tx->created_at, sizeof(out_tx->created_at), "%s", ts);
    }
    return ATM_OK;
}

static AtmStatus seed_demo_data(AtmContext *ctx) {
    sqlite3_stmt *stmt = NULL;
    int count = 0;

    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);

    /* Seed admin profile if empty */
    if (sqlite3_prepare_v2(ctx->db, "SELECT COUNT(*) FROM admin_profile;", -1, &stmt, NULL) != SQLITE_OK) {
        return ATM_ERR_DB;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);

    if (count == 0) {
        const char *ins =
            "INSERT INTO admin_profile (id, admin_name, position, vill, dist, state, phone, email, updated_at) "
            "VALUES (1, 'Rajesh Kumar', 'Branch Manager & ATM Admin', 'Rampur', 'Bankura', 'West Bengal', '+91 98300 11223', 'admin@apexbank.local', ?);";
        if (sqlite3_prepare_v2(ctx->db, ins, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
        sqlite3_bind_text(stmt, 1, ts, -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) return ATM_ERR_DB;
    }

    /* Seed cassettes if empty */
    count = 0;
    if (sqlite3_prepare_v2(ctx->db, "SELECT COUNT(*) FROM cash_cassette;", -1, &stmt, NULL) != SQLITE_OK) {
        return ATM_ERR_DB;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);

    if (count == 0) {
        const int64_t denoms[4] = {10000, 5000, 2000, 1000};
        const int counts[4] = {40, 60, 100, 100};
        for (int i = 0; i < 4; ++i) {
            const char *ins = "INSERT INTO cash_cassette (denomination_cents, bill_count, updated_at) VALUES (?, ?, ?);";
            if (sqlite3_prepare_v2(ctx->db, ins, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
            sqlite3_bind_int64(stmt, 1, denoms[i]);
            sqlite3_bind_int(stmt, 2, counts[i]);
            sqlite3_bind_text(stmt, 3, ts, -1, SQLITE_TRANSIENT);
            int rc = sqlite3_step(stmt);
            sqlite3_finalize(stmt);
            if (rc != SQLITE_DONE) return ATM_ERR_DB;
        }
    }

    /* Seed demo accounts if empty */
    count = 0;
    if (sqlite3_prepare_v2(ctx->db, "SELECT COUNT(*) FROM accounts;", -1, &stmt, NULL) != SQLITE_OK) {
        return ATM_ERR_DB;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);

    if (count == 0) {
        struct SeedCard {
            const char *card;
            const char *acc;
            const char *name;
            const char *type;
            const char *phone;
            const char *email;
            const char *vill;
            const char *dist;
            const char *state;
            const char *pin;
            int64_t bal_cents;
            int64_t limit_cents;
        } seeds[3] = {
            {"4532019283741101", "1001001001", "Aarav Sharma", "Savings",
             "+91 98745 61230", "aarav.sharma@mail.com", "Shantiniketan", "Birbhum", "West Bengal",
             "1234", 485000LL, 150000LL},
            {"5412751234562202", "1001002002", "Maya Lin", "Checking",
             "+91 98112 34560", "maya.lin@mail.com", "Kalyani", "Nadia", "West Bengal",
             "4321", 124000LL, 100000LL},
            {"4916880011223303", "1001003003", "Lucas Vance", "Savings",
             "+91 97321 44556", "lucas.vance@mail.com", "Bishnupur", "Bankura", "West Bengal",
             "2580", 18000LL, 50000LL}
        };

        for (int i = 0; i < 3; ++i) {
            AtmAccount created;
            AtmStatus st = atm_admin_create_account_full(
                ctx, seeds[i].card, seeds[i].acc, seeds[i].name, seeds[i].type,
                seeds[i].phone, seeds[i].email, seeds[i].vill, seeds[i].dist, seeds[i].state,
                seeds[i].pin, seeds[i].bal_cents, seeds[i].limit_cents, &created
            );
            if (st != ATM_OK) return st;

            insert_transaction_internal(
                ctx, created.id, "DEPOSIT", seeds[i].bal_cents, seeds[i].bal_cents,
                "", "{\"100\":0,\"50\":0,\"20\":0,\"10\":0}", "Initial account opening balance", NULL
            );
        }
    }

    return ATM_OK;
}

AtmStatus atm_init(const char *db_path, AtmContext **out_ctx) {
    if (!db_path || !out_ctx) return ATM_ERR_INVALID_INPUT;
    srand((unsigned int)time(NULL));

    sqlite3 *db = NULL;
    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return ATM_ERR_DB;
    }

    exec_sql(db, "PRAGMA foreign_keys = ON;");
    exec_sql(db, "PRAGMA busy_timeout = 5000;");
    exec_sql(db, "PRAGMA journal_mode = WAL;");

    const char *schema_sql =
        "CREATE TABLE IF NOT EXISTS accounts ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  card_number TEXT NOT NULL UNIQUE,"
        "  account_number TEXT NOT NULL UNIQUE,"
        "  holder_name TEXT NOT NULL,"
        "  account_type TEXT NOT NULL,"
        "  phone TEXT NOT NULL DEFAULT '',"
        "  email TEXT NOT NULL DEFAULT '',"
        "  vill TEXT NOT NULL DEFAULT '',"
        "  dist TEXT NOT NULL DEFAULT '',"
        "  state TEXT NOT NULL DEFAULT '',"
        "  pin_hash TEXT NOT NULL,"
        "  balance_cents INTEGER NOT NULL CHECK(balance_cents >= 0),"
        "  daily_limit_cents INTEGER NOT NULL DEFAULT 150000,"
        "  daily_withdrawn_cents INTEGER NOT NULL DEFAULT 0,"
        "  last_withdraw_date TEXT NOT NULL DEFAULT '',"
        "  failed_attempts INTEGER NOT NULL DEFAULT 0,"
        "  is_locked INTEGER NOT NULL DEFAULT 0,"
        "  created_at TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS admin_profile ("
        "  id INTEGER PRIMARY KEY CHECK(id = 1),"
        "  admin_name TEXT NOT NULL,"
        "  position TEXT NOT NULL,"
        "  vill TEXT NOT NULL DEFAULT '',"
        "  dist TEXT NOT NULL DEFAULT '',"
        "  state TEXT NOT NULL DEFAULT '',"
        "  phone TEXT NOT NULL DEFAULT '',"
        "  email TEXT NOT NULL DEFAULT '',"
        "  updated_at TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS transactions ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  account_id INTEGER NOT NULL,"
        "  tx_ref TEXT NOT NULL UNIQUE,"
        "  tx_type TEXT NOT NULL,"
        "  amount_cents INTEGER NOT NULL,"
        "  balance_after_cents INTEGER NOT NULL,"
        "  counterparty_account TEXT NOT NULL DEFAULT '',"
        "  denomination_json TEXT NOT NULL DEFAULT '{}',"
        "  note TEXT NOT NULL DEFAULT '',"
        "  created_at TEXT NOT NULL,"
        "  FOREIGN KEY(account_id) REFERENCES accounts(id) ON DELETE CASCADE"
        ");"
        "CREATE TABLE IF NOT EXISTS cash_cassette ("
        "  denomination_cents INTEGER PRIMARY KEY,"
        "  bill_count INTEGER NOT NULL CHECK(bill_count >= 0),"
        "  updated_at TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS sessions ("
        "  session_token TEXT PRIMARY KEY,"
        "  account_id INTEGER NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  expires_at INTEGER NOT NULL,"
        "  FOREIGN KEY(account_id) REFERENCES accounts(id) ON DELETE CASCADE"
        ");";

    if (exec_sql(db, schema_sql) != SQLITE_OK) {
        sqlite3_close(db);
        return ATM_ERR_DB;
    }

    /* Safe forward-migration if upgrading an older database file */
    exec_ignore_error(db, "ALTER TABLE accounts ADD COLUMN phone TEXT NOT NULL DEFAULT '';");
    exec_ignore_error(db, "ALTER TABLE accounts ADD COLUMN email TEXT NOT NULL DEFAULT '';");
    exec_ignore_error(db, "ALTER TABLE accounts ADD COLUMN vill TEXT NOT NULL DEFAULT '';");
    exec_ignore_error(db, "ALTER TABLE accounts ADD COLUMN dist TEXT NOT NULL DEFAULT '';");
    exec_ignore_error(db, "ALTER TABLE accounts ADD COLUMN state TEXT NOT NULL DEFAULT '';");

    AtmContext *ctx = (AtmContext *)calloc(1, sizeof(AtmContext));
    if (!ctx) {
        sqlite3_close(db);
        return ATM_ERR_DB;
    }
    ctx->db = db;
    ctx->tx_seq = 100;

    AtmStatus st = seed_demo_data(ctx);
    if (st != ATM_OK) {
        atm_close(ctx);
        return st;
    }

    *out_ctx = ctx;
    return ATM_OK;
}

void atm_close(AtmContext *ctx) {
    if (!ctx) return;
    if (ctx->db) sqlite3_close(ctx->db);
    free(ctx);
}

static AtmStatus load_account_by_card(sqlite3 *db, const char *card_number, AtmAccount *out_acc, char out_pin_hash[ATM_MAX_HASH_LEN]) {
    const char *sql =
        "SELECT " ACCOUNT_SELECT_COLS ", pin_hash "
        "FROM accounts WHERE card_number = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, card_number, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        if (out_acc) fill_account_from_stmt(stmt, out_acc);
        if (out_pin_hash) copy_col_text(stmt, 17, out_pin_hash, ATM_MAX_HASH_LEN);
        sqlite3_finalize(stmt);
        return ATM_OK;
    }
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? ATM_ERR_NOT_FOUND : ATM_ERR_DB;
}

static AtmStatus load_account_by_identifier(sqlite3 *db, const char *identifier, AtmAccount *out_acc) {
    const char *sql =
        "SELECT " ACCOUNT_SELECT_COLS " "
        "FROM accounts WHERE card_number = ? OR account_number = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, identifier, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, identifier, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        if (out_acc) fill_account_from_stmt(stmt, out_acc);
        sqlite3_finalize(stmt);
        return ATM_OK;
    }
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? ATM_ERR_NOT_FOUND : ATM_ERR_DB;
}

AtmStatus atm_get_account(AtmContext *ctx, int account_id, AtmAccount *out_acc) {
    if (!ctx || !out_acc || account_id <= 0) return ATM_ERR_INVALID_INPUT;
    const char *sql =
        "SELECT " ACCOUNT_SELECT_COLS " FROM accounts WHERE id = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_int(stmt, 1, account_id);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        fill_account_from_stmt(stmt, out_acc);
        char today[ATM_MAX_DATE_LEN];
        atm_current_date_str(today);
        if (strcmp(out_acc->last_withdraw_date, today) != 0) {
            out_acc->daily_withdrawn_cents = 0;
        }
        sqlite3_finalize(stmt);
        return ATM_OK;
    }
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? ATM_ERR_NOT_FOUND : ATM_ERR_DB;
}

AtmStatus atm_insert_card(AtmContext *ctx, const char *card_number, AtmAccount *out_acc) {
    if (!ctx || !card_number || !out_acc) return ATM_ERR_INVALID_INPUT;
    if (!atm_is_valid_card_format(card_number)) return ATM_ERR_INVALID_INPUT;
    AtmStatus st = load_account_by_card(ctx->db, card_number, out_acc, NULL);
    if (st != ATM_OK) return st;
    if (out_acc->is_locked) return ATM_ERR_LOCKED;
    return ATM_OK;
}

AtmStatus atm_verify_pin(AtmContext *ctx, const char *card_number, const char *pin,
                         char out_token[ATM_MAX_TOKEN_LEN], AtmAccount *out_acc, int *out_attempts_left) {
    if (!ctx || !card_number || !pin || !out_token) return ATM_ERR_INVALID_INPUT;
    if (!atm_is_valid_card_format(card_number) || !atm_is_valid_pin_format(pin)) {
        return ATM_ERR_INVALID_INPUT;
    }

    AtmAccount acc;
    char stored_hash[ATM_MAX_HASH_LEN];
    AtmStatus st = load_account_by_card(ctx->db, card_number, &acc, stored_hash);
    if (st != ATM_OK) return st;

    if (acc.is_locked) {
        if (out_attempts_left) *out_attempts_left = 0;
        if (out_acc) *out_acc = acc;
        return ATM_ERR_LOCKED;
    }

    char input_hash[ATM_MAX_HASH_LEN];
    atm_hash_pin(card_number, pin, input_hash);

    if (strcmp(input_hash, stored_hash) != 0) {
        int new_attempts = acc.failed_attempts + 1;
        int lock_now = (new_attempts >= ATM_MAX_PIN_ATTEMPTS) ? 1 : 0;
        const char *upd = "UPDATE accounts SET failed_attempts = ?, is_locked = ? WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, new_attempts);
            sqlite3_bind_int(stmt, 2, lock_now);
            sqlite3_bind_int(stmt, 3, acc.id);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
        int left = ATM_MAX_PIN_ATTEMPTS - new_attempts;
        if (left < 0) left = 0;
        if (out_attempts_left) *out_attempts_left = left;
        return lock_now ? ATM_ERR_LOCKED : ATM_ERR_AUTH;
    }

    {
        const char *upd = "UPDATE accounts SET failed_attempts = 0 WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, acc.id);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
    }

    generate_session_token(out_token);
    time_t now = time(NULL);
    time_t exp = now + 1800;

    {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, "DELETE FROM sessions WHERE expires_at < ?;", -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, (int64_t)now);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
        const char *ins = "INSERT INTO sessions (session_token, account_id, created_at, expires_at) VALUES (?, ?, ?, ?);";
        if (sqlite3_prepare_v2(ctx->db, ins, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
        sqlite3_bind_text(stmt, 1, out_token, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 2, acc.id);
        sqlite3_bind_int64(stmt, 3, (int64_t)now);
        sqlite3_bind_int64(stmt, 4, (int64_t)exp);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) return ATM_ERR_DB;
    }

    if (out_attempts_left) *out_attempts_left = ATM_MAX_PIN_ATTEMPTS;
    if (out_acc) atm_get_account(ctx, acc.id, out_acc);
    return ATM_OK;
}

AtmStatus atm_sign_in_account(AtmContext *ctx, const char *identifier, const char *pin,
                              char out_token[ATM_MAX_TOKEN_LEN], AtmAccount *out_acc, int *out_attempts_left) {
    if (!ctx || !identifier || !pin || !out_token) return ATM_ERR_INVALID_INPUT;
    if (!atm_is_valid_pin_format(pin)) return ATM_ERR_INVALID_INPUT;

    AtmAccount found;
    AtmStatus st = load_account_by_identifier(ctx->db, identifier, &found);
    if (st != ATM_OK) return st;

    return atm_verify_pin(ctx, found.card_number, pin, out_token, out_acc, out_attempts_left);
}

AtmStatus atm_validate_session(AtmContext *ctx, const char *token, AtmAccount *out_acc) {
    if (!ctx || !token || strlen(token) < 16 || !out_acc) return ATM_ERR_AUTH;

    const char *sql = "SELECT account_id, expires_at FROM sessions WHERE session_token = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, token, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return ATM_ERR_AUTH;
    }
    int acc_id = sqlite3_column_int(stmt, 0);
    int64_t exp = sqlite3_column_int64(stmt, 1);
    sqlite3_finalize(stmt);

    if ((int64_t)time(NULL) > exp) {
        atm_eject_card(ctx, token);
        return ATM_ERR_AUTH;
    }

    AtmStatus st = atm_get_account(ctx, acc_id, out_acc);
    if (st != ATM_OK) return ATM_ERR_AUTH;
    if (out_acc->is_locked) return ATM_ERR_LOCKED;
    return ATM_OK;
}

AtmStatus atm_eject_card(AtmContext *ctx, const char *token) {
    if (!ctx || !token) return ATM_ERR_INVALID_INPUT;
    const char *sql = "DELETE FROM sessions WHERE session_token = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, token, -1, SQLITE_TRANSIENT);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return ATM_OK;
}

AtmStatus atm_list_demo_cards(AtmContext *ctx, AtmAccount *out_accounts, int max_count, int *out_count) {
    return atm_admin_list_accounts(ctx, out_accounts, max_count, out_count);
}

AtmStatus atm_log_balance_inquiry(AtmContext *ctx, int account_id, AtmTransaction *out_tx) {
    if (!ctx || account_id <= 0) return ATM_ERR_INVALID_INPUT;
    AtmAccount acc;
    AtmStatus st = atm_get_account(ctx, account_id, &acc);
    if (st != ATM_OK) return st;
    return insert_transaction_internal(
        ctx, account_id, "BALANCE_INQUIRY", 0, acc.balance_cents,
        "", "{}", "ATM Balance Inquiry", out_tx
    );
}

AtmStatus atm_withdraw(AtmContext *ctx, int account_id, int64_t amount_cents, int is_fast_cash,
                       AtmBills *out_dispensed, AtmTransaction *out_tx, AtmAccount *out_acc) {
    if (!ctx || account_id <= 0) return ATM_ERR_INVALID_INPUT;
    if (amount_cents <= 0 || (amount_cents % 1000LL) != 0) return ATM_ERR_DENOMINATION;

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != SQLITE_OK) return ATM_ERR_DB;

    AtmAccount acc;
    AtmStatus st = atm_get_account(ctx, account_id, &acc);
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }
    if (acc.is_locked) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_LOCKED;
    }
    if (acc.balance_cents < amount_cents) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_INSUFFICIENT_FUNDS;
    }

    char today[ATM_MAX_DATE_LEN];
    atm_current_date_str(today);
    int64_t used_today = (strcmp(acc.last_withdraw_date, today) == 0) ? acc.daily_withdrawn_cents : 0;
    if (used_today + amount_cents > acc.daily_limit_cents) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_DAILY_LIMIT;
    }

    AtmCassette cas;
    st = load_cassettes_internal(ctx->db, &cas);
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    AtmBills plan;
    st = atm_calc_dispense_plan(amount_cents, &cas.bills, &plan);
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    int64_t new_balance = acc.balance_cents - amount_cents;
    int64_t new_daily = used_today + amount_cents;
    {
        const char *upd =
            "UPDATE accounts SET balance_cents = ?, daily_withdrawn_cents = ?, last_withdraw_date = ? WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int64(stmt, 1, new_balance);
        sqlite3_bind_int64(stmt, 2, new_daily);
        sqlite3_bind_text(stmt, 3, today, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 4, account_id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);
    const int64_t denoms[4] = {10000, 5000, 2000, 1000};
    const int used[4] = {plan.count_100, plan.count_50, plan.count_20, plan.count_10};
    for (int i = 0; i < 4; ++i) {
        if (used[i] == 0) continue;
        const char *upd_c =
            "UPDATE cash_cassette SET bill_count = bill_count - ?, updated_at = ? WHERE denomination_cents = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd_c, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int(stmt, 1, used[i]);
        sqlite3_bind_text(stmt, 2, ts, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, denoms[i]);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    char denom_json[ATM_MAX_DENOM_JSON];
    atm_bills_to_json(&plan, denom_json);

    st = insert_transaction_internal(
        ctx, account_id, is_fast_cash ? "FAST_CASH" : "WITHDRAW",
        amount_cents, new_balance, "", denom_json,
        is_fast_cash ? "Fast Cash Withdrawal" : "ATM Cash Withdrawal",
        out_tx
    );
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    if (exec_sql(ctx->db, "COMMIT;") != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_DB;
    }

    if (out_dispensed) *out_dispensed = plan;
    if (out_acc) atm_get_account(ctx, account_id, out_acc);
    return ATM_OK;
}

AtmStatus atm_deposit(AtmContext *ctx, int account_id, const AtmBills *deposited_bills,
                      AtmTransaction *out_tx, AtmAccount *out_acc) {
    if (!ctx || account_id <= 0 || !deposited_bills) return ATM_ERR_INVALID_INPUT;
    if (deposited_bills->count_100 < 0 || deposited_bills->count_50 < 0 ||
        deposited_bills->count_20 < 0 || deposited_bills->count_10 < 0) {
        return ATM_ERR_INVALID_INPUT;
    }
    int64_t amount_cents = atm_bills_total_cents(deposited_bills);
    if (amount_cents <= 0) return ATM_ERR_INVALID_INPUT;

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != SQLITE_OK) return ATM_ERR_DB;

    AtmAccount acc;
    AtmStatus st = atm_get_account(ctx, account_id, &acc);
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    int64_t new_balance = acc.balance_cents + amount_cents;
    {
        const char *upd = "UPDATE accounts SET balance_cents = ? WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int64(stmt, 1, new_balance);
        sqlite3_bind_int(stmt, 2, account_id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);
    const int64_t denoms[4] = {10000, 5000, 2000, 1000};
    const int added[4] = {
        deposited_bills->count_100, deposited_bills->count_50,
        deposited_bills->count_20, deposited_bills->count_10
    };
    for (int i = 0; i < 4; ++i) {
        if (added[i] == 0) continue;
        const char *upd_c =
            "UPDATE cash_cassette SET bill_count = bill_count + ?, updated_at = ? WHERE denomination_cents = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd_c, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int(stmt, 1, added[i]);
        sqlite3_bind_text(stmt, 2, ts, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, denoms[i]);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    char denom_json[ATM_MAX_DENOM_JSON];
    atm_bills_to_json(deposited_bills, denom_json);

    st = insert_transaction_internal(
        ctx, account_id, "DEPOSIT", amount_cents, new_balance,
        "", denom_json, "ATM Cash Deposit", out_tx
    );
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    if (exec_sql(ctx->db, "COMMIT;") != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_DB;
    }

    if (out_acc) atm_get_account(ctx, account_id, out_acc);
    return ATM_OK;
}

AtmStatus atm_transfer(AtmContext *ctx, int account_id, const char *target_account_number,
                       int64_t amount_cents, const char *note,
                       AtmTransaction *out_tx, AtmAccount *out_acc) {
    if (!ctx || account_id <= 0 || !target_account_number || amount_cents <= 0) {
        return ATM_ERR_INVALID_INPUT;
    }

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != SQLITE_OK) return ATM_ERR_DB;

    AtmAccount src;
    AtmStatus st = atm_get_account(ctx, account_id, &src);
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }
    if (strcmp(src.account_number, target_account_number) == 0) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_INVALID_INPUT;
    }
    if (src.balance_cents < amount_cents) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_INSUFFICIENT_FUNDS;
    }

    AtmAccount dst;
    {
        const char *sql =
            "SELECT " ACCOUNT_SELECT_COLS " FROM accounts WHERE account_number = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_text(stmt, 1, target_account_number, -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(stmt);
        if (rc != SQLITE_ROW) {
            sqlite3_finalize(stmt);
            exec_sql(ctx->db, "ROLLBACK;");
            return (rc == SQLITE_DONE) ? ATM_ERR_NOT_FOUND : ATM_ERR_DB;
        }
        fill_account_from_stmt(stmt, &dst);
        sqlite3_finalize(stmt);
    }

    int64_t new_src_bal = src.balance_cents - amount_cents;
    int64_t new_dst_bal = dst.balance_cents + amount_cents;

    {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, "UPDATE accounts SET balance_cents = ? WHERE id = ?;", -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int64(stmt, 1, new_src_bal);
        sqlite3_bind_int(stmt, 2, src.id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }
    {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, "UPDATE accounts SET balance_cents = ? WHERE id = ?;", -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int64(stmt, 1, new_dst_bal);
        sqlite3_bind_int(stmt, 2, dst.id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    const char *final_note = (note && note[0]) ? note : "ATM Fund Transfer";
    st = insert_transaction_internal(
        ctx, src.id, "TRANSFER_OUT", amount_cents, new_src_bal,
        dst.account_number, "{}", final_note, out_tx
    );
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    st = insert_transaction_internal(
        ctx, dst.id, "TRANSFER_IN", amount_cents, new_dst_bal,
        src.account_number, "{}", final_note, NULL
    );
    if (st != ATM_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return st;
    }

    if (exec_sql(ctx->db, "COMMIT;") != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_DB;
    }

    if (out_acc) atm_get_account(ctx, account_id, out_acc);
    return ATM_OK;
}

AtmStatus atm_change_pin(AtmContext *ctx, int account_id, const char *old_pin, const char *new_pin,
                         AtmTransaction *out_tx) {
    if (!ctx || account_id <= 0 || !atm_is_valid_pin_format(old_pin) || !atm_is_valid_pin_format(new_pin)) {
        return ATM_ERR_INVALID_INPUT;
    }
    if (strcmp(old_pin, new_pin) == 0) return ATM_ERR_INVALID_INPUT;

    AtmAccount acc;
    AtmStatus st = atm_get_account(ctx, account_id, &acc);
    if (st != ATM_OK) return st;

    char stored_hash[ATM_MAX_HASH_LEN];
    st = load_account_by_card(ctx->db, acc.card_number, NULL, stored_hash);
    if (st != ATM_OK) return st;

    char old_hash[ATM_MAX_HASH_LEN];
    atm_hash_pin(acc.card_number, old_pin, old_hash);
    if (strcmp(old_hash, stored_hash) != 0) return ATM_ERR_AUTH;

    char new_hash[ATM_MAX_HASH_LEN];
    atm_hash_pin(acc.card_number, new_pin, new_hash);

    const char *upd = "UPDATE accounts SET pin_hash = ? WHERE id = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, new_hash, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, account_id);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return ATM_ERR_DB;

    return insert_transaction_internal(
        ctx, account_id, "PIN_CHANGE", 0, acc.balance_cents,
        "", "{}", "ATM PIN Updated", out_tx
    );
}

AtmStatus atm_get_transactions(AtmContext *ctx, int account_id, int limit,
                               AtmTransaction *out_list, int *out_count) {
    if (!ctx || account_id <= 0 || !out_list || !out_count || limit <= 0) return ATM_ERR_INVALID_INPUT;

    const char *sql =
        "SELECT id, account_id, tx_ref, tx_type, amount_cents, balance_after_cents, "
        "counterparty_account, denomination_json, note, created_at "
        "FROM transactions WHERE account_id = ? ORDER BY id DESC LIMIT ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_int(stmt, 1, account_id);
    sqlite3_bind_int(stmt, 2, limit);

    int idx = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && idx < limit) {
        AtmTransaction *tx = &out_list[idx++];
        memset(tx, 0, sizeof(*tx));
        tx->id = sqlite3_column_int(stmt, 0);
        tx->account_id = sqlite3_column_int(stmt, 1);
        copy_col_text(stmt, 2, tx->tx_ref, sizeof(tx->tx_ref));
        copy_col_text(stmt, 3, tx->tx_type, sizeof(tx->tx_type));
        tx->amount_cents = sqlite3_column_int64(stmt, 4);
        tx->balance_after_cents = sqlite3_column_int64(stmt, 5);
        copy_col_text(stmt, 6, tx->counterparty_account, sizeof(tx->counterparty_account));
        copy_col_text(stmt, 7, tx->denomination_json, sizeof(tx->denomination_json));
        copy_col_text(stmt, 8, tx->note, sizeof(tx->note));
        copy_col_text(stmt, 9, tx->created_at, sizeof(tx->created_at));
    }
    sqlite3_finalize(stmt);
    *out_count = idx;
    return ATM_OK;
}

AtmStatus atm_get_cassettes(AtmContext *ctx, AtmCassette *out_cassette) {
    if (!ctx || !out_cassette) return ATM_ERR_INVALID_INPUT;
    return load_cassettes_internal(ctx->db, out_cassette);
}

AtmStatus atm_admin_refill(AtmContext *ctx, const AtmBills *add_bills, AtmCassette *out_cassette) {
    if (!ctx || !add_bills) return ATM_ERR_INVALID_INPUT;
    if (add_bills->count_100 < 0 || add_bills->count_50 < 0 ||
        add_bills->count_20 < 0 || add_bills->count_10 < 0) {
        return ATM_ERR_INVALID_INPUT;
    }

    if (exec_sql(ctx->db, "BEGIN IMMEDIATE;") != SQLITE_OK) return ATM_ERR_DB;

    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);
    const int64_t denoms[4] = {10000, 5000, 2000, 1000};
    const int adds[4] = {add_bills->count_100, add_bills->count_50, add_bills->count_20, add_bills->count_10};
    for (int i = 0; i < 4; ++i) {
        const char *upd = "UPDATE cash_cassette SET bill_count = bill_count + ?, updated_at = ? WHERE denomination_cents = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) != SQLITE_OK) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
        sqlite3_bind_int(stmt, 1, adds[i]);
        sqlite3_bind_text(stmt, 2, ts, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, denoms[i]);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            exec_sql(ctx->db, "ROLLBACK;");
            return ATM_ERR_DB;
        }
    }

    if (exec_sql(ctx->db, "COMMIT;") != SQLITE_OK) {
        exec_sql(ctx->db, "ROLLBACK;");
        return ATM_ERR_DB;
    }

    if (out_cassette) return load_cassettes_internal(ctx->db, out_cassette);
    return ATM_OK;
}

AtmStatus atm_admin_unlock_card(AtmContext *ctx, const char *card_number, AtmAccount *out_acc) {
    if (!ctx || !card_number) return ATM_ERR_INVALID_INPUT;
    const char *upd = "UPDATE accounts SET failed_attempts = 0, is_locked = 0 WHERE card_number = ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, upd, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, card_number, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt);
    int changes = sqlite3_changes(ctx->db);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return ATM_ERR_DB;
    if (changes == 0) return ATM_ERR_NOT_FOUND;

    if (out_acc) return load_account_by_card(ctx->db, card_number, out_acc, NULL);
    return ATM_OK;
}

AtmStatus atm_admin_create_account_full(AtmContext *ctx, const char *card_number, const char *account_number,
                                        const char *holder_name, const char *account_type,
                                        const char *phone, const char *email,
                                        const char *vill, const char *dist, const char *state,
                                        const char *pin, int64_t initial_balance_cents, int64_t daily_limit_cents,
                                        AtmAccount *out_acc) {
    if (!ctx || !card_number || !account_number || !holder_name || !account_type || !pin) {
        return ATM_ERR_INVALID_INPUT;
    }
    if (!atm_is_valid_card_format(card_number) || !atm_is_valid_pin_format(pin)) {
        return ATM_ERR_INVALID_INPUT;
    }
    if (initial_balance_cents < 0 || daily_limit_cents <= 0 || strlen(holder_name) == 0 || strlen(account_number) < 4) {
        return ATM_ERR_INVALID_INPUT;
    }

    char pin_hash[ATM_MAX_HASH_LEN];
    atm_hash_pin(card_number, pin, pin_hash);

    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);

    const char *sql =
        "INSERT INTO accounts (card_number, account_number, holder_name, account_type, "
        "phone, email, vill, dist, state, pin_hash, "
        "balance_cents, daily_limit_cents, daily_withdrawn_cents, last_withdraw_date, failed_attempts, is_locked, created_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, '', 0, 0, ?);";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, card_number, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, account_number, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, holder_name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, account_type, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, phone ? phone : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, email ? email : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, vill ? vill : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, dist ? dist : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, state ? state : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, pin_hash, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 11, initial_balance_cents);
    sqlite3_bind_int64(stmt, 12, daily_limit_cents);
    sqlite3_bind_text(stmt, 13, ts, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc == SQLITE_CONSTRAINT) return ATM_ERR_DUPLICATE;
    if (rc != SQLITE_DONE) return ATM_ERR_DB;

    if (out_acc) {
        return load_account_by_card(ctx->db, card_number, out_acc, NULL);
    }
    return ATM_OK;
}

AtmStatus atm_admin_create_account(AtmContext *ctx, const char *card_number, const char *account_number,
                                   const char *holder_name, const char *account_type, const char *pin,
                                   int64_t initial_balance_cents, int64_t daily_limit_cents,
                                   AtmAccount *out_acc) {
    return atm_admin_create_account_full(
        ctx, card_number, account_number, holder_name, account_type,
        "", "", "", "", "", pin, initial_balance_cents, daily_limit_cents, out_acc
    );
}

AtmStatus atm_admin_update_account(AtmContext *ctx, int account_id,
                                   const char *holder_name, const char *account_type,
                                   const char *phone, const char *email,
                                   const char *vill, const char *dist, const char *state,
                                   int64_t balance_cents, int64_t daily_limit_cents,
                                   int is_locked, const char *new_pin_optional,
                                   AtmAccount *out_acc) {
    if (!ctx || account_id <= 0 || !holder_name || strlen(holder_name) == 0 || !account_type) {
        return ATM_ERR_INVALID_INPUT;
    }
    if (balance_cents < 0 || daily_limit_cents <= 0) return ATM_ERR_INVALID_INPUT;

    AtmAccount existing;
    AtmStatus st = atm_get_account(ctx, account_id, &existing);
    if (st != ATM_OK) return st;

    int update_pin = (new_pin_optional && new_pin_optional[0] != '\0');
    if (update_pin && !atm_is_valid_pin_format(new_pin_optional)) {
        return ATM_ERR_INVALID_INPUT;
    }

    if (update_pin) {
        char pin_hash[ATM_MAX_HASH_LEN];
        atm_hash_pin(existing.card_number, new_pin_optional, pin_hash);
        const char *sql =
            "UPDATE accounts SET holder_name = ?, account_type = ?, phone = ?, email = ?, "
            "vill = ?, dist = ?, state = ?, balance_cents = ?, daily_limit_cents = ?, "
            "is_locked = ?, failed_attempts = ?, pin_hash = ? WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
        sqlite3_bind_text(stmt, 1, holder_name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, account_type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, phone ? phone : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, email ? email : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, vill ? vill : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, dist ? dist : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, state ? state : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 8, balance_cents);
        sqlite3_bind_int64(stmt, 9, daily_limit_cents);
        sqlite3_bind_int(stmt, 10, is_locked ? 1 : 0);
        sqlite3_bind_int(stmt, 11, is_locked ? existing.failed_attempts : 0);
        sqlite3_bind_text(stmt, 12, pin_hash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 13, account_id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) return ATM_ERR_DB;
    } else {
        const char *sql =
            "UPDATE accounts SET holder_name = ?, account_type = ?, phone = ?, email = ?, "
            "vill = ?, dist = ?, state = ?, balance_cents = ?, daily_limit_cents = ?, "
            "is_locked = ?, failed_attempts = ? WHERE id = ?;";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
        sqlite3_bind_text(stmt, 1, holder_name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, account_type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, phone ? phone : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, email ? email : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, vill ? vill : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, dist ? dist : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, state ? state : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 8, balance_cents);
        sqlite3_bind_int64(stmt, 9, daily_limit_cents);
        sqlite3_bind_int(stmt, 10, is_locked ? 1 : 0);
        sqlite3_bind_int(stmt, 11, is_locked ? existing.failed_attempts : 0);
        sqlite3_bind_int(stmt, 12, account_id);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) return ATM_ERR_DB;
    }

    if (out_acc) return atm_get_account(ctx, account_id, out_acc);
    return ATM_OK;
}

AtmStatus atm_admin_list_accounts(AtmContext *ctx, AtmAccount *out_list, int max_count, int *out_count) {
    if (!ctx || !out_list || !out_count || max_count <= 0) return ATM_ERR_INVALID_INPUT;
    const char *sql =
        "SELECT " ACCOUNT_SELECT_COLS " FROM accounts ORDER BY id ASC LIMIT ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_int(stmt, 1, max_count);

    char today[ATM_MAX_DATE_LEN];
    atm_current_date_str(today);

    int idx = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && idx < max_count) {
        fill_account_from_stmt(stmt, &out_list[idx]);
        if (strcmp(out_list[idx].last_withdraw_date, today) != 0) {
            out_list[idx].daily_withdrawn_cents = 0;
        }
        idx++;
    }
    sqlite3_finalize(stmt);
    *out_count = idx;
    return ATM_OK;
}

AtmStatus atm_admin_list_transactions(AtmContext *ctx, int limit, AtmTransaction *out_list, int *out_count) {
    if (!ctx || !out_list || !out_count || limit <= 0) return ATM_ERR_INVALID_INPUT;
    const char *sql =
        "SELECT t.id, t.account_id, t.tx_ref, t.tx_type, t.amount_cents, t.balance_after_cents, "
        "t.counterparty_account, t.denomination_json, t.note, t.created_at, a.holder_name, a.card_number "
        "FROM transactions t JOIN accounts a ON a.id = t.account_id "
        "ORDER BY t.id DESC LIMIT ?;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_int(stmt, 1, limit);

    int idx = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && idx < limit) {
        AtmTransaction *tx = &out_list[idx++];
        memset(tx, 0, sizeof(*tx));
        tx->id = sqlite3_column_int(stmt, 0);
        tx->account_id = sqlite3_column_int(stmt, 1);
        copy_col_text(stmt, 2, tx->tx_ref, sizeof(tx->tx_ref));
        copy_col_text(stmt, 3, tx->tx_type, sizeof(tx->tx_type));
        tx->amount_cents = sqlite3_column_int64(stmt, 4);
        tx->balance_after_cents = sqlite3_column_int64(stmt, 5);
        copy_col_text(stmt, 6, tx->counterparty_account, sizeof(tx->counterparty_account));
        copy_col_text(stmt, 7, tx->denomination_json, sizeof(tx->denomination_json));
        copy_col_text(stmt, 8, tx->note, sizeof(tx->note));
        copy_col_text(stmt, 9, tx->created_at, sizeof(tx->created_at));
        copy_col_text(stmt, 10, tx->holder_name, sizeof(tx->holder_name));
        copy_col_text(stmt, 11, tx->card_number, sizeof(tx->card_number));
    }
    sqlite3_finalize(stmt);
    *out_count = idx;
    return ATM_OK;
}

AtmStatus atm_admin_get_profile(AtmContext *ctx, AtmAdminProfile *out_profile) {
    if (!ctx || !out_profile) return ATM_ERR_INVALID_INPUT;
    const char *sql =
        "SELECT admin_name, position, vill, dist, state, phone, email, updated_at "
        "FROM admin_profile WHERE id = 1;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return ATM_ERR_NOT_FOUND;
    }
    memset(out_profile, 0, sizeof(*out_profile));
    copy_col_text(stmt, 0, out_profile->admin_name, sizeof(out_profile->admin_name));
    copy_col_text(stmt, 1, out_profile->position, sizeof(out_profile->position));
    copy_col_text(stmt, 2, out_profile->vill, sizeof(out_profile->vill));
    copy_col_text(stmt, 3, out_profile->dist, sizeof(out_profile->dist));
    copy_col_text(stmt, 4, out_profile->state, sizeof(out_profile->state));
    copy_col_text(stmt, 5, out_profile->phone, sizeof(out_profile->phone));
    copy_col_text(stmt, 6, out_profile->email, sizeof(out_profile->email));
    copy_col_text(stmt, 7, out_profile->updated_at, sizeof(out_profile->updated_at));
    sqlite3_finalize(stmt);
    return ATM_OK;
}

AtmStatus atm_admin_update_profile(AtmContext *ctx, const AtmAdminProfile *profile, AtmAdminProfile *out_profile) {
    if (!ctx || !profile || strlen(profile->admin_name) == 0 || strlen(profile->position) == 0) {
        return ATM_ERR_INVALID_INPUT;
    }
    char ts[ATM_MAX_TIME_LEN];
    atm_current_timestamp_str(ts);

    const char *sql =
        "UPDATE admin_profile SET admin_name = ?, position = ?, vill = ?, dist = ?, "
        "state = ?, phone = ?, email = ?, updated_at = ? WHERE id = 1;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(ctx->db, sql, -1, &stmt, NULL) != SQLITE_OK) return ATM_ERR_DB;
    sqlite3_bind_text(stmt, 1, profile->admin_name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, profile->position, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, profile->vill, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, profile->dist, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, profile->state, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, profile->phone, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, profile->email, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, ts, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return ATM_ERR_DB;

    if (out_profile) return atm_admin_get_profile(ctx, out_profile);
    return ATM_OK;
}
