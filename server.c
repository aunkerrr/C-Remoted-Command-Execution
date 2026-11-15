#include "common.h"

#define PAUSE_US 100000   // pause after a temporary accept error (100 ms)

typedef struct {
    int client_fd;
    char ip[INET_ADDRSTRLEN];
    char cmd[CLIENT_BUFFER_SIZE];
    int status; // command exit status
} client_ctx_t;

/* Server global status */
static volatile sig_atomic_t running = 1; // set to 0 by SIGINT/SIGTERM
static int active_clients = 0;
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;

/*
* Whitelist: For each allowed command, specify only the allowed short options
* and whether positional arguments are allowed (0 = none, 1 = any, 2 = only "+format").
* Long options (--xxx) are always rejected: options like "date -f file" or
* "hostname -F file" would otherwise allow reading arbitrary files.
 */
typedef struct {
    const char *name;
    const char *flags;
    int args;
} allowed_cmd_t;

static const allowed_cmd_t ALLOWED_COMMANDS[] __attribute__((unused)) = {
    { "ls", "alhRtrS1dFi", 1 },
    { "pwd", "", 0 },
    { "whoami", "", 0 },
    { "date", "u", 2 },
    { "uptime", "ps", 0 },
    { "hostname", "sfi", 0 },
    { "uname", "asnrvmpio", 0 },
    { "id", "ugGnr", 0 },
    { "df", "hTiaP", 1 },
    { "free", "hbkmgt", 0 },
    { "echo", "ne", 1 },
    { "ps", "aefuxAw", 1 },
    { NULL, NULL, 0 }
};

/* Prototypes */
static void handle_signal(int sig);
static void setup_signal_handlers(void);
static int create_listen_socket(const char *ip, int port);
static int validate_command(const char *cmd);
static int receive_command(int fd, char *cmd, size_t size);
static void execute_command(client_ctx_t *ctx);
static void *client_thread(void *arg);
static void release_slot(void);
static int send_str(int fd, const char *s);

/* ------------------------------------------------------------------ */

