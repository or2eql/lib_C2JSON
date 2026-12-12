#include <stdio.h>
#include <stdlib.h>
#include "http.h"
#include "state_machine.h"

int main(void) {
    printf("--- C.Y.C.L.O.N.I.C. Swarm Test-Main ---\n");

    // 1. Konfiguration für den ersten Schwarm-Knoten definieren[cite: 9]
    struct setup config_node1 = {
        .name_socket = "alpha-node",
        .ip_address = "127.0.0.1",
        .port = 8080,
        .addressfamily = AF_INET
    };

    HTTP_SERV *node1 = NULL;

    // 2. HTTP-Server-Instanz initialisieren[cite: 8, 9]
    init_http_server(config_node1, &node1);
    if (node1 == NULL) {
        fprintf(stderr, "[-] Kritisch: Konnte Schwarm-Knoten 1 nicht initialisieren!\n");
        return 1;
    }

    printf("[*] Starte Schwarm über den variadischen Sentinel-Starter auf Port 8080...\n");
    printf("[*] Drücke Ctrl+C oder schicke einen Request an http://127.0.0.1:8080/quit zum Beenden.\n\n");

    // 3. Schwarm starten (nutzt den Makro-Trick aus http.h mit automatischem NULL-Sentinel)[cite: 9]
    http_server_start_all(node1);

    // 4. Server-Ressourcen sauber freigeben
    destroy_http_server(&node1);

    printf("[+] Test-Main sauber beendet.\n");
    return 0;
}
