#include <sys/socket.h> // socket APIs
#include <netinet/in.h> // sockaddr_in
#include <arpa/inet.h>  // inet_ntop
#include <unistd.h>     // open, close
#include <pthread.h>    // pthread_create
#include <netdb.h>      // getnameinfo
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>     // malloc, calloc, free

#include "helpers/base64.h"
#include "helpers/sha1.h"
#include "../tools/helpers.h"

#include "ews.h"

static pthread_mutex_t ews_timer_count_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t ws_connections_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t http_connections_mutex = PTHREAD_MUTEX_INITIALIZER;

typedef struct ews_timer_args
{
    int interval_ms;
    int repeat;
    void (*fn)(void *);
    void *arg;
} ews_timer_args;

static int ews_timer_count = 0;

#define BACKLOG 10             // number of pending connections queue will hold
#define REQUEST_SIZE 1024 * 8  // request buffer size
#define RESPONSE_SIZE 1024 * 8 // response buffer size

#define WEB_ROOT "resources" // Root directory for static files
#define PORT 8080            // port number to listen on

/**
 * @brief Handshake accept message.
 */
#define WS_HS_ACCEPT                       \
    "HTTP/1.1 101 Switching Protocols\r\n" \
    "Upgrade: websocket\r\n"               \
    "Connection: Upgrade\r\n"              \
    "Sec-WebSocket-Accept: "

/**
 * @brief Handshake accept message length.
 */
#define WS_HS_ACCLEN 130

/**
 * @brief WebSocket key length.
 */
#define WS_KEY_LEN 24

/**
 * @brief Magic string length.
 */
#define WS_MS_LEN 36

/**
 * @brief Accept message response length.
 */
#define WS_KEYMS_LEN (WS_KEY_LEN + WS_MS_LEN)

/**
 * @brief Magic string.
 */
#define MAGIC_STRING "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

int force_exit = 0;

static void getMimeType(char *file, char *mime, size_t mime_len)
{
    const char *type = "text/html";
    const char *dot = strrchr(file, '.');

    if (dot)
    {
        if (strcmp(dot, ".html") == 0)
            type = "text/html";
        else if (strcmp(dot, ".css") == 0)
            type = "text/css";
        else if (strcmp(dot, ".js") == 0)
            type = "application/js";
        else if (strcmp(dot, ".jpg") == 0)
            type = "image/jpeg";
        else if (strcmp(dot, ".png") == 0)
            type = "image/png";
        else if (strcmp(dot, ".gif") == 0)
            type = "image/gif";
    }

    strncpy(mime, type, mime_len - 1);
    mime[mime_len - 1] = '\0';
}

static void getTimeString(char *buf)
{
    time_t now = time(0);
    struct tm tm = *gmtime(&now);
    strftime(buf, sizeof buf, "%a, %d %b %Y %H:%M:%S %Z", &tm);
}

static void send200(int clientSocket, char *data_buffer, int data_buffer_length, char *content_type)
{
    // generate HTTP response header
    char resHeader[2048];

    // get current time
    char timeBuf[100];
    getTimeString(timeBuf);

    // Header value
    sprintf(resHeader, "HTTP/1.1 200 OK\r\nDate: %s\r\nContent-Type: %s\r\n\n", timeBuf, content_type);
    int headerSize = strlen(resHeader);

    // Allocates memory for response buffer and copies response header and file contents to it
    char *resBuffer = (char *)calloc(1, data_buffer_length + headerSize);
    strcpy(resBuffer, resHeader);

    // Copy contents to response buffer padded by headerSize
    memcpy(resBuffer + headerSize, data_buffer, data_buffer_length);

    send(clientSocket, resBuffer, data_buffer_length + headerSize, 0);
    free(resBuffer);
}

static void send400(int clientSocket)
{
    const char response[] = "HTTP/1.1 400 Bad Request\r\n\n";
    send(clientSocket, response, strlen(response), 0);
}

static void send404(int clientSocket)
{
    const char response[] = "HTTP/1.1 404 Not Found\r\n\n";
    send(clientSocket, response, strlen(response), 0);
}

static void send500(int clientSocket)
{
    const char response[] = "HTTP/1.1 500 Internal Server Error\r\n\n";
    send(clientSocket, response, strlen(response), 0);
}

