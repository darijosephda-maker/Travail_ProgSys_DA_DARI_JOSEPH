#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <libgen.h>

#define BUFFER_SIZE 4096

// (le dernier fichier demandé sera mémorisé dans main pour éviter le shadowing)

// --- INTERFACE GRAPHIQUE TERMINAL ---
void print_prompt() {
    printf("%%> ");
    fflush(stdout);
}

void clear_line() {
    printf("\33[2K\r"); // Efface la ligne actuelle et revient au début
}

/// --- LOGIQUE D'ENVOI (Émetteur V5 PRO) ---
void send_file_content(int socket_fd, char *filename) {
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        clear_line();
        printf("[Erreur] Impossible d'ouvrir '%s'.\n", filename);
        /* Notify server by sending a 0-length header so the receiver won't hang */
        unsigned char zero_header[8] = {0};
        send(socket_fd, zero_header, 8, 0);
        return;
    }

    char file_buffer[BUFFER_SIZE];
    int bytes_read;
    long total_sent = 0;

    clear_line();
    printf("[Système] Début du transfert : %s\n", filename);

    // Compute file size and send an 8-byte big-endian length header first
    fseeko(fp, 0, SEEK_END);
    unsigned long long filesize = (unsigned long long)ftello(fp);
    rewind(fp);

    unsigned char size_header[8];
    for (int i = 7; i >= 0; --i) { size_header[i] = (unsigned char)(filesize & 0xFFULL); filesize >>= 8; }
    // send original filesize (we reconstructed filesize variable), but keep total_sent separate
    // Recompute filesize from header for safety on remote
    if (send(socket_fd, size_header, 8, 0) == -1) {
        perror("\n[Erreur] Échec durant l'envoi de la taille");
        fclose(fp);
        return;
    }

    // Boucle de lecture et d'envoi binaire
    // Rewind to start sending data
    rewind(fp);
    while ((bytes_read = fread(file_buffer, 1, BUFFER_SIZE, fp)) > 0) {
        if (send(socket_fd, file_buffer, bytes_read, 0) == -1) {
            perror("\n[Erreur] Échec durant l'envoi");
            break;
        }
        total_sent += bytes_read;
        // Mise à jour de la progression sur la même ligne (\r)
        printf("\r[Système] Progression : %ld octets envoyés...", total_sent);
        fflush(stdout);
    }

    fclose(fp);

    printf("\n[Système] Transfert réussi (%ld octets).\n", total_sent);
}

// --- RÉCEPTION SÉCURISÉE (Version V5 PRO finale) ---
void receive_file_content(int socket_fd, char *original_name) {
    char save_name[256];
    
    // --- GESTION MULTI-OS DES CHEMINS (Linux '/' et Windows '\') ---
    char *filename_only = strrchr(original_name, '/');
    char *win_filename = strrchr(original_name, '\\');
    
    // On prend le séparateur le plus à droite
    if (win_filename > filename_only) filename_only = win_filename;
    
    if (filename_only == NULL) {
        filename_only = original_name; // Nom déjà pur
    } else {
        filename_only++; // On saute le slash ou l'anti-slash
    }

    // On construit le nom local pour éviter d'écraser un fichier existant
    /* Conserver le nom original (basename). Si un fichier du même nom existe,
       ajouter un suffixe numérique avant l'extension pour éviter l'écrasement. */
    char base[256]; char ext[64];
    char *dot = strrchr(filename_only, '.');
    if (dot != NULL) {
        size_t base_len = dot - filename_only;
        if (base_len >= sizeof(base)) base_len = sizeof(base) - 1;
        strncpy(base, filename_only, base_len);
        base[base_len] = '\0';
        strncpy(ext, dot, sizeof(ext) - 1);
        ext[sizeof(ext)-1] = '\0';
    } else {
        strncpy(base, filename_only, sizeof(base) - 1);
        base[sizeof(base)-1] = '\0';
        ext[0] = '\0';
    }

    /* Tentative sûre : construire base+ext en s'assurant qu'on ne déborde pas save_name.
       Si nécessaire, on tronque la partie 'base' pour laisser la place à l'extension
       et éventuellement au suffixe numérique. */
    size_t avail = sizeof(save_name) - 1;
    size_t ext_len = strlen(ext);

    /* Toujours composer via %.*s en limitant explicitement la partie 'base' */
    size_t copy_base_len_init = (avail > ext_len) ? (avail - ext_len) : 0;
    snprintf(save_name, sizeof(save_name), "%.*s%s", (int)copy_base_len_init, base, ext);

    int copy_index = 1;
    while (access(save_name, F_OK) == 0) {
        /* Construire un suffixe (par ex. _1) et recomposer en s'assurant encore du découpage */
        char suffix[32];
        snprintf(suffix, sizeof(suffix), "_%d", copy_index);
        size_t suffix_len = strlen(suffix);

        size_t copy_base_len = (avail > (suffix_len + ext_len)) ? (avail - (suffix_len + ext_len)) : 0;
        snprintf(save_name, sizeof(save_name), "%.*s%s%s", (int)copy_base_len, base, suffix, ext);

        copy_index++;
    }

    FILE *fp = fopen(save_name, "wb");
    if (fp == NULL) {
        clear_line();
        perror("[Erreur] Impossible de créer le fichier local");
        return;
    }

    char file_buffer[BUFFER_SIZE];
    long total_received = 0;

    clear_line();
    printf("[Système] Réception en cours : %s\n", save_name);

    /* New protocol: first receive an 8-byte big-endian file size header, then read exactly that many bytes. */
    unsigned char size_header[8];
    int got = 0;
    while (got < 8) {
        int r = recv(socket_fd, size_header + got, 8 - got, 0);
        if (r <= 0) {
            printf("\n[Erreur] Le flux s'est interrompu prématurément lors de la lecture de la taille.\n");
            fclose(fp);
            return;
        }
        got += r;
    }

    unsigned long long filesize = 0ULL;
    for (int i = 0; i < 8; i++) filesize = (filesize << 8) | (unsigned long long)size_header[i];

    long remaining = (long)filesize;
    while (remaining > 0) {
        int to_read = (remaining > BUFFER_SIZE) ? BUFFER_SIZE : remaining;
        int r = recv(socket_fd, file_buffer, to_read, 0);
        if (r <= 0) {
            printf("\n[Erreur] Le flux s'est interrompu prématurément pendant la réception du fichier.\n");
            break;
        }
        fwrite(file_buffer, 1, r, fp);
        total_received += r;
        remaining -= r;
        printf("\r[Système] Octets reçus : %ld...", total_received);
        fflush(stdout);
    }
    
    fclose(fp);
    clear_line();
    printf("[Système] Fichier enregistré : %s (%ld octets)\n", save_name, total_received);
}

