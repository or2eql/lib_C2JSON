#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include "state_machine.h"

typedef struct {
    int sensor_ready;
    int step_counter;
} AppContext;

int test_worker_step(void *state_machine_inst) {
    StateMachine *sm = (StateMachine *)state_machine_inst;
    AppContext *ctx = (AppContext *)sm->container;

    ctx->step_counter++;
    printf("[Worker] Starte Ausführung (Lauf #%d)...\n", ctx->step_counter);

    if (!ctx->sensor_ready) {
        printf("  -> [Step 1] Initialisiere Sensor-Parameter...\n");
    }

    printf("  -> [Step 2] Versuche Messung zu lesen...\n");
    if (!ctx->sensor_ready) {
        printf("  [!] FEHLER: Hardware-Timeout! Sensor nicht bereit.\n");
        printf("  [!] Zünde longjmp zum Vorgänger...\n");
        
        ctx->sensor_ready = 1; // Für den 2. Versuch reparieren

        // Sicherheitscheck vor longjmp
        if (sm->active_checkpoint == NULL) {
            fprintf(stderr, "FATAL: Kein aktiver Checkpoint vorhanden!\n");
            exit(1);
        }

        // Direkter, sauberer Sprung
        longjmp(*sm->active_checkpoint, 404);
    }

    printf("  -> [Step 3] Messwert erfolgreich erfasst und verarbeitet.\n");
    return 1; // 1 = STATE_DONE
}

int main(void) {
    printf("==========================================\n");
    printf("=== STATE MACHINE & LONGJMP TEST (x86) ===\n");
    printf("==========================================\n\n");

    AppContext app_ctx = {
        .sensor_ready = 0,
        .step_counter = 0
    };

    StateMachine *sm = NULL;
    init_state_machine(&sm, &app_ctx, 1, sizeof(AppContext), NULL);

    static ABSTRACT_STATE_INTERFACE test_vtable = { .execute_state = test_worker_step };
    sm->clist->vtable = &test_vtable;

    execute_state(&sm);

    printf("\n==========================================\n");
    printf("Test erfolgreich! Alle Schritte beendet.\n");
    printf("Gesamte Durchläufe: %d (inklusive Rollback)\n", app_ctx.step_counter);
    printf("==========================================\n");

    destroy_state_machine(&sm);
    return 0;
}