static void send_ws(int clientSocket, char *data_buffer, int data_buffer_length)
{
    // Allocates memory for response buffer and copies response header and file contents to it
    char *resBuffer = (char *)calloc(1, data_buffer_length);
    memcpy(resBuffer, data_buffer, data_buffer_length);

    send(clientSocket, resBuffer, data_buffer_length, 0);
    free(resBuffer);
}

static void getFileURL(char *route, char *fileURL, size_t fileURL_len)
{
    // if route has parameters, remove them
    char *question = strrchr(route, '?');
    if (question)
    {
        *question = '\0';
    }

    // if route is empty, set it to index.html
    if (route[strlen(route) - 1] == '/')
    {
        if (strlen(route) + 10 < fileURL_len)
        {
            strcat(route, "index.html");
        }
        else
        {
            return;
        }
    }

    // get filename from route
    if (snprintf(fileURL, fileURL_len, "resources%s", route) >= (int)fileURL_len)
    {
        return;
    }

    // if filename does not have an extension, set it to .html
    const char *dot = strrchr(fileURL, '.');
    if (!dot || dot == fileURL)
    {
        if (strlen(fileURL) + 5 < fileURL_len)
        {
            strcat(fileURL, ".html");
        }
    }
}

static void readFile(char *fileURL, int clientSocket)
{
    INFO("readFile: %s\n", fileURL);

    // read file
    FILE *file = fopen(fileURL, "r");
    if (!file)
    {
        INFO("File read error !!!!!\n");
        send404(clientSocket);
    }
    else
    {
        // generate HTTP response header
        char resHeader[2048];

        // get current time
        char timeBuf[100];
        getTimeString(timeBuf);

        // generate mime type from file URL
        char mimeType[32];
        getMimeType(fileURL, mimeType, sizeof(mimeType));

        INFO("readFile mimeType: %s\n", mimeType);

        // Calculate file size
        fseek(file, 0, SEEK_END);
        long fsize = ftell(file);
        fseek(file, 0, SEEK_SET);

        // Header value
        sprintf(resHeader, "HTTP/1.1 200 OK\r\nDate: %s\r\nContent-Type: %s\r\nContent-Length: %ld\r\n\n", timeBuf, mimeType, fsize);
        int headerSize = strlen(resHeader);

        // Allocates memory for response buffer and copies response header and file contents to it
        char *resBuffer = (char *)calloc(1, fsize + headerSize);
        strcpy(resBuffer, resHeader);

        // Starting position of file contents in response buffer
        char *fileBuffer = resBuffer + headerSize;
        fread(fileBuffer, fsize, 1, file);

        ssize_t size = send(clientSocket, resBuffer, fsize + headerSize, 0);
        INFO("readFile send: %ld / %ld\n", size, fsize + headerSize);

        free(resBuffer);
        fclose(file);
    }
}

static ews_ws_connection *ews_register_connection(ews_mgr *mgr, int clientSocket, const char *ip_address)
{
    if (mgr == NULL || mgr->ws_connections == NULL)
    {
        return NULL;
    }

    pthread_mutex_lock(&ws_connections_mutex);
    for (int i = 0; i < EWS_MAX_WS_CONNECTIONS; i++)
    {
        ews_ws_connection *conn = &mgr->ws_connections[i];
        if (conn->clientSocket == 0)
        {
            conn->clientSocket = clientSocket;
            conn->event = ON_OPEN;
            conn->connection_data = NULL;
            if (conn->ip_address)
            {
                free(conn->ip_address);
                conn->ip_address = NULL;
            }
            conn->ip_address = strdup(ip_address ? ip_address : "unknown");
            mgr->ws_connections_count++;
            pthread_mutex_unlock(&ws_connections_mutex);
            return conn;
        }
    }
    pthread_mutex_unlock(&ws_connections_mutex);
    return NULL;
}

static void ews_unregister_connection(ews_mgr *mgr, ews_ws_connection *conn)
{
    if (mgr == NULL || conn == NULL)
    {
        return;
    }

    pthread_mutex_lock(&ws_connections_mutex);
    if (conn->ip_address)
    {
        free(conn->ip_address);
        conn->ip_address = NULL;
    }
    conn->clientSocket = 0;
    conn->event = ON_CLOSE;
    conn->connection_data = NULL;
    mgr->ws_connections_count--;
    pthread_mutex_unlock(&ws_connections_mutex);
}

