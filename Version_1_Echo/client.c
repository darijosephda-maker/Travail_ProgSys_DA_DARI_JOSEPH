/*
 * Simple TCP echo client (Version 1 - Echo)
 * Improved: argument parsing, error handling, send/recv robustness.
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
#include <netinet/in.h>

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

    const char *ip = argv[1];
    int port = atoi(argv[2]);
    int sock_fd = -1;
    struct sockaddr_in server_addr;
    char buffer[BUFFER_SIZE];

    sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &server_addr.sin_addr) != 1) {
        fprintf(stderr, "Adresse IP invalide: %s\n", ip);
        close(sock_fd);
        return EXIT_FAILURE;
    }

    if (connect(sock_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("connect");
        close(sock_fd);
        return EXIT_FAILURE;
    }

    printf("Connecté au serveur %s:%d. Tapez votre message (ou /quit) :\n", ip, port);

    /*
     * Use select() to monitor both stdin and the socket. This allows the client
     * to detect server closure (recv == 0) even while waiting for user input.
     */
    while (1) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(0, &readfds);         /* stdin */
        FD_SET(sock_fd, &readfds);  /* server socket */
        int maxfd = (sock_fd > 0) ? sock_fd : 0;

        /* Prompt user for input */
        fputs("%> ", stdout);
        fflush(stdout);

        if (select(maxfd + 1, &readfds, NULL, NULL, NULL) < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        /* If socket is readable, handle server message or closure */
        if (FD_ISSET(sock_fd, &readfds)) {
            ssize_t bytes = recv(sock_fd, buffer, BUFFER_SIZE - 1, 0);
            if (bytes < 0) {
                perror("recv");
                break;
            }
            if (bytes == 0) {
                printf("\nServeur fermé la connexion. Déconnexion automatique.\n");
                break;
            }
            buffer[bytes] = '\0';
            size_t outtrim = strcspn(buffer, "\r\n");
            buffer[outtrim] = '\0';
            printf("\n[Server]: %s\n", buffer);
            continue; /* go back to select (and re-prompt) */
        }

        /* If stdin is readable, read user input and send */
        if (FD_ISSET(0, &readfds)) {
            if (fgets(buffer, BUFFER_SIZE, stdin) == NULL) {
                /* EOF on stdin -> request quit */
                strncpy(buffer, "/quit", BUFFER_SIZE - 1);
                buffer[BUFFER_SIZE - 1] = '\0';
            }
            size_t len = strcspn(buffer, "\r\n");
            buffer[len] = '\0';

            if (send_all(sock_fd, buffer, len) < 0) {
                perror("send");
                break;
            }

            if (strcmp(buffer, "/quit") == 0) {
                printf("Déconnexion demandée. Fermeture du client.\n");
                break;
            }
            /* do not block here; wait for server echo via select */
        }
    }

    close(sock_fd);
    return EXIT_SUCCESS;
}
