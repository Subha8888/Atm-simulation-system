#include "atm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int atm_run_http_server(AtmContext *ctx, int port, const char *frontend_dir);

int main(int argc, char **argv) {
    int port = 8090;
    const char *db_path = "atm.db";
    const char *frontend_dir = "frontend";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            db_path = argv[++i];
        } else if (strcmp(argv[i], "--frontend") == 0 && i + 1 < argc) {
            frontend_dir = argv[++i];
        }
    }

    if (port <= 0 || port > 65535) port = 8090;

    AtmContext *ctx = NULL;
    AtmStatus st = atm_init(db_path, &ctx);
    if (st != ATM_OK || !ctx) {
        fprintf(stderr, "Failed to initialize ATM database (%s): %s\n",
                db_path, atm_status_message(st));
        return 1;
    }

    int rc = atm_run_http_server(ctx, port, frontend_dir);
    atm_close(ctx);
    return rc;
}