static int ews_register_http_connection(ews_mgr *mgr, ews_connection *conn)
{
    if (mgr == NULL || conn == NULL || mgr->connections == NULL)
    {
        return -1;
    }

    pthread_mutex_lock(&http_connections_mutex);
    for (int i = 0; i < EWS_MAX_HTTP_CONNECTIONS; i++)
    {
        if (mgr->connections[i] == NULL)
        {
            mgr->connections[i] = conn;
            mgr->connections_count++;
            pthread_mutex_unlock(&http_connections_mutex);
            return i;
        }
    }
    pthread_mutex_unlock(&http_connections_mutex);
    return -1;
}

static void ews_unregister_http_connection(ews_mgr *mgr, ews_connection *conn)
{
    if (mgr == NULL || conn == NULL || mgr->connections == NULL)
    {
        return;
    }

    pthread_mutex_lock(&http_connections_mutex);
    for (int i = 0; i < EWS_MAX_HTTP_CONNECTIONS; i++)
    {
        if (mgr->connections[i] == conn)
        {
            mgr->connections[i] = NULL;
            mgr->connections_count--;
            break;
        }
    }
    pthread_mutex_unlock(&http_connections_mutex);
}

static int ws_handshake_accept(char *wsKey, unsigned char **dest)
{
    unsigned char hash[SHA1HashSize]; /* SHA-1 Hash.                   */
    SHA1Context ctx;                  /* SHA-1 Context.                */
    char *str;                        /* WebSocket key + magic string. */

    /* Invalid key. */
    if (!wsKey)
    {
        return (-1);
    }

    str = calloc(1, (WS_KEY_LEN + WS_MS_LEN + 1));
    if (!str)
    {
        return (-1);
    }

    strncpy(str, wsKey, WS_KEY_LEN);
    strcat(str, MAGIC_STRING);

    INFO("MAGIC %s\n", str);

    SHA1Reset(&ctx);
    SHA1Input(&ctx, (const uint8_t *)str, WS_KEYMS_LEN);
    SHA1Result(&ctx, hash);

    *dest = base64_encode(hash, SHA1HashSize, NULL);
    printf("MAGIC2 %s\n", *dest);

    *(*dest + strlen((const char *)*dest) - 1) = '\0';
    free(str);

    return (0);
}

static int ws_handshake(char *ws_key, char **hsresponse)
{
    unsigned char *accept; /* Accept message.     */
    int ret;               /* Return value.       */

    ret = ws_handshake_accept(ws_key, &accept);
    if (ret < 0)
    {
        return (ret);
    }

    *hsresponse = calloc(1, WS_HS_ACCLEN);
    if (*hsresponse == NULL)
    {
        return (-1);
    }

    strcpy(*hsresponse, WS_HS_ACCEPT);
    strcat(*hsresponse, (const char *)accept);
    strcat(*hsresponse, "\r\n\r\n");

    free(accept);
    return (0);
}

