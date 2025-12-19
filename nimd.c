#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/socket.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <netdb.h>
#include <signal.h>
#include <errno.h>
#include <poll.h>
#include "network.h"

#define QUEUE_SIZE 8

struct player
{
    char *name;
    int sock;
    int status; // 0 = waiting, 1 = playing
    pid_t pid;
    struct player *next;
} typedef player;

void remove_player(player **head, int sock);
void sendError(int sock, int err_code);
void init_game(int socks[], char *names[], struct sockaddr *rem, socklen_t rem_len);
int player_move(int sock, int *board, int boardlen, struct sockaddr *rem, socklen_t rem_len);
void checkGameOver(int board[], int length, int *active_GAME);
void broadcast(int socks[], char *message, int length);
void terminate(int socks[], char *names[]);

player *all_players = NULL;

volatile int active = 1;

int invalidSocket(int sock)
{
    struct pollfd pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;
    int ret = poll(&pfd, 1, 0);

    if (ret < 0)
        return 1; // Error
    if (ret == 0)
        return 0; // Valid (no events)

    if (pfd.revents & POLLIN)
    {
        char buffer[1];
        recv(sock, buffer, 1, MSG_PEEK | MSG_DONTWAIT);
        return 1;
    }
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
        return 1; // Error events

    return 0;
}

void handler(int signum)
{
    active = 0;
}
void reap(int signum)
{
    int pid;
    // repeatedly wait until all zombies are reaped
    do
    {
        pid = waitpid(-1, NULL, WNOHANG);

        if (pid > 0)
        {
            player *current = all_players;
            player *next;
            while (current != NULL)
            {
                next = current->next;
                if (current->pid == pid)
                    remove_player(&all_players, current->sock);
                current = next;
            }
        }

    } while (pid > 0);
}
void install_handlers(void)
{
    struct sigaction act;
    act.sa_handler = handler;
    sigemptyset(&act.sa_mask);
    sigaddset(&act.sa_mask, SIGINT);
    sigaddset(&act.sa_mask, SIGHUP);
    sigaddset(&act.sa_mask, SIGTERM);
    act.sa_flags = 0;
    sigaction(SIGINT, &act, NULL);
    sigaction(SIGHUP, &act, NULL);
    sigaction(SIGTERM, &act, NULL);

    act.sa_handler = reap;
    sigemptyset(&act.sa_mask);
    act.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &act, NULL);
}
#define BUFSIZE 256
#define HOSTSIZE 100
#define PORTSIZE 10

int TOTALPLAYERS = 0;
void add_player(player **head, char *name, int sock)
{
    player *new_player = (player *)malloc(sizeof(player));
    new_player->name = strdup(name);
    new_player->sock = sock;
    new_player->next = *head;
    new_player->status = 0; // start waiting
    new_player->pid = -1;
    *head = new_player;
    TOTALPLAYERS++;
}
void remove_player(player **head, int sock)
{
    player *current = *head;
    player *previous = NULL;
    while (current != NULL)
    {
        if (current->sock == sock)
        {
            if (previous == NULL)
            {
                *head = current->next;
            }
            else
            {
                previous->next = current->next;
            }
            free(current->name);
            free(current);
            TOTALPLAYERS--;
            return;
        }
        previous = current;
        current = current->next;
    }
}
int init_player(int sock, player **head, struct sockaddr *rem, socklen_t rem_len)
{
    char buf[BUFSIZE + 1], host[HOSTSIZE], port[PORTSIZE];
    int bytes, error;
    error = getnameinfo(rem, rem_len, host, HOSTSIZE, port, PORTSIZE,
                        NI_NUMERICSERV);
    if (error)
    {
        fprintf(stderr, "getnameinfo: %s\n", gai_strerror(error));
        strcpy(host, "??");
        strcpy(port, "??");
    }
    printf("Connection from %s:%s\n", host, port);
    while (active && (bytes = read(sock, buf, BUFSIZE)) > 0)
    {
        buf[bytes] = '\0';
        printf("[%s:%s] read %d bytes %s\n", host, port, bytes, buf);

        int protocol_version;
        int message_length;
        char message_type[5];
        int fields = sscanf(buf, "%d|%02d|%4s", &protocol_version, &message_length, message_type);

        printf("Parsed message: protocol_version=%d, message_length=%d, message_type=%s, fields=%d\n",
               protocol_version, message_length, message_type, fields);

        if (fields != 3)
        {
            sendError(sock, 10);
            return -1;
        }
        if (!(isdigit(protocol_version) == 0 && isdigit(message_length) == 0))
        {
            sendError(sock, 10);
            return -1;
        }

        if (strcmp(message_type, "OPEN") == 0)
        {
            int k = 0;
            int i = 0;
            while (buf[i] != '\0' && k < 3)
            {
                if (buf[i] == '|')
                    k++;
                i++;
            }
            char *name = &buf[i];
            char *end = strchr(name, '|');
            if (end != NULL)
                *end = '\0';

            // printf("Handling OPEN message for player: %s\n", name);

            if (strlen(name) > 72)
            {
                sendError(sock, 21); // name too long
                return -1;
            }
            char response[20];
            snprintf(response, sizeof(response), "%d|%02d|WAIT|", protocol_version, 5);
            write(sock, response, strlen(response));

            player *curr2 = *head;
            while (curr2 != NULL)
            {

                if (curr2->status == 1 && strcmp(curr2->name, name) == 0)
                {
                    sendError(sock, 22);
                    return -1;
                }
                curr2 = curr2->next;
            }

            add_player(head, name, sock);
            return 0;
        }
        else if (strcmp(message_type, "MOVE") == 0)
        {
            sendError(sock, 24); // not playing
            return -1;
        }
    }
    sendError(sock, 10); // invalid message
    return -1;
}

