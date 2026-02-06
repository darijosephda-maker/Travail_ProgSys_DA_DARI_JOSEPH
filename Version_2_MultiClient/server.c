/*
 * Multi-client server (Version 2)
 * Corrections: robust checks, proper recv/send handling, signal handling and safer formatting.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/socket.h>

#define BUFFER_SIZE 1024
#define MAX_CLIENTS 2

static int server_fd = -1;

static void handle_sigint(int sig) {
    (void)sig;
    if (server_fd != -1) close(server_fd);
    printf("\nServeur V2 arrêté (SIGINT)\n");
    exit(0);
}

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
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <port>\n", argv[0]);
        return EXIT_FAILURE;
    }

    signal(SIGINT, handle_sigint);

    int port = atoi(argv[1]);
    int new_socket, client_sockets[MAX_CLIENTS];
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size = sizeof(client_addr);
    char buffer[BUFFER_SIZE];
    fd_set readfds;

    for (int i = 0; i < MAX_CLIENTS; i++) client_sockets[i] = 0;

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    int opt = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(server_fd);
        return EXIT_FAILURE;
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind");
        close(server_fd);
        return EXIT_FAILURE;
    }

    if (listen(server_fd, 5) < 0) {
        perror("listen");
        close(server_fd);
        return EXIT_FAILURE;
    }

    printf("Serveur V2 prêt. En attente sur le port %d...\n", port);

    while (1) {
        FD_ZERO(&readfds);
        FD_SET(server_fd, &readfds);
        int max_sd = server_fd;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            int sd = client_sockets[i];
            if (sd > 0) {
                FD_SET(sd, &readfds);
                if (sd > max_sd) max_sd = sd;
            }
        }

        int sel = select(max_sd + 1, &readfds, NULL, NULL, NULL);
        if (sel < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        /* New connection */
        if (FD_ISSET(server_fd, &readfds)) {
            new_socket = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);
            if (new_socket < 0) {
                if (errno == EINTR) continue;
                perror("accept");
            } else {
                int added = 0;
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (client_sockets[i] == 0) {
                        client_sockets[i] = new_socket;
                        printf("[LOG] Nouveau client connecté (fd: %d)\n", new_socket);
                        added = 1;
                        break;
                    }
                }
                if (!added) {
                    const char *err = "Server cannot accept incoming connections anymore. Try again later.\n";
                    send_all(new_socket, err, strlen(err));
                    printf("[ALERTE] Connexion refusée (fd potentiel: %d) : Serveur plein.\n", new_socket);
                    close(new_socket);
                }
            }
        }

        /* I/O on clients */
        for (int i = 0; i < MAX_CLIENTS; i++) {
            int sd = client_sockets[i];
            if (sd > 0 && FD_ISSET(sd, &readfds)) {
                memset(buffer, 0, BUFFER_SIZE);
                ssize_t bytes = recv(sd, buffer, BUFFER_SIZE - 1, 0);

                if (bytes < 0) {
                    if (errno == EINTR) continue;
                    perror("recv");
                    close(sd);
                    client_sockets[i] = 0;
                    continue;
                }

                if (bytes == 0) {
                    /* Client disconnected */
                    printf("[LOG] Déconnexion du client fd: %d\n", sd);
                    close(sd);
                    client_sockets[i] = 0;
                    continue;
                }

                buffer[bytes] = '\0';
                /* trim CR/LF */
                buffer[strcspn(buffer, "\r\n")] = '\0';

                if (strncmp(buffer, "/quit", 5) == 0) {
                    printf("[LOG] Client fd %d envoie /quit. Fermeture.\n", sd);
                    const char *term = "[Server] : You will be terminated\n";
                    send_all(sd, term, strlen(term));
                    close(sd);
                    client_sockets[i] = 0;
                } else {
                    printf("[RECU] Message du client %d : %s\n", sd, buffer);
                    char response[BUFFER_SIZE + 30];
                    int n = snprintf(response, sizeof(response), "[Server] : %s\n", buffer);
                    if (n > 0) send_all(sd, response, (size_t)n);
                }
            }
        }
    }

    if (server_fd != -1) close(server_fd);
    return EXIT_SUCCESS;
}