static void ws_loop(ews_connection *connection, char *ws_key)
{
    if (connection == NULL || connection->manager == NULL || connection->manager->ws_handler == NULL)
    {
        if (connection != NULL && connection->clientSocket > 0)
        {
            send404(connection->clientSocket);
        }
        return;
    }

    // Do handshake
    char *response = NULL;
    if (ws_handshake(ws_key, &response) != 0)
    {
        send400(connection->clientSocket);
        return;
    }

    printf("Client do handshake\n");
    printf("WS resp: %s\n", response);
    send(connection->clientSocket, response, strlen(response), 0);
    free(response);

    char peer_ip[INET_ADDRSTRLEN] = "unknown";
    struct sockaddr_in peer_addr;
    socklen_t peer_len = sizeof(peer_addr);
    if (getpeername(connection->clientSocket, (struct sockaddr *)&peer_addr, &peer_len) == 0)
    {
        inet_ntop(AF_INET, &peer_addr.sin_addr, peer_ip, sizeof(peer_ip));
    }

    ews_ws_connection *ws_conn = ews_register_connection(connection->manager, connection->clientSocket, peer_ip);
    if (ws_conn == NULL)
    {
        send404(connection->clientSocket);
        return;
    }

    ws_conn->event = ON_OPEN;
    connection->manager->ws_handler(ws_conn, NULL, 0);

    char *request_data = calloc(1, REQUEST_SIZE);
    if (request_data == NULL)
    {
        ews_unregister_connection(connection->manager, ws_conn);
        return;
    }

    while (!force_exit)
    {
        ssize_t bytes_received = recv(connection->clientSocket, request_data, REQUEST_SIZE, 0);
        if (bytes_received <= 0)
        {
            break;
        }

        if ((size_t)bytes_received < 2)
        {
            continue;
        }

        ews_ws_opcode opcode = (ews_ws_opcode)(request_data[0] & 0x0F);
        bool masked = (request_data[1] & 0x80) != 0;
        uint64_t payload_len = request_data[1] & 0x7F;
        size_t header_len = 2;

        if (payload_len == 126)
        {
            if (bytes_received < 4)
            {
                continue;
            }
            payload_len = (uint16_t)((request_data[2] << 8) | request_data[3]);
            header_len = 4;
        }
        else if (payload_len == 127)
        {
            if (bytes_received < 10)
            {
                continue;
            }
            payload_len = ((uint64_t)(uint8_t)request_data[2] << 56) |
                          ((uint64_t)(uint8_t)request_data[3] << 48) |
                          ((uint64_t)(uint8_t)request_data[4] << 40) |
                          ((uint64_t)(uint8_t)request_data[5] << 32) |
                          ((uint64_t)(uint8_t)request_data[6] << 24) |
                          ((uint64_t)(uint8_t)request_data[7] << 16) |
                          ((uint64_t)(uint8_t)request_data[8] << 8) |
                          ((uint64_t)(uint8_t)request_data[9]);
            header_len = 10;
        }

        uint8_t masking_key[4] = {0};
        if (masked)
        {
            if ((size_t)bytes_received < header_len + 4)
            {
                continue;
            }
            masking_key[0] = request_data[header_len];
            masking_key[1] = request_data[header_len + 1];
            masking_key[2] = request_data[header_len + 2];
            masking_key[3] = request_data[header_len + 3];
            header_len += 4;
        }

        if ((size_t)bytes_received < header_len + payload_len)
        {
            continue;
        }

        char *payload = calloc(1, payload_len + 1);
        memcpy(payload, request_data + header_len, payload_len);
        payload[payload_len] = '\0';

        if (masked)
        {
            for (uint64_t i = 0; i < payload_len; i++)
            {
                payload[i] ^= masking_key[i % 4];
            }
        }

        if (opcode == WS_FR_OP_CLSE)
        {
            ws_conn->event = ON_CLOSE;
            connection->manager->ws_handler(ws_conn, NULL, 0);
            break;
        }

        if (opcode == WS_FR_OP_PING)
        {
            ews_send(ws_conn, payload, (int)payload_len, WS_FR_OP_PONG);
            continue;
        }

        if (opcode == WS_FR_OP_TXT || opcode == WS_FR_OP_BIN || opcode == WS_FR_OP_CONT)
        {
            ws_conn->event = ON_MESSAGE;
            connection->manager->ws_handler(ws_conn, payload, (int)payload_len);
        }

        free(payload);
    }

    free(request_data);
    ews_unregister_connection(connection->manager, ws_conn);
}

static void serveFile(char *path, int clientSocket)
{
    char fileURL[256];

    // generate file URL
    getFileURL(path, fileURL, sizeof(fileURL));
    printf("File url %s\n", fileURL);

    readFile(fileURL, clientSocket);
}

static void parseHeaders(void)
{
}

static char *headerValue(ews_http_request *request, char *key)
{
    for (int i = 0; i < request->headers_count; i++)
    {
        if (strcmp(request->headers[i].key, key) == 0)
        {
            return request->headers[i].value;
        }
    }
    return NULL;
}

static int should_keep_alive(ews_http_request *request)
{
    if (request == NULL)
        return 0;

    char *http_version = request->version;
    char *connection = headerValue(request, "Connection:");

    // HTTP/1.1: keep-alive by default, unless Connection: close
    if (http_version && strstr(http_version, "1.1"))
        return !connection || strcmp(connection, "close") != 0;

    // HTTP/1.0: keep-alive only if Connection: keep-alive
    if (http_version && strstr(http_version, "1.0"))
        return connection && strcmp(connection, "keep-alive") == 0;

    return 0;
}

