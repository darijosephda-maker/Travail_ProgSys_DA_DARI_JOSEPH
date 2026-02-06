#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/select.h>

#include <stdint.h>

#define BUFFER_SIZE 4096 
#define MAX_CLIENTS 20
#define NICK_LEN 32
#define ROOM_LEN 32
#define MAX_ROOMS 50

typedef struct {
    int fd;
    char nickname[NICK_LEN];
    char current_room[ROOM_LEN]; 
    int file_peer;               
    int pending_sender_fd;       
    char pending_filename[128];  
    /* Transfer state */
    unsigned char size_buf[8];   /* temporary buffer for incoming size */
    int size_buf_len;
    unsigned long long file_bytes_left; /* bytes left to forward for current transfer */
    int waiting_for_size; /* if 1, this client should send the 8-byte size next */
} Client;

Client clients[MAX_CLIENTS];
char rooms[MAX_ROOMS][ROOM_LEN];
int rooms_count = 0;

// Retourne l'index de la salle ou -1 si introuvable
int find_room(const char *name) {
    for (int i = 0; i < rooms_count; i++) {
        if (strcmp(rooms[i], name) == 0) return i;
    }
    return -1;
}

// Ajoute une salle si possible. Retourne index ou -1 si plein, -2 si existe déjà
int add_room(const char *name) {
    if (find_room(name) != -1) return -2;
    if (rooms_count >= MAX_ROOMS) return -1;
    strncpy(rooms[rooms_count], name, ROOM_LEN - 1);
    rooms[rooms_count][ROOM_LEN - 1] = '\0';
    rooms_count++;
    return rooms_count - 1;
}

// forward: function defined earlier/later
void system_broadcast(char *msg);

// Supprime la salle si elle ne contient plus aucun client
void remove_room_if_empty(const char *name) {
    if (name == NULL || strlen(name) == 0) return;
    // Vérifier s'il reste un membre
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && strcmp(clients[i].current_room, name) == 0) {
            return; // encore des membres, ne rien faire
        }
    }

    // Trouver l'index de la salle
    int idx = find_room(name);
    if (idx == -1) return; // déjà supprimée

    // Décaler les entrées pour supprimer la salle
    for (int j = idx; j < rooms_count - 1; j++) {
        strncpy(rooms[j], rooms[j+1], ROOM_LEN);
    }
    rooms_count--;
    // Optionnel: notifier tout le monde
    char notice[128];
    snprintf(notice, sizeof(notice), "[Server] : Salon '%s' supprimé (vide)\n", name);
    system_broadcast(notice);
    printf("[LOG] SALON SUPPRIME : %s\n", name);
}

// Envoie la liste des salles au client fd
void list_rooms(int fd) {
    char msg[BUFFER_SIZE];
    if (rooms_count == 0) {
        send(fd, "[Server] : Aucune chambre disponible. Tapez /create <nom> pour en créer une.\n", strlen("[Server] : Aucune chambre disponible. Tapez /create <nom> pour en créer une.\n"), 0);
        return;
    }

    int offset = snprintf(msg, sizeof(msg), "[Server] : Chambres disponibles (%d):\n", rooms_count);
    for (int i = 0; i < rooms_count && offset < (int)sizeof(msg) - 1; i++) {
        offset += snprintf(msg + offset, sizeof(msg) - offset, "- %s\n", rooms[i]);
    }
    send(fd, msg, strlen(msg), 0);
}

// Envoie des informations sur une salle (nombre de membres + liste)
void room_info(int fd, const char *room_name) {
    if (find_room(room_name) == -1) {
        char buf[128];
        snprintf(buf, sizeof(buf), "[Server] : Salon '%s' introuvable.\n", room_name);
        send(fd, buf, strlen(buf), 0);
        return;
    }

    char msg[BUFFER_SIZE];
    int count = 0;
    int offset = snprintf(msg, sizeof(msg), "[Server] : Informations pour le salon '%s' :\n", room_name);

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && strcmp(clients[i].current_room, room_name) == 0) {
            if (offset < (int)sizeof(msg) - 1) {
                offset += snprintf(msg + offset, sizeof(msg) - offset, "- %s\n", clients[i].nickname);
            }
            count++;
        }
    }

    // Préfixer par le nombre
    char header[128];
    snprintf(header, sizeof(header), "[Server] : %d membre(s) dans '%s'\n", count, room_name);
    // Envoyer d'abord le header puis le détail
    send(fd, header, strlen(header), 0);
    if (count > 0) send(fd, msg, strlen(msg), 0);
}