int main(int argc, char **argv)
{

    int socks[2] = {-1, -1};
    char *names[2] = {NULL, NULL};

    struct sockaddr_storage remote_host;
    socklen_t remote_host_len;
    char *service = argc == 2 ? argv[1] : "15000";
    install_handlers();
    int listener = open_listener(service, QUEUE_SIZE);
    if (listener < 0)
        exit(EXIT_FAILURE);
    printf("Listening for incoming connections on %s\n", service);

    while (active)
    {

        remote_host_len = sizeof(remote_host);
        int sock = accept(listener,
                          (struct sockaddr *)&remote_host,
                          &remote_host_len);
        if (sock < 0)
        {
            perror("accept");
            continue;
        }

        int success = init_player(sock, &all_players, (struct sockaddr *)&remote_host, remote_host_len);

        printf("ACCEPTED %d\n\n", sock);

        if (success == -1)
            continue; // sock should be closed in init_player on error

        player *r = all_players;
        while (r != NULL)
        {
            if (invalidSocket(r->sock))
            {
                printf("Removing disconnected player: %s\n", r->name);
                remove_player(&all_players, r->sock);
                r = all_players;
                continue;
            }
            r = r->next;
        }

        player *curr = all_players;
        int player1 = 0;
        int player2 = 0;
        while (curr != NULL)
        {
            if (curr->status == 0 && player1 == 0)
            {
                player1 = 1;
                socks[0] = curr->sock;
                names[0] = strdup(curr->name);
            }
            else if (curr->status == 0 && player2 == 0 && curr->sock != socks[0])
            {

                if (strcmp(names[0], curr->name) == 0)
                {
                    curr = curr->next;
                    continue;
                }

                player2 = 1;
                socks[1] = curr->sock;
                names[1] = strdup(curr->name);
            }

            if (player1 && player2)
                break;
            curr = curr->next;
        }

        if (player1 && player2)
        {
            printf("Both players connected. Starting the game...\n");

            printf("IN GAME: %d, %d\n", socks[0], socks[1]);

            player *curr = all_players;
            while (curr != NULL)
            {
                if (curr->sock == socks[0] || curr->sock == socks[1])
                    curr->status = 1; // playing
                curr = curr->next;
            }

            pid_t pid = fork();

            if (pid > 0)
            {
                player1 = 0;
                player2 = 0;

                player *curr = all_players;
                while (curr != NULL)
                {
                    if (curr->sock == socks[0] || curr->sock == socks[1])
                        curr->pid = pid;
                    curr = curr->next;
                }

                for (int i = 0; i < 2; i++)
                    if (names[i] != NULL)
                    {
                        free(names[i]);
                        names[i] = NULL;
                    }

                close(socks[0]);
                close(socks[1]);
            }
            else if (pid == 0)
            {
                close(listener);
                init_game(socks, names, (struct sockaddr *)&remote_host, remote_host_len);
                exit(EXIT_SUCCESS);
            }
            else
            {
                terminate(socks, names);
                socks[0] = -1;
                socks[1] = -1;
                player1 = 0;
                player2 = 0;
                continue;
            }
        }

        if (player1 && !player2)
        {
            if (names[0] != NULL)
                free(names[0]);
            names[0] = NULL;
            socks[0] = -1;
        }
    }
    puts("Shutting down");

    close(listener);

    player *ptr = all_players;
    while (ptr != NULL)
    {
        player *temp = ptr;
        ptr = ptr->next;
        close(temp->sock);
        free(temp->name);
        free(temp);
    }

    // free most recent ones
    for (int i = 0; i < 2; i++)
        if (socks[i] != -1)
            close(socks[i]);

    for (int i = 0; i < 2; i++)
        if (names[i] != NULL)
            free(names[i]);

    return EXIT_SUCCESS;
}