static void parseRequest(char *request_data, ews_http_request *request)
{
    char method[10];
    char url[100];
    char version[10];

    int i = 0;
    char *saveptr;  /* strtok_r() pointer. */
    char *saveptr2; /* strtok_r() pointer. */
    char *s;        /* Current string.     */

    // Parse first line
    int index;
    sscanf(request_data, "%s %s %s%n", method, url, version, &index);
    printf("%s\n", request_data);

    printf("Method: %s\n", method);
    printf("Url: %s\n", url);
    printf("Version: %s\n", version);

    // Create path and querry
    saveptr = NULL;
    char *path = strtok_r(url, "?", &saveptr);
    char *querry = strtok_r(NULL, " ", &saveptr);
    printf("Path: %s\n", path);
    printf("Querry: %s\n", querry);

    // uri_unescape(path);

    request->method = method;
    request->path = path;
    request->query = querry;
    request->version = version;

    printf("index: %i\n", index);

    // Parse headers

    saveptr = NULL;
    for (i = 0, s = strtok_r(&request_data[index], "\r\n", &saveptr); i < EWS_MAX_HTTP_HEADERS && s != NULL; i++, s = strtok_r(NULL, "\r\n", &saveptr))
    {
        // printf("readHeaders1: %s\n", s);

        saveptr2 = NULL;
        char *key = strtok_r(s, " ", &saveptr2);
        // printf("readHeaders KEY: %s\n", key);

        char *val = strtok_r(NULL, " ", &saveptr2);
        // printf("readHeaders VAL: %s\n", val);

        request->headers[i].key = key;
        request->headers[i].value = val;
    }

    request->headers_count = i;

    // printf("readHeaders count: %i\n", i);
    // printf("readHeaders3: %s\n", s);
}

static void *ws_handle_client(void *arg)
{
    ews_connection *connection = arg;
    char *request_data = (char *)calloc(1, REQUEST_SIZE);
    if (request_data == NULL)
    {
        send500(connection->clientSocket);
        free(connection);
        close(connection->clientSocket);
        return 0;
    }

    int keep_alive = 1;
    while (keep_alive && !force_exit)
    {
        memset(request_data, 0, REQUEST_SIZE);
        ssize_t bytes_received = recv(connection->clientSocket, request_data, REQUEST_SIZE - 1, 0);
        printf("bytes_received %li\n", bytes_received);

        // Check read size
        if (bytes_received < 0)
        {
            // Receive error (timeout or other error)
            printf("recv() error %li\n", bytes_received);
            printf("Value of errno: %d\n", errno);
            send400(connection->clientSocket);
            break;
        }
        else if (bytes_received == 0)
        {
            // Receive socket closed or timeout (keep-alive timeout is OK)
            printf("Client disconnected or keep-alive timeout\n");
            send400(connection->clientSocket);
            break;
        }
        else
        {
            ews_http_request *request = calloc(1, sizeof(ews_http_request));
            if (request == NULL)
            {
                send500(connection->clientSocket);
                break;
            }

            request->headers = calloc(EWS_MAX_HTTP_HEADERS, sizeof(ews_http_header));
            if (request->headers == NULL)
            {
                send500(connection->clientSocket);
                free(request);
                break;
            }

            // Parse HTTP request
            parseRequest(request_data, request);

            // Check for upgrade
            char *ws_key = headerValue(request, "Sec-WebSocket-Key:");
            if (ws_key != NULL)
            {
                ws_loop(connection, ws_key);
                keep_alive = 0;  // WebSocket connection, exit HTTP loop
            }
            else if (connection->manager->http_handler)
            {
                printf("Client handle_route\n");
                int length = 2048;
                char *data = calloc(1, length);
                if (data == NULL)
                {
                    send500(connection->clientSocket);
                }
                else
                {
                    ews_connection_response_status ret = connection->manager->http_handler(request, data, length);
                    switch (ret)
                    {
                    case OK_200:
                        send200(connection->clientSocket, data, length, "TODO: Mime");
                        break;
                    case NOT_FOUND_404:
                        send404(connection->clientSocket);
                        break;
                    case BAD_REQUEST_400:
                        send400(connection->clientSocket);
                        break;
                    case INTERNAL_ERROR:
                        send500(connection->clientSocket);
                        break;
                    case SERVE_STATIC_FILE:
                        printf("Client serveFile\n");
                        serveFile(request->path, connection->clientSocket);
                        break;
                    }

                    free(data);
                }

                // Check if client wants to keep connection alive
                // keep_alive = should_keep_alive(request);
                // printf("Keep-Alive: %s\n", keep_alive ? "enabled" : "disabled");
            }
            else
            {
                INFO("Client serveFile\n");
                serveFile(request->path, connection->clientSocket);
                // keep_alive = should_keep_alive(request);
            }

            free(request->headers);
            free(request);
        }
    }

    free(request_data);

    // unregister HTTP connection
    ews_unregister_http_connection(connection->manager, connection);

    close(connection->clientSocket);
    free(connection);

    return 0;
}

