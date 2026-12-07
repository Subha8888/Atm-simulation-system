#ifndef ATM_H
#define ATM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ATM_MAX_CARD_LEN      24
#define ATM_MAX_ACC_LEN       24
#define ATM_MAX_NAME_LEN      64
#define ATM_MAX_TYPE_LEN      24
#define ATM_MAX_PHONE_LEN     24
#define ATM_MAX_EMAIL_LEN     64
#define ATM_MAX_LOC_LEN       48
#define ATM_MAX_POS_LEN       64
#define ATM_MAX_HASH_LEN      65
#define ATM_MAX_DATE_LEN      16
#define ATM_MAX_TIME_LEN      32
#define ATM_MAX_TOKEN_LEN     65
#define ATM_MAX_REF_LEN       32
#define ATM_MAX_NOTE_LEN      128
#define ATM_MAX_DENOM_JSON    96
#define ATM_MAX_TX_TYPE_LEN   24
#define ATM_MAX_PIN_ATTEMPTS  3
#define ATM_ADMIN_PIN         "999999"

typedef enum {
    ATM_OK = 0,
    ATM_ERR_DB = -1,
    ATM_ERR_NOT_FOUND = -2,
    ATM_ERR_INVALID_INPUT = -3,
    ATM_ERR_AUTH = -4,
    ATM_ERR_LOCKED = -5,
    ATM_ERR_INSUFFICIENT_FUNDS = -6,
    ATM_ERR_DAILY_LIMIT = -7,
    ATM_ERR_ATM_CASH = -8,
    ATM_ERR_DENOMINATION = -9,
    ATM_ERR_DUPLICATE = -10
} AtmStatus;

typedef struct {
    int id;
    char card_number[ATM_MAX_CARD_LEN];
    char account_number[ATM_MAX_ACC_LEN];
    char holder_name[ATM_MAX_NAME_LEN];
    char account_type[ATM_MAX_TYPE_LEN];
    char phone[ATM_MAX_PHONE_LEN];
    char email[ATM_MAX_EMAIL_LEN];
    char vill[ATM_MAX_LOC_LEN];
    char dist[ATM_MAX_LOC_LEN];
    char state[ATM_MAX_LOC_LEN];
    int64_t balance_cents;
    int64_t daily_limit_cents;
    int64_t daily_withdrawn_cents;
    char last_withdraw_date[ATM_MAX_DATE_LEN];
    int failed_attempts;
    int is_locked;
    char created_at[ATM_MAX_TIME_LEN];
} AtmAccount;

typedef struct {
    char admin_name[ATM_MAX_NAME_LEN];
    char position[ATM_MAX_POS_LEN];
    char vill[ATM_MAX_LOC_LEN];
    char dist[ATM_MAX_LOC_LEN];
    char state[ATM_MAX_LOC_LEN];
    char phone[ATM_MAX_PHONE_LEN];
    char email[ATM_MAX_EMAIL_LEN];
    char updated_at[ATM_MAX_TIME_LEN];
} AtmAdminProfile;

typedef struct {
    int id;
    int account_id;
    char tx_ref[ATM_MAX_REF_LEN];
    char tx_type[ATM_MAX_TX_TYPE_LEN];
    int64_t amount_cents;
    int64_t balance_after_cents;
    char counterparty_account[ATM_MAX_ACC_LEN];
    char denomination_json[ATM_MAX_DENOM_JSON];
    char note[ATM_MAX_NOTE_LEN];
    char created_at[ATM_MAX_TIME_LEN];
    char holder_name[ATM_MAX_NAME_LEN];
    char card_number[ATM_MAX_CARD_LEN];
} AtmTransaction;

typedef struct {
    int count_100;
    int count_50;
    int count_20;
    int count_10;
} AtmBills;

typedef struct {
    AtmBills bills;
    int64_t total_cents;
    char updated_at[ATM_MAX_TIME_LEN];
} AtmCassette;

typedef struct AtmContext AtmContext;

/* Lifecycle */
AtmStatus atm_init(const char *db_path, AtmContext **out_ctx);
void atm_close(AtmContext *ctx);

/* Core utilities & algorithms */
void atm_hash_pin(const char *card_number, const char *pin, char out_hex[ATM_MAX_HASH_LEN]);
void atm_current_date_str(char out_date[ATM_MAX_DATE_LEN]);
void atm_current_timestamp_str(char out_ts[ATM_MAX_TIME_LEN]);
void atm_mask_card(const char *card_number, char *out_masked, size_t out_cap);
int atm_is_valid_pin_format(const char *pin);
int atm_is_valid_card_format(const char *card_number);
AtmStatus atm_calc_dispense_plan(int64_t amount_cents, const AtmBills *available, AtmBills *out_plan);
void atm_bills_to_json(const AtmBills *bills, char out_json[ATM_MAX_DENOM_JSON]);
int64_t atm_bills_total_cents(const AtmBills *bills);