// --- PROGRAMME PRINCIPAL ---
int main(int argc, char *argv[]) {
    if (argc != 3) {
        printf("Usage : %s <IP_address> <port_number>\n", argv[0]);
        exit(1);
    }

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in serv_addr;
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(atoi(argv[2]));
    inet_pton(AF_INET, argv[1], &serv_addr.sin_addr);

    if (connect(sock, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("Connexion échouée"); 
        return 1;
    }

    // --- AFFICHAGE DU MENU (V5 PRO) ---
    printf("--- Client Chat V5 PRO Connecté ---\n");
    printf("Profil   : /nick <nom>, /quit\n");
    printf("Salons   : /create <nom>, /join <nom>, /leave, /rooms\n");
    printf("Messages : /msg <nom> <msg>, ou texte direct pour le salon\n");
    printf("Fichiers : /send <nom_dest> <nom_fichier>, /accept, /refuse\n");
    printf("Astuce   : Tapez /rooms pour afficher les salons disponibles.\n");
    printf("Tapez /roominfo <nom> pour voir la liste des membres d'une salle.\n\n");
    
    print_prompt();

        fd_set readfds;
        char buffer[BUFFER_SIZE];
        char last_requested_file[128] = ""; // Pour mémoriser le fichier à envoyer

        while (1) {
        FD_ZERO(&readfds);
        FD_SET(0, &readfds);      // Surveiller le clavier
        FD_SET(sock, &readfds);   // Surveiller le serveur

        // Multiplexage avec select
        if (select(sock + 1, &readfds, NULL, NULL, NULL) < 0) break;

        // --- 1. RÉCEPTION DE DONNÉES DU SERVEUR ---
        if (FD_ISSET(sock, &readfds)) {
            memset(buffer, 0, BUFFER_SIZE);
            int n = recv(sock, buffer, BUFFER_SIZE - 1, 0);
            
            if (n <= 0) { 
                clear_line();
                printf("Le serveur s'est deconnecté\n");
                printf("Connexion terminée!\n");
                break; 
            }
            buffer[n] = '\0';

            clear_line();
            
            // --- LOGIQUE DE TRANSFERT DE FICHIERS (SIGNAUX V5 PRO) ---
            if (strcmp(buffer, "START_SENDING") == 0) {
                send_file_content(sock, last_requested_file);
            } 
            else if (strncmp(buffer, "START_RECEIVING:", 16) == 0) {
                receive_file_content(sock, buffer + 16);
            }
            else {
                printf("%s", buffer);
            }
            print_prompt();
        }

        // --- 2. ENVOI DE DONNÉES (CLAVIER) ---
        if (FD_ISSET(0, &readfds)) {
            if (fgets(buffer, BUFFER_SIZE, stdin) != NULL) {
                buffer[strcspn(buffer, "\n")] = 0; // Enlever le \n

                if (strlen(buffer) == 0) {
                    print_prompt();
                    continue;
                }

                // GESTION DU /SEND : On mémorise le fichier AVANT d'envoyer la commande
                if (strncmp(buffer, "/send ", 6) == 0) {
                    char target[32], file_path[128];
                    if (sscanf(buffer + 6, "%s %127s", target, file_path) == 2) {
                        if (access(file_path, F_OK) != -1) {
                            strncpy(last_requested_file, file_path, sizeof(last_requested_file) - 1);
                        } else {
                            printf("[Erreur] Fichier introuvable : %s\n", file_path);
                            print_prompt();
                            continue;
                        }
                    } else {
                        printf("[Erreur] Usage : /send <pseudo> <chemin_fichier>\n");
                        print_prompt();
                        continue;
                    }
                }

                // Envoi normal (chat ou autres commandes)
                send(sock, buffer, strlen(buffer), 0);
                if (strcmp(buffer, "/quit") == 0) break;

                // On ne réaffiche le prompt que si on n'est pas en attente d'un fichier
                if (strcmp(buffer, "/accept") != 0) {
                    print_prompt();
                }
            }
        }
    } // Fin de la boucle while(1)

    // Sortie propre de l'application
    clear_line();
    printf("[Système] Fermeture de la connexion.\n");
    close(sock);
    return 0;
}