/*
* main: server entry point.
* 1. (safe build) Refuses to start as root and checks [port] [ip] arguments;
* 2. Installs signal handlers and creates the listening socket;
* 3. Main loop: accept4() -> Checks client limit (under mutex) ->
* Allocates the client context -> Creates a detached thread to serve it;
* 4. Upon arrival of SIGINT/SIGTERM, exits the loop, closes the listening socket, and
* waits (with a time limit) for any threads that are still active.
* The main thread never executes commands: it only accepts, so a slow client
* can't block others. If a step fails after accept (limit reached,
* calloc or pthread_create failed), the resource is released and the server continues.
*/
int main(int argc, char *argv[])
{
    int port = PORT;
    const char *bind_ip = DEFAULT_SERVER;

/* This block decides, at compile time, what the server does when it starts: it warns if it is the vulnerable version, or refuses to start as root if it is the safe one. */
#ifdef VULNERABLE
    fprintf(stderr, "*** ATTENZIONE: versione VOLUTAMENTE VULNERABILE (usare solo per i test della relazione) ***\n");
#else
    if (geteuid() == 0)
    {
        fprintf(stderr, "Error: do not run the server as a root.\n");
        return EXIT_FAILURE;
    }
#endif

    /* This block reads the arguments you started the server with (./server [port] [ip]) and checks that they are valid.*/
    if (argc > 3)
    {
        fprintf(stderr, "Use: %s [port] [ip_address]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc >= 2 && (port = parse_port(argv[1])) < 0)
    {
        fprintf(stderr, "Error: wrong port (%s). Allowed Values: 1-65535.\n", argv[1]);
        return EXIT_FAILURE;
    }
    if (argc == 3)
    {
        bind_ip = argv[2];
    }

    setup_signal_handlers();

    int server_fd = create_listen_socket(bind_ip, port);
    printf("\n --- The server is listening on: %s:%d ---\n", bind_ip, port);

    /*Accept loop*/
    while (running)
    {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        /* Creates a comms socket with accept4*/
        int new_socket = accept4(server_fd, (struct sockaddr *)&client_addr, &client_len, SOCK_CLOEXEC);
        if (new_socket < 0)
        {
            if (errno == EINTR || errno == ECONNABORTED)
            {
                continue;
            }
            if (errno == EBADF || errno == EINVAL || errno == ENOTSOCK)
            {
                perror("Fatal error during accept");
                break;
            }
            /* EMFILE, ENFILE, ENOBUFS, ENOMEM...: temporary errors, do not kill the server */
            perror("Temp error in the accept");
            usleep(PAUSE_US);
            continue;
        }

        /* reserves a slot for the new client, then builds the context the worker thread will use. */
        pthread_mutex_lock(&clients_lock);
        int accepted = (active_clients < MAX_CLIENTS);
        if (accepted) active_clients++;
        pthread_mutex_unlock(&clients_lock);

        if (!accepted)
        {
            send_str(new_socket, "Errore: server is full, retry later\n");
            close(new_socket);
            continue;
        }

        client_ctx_t *ctx = calloc(1, sizeof(*ctx)); // If the slot was reserved, the server allocates a client_ctx_t for the client
        if (ctx == NULL)
        {
            perror("Calloc error");
            close(new_socket);
            release_slot();
            continue;
        }
        ctx->client_fd = new_socket;
        inet_ntop(AF_INET, &client_addr.sin_addr, ctx->ip, sizeof(ctx->ip));

        /* Detached threads; SIGINT/SIGTERM blocked in the worker (only main handles them) */
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

        /* A new thread inherits the signal mask of the thread that creates it. The code blocks SIGINT and SIGTERM in the main thread just before pthread_create, so the worker starts with them blocked. */
        sigset_t block, old;
        sigemptyset(&block);
        sigaddset(&block, SIGINT);
        sigaddset(&block, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &block, &old);

        pthread_t tid;
        int rc = pthread_create(&tid, &attr, client_thread, ctx);

        pthread_sigmask(SIG_SETMASK, &old, NULL);
        pthread_attr_destroy(&attr);

        if (rc != 0)
        {
            fprintf(stderr, "Error pthread_create: %s\n", strerror(rc));
            close(new_socket);
            free(ctx);
            release_slot();
            continue;
        }
    }

    printf("\n- Terminating server...\n");
    close(server_fd);

    /* Waits for the still active threads */
    for (int i = 0; i < (RECV_TIMEOUT_SEC + CMD_TIMEOUT_SEC + 2) * 10; i++)
    {
        pthread_mutex_lock(&clients_lock);
        int n = active_clients;
        pthread_mutex_unlock(&clients_lock);
        if (n == 0) break;
        usleep(PAUSE_US);
    }
    return 0;
}

/* ------------------------------------------------------------------ */

/*
* handle_signal: SIGINT and SIGTERM handler.
* It simply sets the 'running' flag to 0 (of type sig_atomic_t, the only type
* safe to write to a handler). The rest of the shutdown is done by main.
 */
static void handle_signal(int sig)
{
    (void)sig;
    running = 0;
}

/*
 * setup_signal_handlers: Configures signals with sigaction().
* - SIGPIPE ignored: writing to a closed client causes send() with EPIPE to fail
* instead of terminating the entire server;
* - SIGINT/SIGTERM -> handle_signal, without SA_RESTART: this stops accept()
* (errno = EINTR) and the main loop can check 'running'.
 */
static void setup_signal_handlers(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);

    // SIGPIPE ignored: Send on a closed client returns EPIPE instead of killing the server.sa.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &sa, NULL) < 0)
    {
        ErrorManagement("sigaction SIGPIPE Error", -1);
    }

    // No SA_RESTART: so accept() is interrupted (EINTR) and the loop checks 'running'
    sa.sa_handler = handle_signal;
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0)
    {
        ErrorManagement("sigaction SIGINT/SIGTERM Errore ", -1);
    }
}

/*
* create_listen_socket: Creates the listening TCP socket and returns it.
* Sequence: socket() -> setsockopt(SO_REUSEADDR, to restart the server immediately without
* waiting for the TIME_WAIT) -> inet_pton() on the address -> bind() -> listen().
* SOCK_CLOEXEC prevents the descriptor from being inherited by processes launched by popen().
* In case of error, it prints the message with perror() and terminates the program: this is legal
* because it is only called at startup, before any clients exist.
 */