static void *accept_connection(void *arg)
{
    ews_mgr *manager = arg;

    while (!force_exit)
    {
        // accept connection
        int clientSocket = accept(manager->serverSocket, NULL, NULL);
        if (clientSocket < 0)
        {
            INFO("accept() error %i\n", clientSocket);
            exit(1);
        }

        ews_connection *connection = calloc(1, sizeof(ews_connection));
        connection->manager = manager;
        connection->clientSocket = clientSocket;

        // register HTTP connection
        int conn_idx = ews_register_http_connection(manager, connection);
        if (conn_idx < 0)
        {
            INFO("Max HTTP connections reached\n");
            close(clientSocket);
            free(connection);
            continue;
        }

        // create a new thread to handle client request
        pthread_t thread_id;
        pthread_create(&thread_id, NULL, ws_handle_client, connection);
        pthread_detach(thread_id);

        INFO("accept connection pthread created for socket %i\n", clientSocket);
    }

    return 0;
}

static void *ews_timer_thread(void *arg)
{
    ews_timer_args *timer = (ews_timer_args *)arg;
    if (timer == NULL)
    {
        return NULL;
    }

    do
    {
        if (timer->interval_ms > 0)
        {
            usleep((useconds_t)timer->interval_ms * 1000);
        }

        if (force_exit)
        {
            break;
        }

        timer->fn(timer->arg);
    } while (timer->repeat && !force_exit);

    pthread_mutex_lock(&ews_timer_count_mutex);
    ews_timer_count--;
    pthread_mutex_unlock(&ews_timer_count_mutex);

    free(timer);
    return NULL;
}

// ----- Public API -----

void ews_start(ews_mgr *manager)
{
    // create a new thread to handle clients requests
    pthread_t thread_id;
    pthread_create(&thread_id, NULL, accept_connection, manager);
    pthread_detach(thread_id);
}

void ews_stop(ews_mgr *manager)
{
    force_exit = 1;
    close(manager->serverSocket);

    while (1)
    {
        pthread_mutex_lock(&ews_timer_count_mutex);
        int count = ews_timer_count;
        pthread_mutex_unlock(&ews_timer_count_mutex);

        if (count == 0)
        {
            break;
        }

        usleep(10000);
    }

    // Cleanup HTTP connections
    pthread_mutex_lock(&http_connections_mutex);
    if (manager->connections)
    {
        for (int i = 0; i < EWS_MAX_HTTP_CONNECTIONS; i++)
        {
            if (manager->connections[i] != NULL)
            {
                ews_connection *conn = manager->connections[i];
                if (conn->clientSocket > 0)
                {
                    close(conn->clientSocket);
                }
                free(conn);
                manager->connections[i] = NULL;
            }
        }
        free(manager->connections);
        manager->connections = NULL;
    }
    manager->connections_count = 0;
    pthread_mutex_unlock(&http_connections_mutex);

    // Cleanup WebSocket connections
    pthread_mutex_lock(&ws_connections_mutex);
    if (manager->ws_connections)
    {
        for (int i = 0; i < EWS_MAX_WS_CONNECTIONS; i++)
        {
            ews_ws_connection *conn = &manager->ws_connections[i];
            if (conn->ip_address)
            {
                free(conn->ip_address);
                conn->ip_address = NULL;
            }
        }
        free(manager->ws_connections);
        manager->ws_connections = NULL;
    }
    manager->ws_connections_count = 0;
    pthread_mutex_unlock(&ws_connections_mutex);
}

