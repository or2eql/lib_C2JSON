#include <stdio.h>

// Signatur entspricht GENFUNC
int *read_sensor(void *gen) {
    (void)gen;
    printf("\n   >>> [PLUGIN] BOOM! read_sensor() aus der dynamischen .so geladen! <<<\n");
    printf("   >>> [PLUGIN] Hardware meldet: 42.5 Grad.\n\n");
    static int temp = 425;
    return &temp;
}