static int create_listen_socket(const char *ip, int port)
{
    int opt = 1;
    struct sockaddr_in address;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        ErrorManagement("Error occurred during socket creation", -1);
    }

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0)
    {
        ErrorManagement("Error occurred during socket configuration", fd);
    }

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &address.sin_addr) <= 0)
    {
        fprintf(stderr, "Error: IP Address not valid (%s)\n", ip);
        close(fd);
        exit(EXIT_FAILURE);
    }

    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0)
    {
        ErrorManagement("Error during binding", fd);
    }
    if (listen(fd, LISTEN_BACKLOG) < 0)
    {
        ErrorManagement("Errore durante il listen", fd);
    }
    return fd;
}

/*
* validate_command: Decides whether a received command can be executed (1) or not (0).
* 1. Rejects shell wildcards; | & $ \ < > ( ) ` ' " { } and control characters
* (so you can't chain a second command);
* 2. Breaks the command into words with strtok_r() (on a copy, because strtok modifies
* the string) and checks that the first one is in ALLOWED_COMMANDS;
* 3. Checks the other words: options (-x) must be short and among those
* allowed for that command (no "--xxx"); positional arguments are
* allowed only if the rule allows it.
* In the build, -DVULNERABLE always returns 1 (this is used to demonstrate command injection).
*/
static int validate_command(const char *cmd)
{
#ifdef VULNERABLE
    (void)cmd;
    return 1;
#else
    static const char FORBIDDEN[] = ";|&$\\<>()`'\"{}";

    for (const char *p = cmd; *p != '\0'; p++)
    {
        if (strchr(FORBIDDEN, *p) != NULL) return 0;
        if (iscntrl((unsigned char)*p) && *p != '\t') return 0;
    }

    char copy[CLIENT_BUFFER_SIZE];
    snprintf(copy, sizeof(copy), "%s", cmd);

    char *save = NULL;
    char *tok = strtok_r(copy, " \t", &save);
    if (tok == NULL) return 0;

    const allowed_cmd_t *rule = NULL;
    for (int i = 0; ALLOWED_COMMANDS[i].name != NULL; i++)
    {
        if (strcmp(tok, ALLOWED_COMMANDS[i].name) == 0)
        {
            rule = &ALLOWED_COMMANDS[i];
            break;
        }
    }
    if (rule == NULL) return 0;

    while ((tok = strtok_r(NULL, " \t", &save)) != NULL)
    {
        if (tok[0] == '-')
        {
            if (tok[1] == '\0' || tok[1] == '-') return 0;      /* "-" e "--xxx" not allowed */
            for (const char *f = tok + 1; *f != '\0'; f++)
            {
                if (strchr(rule->flags, *f) == NULL) return 0;
            }
        }
        else if (rule->args == 0 || (rule->args == 2 && tok[0] != '+'))
        {
            return 0;
        }
    }
    return 1;
#endif
}

/*
* receive_command: Reads the client's command from the socket, terminated by '\n'.
* Repeats recv() until it finds '\n', or the client exits (EOF), or
* the buffer is full. The loop is needed because TCP is a byte stream: a command can
* arrive broken up into multiple recv()s. Each search for '\n' looks only at the new bytes.
* Finally, terminates the string with '\0' and removes any '\r'.
* Returns the length of the command (0 = empty), -1 error, -2 too long,
* -3 timeout (SO_RCVTIMEO set in client_thread triggers).
 */
static int receive_command(int fd, char *cmd, size_t size)
{
    size_t len = 0;
    int found = 0, eof = 0;

    while (!found && !eof && len < size - 1)
    {
        ssize_t n = recv(fd, cmd + len, size - 1 - len, 0);
        if (n < 0)
        {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return -3;
            perror("Error during receive");
            return -1;
        }
        if (n == 0)
        {
            eof = 1;
            break;
        }
        char *nl = memchr(cmd + len, '\n', (size_t)n);
        if (nl != NULL)
        {
            len = (size_t)(nl - cmd);
            found = 1;
        }
        else
        {
            len += (size_t)n;
        }
    }

    if (!found && !eof)
    {
        return -2;   // full buffer without '\n'
    }

    cmd[len] = '\0';
    if (len > 0 && cmd[len - 1] == '\r')
    {
        cmd[--len] = '\0';
    }
    return (int)strlen(cmd);
}

