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
#define MAX_CLIENTS 20
#define NICK_LEN 32

typedef struct {
    int fd;
    char nickname[NICK_LEN];
} Client;

int main(int argc, char *argv[]) {
    if (argc != 2) {
        printf("Usage: ./server <port>\n");
        exit(1);
    }

    int port = atoi(argv[1]);
    int server_fd, new_socket;
    Client clients[MAX_CLIENTS];
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size = sizeof(client_addr);
    char buffer[BUFFER_SIZE];
    fd_set readfds;

    /* Initialisation des slots clients */
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = 0;
        strcpy(clients[i].nickname, "Guest");
    }

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("Bind failed"); exit(1);
    }

    listen(server_fd, 5);
    printf("Serveur V3 (Pseudos + WHO + WHOIS) prêt sur le port %d...\n", port);

    while (1) {
        FD_ZERO(&readfds);
        FD_SET(server_fd, &readfds);
        int max_sd = server_fd;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd > 0) {
                FD_SET(clients[i].fd, &readfds);
                if (clients[i].fd > max_sd) max_sd = clients[i].fd;
            }
        }

        select(max_sd + 1, &readfds, NULL, NULL, NULL);

        if (FD_ISSET(server_fd, &readfds)) {
            new_socket = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);
	    int added = 0;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd == 0) {
                    clients[i].fd = new_socket;
                    sprintf(clients[i].nickname, "Guest%d", new_socket);
		    printf("[LOG] %s connecte (fd: %d)\n", clients[i].nickname, new_socket);
		    added = 1;
                    break;
                }
            }
        }

        for (int i = 0; i < MAX_CLIENTS; i++) {
            int sd = clients[i].fd;
            if (sd > 0 && FD_ISSET(sd, &readfds)) {
                memset(buffer, 0, BUFFER_SIZE);
                int bytes = recv(sd, buffer, BUFFER_SIZE - 1, 0);

                if (bytes <= 0) {
                    printf("[LOG] %s s'est deconnecte\n", clients[i].nickname);
                    close(sd);
                    clients[i].fd = 0;
                    continue;
                }

                /* Nettoyage des caractères de nouvelle ligne */
                buffer[strcspn(buffer, "\r\n")] = 0;

                // --- AJOUT : COMMANDE /QUIT ---
                if (strcmp(buffer, "/quit") == 0) {
                    printf("[LOG] %s s'est deconnecte (logout)\n", clients[i].nickname);
                    // Message mis à jour selon ton souhait
                    char *bye = "[Server] : You will be terminated\n";
                    send(sd, bye, strlen(bye), 0);
                    close(sd);
                    clients[i].fd = 0;
                    continue;
                }
                // --- 1. COMMANDE /NICK ---
                else if (strncmp(buffer, "/nick ", 6) == 0) {
                    char old_name[NICK_LEN];
                    char new_name[NICK_LEN];
                    if (sscanf(buffer + 6, "%s", new_name) == 1) {
                        strcpy(old_name, clients[i].nickname);
                        strcpy(clients[i].nickname, new_name);
                        printf("[LOG] %s est devenu -> %s\n", old_name, clients[i].nickname);
                        char msg[BUFFER_SIZE];
                        sprintf(msg, "[Server] : Your name is now %s\n", clients[i].nickname);
                        send(sd, msg, strlen(msg), 0);
                    }
                }
                // --- 2. COMMANDE /WHO ---
                else if (strcmp(buffer, "/who") == 0) {
                    char list[BUFFER_SIZE] = "[Server] : Online: ";
                    for (int j = 0; j < MAX_CLIENTS; j++) {
                        if (clients[j].fd > 0) {
                            strcat(list, clients[j].nickname);
                            strcat(list, " ");
                        }
                    }
                    strcat(list, "\n");
                    send(sd, list, strlen(list), 0);
                }
                // --- 3. COMMANDE /WHOIS ---
                else if (strncmp(buffer, "/whois ", 7) == 0) {
                    char target[NICK_LEN];
                    if (sscanf(buffer + 7, "%s", target) == 1) {
                        int found = 0;
                        for (int j = 0; j < MAX_CLIENTS; j++) {
                            if (clients[j].fd > 0 && strcmp(clients[j].nickname, target) == 0) {
                                struct sockaddr_in addr;
                                socklen_t len = sizeof(addr);
                                getpeername(clients[j].fd, (struct sockaddr*)&addr, &len);
                                char info[BUFFER_SIZE];
                                sprintf(info, "[Server] : %s (IP: %s, Port: %d)\n", 
                                        clients[j].nickname, inet_ntoa(addr.sin_addr), ntohs(addr.sin_port));
                                send(sd, info, strlen(info), 0);
                                found = 1;
                                break;
                            }
                        }
                        if (!found) send(sd, "[Server] : User not found.\n", 27, 0);
                    }
                }
                // --- 4. ECHO ---
                else if (strlen(buffer) > 0) {
                    printf("[RECU] %s : %s\n", clients[i].nickname, buffer);
                    char res[BUFFER_SIZE + 50];
                    sprintf(res, "[Server] : %s\n", buffer);
                    send(sd, res, strlen(res), 0);
                }
            }
        }
    }
    return 0;
}