// --- INITIALISATION D'UN CLIENT ---
void init_client(int index) {
    clients[index].fd = 0;
    memset(clients[index].nickname, 0, NICK_LEN);
    memset(clients[index].current_room, 0, ROOM_LEN);
    clients[index].file_peer = -1;
    clients[index].pending_sender_fd = -1;
    memset(clients[index].pending_filename, 0, sizeof(clients[index].pending_filename));
}

/* Clear any transfer-related state for the client with given fd */
void clear_transfer_state_by_fd(int fd) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd == fd) {
            clients[i].file_peer = -1;
            clients[i].waiting_for_size = 0;
            clients[i].size_buf_len = 0;
            clients[i].file_bytes_left = 0ULL;
            break;
        }
    }
}

// --- DIFFUSION GLOBALE (Notifications système : ex: /nick, /quit) ---
// Note : Pour les notifications, on envoie à TOUT LE MONDE (sauf file_peer binaire)
void system_broadcast(char *msg) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && clients[i].file_peer == -1) {
            send(clients[i].fd, msg, strlen(msg), 0);
        }
    }
}

// --- DIFFUSION CHAT (Messages normaux dans le Lobby) ---
void broadcast(int sender_fd, char *msg) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        // Envoi si : actif, pas l'expéditeur, pas en salon, pas en transfert binaire
        if (clients[i].fd > 0 && clients[i].fd != sender_fd && 
            strlen(clients[i].current_room) == 0 && clients[i].file_peer == -1) {
            send(clients[i].fd, msg, strlen(msg), 0);
        }
    }
}

// --- DIFFUSION SALON (Multicast) ---
void multicast(int sender_fd, char *room_name, char *msg) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd > 0 && clients[i].fd != sender_fd && 
            strcmp(clients[i].current_room, room_name) == 0 && clients[i].file_peer == -1) {
            send(clients[i].fd, msg, strlen(msg), 0);
        }
    }
}

