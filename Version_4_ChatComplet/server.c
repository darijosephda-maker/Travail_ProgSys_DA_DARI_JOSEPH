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
#define MAX_ROOMS 10
#define NICK_LEN 32
#define ROOM_LEN 32

typedef struct {
    int fd;
    char nickname[NICK_LEN];
    char current_room[ROOM_LEN]; 
} Client;

typedef struct {
    char name[ROOM_LEN];
    int active;
} Room;

Room rooms[MAX_ROOMS];
Client clients[MAX_CLIENTS];

/* prototype pour envoi fiable */
static ssize_t send_all(int fd, const void *buf, size_t len);

// --- DIFFUSION ---
void broadcast(int sender_fd, char *msg) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && clients[i].fd != sender_fd) {
            send_all(clients[i].fd, msg, strlen(msg));
        }
    }
}

void multicast(int sender_fd, char *room_name, char *msg) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && clients[i].fd != sender_fd && strcmp(clients[i].current_room, room_name) == 0) {
            send_all(clients[i].fd, msg, strlen(msg));
        }
    }
}

/* Envoi fiable (gère envois partiels et EINTR) */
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

void cleanup_rooms() {
    for (int j = 0; j < MAX_ROOMS; j++) {
        if (rooms[j].active) {
            int count = 0;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd > 0 && strcmp(clients[i].current_room, rooms[j].name) == 0) count++;
            }
            if (count == 0) {
                printf("[LOG] Salon '%s' detruit (vide)\n", rooms[j].name);
                rooms[j].active = 0;
                memset(rooms[j].name, 0, ROOM_LEN);
            }
        }
    }
}

