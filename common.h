#ifndef COMMON_H
#define COMMON_H

/* Required for accept4() and SOCK_CLOEXEC: must be defined before any #include */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* Standard libraries */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#include <ctype.h>
#include <pthread.h>

/* Linux and POSIX System Calls */
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Net constants */
#define PORT 8080
#define DEFAULT_SERVER "127.0.0.1" // the server only listens locally (see README)
#define LISTEN_BACKLOG 10

/* Server limits */
#define MAX_CLIENTS 16 // maximum number of clients served simultaneously
#define RECV_TIMEOUT_SEC 30 // timeout waiting for command from client
#define CMD_TIMEOUT_SEC 10 // maximum execution time of a command

/* Buffer Dimensions */
#define CLIENT_BUFFER_SIZE 1024 // Maximum size of the command sent by the client (including '\n')
#define CHUNK_BUFFER_SIZE 4096 // Block size for reading output from popen() and sending it

/*
* send_all: Send exactly len bytes. send() may send fewer than requested.
* (network buffer full): The loop restarts where it left off. Retries if the
* call is interrupted by a signal (EINTR). MSG_NOSIGNAL avoids SIGPIPE.
* Returns 0 if successful, -1 if an error occurs (e.g., client disconnected, send timeout).
*/
static inline int send_all(int sockfd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t sent = 0;

    while (sent < len)
    {
        ssize_t n = send(sockfd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0)
        {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/*
* parse_port: Converts a string to a port number. Use strtol() instead of atoi()
* to catch errors: reject empty strings, strings with characters after the number
* ("80a"), out-of-range strings, or overflow strings. Returns 1-65535 or -1.
*/
static inline int parse_port(const char *s)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);

    if (errno != 0 || end == s || *end != '\0' || v < 1 || v > 65535)
    {
        return -1;
    }
    return (int)v;
}

/*
* ErrorManagement: Handling fatal errors. Prints the message followed by the
* errno (perror) description, closes the descriptor if valid, and exits with
* EXIT_FAILURE. Use only in main/startup: exit() in a client thread
* would kill the entire server (that's why threads handle errors themselves).
 */
static inline void ErrorManagement(const char *messaggio, int fd)
    __attribute__((noreturn));

static inline void ErrorManagement(const char *messaggio, int fd)
{
    perror(messaggio);
    if (fd >= 0) close(fd);
    exit(EXIT_FAILURE);
}

#endif
