/*
 * Simple TCP echo server (Version 1 - Echo)
 * Improved: error checks, resource cleanup, modular functions, graceful shutdown.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>

#define BUFFER_SIZE 1024

static int server_fd = -1;

static void handle_sigint(int sig) {
    (void)sig;
    if (server_fd != -1) {
        close(server_fd);
        server_fd = -1;
    }
    printf("\nServeur arrêté (SIGINT).\n");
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

    int port = atoi(argv[1]);
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size;
    char buffer[BUFFER_SIZE];

    signal(SIGINT, handle_sigint);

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
    server_addr.sin_port = htons(port);
    server_addr.sin_addr.s_addr = INADDR_ANY;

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

    printf("Serveur V1 prêt. En attente sur le port %d...\n", port);

    /* Accept loop: accept one client at a time, echo messages until /quit, then go back to accept. */
    while (1) {
        addr_size = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);
        if (client_fd < 0) {
            if (errno == EINTR) continue; /* interrupted by signal */
            perror("accept");
            break;
        }

        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
        printf("Client connecté depuis %s:%d\n", client_ip, ntohs(client_addr.sin_port));

        while (1) {
            ssize_t bytes_received = recv(client_fd, buffer, BUFFER_SIZE - 1, 0);
            if (bytes_received < 0) {
                if (errno == EINTR) continue;
                perror("recv");
                break;
            }
            if (bytes_received == 0) {
                /* client closed connection */
                printf("Client déconnecté.\n");
                break;
            }

            buffer[bytes_received] = '\0';
            /* Trim trailing newlines */
            size_t trim = strcspn(buffer, "\r\n");
            buffer[trim] = '\0';

            if (strcmp(buffer, "/quit") == 0) {
                printf("Commande /quit reçue. Fermeture de la connexion.\n");
                break;
            }

            printf("Reçu: %s\n", buffer);
            /* echo back with a newline for client readability */
            size_t out_len = strlen(buffer);
            char outbuf[BUFFER_SIZE];
            if (out_len + 1 < sizeof(outbuf)) {
                memcpy(outbuf, buffer, out_len);
                outbuf[out_len] = '\n';
                out_len++;
                if (send_all(client_fd, outbuf, out_len) < 0) {
                    perror("send");
                    break;
                }
            } else {
                /* message too long; send what we can */
                if (send_all(client_fd, buffer, out_len) < 0) {
                    perror("send");
                    break;
                }
            }
        }

        close(client_fd);
        printf("Connexion fermée. En attente d'un nouveau client...\n");
    }

    if (server_fd != -1) close(server_fd);
    return EXIT_SUCCESS;
}