int main(int argc, char *argv[]) {
    if (argc != 2) { 
        printf("Usage: ./server <port>\n"); 
        exit(1); 
    }
    
    int port = atoi(argv[1]);
    int server_fd, new_socket;
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size = sizeof(client_addr);
    fd_set readfds;

    // --- 1. INITIALISATION DES STRUCTURES ---
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = 0; // 0 signifie emplacement libre
        clients[i].file_peer = -1;
        clients[i].pending_sender_fd = -1;
        memset(clients[i].nickname, 0, NICK_LEN);
        memset(clients[i].current_room, 0, ROOM_LEN);
        memset(clients[i].pending_filename, 0, sizeof(clients[i].pending_filename));
        clients[i].size_buf_len = 0;
        clients[i].file_bytes_left = 0ULL;
        clients[i].waiting_for_size = 0;
    }

    // --- 2. CRÉATION DU SOCKET SERVEUR ---
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == -1) { perror("Socket failed"); exit(1); }

    int opt = 1; 
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);
    
    if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("Bind failed"); exit(1);
    }
    
    listen(server_fd, 5);
    printf("Serveur V5 PRO prêt sur le port %d...\n", port);

    // --- 3. DÉCLARATION DES BUFFERS ---
    char buffer[BUFFER_SIZE];
    int bytes;
   
    // --- 3. BOUCLE PRINCIPALE SELECT ---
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

        if (select(max_sd + 1, &readfds, NULL, NULL, NULL) < 0) {
            continue; // En cas d'interruption système
        }

        // --- 4. GESTION DES NOUVELLES ARRIVÉES ---
        if (FD_ISSET(server_fd, &readfds)) {
            new_socket = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);

            int found = 0;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd == 0) {
                    clients[i].fd = new_socket;
                    clients[i].file_peer = -1;
                    clients[i].pending_sender_fd = -1;
                    memset(clients[i].current_room, 0, ROOM_LEN);
                    memset(clients[i].pending_filename, 0, sizeof(clients[i].pending_filename));
                    // On donne un pseudo par défaut immédiatement pour le chat
                    snprintf(clients[i].nickname, NICK_LEN, "Guest%d", new_socket);

                    printf("[LOG] CONNEXION : %s (FD %d)\n", clients[i].nickname, new_socket);

                    char welcome[100];
                    snprintf(welcome, sizeof(welcome), "[Server] Bienvenue %s !\n", clients[i].nickname);
                    send(new_socket, welcome, strlen(welcome), 0);

                    found = 1;
                    break;
                }
            }
            if (!found) {
                send(new_socket, "Serveur plein\n", strlen("Serveur plein\n"), 0);
                close(new_socket);
            }
        }

        // --- GESTION DES MESSAGES ET DÉCONNEXIONS ---
        for (int i = 0; i < MAX_CLIENTS; i++) {
            int sd = clients[i].fd;
            if (sd > 0 && FD_ISSET(sd, &readfds)) {
                memset(buffer, 0, BUFFER_SIZE);
                bytes = recv(sd, buffer, BUFFER_SIZE - 1, 0);

                // --- CAS DÉCONNEXION ---
                if (bytes <= 0) {
                    char leave_msg[128];
                    snprintf(leave_msg, sizeof(leave_msg), "[Info] %s a quitté le chat.\n", clients[i].nickname);

                    printf("[LOG] DÉCONNEXION : %s\n", clients[i].nickname);

                    // 1. Prévenir tout le monde du départ (sauf transferts binaires)
                    for (int j = 0; j < MAX_CLIENTS; j++) {
                        if (clients[j].fd > 0 && clients[j].fd != sd && clients[j].file_peer == -1) {
                            send(clients[j].fd, leave_msg, strlen(leave_msg), 0);
                        }
                    }

                    // 2. Gérer si le client était en plein transfert
                    if (clients[i].file_peer != -1) {
                        int partner_fd = clients[i].file_peer;
                        send(partner_fd, "[Server] : Partenaire déconnecté. Transfert stoppé.\n", strlen("[Server] : Partenaire déconnecté. Transfert stoppé.\n"), 0);
                        clear_transfer_state_by_fd(partner_fd);
                    }

                    // 3. Capture du salon avant nettoyage pour potentielle suppression
                    char old_room[ROOM_LEN];
                    strncpy(old_room, clients[i].current_room, ROOM_LEN);

                    // 4. Nettoyage du client
                    close(sd);
                    clients[i].fd = 0;
                    clients[i].file_peer = -1;
                    clients[i].pending_sender_fd = -1;
                    memset(clients[i].nickname, 0, NICK_LEN);
                    memset(clients[i].current_room, 0, ROOM_LEN);
                    memset(clients[i].pending_filename, 0, sizeof(clients[i].pending_filename));

                    // 5. Si le salon est désormais vide, le supprimer
                    remove_room_if_empty(old_room);
                    continue;
                }

                // --- 2. SÉCURITÉ : DÉTECTION DE COMMANDE (FORCER LA SORTIE DU RELAIS) ---
                // Si on reçoit un message qui commence par '/', on considère que l'utilisateur
                // veut reprendre la main sur le chat et on coupe le mode file_peer.
                if (bytes >= 1 && buffer[0] == '/') {
                    if (clients[i].file_peer != -1) {
                        int old_peer = clients[i].file_peer;
                        clients[i].file_peer = -1;
                        clear_transfer_state_by_fd(old_peer);
                        printf("[LOG] Commande détectée : désactivation forcée du mode relais pour %s\n", clients[i].nickname);
                    }
                }

             // --- 3. MODE RELAIS BINAIRE (TRANSFERT DE FICHIER) ---
                if (clients[i].file_peer != -1) {
                    int peer_fd = clients[i].file_peer;

                    /* If this client is expected to send the 8-byte size header, accumulate
                       the header first and forward it to the receiver. The size header may
                       be split across recv() calls, so we buffer until we have 8 bytes. */
                    if (clients[i].waiting_for_size) {
                        int need = 8 - clients[i].size_buf_len;
                        int to_copy = (bytes < need) ? bytes : need;
                        memcpy(clients[i].size_buf + clients[i].size_buf_len, buffer, to_copy);
                        clients[i].size_buf_len += to_copy;

                        if (clients[i].size_buf_len < 8) {
                            /* Still waiting for the rest of the size header */
                            continue;
                        }

                        /* We have a full 8-byte big-endian size header */
                        unsigned long long netlen = 0ULL;
                        for (int b = 0; b < 8; b++) netlen = (netlen << 8) | clients[i].size_buf[b];
                        unsigned long long filesize = netlen;

                        /* Store bytes-left for both peers */
                        clients[i].file_bytes_left = filesize;
                        for (int k = 0; k < MAX_CLIENTS; k++) {
                            if (clients[k].fd == peer_fd) {
                                clients[k].file_bytes_left = filesize;
                                break;
                            }
                        }

                        clients[i].waiting_for_size = 0;

                        /* Forward the 8-byte size header to the receiver */
                        if (send(peer_fd, clients[i].size_buf, 8, 0) == -1) {
                            clients[i].file_peer = -1;
                            for (int k = 0; k < MAX_CLIENTS; k++) if (clients[k].fd == peer_fd) clients[k].file_peer = -1;
                            send(sd, "[Server] : Erreur de transfert, connexion partenaire perdue.\n", 62, 0);
                            continue;
                        }

                        /* If the recv contained more than the size header, adjust buffer to
                           contain only the file data that follows the header. */
                        int remaining = bytes - to_copy;
                        if (remaining <= 0) continue;
                        memmove(buffer, buffer + to_copy, remaining);
                        bytes = remaining;
                    }

                    /* Forward file data to peer */
                    if (send(peer_fd, buffer, bytes, 0) == -1) {
                        printf("[ERREUR] Échec de l'envoi vers FD %d. Annulation.\n", peer_fd);
                        
                        /* In case of error, free the peers and clear transfer state */
                        clear_transfer_state_by_fd(peer_fd);
                        clear_transfer_state_by_fd(sd);
                        send(sd, "[Server] : Erreur de transfert, connexion partenaire perdue.\n", 62, 0);
                        continue;
                    }

                    /* Update remaining-byte counters and detect completion */
                    if (clients[i].file_bytes_left > 0) {
                        unsigned long long dec = (unsigned long long)bytes;
                        if (dec >= clients[i].file_bytes_left) {
                            /* Transfer finished */
                            printf("[LOG] TRANSFERT : Terminé proprement entre %s et FD %d\n", clients[i].nickname, peer_fd);
                            clients[i].file_bytes_left = 0ULL;
                            clients[i].file_peer = -1;
                            for (int k = 0; k < MAX_CLIENTS; k++) {
                                if (clients[k].fd == peer_fd) {
                                    clients[k].file_bytes_left = 0ULL;
                                    clients[k].file_peer = -1;
                                    break;
                                }
                            }
                            send(sd, "[Server] : Envoi terminé avec succès.\n", 39, 0);
                            send(peer_fd, "[Server] : Réception terminée avec succès.\n", 44, 0);
                        } else {
                            clients[i].file_bytes_left -= dec;
                            for (int k = 0; k < MAX_CLIENTS; k++) {
                                if (clients[k].fd == peer_fd) {
                                    if (clients[k].file_bytes_left >= dec) clients[k].file_bytes_left -= dec;
                                    else clients[k].file_bytes_left = 0ULL;
                                    break;
                                }
                            }
                        }
                    }

                    continue; 
                }

                // --- 4. TRAITEMENT DES COMMANDES TEXTE ---
                if (bytes < BUFFER_SIZE) buffer[bytes] = '\0'; 
                buffer[strcspn(buffer, "\r\n")] = 0;


// --- GESTION DES COMMANDES (Version Corrigée) ---
                
                // 1. Changement de pseudo (Version avec Diffusion)
                if (strncmp(buffer, "/nick ", 6) == 0) {
                    char old_nick[NICK_LEN];
                    char response[128];
                    char announce[128];
                    
                    strcpy(old_nick, clients[i].nickname);
                    // Utilisation de %s pour ne prendre que le premier mot (évite les espaces)
                    if (sscanf(buffer + 6, "%s", clients[i].nickname) > 0) {
                        
                        // A. Confirmation au client lui-même
                        snprintf(response, sizeof(response), "[Server] : Votre nom est devenu -> %s\n", clients[i].nickname);
                        send(sd, response, strlen(response), 0);
                        
                        // B. Annonce à TOUT LE MONDE (Lobby + Salons)
                        snprintf(announce, sizeof(announce), "[Info] %s est devenu -> %s\n", old_nick, clients[i].nickname);
                        
                        for (int j = 0; j < MAX_CLIENTS; j++) {
                    if (clients[j].fd > 0 && clients[j].fd != sd) {
                                send(clients[j].fd, announce, strlen(announce), 0);
                            }
                        }
                        printf("[LOG] PSEUDO : %s est devenu -> %s\n", old_nick, clients[i].nickname);
                    }
                }
                
                // 2. Gestion des salons : /create, /join, /rooms
                else if (strncmp(buffer, "/create ", 8) == 0) {
                    char room[ROOM_LEN];
                    if (sscanf(buffer + 8, "%31s", room) == 1) {
                        int r = add_room(room);
                        if (r == -2) {
                            send(sd, "[Server] : Salon déjà existant.\n", strlen("[Server] : Salon déjà existant.\n"), 0);
                        } else if (r == -1) {
                            send(sd, "[Server] : Impossible de créer plus de salons.\n", strlen("[Server] : Impossible de créer plus de salons.\n"), 0);
                        } else {
                            // On place le client dans la salle créée
                            strncpy(clients[i].current_room, room, ROOM_LEN - 1);
                            clients[i].current_room[ROOM_LEN - 1] = '\0';

                            char msg[128];
                            snprintf(msg, sizeof(msg), "[Server] : Vous avez créé le salon : '%s'\n", room);
                            send(sd, msg, strlen(msg), 0);

                            char announce[128];
                            snprintf(announce, sizeof(announce), "[Info] %s a créé le salon '%s'\n", clients[i].nickname, room);
                            // Annonce globale
                            system_broadcast(announce);

                            printf("[LOG] SALON CREE : %s a créé '%s'\n", clients[i].nickname, room);
                        }
                    } else {
                        send(sd, "[Server] : Usage : /create <nom_du_salon>\n", strlen("[Server] : Usage : /create <nom_du_salon>\n"), 0);
                    }
                }
                else if (strncmp(buffer, "/join ", 6) == 0) {
                    char room[ROOM_LEN];
                    if (sscanf(buffer + 6, "%31s", room) == 1) {
                        int idx = find_room(room);
                        if (idx == -1) {
                            send(sd, "[Server] : Salon introuvable. Tapez /rooms pour la liste ou /create <nom> pour le créer.\n", strlen("[Server] : Salon introuvable. Tapez /rooms pour la liste ou /create <nom> pour le créer.\n"), 0);
                        } else {
                            // Rejoindre la salle
                            strncpy(clients[i].current_room, room, ROOM_LEN - 1);
                            clients[i].current_room[ROOM_LEN - 1] = '\0';

                            char msg[128];
                            snprintf(msg, sizeof(msg), "[Server] : Vous avez rejoint le salon : '%s'\n", room);
                            send(sd, msg, strlen(msg), 0);

                            // Annonce aux membres du salon
                            char announce[128];
                            snprintf(announce, sizeof(announce), "[Info] %s a rejoint le salon '%s'\n", clients[i].nickname, room);
                            for (int j = 0; j < MAX_CLIENTS; j++) {
                                if (clients[j].fd > 0 && clients[j].fd != sd && strcmp(clients[j].current_room, room) == 0) {
                                    send(clients[j].fd, announce, strlen(announce), 0);
                                }
                            }
                            printf("[LOG] SALON : %s a rejoint '%s'\n", clients[i].nickname, room);
                        }
                    } else {
                        send(sd, "[Server] : Usage : /join <nom_du_salon>\n", strlen("[Server] : Usage : /join <nom_du_salon>\n"), 0);
                    }
                }
                else if (strcmp(buffer, "/rooms") == 0) {
                    list_rooms(sd);
                }
                else if (strncmp(buffer, "/roominfo ", 10) == 0) {
                    char room[ROOM_LEN];
                    if (sscanf(buffer + 10, "%31s", room) == 1) {
                        room_info(sd, room);
                    } else {
                        send(sd, "[Server] : Usage : /roominfo <nom_du_salon>\n", strlen("[Server] : Usage : /roominfo <nom_du_salon>\n"), 0);
                    }
                }
                

                // 3. Quitter un salon (Retour au Lobby)
                else if (strcmp(buffer, "/leave") == 0) {
                    if (strlen(clients[i].current_room) > 0) {
                        char announce[128];
                        snprintf(announce, sizeof(announce), "[Info] %s a quitté le salon.\n", clients[i].nickname);
                        
                        // Prévenir les autres membres du salon avant de partir
                        for (int j = 0; j < MAX_CLIENTS; j++) {
                            if (clients[j].fd > 0 && clients[j].fd != sd && 
                                strcmp(clients[j].current_room, clients[i].current_room) == 0) {
                                send(clients[j].fd, announce, strlen(announce), 0);
                            }
                        }

                        printf("[LOG] SALON : %s est retourné au lobby\n", clients[i].nickname);
                            // Capturer le nom du salon avant de l'effacer
                            char prev_room[ROOM_LEN];
                            strncpy(prev_room, clients[i].current_room, ROOM_LEN - 1);
                            prev_room[ROOM_LEN - 1] = '\0';

                            memset(clients[i].current_room, 0, ROOM_LEN);
                            send(sd, "[Server] : Vous avez quitté le salon. Retour au Lobby.\n", 55, 0);

                            // Supprimer la salle si elle est désormais vide
                            remove_room_if_empty(prev_room);
                    } else {
                        send(sd, "[Server] : Vous êtes déjà dans le Lobby.\n", 41, 0);
                    }
                }

                // 4. Message Privé (MP)
                else if (strncmp(buffer, "/msg ", 5) == 0) {
                    char target_nick[NICK_LEN];
                    char message_content[BUFFER_SIZE];
                    
                    // sscanf avec %[^\n] permet de capturer tout le reste de la ligne après le pseudo
                    if (sscanf(buffer + 5, "%s %[^\n]", target_nick, message_content) == 2) {
                        int found = 0;
                        for (int j = 0; j < MAX_CLIENTS; j++) {
                            if (clients[j].fd > 0 && strcmp(clients[j].nickname, target_nick) == 0) {
                                char formatted_msg[BUFFER_SIZE + 128];
                                
                                // Envoi au destinataire
                                snprintf(formatted_msg, sizeof(formatted_msg), "[MP de %s] : %s\n", clients[i].nickname, message_content);
                                send(clients[j].fd, formatted_msg, strlen(formatted_msg), 0);
                                
                                // AJOUT : Confirmation à l'envoyeur (indispensable pour l'expérience utilisateur)
                                char confirm[BUFFER_SIZE + 128];
                                snprintf(confirm, sizeof(confirm), "[MP à %s] : %s\n", target_nick, message_content);
                                send(sd, confirm, strlen(confirm), 0);
                                
                                found = 1;
                                break;
                            }
                        }
                        if (!found) {
                            send(sd, "[Server] : Utilisateur introuvable.\n", 37, 0);
                        } else {
                            printf("[LOG] MP : %s -> %s\n", clients[i].nickname, target_nick);
                        }
                    } else {
                        send(sd, "[Server] : Usage : /msg <pseudo> <message>\n", 44, 0);
                    }
                }


                // --- 5. Demande d'envoi de fichier ---
                else if (strncmp(buffer, "/send ", 6) == 0) {
                    char target[NICK_LEN], filename[100];
                    if (sscanf(buffer + 6, "%s %s", target, filename) == 2) {
                        int found = 0;
                        for(int j = 0; j < MAX_CLIENTS; j++) {
                            if(clients[j].fd > 0 && strcmp(clients[j].nickname, target) == 0) {
                                
                                // Sécurité : On vérifie si le destinataire n'est pas déjà sollicité
                                if (clients[j].pending_sender_fd != -1) {
                                    send(sd, "[Server] : Cet utilisateur est déjà en attente d'un autre fichier.\n", 68, 0);
                                    found = 1; // On l'a trouvé, mais il est occupé
                                    break;
                                }

                                // On mémorise l'expéditeur et le fichier chez le destinataire
                                clients[j].pending_sender_fd = sd; 
                                strncpy(clients[j].pending_filename, filename, 99);
                                
                                // A. Alerte pour le destinataire
                                char alert[300];
                                snprintf(alert, sizeof(alert), 
                                    "\n[SERVEUR] %s souhaite vous envoyer : '%s'\n"
                                    "[ACTION] Tapez /accept pour recevoir ou /refuse pour décliner.\n", 
                                    clients[i].nickname, filename);
                                send(clients[j].fd, alert, strlen(alert), 0);
                                
                                // B. Confirmation pour l'expéditeur
                                char confirm[128];
                                snprintf(confirm, sizeof(confirm), "[Server] : Demande envoyée à %s. En attente de réponse...\n", target);
                                send(sd, confirm, strlen(confirm), 0);

                                printf("[LOG] FICHIER : Requête de %s vers %s (%s)\n", clients[i].nickname, target, filename);
                                found = 1;
                                break;
                            }
                        }
                        if(!found) send(sd, "[Server] : Utilisateur introuvable.\n", 37, 0);
                    } else {
                        send(sd, "[Server] : Usage : /send <pseudo> <fichier>\n", 45, 0);
                    }
                }
           // --- 6. Acceptation du transfert ---
                else if (strcmp(buffer, "/accept") == 0) {
                    int sender_sd = clients[i].pending_sender_fd;
                    
                    if (sender_sd > 0) {
                        int sender_index = -1;
                        for(int k = 0; k < MAX_CLIENTS; k++) {
                            if(clients[k].fd == sender_sd) { 
                                sender_index = k;
                                break; 
                            }
                        }

                        if (sender_index != -1) {
                            // 1. LIAISON BIDIRECTIONNELLE (Activation du mode relais)
                            clients[i].file_peer = sender_sd;      
                            clients[sender_index].file_peer = sd;  
                            
                            // 2. PRÉPARATION DU SIGNAL
                            char start_sig[150];
                            snprintf(start_sig, sizeof(start_sig), "START_RECEIVING:%s", clients[i].pending_filename);
                            
                            // 3. ENVOI DES SIGNAUX (L'ordre est important)
                            // On prévient d'abord le receveur pour qu'il ouvre son fichier local
                            send(sd, start_sig, strlen(start_sig), 0);
                            
                            // Petit délai symbolique ou envoi immédiat pour l'expéditeur
                            send(sender_sd, "START_SENDING", 13, 0);
                            // Mark that the sender will send an 8-byte size header next
                            clients[sender_index].waiting_for_size = 1;
                            clients[sender_index].size_buf_len = 0;
                            clients[sender_index].file_bytes_left = 0ULL;
                            /* ensure receiver's counters are clear */
                            for (int k = 0; k < MAX_CLIENTS; k++) {
                                if (clients[k].fd == sd) {
                                    clients[k].file_bytes_left = 0ULL;
                                    break;
                                }
                            }
                            
                            printf("[LOG] TRANSFERT : Liaison active entre %s et %s\n", 
                                    clients[sender_index].nickname, clients[i].nickname);
                            
                            // 4. Reset de la demande
                            clients[i].pending_sender_fd = -1; 
                            // Note: On ne vide pas pending_filename ici car il a été utilisé pour start_sig
                        } else {
                            send(sd, "[Server] : L'expéditeur a quitté la session.\n", 46, 0);
                            clients[i].pending_sender_fd = -1;
                        }
                    } else {
                        send(sd, "[Server] : Aucune demande de transfert en cours.\n", 50, 0);
                    }
                }

                // --- 7. Refus du transfert ---
                else if (strcmp(buffer, "/refuse") == 0) {
                    int sender_sd = clients[i].pending_sender_fd;
                    if (sender_sd > 0) {
                        char msg_to_sender[128];
                        snprintf(msg_to_sender, sizeof(msg_to_sender), "[SERVEUR] %s a refusé votre fichier.\n", clients[i].nickname);
                        
                        // Notification à l'expéditeur
                        send(sender_sd, msg_to_sender, strlen(msg_to_sender), 0);
                        
                        // Confirmation au receveur
                        send(sd, "[SERVEUR] Transfert annulé.\n", 28, 0);
                        
                        // Réinitialisation complète
                        clients[i].pending_sender_fd = -1;
                        memset(clients[i].pending_filename, 0, sizeof(clients[i].pending_filename));
                        
                        printf("[LOG] FICHIER : Refus de %s pour le transfert de FD %d\n", clients[i].nickname, sender_sd);
                    } else {
                        send(sd, "[SERVEUR] Aucune demande en attente.\n", 37, 0);
                    }
                }


             // --- 8. Déconnexion volontaire ---
                else if (strcmp(buffer, "/quit") == 0) {
                    char leave_msg[128];
                    snprintf(leave_msg, sizeof(leave_msg), "[Info] %s a quitté le chat.\n", clients[i].nickname);
                    
                    // 1. Prévenir tous les autres clients
                    broadcast(sd, leave_msg); 
                    
                    // 2. Message de courtoisie à l'utilisateur
                    send(sd, "[Server] : Au revoir !\n", 23, 0);
                    
                    printf("[LOG] QUIT : %s a quitté le serveur.\n", clients[i].nickname);

                    // Capture du salon courant avant nettoyage
                    char prev_room_q[ROOM_LEN];
                    strncpy(prev_room_q, clients[i].current_room, ROOM_LEN - 1);
                    prev_room_q[ROOM_LEN - 1] = '\0';

                    close(sd);
                    clients[i].fd = 0;
                    clients[i].file_peer = -1; // Sécurité supplémentaire
                    memset(clients[i].current_room, 0, ROOM_LEN);

                    // Supprimer la salle si elle est désormais vide
                    remove_room_if_empty(prev_room_q);
                    continue; 
                }
                
                // --- 9. MESSAGE PRIVÉ (MP) ---
                else if (strncmp(buffer, "/msg ", 5) == 0) {
                    char target_nick[NICK_LEN];
                    char message_content[BUFFER_SIZE];

                    if (sscanf(buffer + 5, "%s %[^\n]", target_nick, message_content) == 2) {
                        int found = 0;
                        for (int j = 0; j < MAX_CLIENTS; j++) {
                            if (clients[j].fd > 0 && strcmp(clients[j].nickname, target_nick) == 0) {
                                char formatted_msg[BUFFER_SIZE + 128];
                                
                                // A. Envoi au destinataire
                                snprintf(formatted_msg, sizeof(formatted_msg), "[MP de %s] : %s\n", clients[i].nickname, message_content);
                                send(clients[j].fd, formatted_msg, strlen(formatted_msg), 0);
                                
                                // B. ÉCHO à l'expéditeur (Pour qu'il voie son propre message)
                                char echo_msg[BUFFER_SIZE + 128];
                                snprintf(echo_msg, sizeof(echo_msg), "[MP à %s] : %s\n", target_nick, message_content);
                                send(sd, echo_msg, strlen(echo_msg), 0);
                                
                                found = 1;
                                break;
                            }
                        }
                        if (!found) {
                            send(sd, "[Server] : Utilisateur introuvable.\n", 37, 0);
                        } else {
                            printf("[LOG] MP : %s -> %s\n", clients[i].nickname, target_nick);
                        }
                    }
                }

               // --- 10. MESSAGE CHAT CLASSIQUE (Lobby ou Salon) ---
                else if (strlen(buffer) > 0) {
                    char chat_msg[BUFFER_SIZE + NICK_LEN + 32];
                    
                    if (strlen(clients[i].current_room) > 0) {
                        // Formatage pour un SALON : [NomSalon] Pseudo : Message
                        snprintf(chat_msg, sizeof(chat_msg), "[%s] %s : %.*s\n",
         clients[i].current_room, 
         clients[i].nickname, 
         (int)(sizeof(chat_msg) - 200), // On dit : "prend le buffer mais laisse 200 octets de marge"
         buffer);
                        // Diffusion uniquement aux membres du salon
                        multicast(sd, clients[i].current_room, chat_msg);
                    } 
                    else {
                        // Formatage pour le LOBBY : Pseudo : Message
                        snprintf(chat_msg, sizeof(chat_msg), "%s : %s\n", 
                                 clients[i].nickname, buffer);
                        
                        // Diffusion à tout le monde dans le Lobby
                        broadcast(sd, chat_msg);
                    }
                    
                    // Log sur la console du serveur pour le monitoring
                    printf("[CHAT] %s", chat_msg);
                }
            } // Fin du if (sd > 0 && FD_ISSET(sd, &readfds))
        } // Fin de la boucle for (int i = 0; i < MAX_CLIENTS; i++)
    } // Fin du while (1)
    
    close(server_fd);
    return 0;
}