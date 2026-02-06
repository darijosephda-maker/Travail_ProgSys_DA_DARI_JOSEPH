#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <errno.h>
#include <sys/select.h>

#define BUFFER_SIZE 1024

/* Envoi fiable pour le client */
static ssize_t send_all(int fd, const void *buf, size_t len) {
    size_t total = 0;
    const char *p = buf;
    while (total < len) {
        ssize_t sent = send(fd, p + total, len - total, 0);
        if (sent < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (sent == 0) break;
        total += (size_t)sent;
    }
    return (ssize_t)total;
}

int main(int argc, char *argv[]) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <server_ip> <port>\n", argv[0]);
        exit(1);
    }

    const char *server_ip = argv[1];
    int port = atoi(argv[2]);

    int sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) { perror("socket"); exit(1); }
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    if (inet_pton(AF_INET, server_ip, &server_addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid server IP: %s\n", server_ip);
        close(sock_fd); exit(1);
    }

    if (connect(sock_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("Connection failed"); 
        exit(1);
    }

    char buffer[BUFFER_SIZE];
    fd_set readfds;
    int prompt_shown = 0;

    // --- TEST INITIAL DU SERVEUR (Inchangé) ---
    struct timeval tv = {0, 500000}; 
    FD_ZERO(&readfds);
    FD_SET(sock_fd, &readfds);
    if (select(sock_fd + 1, &readfds, NULL, NULL, &tv) > 0) {
        int r = recv(sock_fd, buffer, BUFFER_SIZE, 0);
        if (r > 0) {
            printf("%%> %s", buffer);
            if (strstr(buffer, "anymore") != NULL) {
                close(sock_fd);
                return 0;
            }
        }
    }

    printf("--- Client Chat V4 Connecté ---\n");
    printf("Commandes disponibles :\n");
    printf("  /nick <pseudo>          -> s'identifier ou changer de pseudo (obligatoire pour s'identifier)\n");
    printf("  /create <salon>         -> créer et rejoindre un salon (erreur si le salon existe déjà)\n");
    printf("  /join <salon>           -> rejoindre un salon existant\n");
    printf("  /leave                  -> quitter le salon courant\n");
    printf("  /rooms                  -> lister les salons actifs\n");
    printf("  /who                    -> lister les utilisateurs (dans le salon courant ou global)\n");
    printf("  /msg <nom1,nom2> <msg>  -> envoyer un message privé à un ou plusieurs utilisateurs (séparés par des virgules)\n");
    printf("  <texte simple>          -> envoyer un message : multicast si vous êtes dans un salon, sinon broadcast\n");
    printf("  /quit                   -> se déconnecter proprement\n");

    while (1) {
        // Affiche le prompt pour l'utilisateur seulement s'il n'a pas déjà été affiché
        if (!prompt_shown) {
            printf("%%> ");
            fflush(stdout);
            prompt_shown = 1;
        }

        FD_ZERO(&readfds);
        FD_SET(0, &readfds);       // Entrée clavier
        FD_SET(sock_fd, &readfds); // Socket réseau

        if (select(sock_fd + 1, &readfds, NULL, NULL, NULL) < 0) {
            perror("Select error");
            break;
        }

        // --- RÉCEPTION : Données venant du serveur (Broadcast, Salon, Privé) ---
        if (FD_ISSET(sock_fd, &readfds)) {
            memset(buffer, 0, BUFFER_SIZE);
            int r = recv(sock_fd, buffer, BUFFER_SIZE, 0);
            if (r <= 0) {
                printf("\nServeur déconnecté.\n");
                break;
            }

            // Pour éviter que le message reçu ne se mélange au prompt actuel
            // on écrase la ligne courante puis on affiche le message
            printf("\r%s", buffer);
            /* après affichage d'un message entrant, on considère que le prompt doit
               être réaffiché à la prochaine itération (pour éviter double %> ) */
            prompt_shown = 0;
            
            // Si le message contient "terminated", on quitte
            if (strstr(buffer, "terminated") != NULL) {
                printf("Connection terminated\n");
                break;
            }
        }

        // --- ENVOI : L'utilisateur tape quelque chose ---
        if (FD_ISSET(0, &readfds)) {
            memset(buffer, 0, BUFFER_SIZE);
            if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) break;
            /* enlever \r\n */
            buffer[strcspn(buffer, "\r\n")] = '\0';
            size_t len = strlen(buffer);
            if (len > 0) {
                if (send_all(sock_fd, buffer, len) < 0) { perror("send"); break; }
                /* après envoi, supprimer le prompt localement (sera réaffiché à la prochaine itération)
                   pour éviter que le prompt apparaisse deux fois lorsque le serveur renvoie vite */
                prompt_shown = 0;
            }
        }

       
    }

    close(sock_fd);
    return 0;
}