int main(int argc, char *argv[]) {
    if (argc != 2) { printf("Usage: ./server <port>\n"); exit(1); }
    int port = atoi(argv[1]);
    int server_fd, new_socket;
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size = sizeof(client_addr);
    char buffer[BUFFER_SIZE];
    fd_set readfds;

    for (int i = 0; i < MAX_CLIENTS; i++) { 
        clients[i].fd = 0; 
        clients[i].current_room[0] = '\0'; 
    }
    for (int i = 0; i < MAX_ROOMS; i++) rooms[i].active = 0;

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1; setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);
    bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr));
    listen(server_fd, 5);

    // LOG: Démarrage
    printf("Serveur V4 (Chat Application) pret sur le port %d...\n", port);

    while (1) {
        FD_ZERO(&readfds); FD_SET(server_fd, &readfds);
        int max_sd = server_fd;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd > 0) { FD_SET(clients[i].fd, &readfds); if (clients[i].fd > max_sd) max_sd = clients[i].fd; }
        }
        select(max_sd + 1, &readfds, NULL, NULL, NULL);

        if (FD_ISSET(server_fd, &readfds)) {
            new_socket = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd == 0) { 
                    clients[i].fd = new_socket; 
                    snprintf(clients[i].nickname, NICK_LEN, "Guest%d", new_socket); 
                    // LOG: Connexion
                    printf("[LOG] %s connecte (fd=%d)\n", clients[i].nickname, new_socket);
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
                    printf("[LOG] %s deconnecte\n", clients[i].nickname);
                    close(sd); clients[i].fd = 0; cleanup_rooms(); continue; 
                }
                buffer[bytes] = '\0';
                buffer[strcspn(buffer, "\r\n")] = 0;

                // 1. /QUIT
                if (strcmp(buffer, "/quit") == 0) {
                    send_all(sd, "[Server] : You will be terminated\n", strlen("[Server] : You will be terminated\n"));
                    close(sd); clients[i].fd = 0; cleanup_rooms();
                }
                // 2. /NICK
                else if (strncmp(buffer, "/nick ", 6) == 0) {
                    char new_nick[NICK_LEN];
                    if (sscanf(buffer + 6, "%31s", new_nick) == 1) {
                        int unique = 1;
                        for (int k = 0; k < MAX_CLIENTS; k++) {
                            if (clients[k].fd > 0 && k != i && strcmp(clients[k].nickname, new_nick) == 0) { unique = 0; break; }
                        }
                        if (!unique) {
                            send_all(sd, "[Server] : Nick already in use\n", strlen("[Server] : Nick already in use\n"));
                        } else {
                            char old_name[NICK_LEN]; strncpy(old_name, clients[i].nickname, NICK_LEN);
                            strncpy(clients[i].nickname, new_nick, NICK_LEN - 1);
                            clients[i].nickname[NICK_LEN-1] = '\0';
                            printf("[LOG] %s est devenu -> %s\n", old_name, clients[i].nickname);
                            char msg[128]; snprintf(msg, sizeof(msg), "[Server] : Your name is now %s\n", clients[i].nickname);
                            send_all(sd, msg, strlen(msg));
                        }
                    }
                }
                // 3. /CREATE
                else if (strncmp(buffer, "/create ", 8) == 0) {
                    char r_name[ROOM_LEN]; if (sscanf(buffer + 8, "%31s", r_name) != 1) continue;
                    int found = -1, first_free = -1;
                    for (int j = 0; j < MAX_ROOMS; j++) {
                        if (rooms[j].active && strcmp(rooms[j].name, r_name) == 0) found = j;
                        if (!rooms[j].active && first_free == -1) first_free = j;
                    }
                    if (found != -1) {
                        send_all(sd, "[Error] : Salon deja existant\n", strlen("[Error] : Salon deja existant\n"));
                    } else if (first_free != -1) {
                        rooms[first_free].active = 1; strncpy(rooms[first_free].name, r_name, ROOM_LEN - 1);
                        rooms[first_free].name[ROOM_LEN-1] = '\0';
                        /* quitter ancien salon si nécessaire */
                        if (clients[i].current_room[0] != '\0' && strcmp(clients[i].current_room, r_name) != 0) {
                            printf("[LOG] %s quitte %s pour creer/rejoindre %s\n", clients[i].nickname, clients[i].current_room, r_name);
                        }
                        strncpy(clients[i].current_room, r_name, ROOM_LEN - 1);
                        clients[i].current_room[ROOM_LEN-1] = '\0';
                        char msg[128]; snprintf(msg, sizeof(msg), "[Server] : Salon %s cree et rejoint.\n", r_name);
                        send_all(sd, msg, strlen(msg));
                        printf("[LOG] %s a cree le salon %s\n", clients[i].nickname, r_name);
                    } else {
                        send_all(sd, "[Error] : Nombre maximal de salons atteint\n", strlen("[Error] : Nombre maximal de salons atteint\n"));
                    }
                }
                // 4. /JOIN
                else if (strncmp(buffer, "/join ", 6) == 0) {
                    char r_name[ROOM_LEN]; if (sscanf(buffer + 6, "%31s", r_name) != 1) continue;
                    int ok = 0;
                    for (int j = 0; j < MAX_ROOMS; j++) {
                        if (rooms[j].active && strcmp(rooms[j].name, r_name) == 0) { ok = 1; break; }
                    }
                    if (ok) {
                        if (clients[i].current_room[0] != '\0' && strcmp(clients[i].current_room, r_name) == 0) {
                            send_all(sd, "[Server] : Vous êtes déjà dans ce salon.\n", strlen("[Server] : Vous êtes déjà dans ce salon.\n"));
                        } else {
                            char old_room[ROOM_LEN]; strncpy(old_room, clients[i].current_room, ROOM_LEN);
                            strncpy(clients[i].current_room, r_name, ROOM_LEN - 1);
                            clients[i].current_room[ROOM_LEN-1] = '\0';
                            send_all(sd, "[Server] : Salon rejoint.\n", strlen("[Server] : Salon rejoint.\n"));
                            printf("[LOG] %s a rejoint %s (avant: %s)\n", clients[i].nickname, r_name, old_room);
                            cleanup_rooms();
                        }
                    } else {
                        send_all(sd, "[Error] : Ce salon n'existe pas.\n", strlen("[Error] : Ce salon n'existe pas.\n"));
                    }
                }
                // 5. /LEAVE
                else if (strcmp(buffer, "/leave") == 0) {
                    if (clients[i].current_room[0] == '\0') {
                        send_all(sd, "[Server] : Vous n'êtes dans aucun salon.\n", strlen("[Server] : Vous n'êtes dans aucun salon.\n"));
                    } else {
                        printf("[LOG] %s a quitte le salon %s\n", clients[i].nickname, clients[i].current_room);
                        clients[i].current_room[0] = '\0';
                        send_all(sd, "[Server] : Vous avez quitte le salon.\n", strlen("[Server] : Vous avez quitte le salon.\n"));
                        cleanup_rooms();
                    }
                }
                // 6. /ROOMS -> lister salons actifs
                else if (strcmp(buffer, "/rooms") == 0) {
                    char list[BUFFER_SIZE]; list[0] = '\0';
                    strcat(list, "[Server] : Salons actifs: ");
                    for (int j = 0; j < MAX_ROOMS; j++) {
                        if (rooms[j].active) {
                            strcat(list, rooms[j].name);
                            strcat(list, " ");
                        }
                    }
                    strcat(list, "\n");
                    send_all(sd, list, strlen(list));
                }
                // 7. /WHO -> lister utilisateurs (si dans salon, lister salon; sinon tous)
                else if (strcmp(buffer, "/who") == 0) {
                    char list[BUFFER_SIZE]; list[0] = '\0';
                    if (clients[i].current_room[0] != '\0') {
                        snprintf(list, sizeof(list), "[Server] : Utilisateurs dans %s: ", clients[i].current_room);
                        for (int k = 0; k < MAX_CLIENTS; k++) {
                            if (clients[k].fd > 0 && strcmp(clients[k].current_room, clients[i].current_room) == 0) {
                                strncat(list, clients[k].nickname, sizeof(list) - strlen(list) - 1);
                                strncat(list, " ", sizeof(list) - strlen(list) - 1);
                            }
                        }
                    } else {
                        strcat(list, "[Server] : Utilisateurs connectés: ");
                        for (int k = 0; k < MAX_CLIENTS; k++) {
                            if (clients[k].fd > 0) {
                                strncat(list, clients[k].nickname, sizeof(list) - strlen(list) - 1);
                                strncat(list, " ", sizeof(list) - strlen(list) - 1);
                            }
                        }
                    }
                    strcat(list, "\n"); send_all(sd, list, strlen(list));
                }
                // 8. /MSG (Multi)
                else if (strncmp(buffer, "/msg ", 5) == 0) {
                        char list[256], message[BUFFER_SIZE]; 
                        if (sscanf(buffer + 5, "%255s %[^\n]", list, message) == 2) {
                        char *name = strtok(list, ",");
                        while(name) {
                            for(int j=0; j<MAX_CLIENTS; j++) {
                                if (clients[j].fd > 0 && strcmp(clients[j].nickname, name) == 0) {
                                        char out[BUFFER_SIZE + 100]; 
                                        snprintf(out, sizeof(out), "[Private from %s] : %s\n", clients[i].nickname, message);
                                        send_all(clients[j].fd, out, strlen(out));
                                }
                            }
                            name = strtok(NULL, ",");
                        }
                    }
                }
                // 7. CHAT
                else if (strlen(buffer) > 0) {
                    char final_msg[BUFFER_SIZE + 200];
                    if (strlen(clients[i].current_room) > 0) {
                        snprintf(final_msg, sizeof(final_msg), "[%s] %s : %s\n", clients[i].current_room, clients[i].nickname, buffer);
                        multicast(sd, clients[i].current_room, final_msg);
                    } else {
                        snprintf(final_msg, sizeof(final_msg), "[Broadcast] %s : %s\n", clients[i].nickname, buffer);
                        broadcast(sd, final_msg);
                    }
                }
            }
        }
    }
    return 0;
}