/*
* execute_command: Executes the client command and sends its output back.
* Constructs "( timeout N <command> ) 2>&1": 'timeout' limits the duration to CMD_TIMEOUT_SEC
* seconds; the subshell with 2>&1 brings stdout and stderr into the same stream, so the client
* also sees error messages. Then popen(..., "r") opens a read pipe to the output
* and a fread() -> send_all() loop transmits it in chunks of CHUNK_BUFFER_SIZE bytes (suitable
* for very long output, without keeping it all in memory). If the send fails (client
* disappears), it aborts the loop. pclose() waits for the process and saves its exit status
* in ctx->status, which ends up in the log.
 */
static void execute_command(client_ctx_t *ctx)
{
    char full_cmd[CLIENT_BUFFER_SIZE + 64];

    // timeout limits duration; subshell ( ) applies 2>&1 to everything; stderr included in output
    int w = snprintf(full_cmd, sizeof(full_cmd), "( timeout %d %s ) 2>&1", CMD_TIMEOUT_SEC, ctx->cmd);
    if (w < 0 || (size_t)w >= sizeof(full_cmd))
    {
        send_str(ctx->client_fd, "Error: command too long\n");
        ctx->status = -1;
        return;
    }

    FILE *fp = popen(full_cmd, "r");
    if (fp == NULL)
    {
        send_str(ctx->client_fd, "Error: impossibile to execute the command\n");
        ctx->status = -1;
        return;
    }

    char buf[CHUNK_BUFFER_SIZE];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
    {
        if (send_all(ctx->client_fd, buf, n) < 0)
        {
            perror("Error occurred during send");
            break;
        }
    }
    ctx->status = pclose(fp);
}

/*
* client_thread: body of the thread serving ONE client (one per connection).
* 1. Sets SO_RCVTIMEO/SO_SNDTIMEO timeouts: a quiet or slow client doesn't keep the thread (and one of the slots) busy indefinitely;
* 2. receive_command() and handle anomalous outcomes (too long, timeout, empty),
* each with a message to the client and a log line;
* 3. validate_command(): if not allowed, it responds with "command not allowed";
* otherwise, execute_command();
* 4. Closes the socket, frees the context, and returns the slot with release_slot().
* Each thread works only on its own client_ctx_t (allocated by main): there is no shared data
* to protect, apart from the active_clients counter.
 */
static void *client_thread(void *arg)
{
    client_ctx_t *ctx = (client_ctx_t *)arg;

    /* Timeout: A silent or slow client does not block the thread forever*/
    struct timeval tv = { .tv_sec = RECV_TIMEOUT_SEC, .tv_usec = 0 };
    setsockopt(ctx->client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(ctx->client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    int len = receive_command(ctx->client_fd, ctx->cmd, sizeof(ctx->cmd));

    if (len == -2)
    {
        printf("- [%s] command too long: REJECTED\n", ctx->ip);
        send_str(ctx->client_fd, "Error: command too long\n");
    }
    else if (len == -3)
    {
        printf("- [%s] reception timeout\n", ctx->ip);
        send_str(ctx->client_fd, "Error: timeout waiting for command\n");
    }
    else if (len == 0)
    {
        printf("- [%s] empty command\n", ctx->ip);
        send_str(ctx->client_fd, "Error: empty command\n");
    }
    else if (len > 0)
    {
        printf("- [%s] command received: %s\n", ctx->ip, ctx->cmd);
        if (!validate_command(ctx->cmd))
        {
            printf("- [%s] command REJECTED (not allowed)\n", ctx->ip);
            send_str(ctx->client_fd, "Errore: command not allowed\n");
        }
        else
        {
            execute_command(ctx);
            printf("- [%s] command executed, exit status: %d\n", ctx->ip, ctx->status);
        }
    }

    close(ctx->client_fd);
    free(ctx);
    release_slot();
    return NULL;
}

/*
* release_slot: Decrements the counter of active clients under the mutex. Called at the end of the thread and on each main error path after the slot has been reserved.
 */
static void release_slot(void)
{
    pthread_mutex_lock(&clients_lock);
    active_clients--;
    pthread_mutex_unlock(&clients_lock);
}

/*
* send_str: Sends a C string to the client (send_all wrapper). Returns 0 or -1.
 */
static int send_str(int fd, const char *s)
{
    return send_all(fd, s, strlen(s));
}