int player_move(int sock, int *board, int boardlen, struct sockaddr *rem, socklen_t rem_len)
{
    char buf[BUFSIZE + 1], host[HOSTSIZE], port[PORTSIZE];
    int bytes, error;
    error = getnameinfo(rem, rem_len, host, HOSTSIZE, port, PORTSIZE,
                        NI_NUMERICSERV);
    if (error)
    {
        fprintf(stderr, "getnameinfo: %s\n", gai_strerror(error));
        strcpy(host, "??");
        strcpy(port, "??");
    }
    if (active && (bytes = read(sock, buf, BUFSIZE)) > 0)
    {
        buf[bytes] = '\0';
        int protocol_version;
        int message_length;
        char message_type[5];
        int ind;
        int amt;
        sscanf(buf, "%d|%02d|%4s|%d|%d", &protocol_version, &message_length, message_type, &ind, &amt);

        if (strcmp(message_type, "MOVE") == 0)
        {
            if (ind < 0 || ind >= 5)
                sendError(sock, 32);
            else if (amt <= 0 || amt > board[ind])
                sendError(sock, 33);
            else
            {

                if (ind < 0 || ind >= boardlen)
                {
                    sendError(sock, 32);
                    return -1;
                }
                if (amt <= 0 || amt > board[ind])
                {
                    sendError(sock, 33);
                    return -1;
                }

                board[ind] -= amt;
                if (board[ind] < 0)
                    board[ind] = 0;
            }
            return 0;
        }
        else if (strcmp(message_type, "OPEN") == 0)
        {
            sendError(sock, 23); // already open
            return -1;
        }
        else
        {
            printf("Unknown message type: %s\n", message_type);
            return -1;
        }
    }
    if (bytes == 0)
    {
        printf("[%s:%s] got EOF\n", host, port); // trigger forfeit
        return 1;
    }
    return -1;
}
void init_game(int socks[], char *names[], struct sockaddr *rem, socklen_t rem_len)
{
    printf("Game initialized between Player 1 and Player 2!\n");
    int active_GAME = 1;

    int boardlen = 5;
    int board[] = {5, 5, 5, 5, 5};

    char p1msgBuf[128];
    char p2msgBuf[128];
    snprintf(p1msgBuf, sizeof(p1msgBuf), "0|%02ld|NAME|1|%s|", strlen(names[1]) + 8, names[1]);
    snprintf(p2msgBuf, sizeof(p2msgBuf), "0|%02ld|NAME|2|%s|", strlen(names[0]) + 8, names[0]);

    write(socks[0], p1msgBuf, strlen(p1msgBuf));
    write(socks[1], p2msgBuf, strlen(p2msgBuf));

    int turn = 0;
    int ff = 0;
    while (active && active_GAME)
    {
        char announcement[128];

        char boardStr[64] = {0}; // assumes single digit board values
        for (int i = 0; i < boardlen; i++)
            sprintf(&boardStr[strlen(boardStr)], "%d ", board[i]);
        boardStr[strlen(boardStr) - 1] = '\0';

        snprintf(announcement, sizeof(announcement), "0|%02ld|PLAY|%d|%s|", 8 + strlen(boardStr), turn + 1, boardStr);
        write(socks[turn], announcement, strlen(announcement));

        struct pollfd pfds[2];
        pfds[0].fd = socks[0];
        pfds[0].events = POLLIN;
        pfds[1].fd = socks[1];
        pfds[1].events = POLLIN;

        int res = poll(&pfds, 2, -1);
        if (res < 0)
            break;

        int p1_ready = (pfds[0].revents & POLLIN) != 0;
        int p2_ready = (pfds[1].revents & POLLIN) != 0;

        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL) || pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            ff = 1;
            turn = (turn + 1) % 2;
            break;
        }

        if (p1_ready && turn != 0)
        {
            char waste[BUFSIZE];
            int b = read(socks[0], waste, BUFSIZE);
            if (b <= 0)
            {
                ff = 1;
                turn = (turn + 1) % 2;
                break;
            }
            sendError(socks[0], 31); // impatient
            p1_ready = 0;
        }
        if (p2_ready && turn != 1)
        {
            char waste[BUFSIZE];
            int b = read(socks[1], waste, BUFSIZE);
            if (b <= 0)
            {
                ff = 1;
                turn = (turn + 1) % 2;
                break;
            }
            sendError(socks[1], 31); // impatient
            p2_ready = 0;
        }

        if ((turn == 0 && !p1_ready) || (turn == 1 && !p2_ready))
            continue;

        int moveStatus = player_move(socks[turn], board, boardlen, rem, rem_len); // 0 = success, 1 = forfeit, -1 = error

        if (moveStatus == 1)
        {
            ff = 1;
            turn = (turn + 1) % 2;
            break;
        }

        if (moveStatus == -1)
            continue;

        checkGameOver(board, boardlen, &active_GAME);

        if (active_GAME)
            turn = (turn + 1) % 2;
    }

    char boardStrFinal[64] = {0}; // assumes single digit board values
    for (int i = 0; i < boardlen; i++)
        sprintf(&boardStrFinal[strlen(boardStrFinal)], "%d ", board[i]);
    boardStrFinal[strlen(boardStrFinal) - 1] = '\0';

    char endMessage[128];
    if (ff == 0)
        snprintf(endMessage, sizeof(endMessage), "0|%02d|OVER|%d|%s||", 18, turn + 1, boardStrFinal);
    else
        snprintf(endMessage, sizeof(endMessage), "0|%02d|OVER|%d|%s|FORFEIT|", 25, (turn + 1) % 2 + 1, boardStrFinal);

    broadcast(socks, endMessage, strlen(endMessage));
    terminate(socks, names);
}
void checkGameOver(int board[], int length, int *active_GAME)
{
    *active_GAME = 0;
    for (int i = 0; i < length; i++)
        if (board[i] > 0)
        {
            *active_GAME = 1;
            return;
        }
}
void broadcast(int socks[], char *message, int length)
{
    for (int i = 0; i < 2; i++)
        if (socks[i] != -1)
            write(socks[i], message, length);
}
void terminate(int socks[], char *names[])
{
    for (int i = 0; i < 2; i++)
        if (socks[i] != -1)
            close(socks[i]);

    for (int i = 0; i < 2; i++)
        if (names[i])
            free(names[i]);
}
void sendError(int sock, int err_code)
{
    char buf[BUFSIZE];
    int lenmsg;
    const char *err_msg;
    int closeSock = 0;
    switch (err_code)
    {
    case 10:
        err_msg = "Invalid Message";
        closeSock = 1;
        break;
    case 21:
        err_msg = "Long Name";
        closeSock = 1;
        break;
    case 22:
        err_msg = "Already Playing";
        closeSock = 1;
        break;
    case 23:
        err_msg = "Already Open";
        closeSock = 1;
        break;
    case 24:
        err_msg = "Not Playing";
        closeSock = 1;
        break;
    case 31:
        err_msg = "Impatient";
        break;
    case 32:
        err_msg = "Pile Index";
        break;
    case 33:
        err_msg = "Quantity";
        break;
    default:
        err_msg = "Unknown Error";
    }
    lenmsg = strlen(err_msg) + 6;
    snprintf(buf, sizeof(buf), "0|%02d|FAIL|%s|", lenmsg, err_msg);
    write(sock, buf, strlen(buf));

    if (closeSock)
        close(sock);
}