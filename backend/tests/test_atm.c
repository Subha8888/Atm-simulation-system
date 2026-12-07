#include "atm.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_dispense_algorithm(void) {
    AtmBills avail = {1, 1, 3, 0}; /* $100x1, $50x1, $20x3, $10x0 = $210 */
    AtmBills plan;

    /* $60 when $10 is 0 and $50 is 1: greedy fails ($50 + $10 impossible), DP must choose 3x$20! */
    AtmStatus st = atm_calc_dispense_plan(6000, &avail, &plan);
    assert(st == ATM_OK);
    assert(plan.count_100 == 0 && plan.count_50 == 0 && plan.count_20 == 3 && plan.count_10 == 0);

    /* $160: 1x$100 + 3x$20 */
    st = atm_calc_dispense_plan(16000, &avail, &plan);
    assert(st == ATM_OK);
    assert(plan.count_100 == 1 && plan.count_50 == 0 && plan.count_20 == 3 && plan.count_10 == 0);

    /* $15 not divisible by $10 */
    st = atm_calc_dispense_plan(1500, &avail, &plan);
    assert(st == ATM_ERR_DENOMINATION);

    /* $220 exceeds ATM cash */
    st = atm_calc_dispense_plan(22000, &avail, &plan);
    assert(st == ATM_ERR_ATM_CASH);

    printf("[PASS] test_dispense_algorithm\n");
}

