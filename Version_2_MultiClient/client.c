/*
 * Version 2 multi-client : client propre
 * Usage: ./client <server_ip> <port>
 * - utilise select() pour lire sur stdin et la socket
 * - envoie des lignes sans saut de ligne
 * - commande "/quit" ferme proprement la connexion
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <limits.h>
#include <unistd.h>

#define BUFFER_SIZE 1024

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
        return EXIT_FAILURE;
    }

    const char *server_ip = argv[1];
    int port = atoi(argv[2]);

    int sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    if (inet_pton(AF_INET, server_ip, &server_addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid IP address: %s\n", server_ip);
        close(sock_fd);
        return EXIT_FAILURE;
    }

    if (connect(sock_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("connect");
        close(sock_fd);
        return EXIT_FAILURE;
    }

    char buffer[BUFFER_SIZE];
    fd_set readfds;
    int prompt_shown = 0; /* indique si le prompt a déjà été affiché */
    int local_quit = 0; /* indique que l'utilisateur a demandé /quit localement */

    /* Message d'accueil et prompt initial */
    printf("Connecté au serveur %s:%d. Tapez votre message (ou /quit) :\n", server_ip, port);
    printf("%%> ");
    fflush(stdout);
    prompt_shown = 1;

    /* Petit test initial : vérifier si le serveur envoie immédiatement un message (ex : serveur plein) */
    struct timeval tv = {0, 500000}; /* 0.5 seconde */
    FD_ZERO(&readfds);
    FD_SET(sock_fd, &readfds);
    int sel = select(sock_fd + 1, &readfds, NULL, NULL, &tv);
    if (sel < 0) {
        perror("select");
        close(sock_fd);
        return EXIT_FAILURE;
    }
    if (sel > 0 && FD_ISSET(sock_fd, &readfds)) {
        ssize_t r = recv(sock_fd, buffer, BUFFER_SIZE - 1, 0);
        if (r > 0) {
            buffer[r] = '\0';
            printf("%%> %s\n", buffer);
            if (strstr(buffer, "anymore") != NULL) {
                /* Le serveur indique qu'il ne peut plus accepter de connexions.
                   On marque local_quit pour que la routine de nettoyage affiche
                   le prompt final de l'hôte, puis on saute au nettoyage. */
                local_quit = 1;
                close(sock_fd);
                goto cleanup;
            }
        }
    }

    /* boucle principale */
    while (1) {
            /* Affiche le prompt seulement s'il n'a pas déjà été affiché */
            if (!prompt_shown) {
                printf("%%> ");
                fflush(stdout);
                prompt_shown = 1;
            }
        FD_ZERO(&readfds);
        FD_SET(STDIN_FILENO, &readfds);
        FD_SET(sock_fd, &readfds);

        int maxfd = sock_fd > STDIN_FILENO ? sock_fd : STDIN_FILENO;
        sel = select(maxfd + 1, &readfds, NULL, NULL, NULL);
        if (sel < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        if (FD_ISSET(STDIN_FILENO, &readfds)) {
            if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) {
                /* EOF sur stdin -> demander la déconnexion (/quit) */
                strncpy(buffer, "/quit", BUFFER_SIZE - 1);
                buffer[BUFFER_SIZE - 1] = '\0';
            }
            /* suppression du saut de ligne */
            size_t len = strcspn(buffer, "\r\n");
            buffer[len] = '\0';

            if (send_all(sock_fd, buffer, len) < 0) {
                perror("send");
                break;
            }

            if (strcmp(buffer, "/quit") == 0) {
                /* Ne pas quitter immédiatement : attendre la confirmation/notification du serveur
                   (le serveur peut envoyer un message de terminaison avant de fermer). */
                local_quit = 1;
                /* Retirer le prompt localement ; on le réaffichera si nécessaire */
                prompt_shown = 0;
            } else {
                /* Après envoi normal, on supprimera le prompt et le réaffichera à l'itération suivante */
                prompt_shown = 0;
            }
        }

        if (FD_ISSET(sock_fd, &readfds)) {
            ssize_t r = recv(sock_fd, buffer, BUFFER_SIZE - 1, 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                perror("recv");
                break;
            }
            if (r == 0) {
                /* La socket a été fermée côté serveur. Si l'utilisateur a demandé /quit,
                   afficher un message de confirmation de terminaison; sinon indiquer la perte de connexion. */
                if (local_quit) {
                    printf("%%> Connection terminated\n");
                } else {
                    printf("%%> Serveur a fermé la connexion.\n");
                }
                break;
            }
            buffer[r] = '\0';
            /* Affiche seulement le message reçu (le serveur inclut son préfixe si nécessaire) */
            printf("%s\n", buffer);
            /* Si le serveur indique qu'il va terminer la connexion, on affiche la confirmation
               et on sort pour fermer proprement la socket côté client. */
            if (strstr(buffer, "terminated") != NULL || strstr(buffer, "terminated") != NULL) {
                /* Message d'état rencontré dans le texte du serveur */
                printf("%%> Connection terminated\n");
                break;
            }
            /* On réaffichera le prompt au début de l'itération suivante */
            prompt_shown = 0;
        }
    }

cleanup:
    close(sock_fd);
    /* Affiche un prompt final avec le nom d'hôte local pour retourner au shell/UX attendu */
    char host[256];
    if (gethostname(host, sizeof(host)) == 0) {
        printf("%s >\n", host);
    } else {
        printf("localhost >\n");
    }
    return EXIT_SUCCESS;
}
