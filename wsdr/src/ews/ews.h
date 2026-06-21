#ifndef _EWS_
#define _EWS_

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EWS_MAX_HTTP_HEADERS 32
#define EWS_MAX_WS_CONNECTIONS 8
#define EWS_MAX_HTTP_CONNECTIONS 32

struct ews_connection;

typedef enum
{
    ON_OPEN,
    ON_MESSAGE,
    ON_CLOSE
} ews_ws_event;

typedef struct
{
    ews_ws_event event;
    char *ip_address;
    char *data;
} ews_ws_request;

typedef struct
{
    char *key;
    char *value;
} ews_http_header;

typedef struct
{
    char *method;
    char *path;
    char *query;
    char *version;
    char *proto;
    ews_http_header *headers;
    uint8_t headers_count;
    char *body;
} ews_http_request;

typedef struct
{
    int connection;
} ews_http_connection;

typedef struct
{
    int clientSocket;
    char *ip_address;
    ews_ws_event event;
    void *connection_data;
} ews_ws_connection;

typedef enum
{
    OK_200,
    NOT_FOUND_404,
    BAD_REQUEST_400,
    INTERNAL_ERROR,
    SERVE_STATIC_FILE
} ews_connection_response_status;

typedef enum
{
    WS_FR_OP_CONT = 0,          // Continuation frame.
    WS_FR_OP_TXT = 1,           // Text frame.
    WS_FR_OP_BIN = 2,           // Binary frame.
    WS_FR_OP_CLSE = 8,          // Close frame.
    WS_FR_OP_PING = 0x9,        // Ping frame.
    WS_FR_OP_PONG = 0xA,        // Pong frame.
    WS_FR_OP_UNSUPPORTED = 0xF, // Unsupported frame.
} ews_ws_opcode;

typedef ews_connection_response_status (*ews_http_request_handler)(ews_http_request *request, char *resp_data, int resp_data_length);

typedef ews_connection_response_status (*ews_ws_request_handler)(ews_ws_connection *connection, char *data, int resp_data_length);

typedef struct
{
    char *ip_address;
    int port;

    // Server socket handle
    int serverSocket;

    // Array of HTTP connections
    struct ews_connection **connections;
    int connections_count;

    // Array of web socket connections
    ews_ws_connection **ws_connections;
    int ws_connections_count;

    // Request handlers
    ews_http_request_handler http_handler;
    ews_ws_request_handler ws_handler;
} ews_mgr;

typedef struct
{
    ews_mgr *manager;
    int clientSocket;
} ews_connection;

int ews_init(ews_mgr *manager, const char *url, const char *root, ews_http_request_handler http_request_handler, ews_ws_request_handler ws_request_handler);

int ews_timer_add(ews_mgr *manager, int interval_ms, int repeat, void (*fn)(void *), void *arg);

int ews_send(ews_ws_connection *connection, const char *data, int len, ews_ws_opcode opcode);

void ews_start(ews_mgr *manager);

void ews_stop(ews_mgr *manager);

#endif
