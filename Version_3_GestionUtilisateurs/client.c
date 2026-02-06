/*
 * Version 3 - Client pour gestion utilisateurs
 * Usage: ./client <server_ip> <port>
 * Fonctionnalités:
 *  - oblige l'utilisateur à s'identifier avec la commande /nick <pseudo> après connexion
 *  - supporte les commandes /who, /whois, /quit (relayées au serveur)
 *  - affiche les messages du serveur et gère proprement la terminaison
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/select.h>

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

static void print_commands(void) {
    printf("Commandes disponibles :\n");
    printf("  /nick <pseudo>    -> s'identifier ou changer de pseudo (obligatoire après connexion)\n");
    printf("  /who              -> lister les utilisateurs connectés\n");
    printf("  /whois <pseudo>   -> obtenir IP/port d'un utilisateur\n");
    printf("  /quit             -> se déconnecter proprement\n");
    printf("  <message>         -> envoyer un message (sera echo par le serveur)\n");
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
    int identified = 0; /* vrai une fois que le client a fait /nick */

    /* Indication à l'utilisateur: il doit s'identifier */
    printf("Connecté au serveur %s:%d\n", server_ip, port);
    printf("Veuillez vous identifier avec : /nick <pseudo>\n");
    print_commands();

    /* boucle d'identification: on attend que l'utilisateur envoie /nick et
       que le serveur confirme le changement de pseudo */
    while (!identified) {
        printf("%%> "); fflush(stdout);

        FD_ZERO(&readfds);
        FD_SET(STDIN_FILENO, &readfds);
        FD_SET(sock_fd, &readfds);

        int maxfd = sock_fd > STDIN_FILENO ? sock_fd : STDIN_FILENO;
        if (select(maxfd + 1, &readfds, NULL, NULL, NULL) < 0) {
            if (errno == EINTR) continue;
            perror("select");
            close(sock_fd);
            return EXIT_FAILURE;
        }

        if (FD_ISSET(STDIN_FILENO, &readfds)) {
            if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) {
                /* EOF sur stdin: quitter */
                close(sock_fd);
                return EXIT_SUCCESS;
            }
            /* enlever \r\n */
            buffer[strcspn(buffer, "\r\n")] = '\0';

            if (strncmp(buffer, "/nick ", 6) == 0) {
                size_t len = strlen(buffer);
                if (len > 6) {
                    if (send_all(sock_fd, buffer, len) < 0) {
                        perror("send");
                        close(sock_fd);
                        return EXIT_FAILURE;
                    }
                } else {
                    printf("Usage: /nick <pseudo>\n");
                }
            } else {
                printf("Vous devez d'abord vous identifier avec /nick <pseudo>\n");
            }
        }

        if (FD_ISSET(sock_fd, &readfds)) {
            ssize_t r = recv(sock_fd, buffer, BUFFER_SIZE - 1, 0);
            if (r <= 0) {
                printf("Serveur a fermé la connexion pendant l'identification.\n");
                close(sock_fd);
                return EXIT_FAILURE;
            }
            buffer[r] = '\0';
            printf("%s\n", buffer);
            /* le serveur répond "Your name is now XXX" sur succès */
            if (strstr(buffer, "Your name is now") != NULL) {
                identified = 1;
                /* afficher la liste des commandes une fois identifié */
                print_commands();
            }
        }
    }

    /* Boucle principale après identification */
    int local_quit = 0;
    while (1) {
        printf("%%> "); fflush(stdout);

        FD_ZERO(&readfds);
        FD_SET(STDIN_FILENO, &readfds);
        FD_SET(sock_fd, &readfds);

        int maxfd = sock_fd > STDIN_FILENO ? sock_fd : STDIN_FILENO;
        if (select(maxfd + 1, &readfds, NULL, NULL, NULL) < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        if (FD_ISSET(STDIN_FILENO, &readfds)) {
            if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) {
                /* EOF -> demander déconnexion */
                strncpy(buffer, "/quit", BUFFER_SIZE - 1);
                buffer[BUFFER_SIZE - 1] = '\0';
            }
            buffer[strcspn(buffer, "\r\n")] = '\0';

            size_t len = strlen(buffer);
            if (send_all(sock_fd, buffer, len) < 0) {
                perror("send");
                break;
            }

            if (strcmp(buffer, "/quit") == 0) {
                /* marquer qu'on a demandé la déconnexion ; attendre la confirmation serveur */
                local_quit = 1;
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
                if (local_quit) printf("Connection terminated\n");
                else printf("Serveur a fermé la connexion.\n");
                break;
            }
            buffer[r] = '\0';
            printf("%s\n", buffer);
            if (strstr(buffer, "terminated") != NULL) {
                printf("Connection terminated\n");
                break;
            }
        }
    }

    close(sock_fd);
    return EXIT_SUCCESS;
}