int ews_send(ews_ws_connection *connection, const char *data, int len, ews_ws_opcode opcode)
{
    if (connection == NULL || connection->clientSocket <= 0 || len < 0)
    {
        return -1;
    }

    uint8_t header[14];
    size_t header_len = 0;
    uint64_t payload_len = (uint64_t)len;

    header[0] = 0x80 | (uint8_t)(opcode & 0x0F);

    if (payload_len <= 125)
    {
        header[1] = (uint8_t)payload_len;
        header_len = 2;
    }
    else if (payload_len <= 0xFFFF)
    {
        header[1] = 126;
        header[2] = (payload_len >> 8) & 0xFF;
        header[3] = payload_len & 0xFF;
        header_len = 4;
    }
    else
    {
        header[1] = 127;
        header[2] = (payload_len >> 56) & 0xFF;
        header[3] = (payload_len >> 48) & 0xFF;
        header[4] = (payload_len >> 40) & 0xFF;
        header[5] = (payload_len >> 32) & 0xFF;
        header[6] = (payload_len >> 24) & 0xFF;
        header[7] = (payload_len >> 16) & 0xFF;
        header[8] = (payload_len >> 8) & 0xFF;
        header[9] = payload_len & 0xFF;
        header_len = 10;
    }

    if (send(connection->clientSocket, header, header_len, 0) != (ssize_t)header_len)
    {
        return -1;
    }

    if (len > 0 && data != NULL)
    {
        if (send(connection->clientSocket, data, len, 0) != len)
        {
            return -1;
        }
    }

    return len;
}

int ews_timer_add(ews_mgr *manager, int interval_ms, int repeat, void (*fn)(void *), void *arg)
{
    if (interval_ms <= 0 || fn == NULL)
    {
        return -1;
    }

    ews_timer_args *timer = calloc(1, sizeof(*timer));
    if (!timer)
    {
        return -1;
    }

    timer->interval_ms = interval_ms;
    timer->repeat = repeat;
    timer->fn = fn;
    timer->arg = arg;

    pthread_mutex_lock(&ews_timer_count_mutex);
    ews_timer_count++;
    pthread_mutex_unlock(&ews_timer_count_mutex);

    pthread_t thread_id;
    if (pthread_create(&thread_id, NULL, ews_timer_thread, timer) != 0)
    {
        pthread_mutex_lock(&ews_timer_count_mutex);
        ews_timer_count--;
        pthread_mutex_unlock(&ews_timer_count_mutex);
        free(timer);
        return -1;
    }

    pthread_detach(thread_id);
    return 0;
}

int ews_init(ews_mgr *manager, const char *url, const char *root, ews_http_request_handler http_request_handler, ews_ws_request_handler ws_request_handler)
{
    // Cleanup
    memset(manager, 0, sizeof(*manager));

    // server internet socket address
    struct sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(PORT);

    // socket of type IPv4 using TCP protocol
    manager->serverSocket = socket(AF_INET, SOCK_STREAM, 0);

    // reuse address and port
    setsockopt(manager->serverSocket, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));

    // Set receive timeout to 30 seconds
    struct timeval tv;
    tv.tv_sec = 30;
    tv.tv_usec = 0;
    setsockopt(manager->serverSocket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);

    // bind socket to address
    if (bind(manager->serverSocket, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
    {
        printf("Error: The server is not bound to the address.\n");
        return -1;
    }

    // get server address information
    char hostBuffer[128];
    char serviceBuffer[128];
    int error = getnameinfo((struct sockaddr *)&server_addr, sizeof(server_addr), hostBuffer, sizeof(hostBuffer), serviceBuffer, sizeof(serviceBuffer), 0);
    if (error != 0)
    {
        printf("Error: %s\n", gai_strerror(error));
        return 1;
    }

    printf("\nServer is listening on http://%s:%s/\n\n", hostBuffer, serviceBuffer);
    // listen for connections
    if (listen(manager->serverSocket, BACKLOG) < 0)
    {
        printf("Error: The server is not listening.\n");
        return -2;
    }

    manager->http_handler = http_request_handler;
    manager->ws_handler = ws_request_handler;

    // Allocate HTTP connections array
    manager->connections = calloc(EWS_MAX_HTTP_CONNECTIONS, sizeof(ews_connection *));
    if (!manager->connections)
    {
        return -1;
    }

    // Allocate WebSocket connections array
    manager->ws_connections = calloc(EWS_MAX_WS_CONNECTIONS, sizeof(ews_ws_connection));
    if (!manager->ws_connections)
    {
        free(manager->connections);
        return -1;
    }

    return 0;
}