/* Card & Account Holder Sign-In / Session */
AtmStatus atm_insert_card(AtmContext *ctx, const char *card_number, AtmAccount *out_acc);
AtmStatus atm_verify_pin(AtmContext *ctx, const char *card_number, const char *pin,
                         char out_token[ATM_MAX_TOKEN_LEN], AtmAccount *out_acc, int *out_attempts_left);
AtmStatus atm_sign_in_account(AtmContext *ctx, const char *identifier, const char *pin,
                              char out_token[ATM_MAX_TOKEN_LEN], AtmAccount *out_acc, int *out_attempts_left);
AtmStatus atm_validate_session(AtmContext *ctx, const char *token, AtmAccount *out_acc);
AtmStatus atm_eject_card(AtmContext *ctx, const char *token);
AtmStatus atm_list_demo_cards(AtmContext *ctx, AtmAccount *out_accounts, int max_count, int *out_count);

/* Authenticated Customer Operations */
AtmStatus atm_get_account(AtmContext *ctx, int account_id, AtmAccount *out_acc);
AtmStatus atm_log_balance_inquiry(AtmContext *ctx, int account_id, AtmTransaction *out_tx);
AtmStatus atm_withdraw(AtmContext *ctx, int account_id, int64_t amount_cents, int is_fast_cash,
                       AtmBills *out_dispensed, AtmTransaction *out_tx, AtmAccount *out_acc);
AtmStatus atm_deposit(AtmContext *ctx, int account_id, const AtmBills *deposited_bills,
                      AtmTransaction *out_tx, AtmAccount *out_acc);
AtmStatus atm_transfer(AtmContext *ctx, int account_id, const char *target_account_number,
                       int64_t amount_cents, const char *note,
                       AtmTransaction *out_tx, AtmAccount *out_acc);
AtmStatus atm_change_pin(AtmContext *ctx, int account_id, const char *old_pin, const char *new_pin,
                         AtmTransaction *out_tx);
AtmStatus atm_get_transactions(AtmContext *ctx, int account_id, int limit,
                               AtmTransaction *out_list, int *out_count);

/* Cassette & Admin Portal Operations */
AtmStatus atm_get_cassettes(AtmContext *ctx, AtmCassette *out_cassette);
AtmStatus atm_admin_refill(AtmContext *ctx, const AtmBills *add_bills, AtmCassette *out_cassette);
AtmStatus atm_admin_unlock_card(AtmContext *ctx, const char *card_number, AtmAccount *out_acc);
AtmStatus atm_admin_create_account(AtmContext *ctx, const char *card_number, const char *account_number,
                                   const char *holder_name, const char *account_type, const char *pin,
                                   int64_t initial_balance_cents, int64_t daily_limit_cents,
                                   AtmAccount *out_acc);
AtmStatus atm_admin_create_account_full(AtmContext *ctx, const char *card_number, const char *account_number,
                                        const char *holder_name, const char *account_type,
                                        const char *phone, const char *email,
                                        const char *vill, const char *dist, const char *state,
                                        const char *pin, int64_t initial_balance_cents, int64_t daily_limit_cents,
                                        AtmAccount *out_acc);
AtmStatus atm_admin_update_account(AtmContext *ctx, int account_id,
                                   const char *holder_name, const char *account_type,
                                   const char *phone, const char *email,
                                   const char *vill, const char *dist, const char *state,
                                   int64_t balance_cents, int64_t daily_limit_cents,
                                   int is_locked, const char *new_pin_optional,
                                   AtmAccount *out_acc);
AtmStatus atm_admin_list_accounts(AtmContext *ctx, AtmAccount *out_list, int max_count, int *out_count);
AtmStatus atm_admin_list_transactions(AtmContext *ctx, int limit, AtmTransaction *out_list, int *out_count);
AtmStatus atm_admin_get_profile(AtmContext *ctx, AtmAdminProfile *out_profile);
AtmStatus atm_admin_update_profile(AtmContext *ctx, const AtmAdminProfile *profile, AtmAdminProfile *out_profile);

/* Error message helper */
const char *atm_status_message(AtmStatus status);

#ifdef __cplusplus
}
#endif

#endif /* ATM_H */
