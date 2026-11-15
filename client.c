#include "common.h"

/*
* main: client, one command per execution.
* 1. Checks the <ip> <port> arguments;
* 2. Reads ONE line from stdin with fgets() (the prompt goes to stderr, so with a pipe
* "echo ls | ./client ..." on stdout, only the server's output remains); rejects
* empty or long commands and strips the trailing '\n';
* 3. socket() -> inet_pton() -> connect();
* 4. Sends command + '\n' with send_all() and calls shutdown(SHUT_WR): this only stops the
* write, so the server knows the command is finished but the client can still read;
* 5. A recv() loop prints everything until the server closes
* (recv returns 0), then close().
 */
int main(int argc, char *argv[])
{
    /*Argument error management*/
    if (argc != 3)
    {
        fprintf(stderr, "** WRONG ARGUMENTS **\n Use: %s <server IP address> <port>\n" "Example: %s 127.0.0.1 8080\n", argv[0], argv[0]);
        return EXIT_FAILURE;
    }

    
    const char *server_ip = argv[1];
    
    /*Port Parsing*/
    int server_port = parse_port(argv[2]);
    if (server_port < 0)
    {
        fprintf(stderr, "** Error: not a valid port (%s). Allowed values: 1-65535 **\n", argv[2]);
        return EXIT_FAILURE;
    }

    /* reads from the keyboard the command that the user wants to execute on the server and checks that it is valid before sending it.*/
    char cmd[CLIENT_BUFFER_SIZE];
    fprintf(stderr, "Comando da eseguire: ");
    if (fgets(cmd, sizeof(cmd), stdin) == NULL)
    {
        fprintf(stderr, "** Error: no command read from stdin **\n");
        return EXIT_FAILURE;
    }
    if (strchr(cmd, '\n') == NULL && strlen(cmd) == sizeof(cmd) - 1)
    {
        fprintf(stderr, "** Error: command is too long (max %d characters) **\n", CLIENT_BUFFER_SIZE - 2);
        return EXIT_FAILURE;
    }
    size_t len = strcspn(cmd, "\r\n");
    cmd[len] = '\0';
    if (len == 0)
    {
        fprintf(stderr, "** Error: empty command **\n");
        return EXIT_FAILURE;
    }

    /*Client socket creation*/
    int client_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (client_fd < 0)
    {
        ErrorManagement("** Error: socket creation failed", -1);
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons((uint16_t)server_port);

    /*converts the network address structure src in the af address family into a char string. */
    if (inet_pton(AF_INET, server_ip, &server_addr.sin_addr) <= 0)
    {
        fprintf(stderr, "** Error: IP address not valid (%s) **\n", server_ip);
        close(client_fd);
        return EXIT_FAILURE;
    }

    /*sets up a connection with a server*/
    if (connect(client_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
    {
        ErrorManagement("** Failed to connect", client_fd);
    }

    /* This block sends the command to the server and then signals that the client has finished writing */
    if (send_all(client_fd, cmd, len) < 0 || send_all(client_fd, "\n", 1) < 0)
    {
        perror("** Error: can't send");
        close(client_fd);
        return EXIT_FAILURE;
    }
    shutdown(client_fd, SHUT_WR);

    /* Receiving full output until server closes */
    char buf[CHUNK_BUFFER_SIZE];
    ssize_t n;
    while ((n = recv(client_fd, buf, sizeof(buf), 0)) != 0)
    {
        if (n < 0)
        {
            if (errno == EINTR) continue;
            perror("** Error: can't recieve");
            close(client_fd);
            return EXIT_FAILURE;
        }
        fwrite(buf, 1, (size_t)n, stdout);
    }
    fflush(stdout);

    close(client_fd);
    return EXIT_SUCCESS;
}