static void test_sqlite_atm_workflow(void) {
    const char *test_db = "test_atm_temp.db";
    remove(test_db);

    AtmContext *ctx = NULL;
    assert(atm_init(test_db, &ctx) == ATM_OK);
    assert(ctx != NULL);

    /* 1. Verify seeded demo accounts */
    AtmAccount cards[10];
    int n = 0;
    assert(atm_list_demo_cards(ctx, cards, 10, &n) == ATM_OK);
    assert(n == 3);

    /* 2. Insert card & verify PIN */
    AtmAccount acc;
    assert(atm_insert_card(ctx, "4532019283741101", &acc) == ATM_OK);
    assert(strcmp(acc.holder_name, "Aarav Sharma") == 0);

    char token[ATM_MAX_TOKEN_LEN];
    int left = 0;
    assert(atm_verify_pin(ctx, "4532019283741101", "0000", token, &acc, &left) == ATM_ERR_AUTH);
    assert(left == 2);

    assert(atm_verify_pin(ctx, "4532019283741101", "1234", token, &acc, &left) == ATM_OK);
    assert(strlen(token) >= 32);
    assert(acc.balance_cents == 485000LL);

    /* 3. Validate session */
    AtmAccount sess_acc;
    assert(atm_validate_session(ctx, token, &sess_acc) == ATM_OK);
    assert(sess_acc.id == acc.id);

    /* 4. Withdraw $280 -> 2x$100 + 1x$50 + 1x$20 + 1x$10 */
    AtmBills disp;
    AtmTransaction tx;
    AtmAccount updated;
    assert(atm_withdraw(ctx, acc.id, 28000LL, 0, &disp, &tx, &updated) == ATM_OK);
    assert(disp.count_100 == 2 && disp.count_50 == 1 && disp.count_20 == 1 && disp.count_10 == 1);
    assert(updated.balance_cents == 457000LL);

    /* 5. Daily limit check (limit is $1,500; already withdrew $280; $1,300 more should fail) */
    assert(atm_withdraw(ctx, acc.id, 130000LL, 0, &disp, &tx, &updated) == ATM_ERR_DAILY_LIMIT);

    /* 6. Deposit $170 (1x$100 + 1x$50 + 1x$20) */
    AtmBills dep = {1, 1, 1, 0};
    assert(atm_deposit(ctx, acc.id, &dep, &tx, &updated) == ATM_OK);
    assert(updated.balance_cents == 474000LL);

    /* 7. Transfer $240 to Maya Lin (1001002002) */
    assert(atm_transfer(ctx, acc.id, "1001002002", 24000LL, "Rent share", &tx, &updated) == ATM_OK);
    assert(updated.balance_cents == 450000LL);

    AtmAccount maya;
    assert(atm_insert_card(ctx, "5412751234562202", &maya) == ATM_OK);
    assert(maya.balance_cents == 148000LL); /* 1240 + 240 */

    /* 8. Change PIN and verify new PIN */
    assert(atm_change_pin(ctx, acc.id, "1234", "5678", &tx) == ATM_OK);
    assert(atm_verify_pin(ctx, "4532019283741101", "1234", token, &acc, &left) == ATM_ERR_AUTH);
    assert(atm_verify_pin(ctx, "4532019283741101", "5678", token, &acc, &left) == ATM_OK);

    /* 9. 3-strike lock + admin unlock */
    assert(atm_verify_pin(ctx, "4916880011223303", "1111", token, &acc, &left) == ATM_ERR_AUTH);
    assert(atm_verify_pin(ctx, "4916880011223303", "1111", token, &acc, &left) == ATM_ERR_AUTH);
    assert(atm_verify_pin(ctx, "4916880011223303", "1111", token, &acc, &left) == ATM_ERR_LOCKED);
    assert(atm_insert_card(ctx, "4916880011223303", &acc) == ATM_ERR_LOCKED);

    assert(atm_admin_unlock_card(ctx, "4916880011223303", &acc) == ATM_OK);
    assert(acc.is_locked == 0 && acc.failed_attempts == 0);
    assert(atm_verify_pin(ctx, "4916880011223303", "2580", token, &acc, &left) == ATM_OK);

    /* 10. Mini statement */
    AtmTransaction hist[10];
    int hcount = 0;
    assert(atm_get_transactions(ctx, acc.id, 10, hist, &hcount) == ATM_OK);
    assert(hcount >= 1);

    /* 11. Eject card invalidates session */
    assert(atm_eject_card(ctx, token) == ATM_OK);
    assert(atm_validate_session(ctx, token, &sess_acc) == ATM_ERR_AUTH);

    /* 12. Account Holder sign-in by Account Number + PIN */
    assert(atm_sign_in_account(ctx, "1001002002", "4321", token, &acc, &left) == ATM_OK);
    assert(strcmp(acc.holder_name, "Maya Lin") == 0);
    assert(strcmp(acc.vill, "Kalyani") == 0);
    assert(atm_eject_card(ctx, token) == ATM_OK);

    /* 13. Admin Profile read & update (Position, Vill, Dist, State) */
    AtmAdminProfile prof, updated_prof;
    assert(atm_admin_get_profile(ctx, &prof) == ATM_OK);
    assert(strlen(prof.admin_name) > 0);
    snprintf(prof.position, sizeof(prof.position), "Senior Branch Manager");
    snprintf(prof.vill, sizeof(prof.vill), "Durgapur");
    snprintf(prof.dist, sizeof(prof.dist), "Paschim Bardhaman");
    snprintf(prof.state, sizeof(prof.state), "West Bengal");
    assert(atm_admin_update_profile(ctx, &prof, &updated_prof) == ATM_OK);
    assert(strcmp(updated_prof.position, "Senior Branch Manager") == 0);
    assert(strcmp(updated_prof.vill, "Durgapur") == 0);
    assert(strcmp(updated_prof.dist, "Paschim Bardhaman") == 0);

    /* 14. Admin creates new account with full KYC and edits all details */
    AtmAccount created_full, edited_full;
    assert(atm_admin_create_account_full(
        ctx, "4111222233334444", "1001004004", "Elena Ray", "Savings",
        "+91 90000 11111", "elena@mail.com", "Bolpur", "Birbhum", "West Bengal",
        "7788", 300000LL, 200000LL, &created_full) == ATM_OK);
    assert(strcmp(created_full.vill, "Bolpur") == 0);

    assert(atm_admin_update_account(
        ctx, created_full.id, "Elena Ray-Sen", "Checking",
        "+91 90000 22222", "elena.sen@mail.com", "Suri", "Birbhum", "West Bengal",
        350000LL, 250000LL, 0, "8899", &edited_full) == ATM_OK);
    assert(strcmp(edited_full.holder_name, "Elena Ray-Sen") == 0);
    assert(strcmp(edited_full.vill, "Suri") == 0);
    assert(edited_full.balance_cents == 350000LL);
    assert(atm_sign_in_account(ctx, "1001004004", "8899", token, &acc, &left) == ATM_OK);

    atm_close(ctx);
    remove(test_db);
    printf("[PASS] test_sqlite_atm_workflow\n");
}

int main(void) {
    test_dispense_algorithm();
    test_sqlite_atm_workflow();
    printf("All ATM Simulation System tests passed!\n");
    return 0;
}
