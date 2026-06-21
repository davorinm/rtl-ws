#include "web_handler.h"

#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include "../sensor/sensor.h"
#include "../dsp/dsp.h"
#include "../tools/helpers.h"
#include "../tools/timer.h"
#include "../ews/ews.h"

// WS buffer size
#define WS_BUFFER_SIZE 1024 * 32
static char *ws_data_buffer = NULL;

// WS commands
#define FREQ_CMD "freq"
#define BAND_WIDTH_CMD "rfbw"
#define SAMPLE_RATE_CMD "samplerate"
#define RF_GAIN_MODE_CMD "gain_mode"
#define RF_GAIN_CMD "rfgain"
#define START_CMD "start"
#define STOP_CMD "stop"
#define START_AUDIO_CMD "start_audio"
#define STOP_AUDIO_CMD "stop_audio"
#define KILL_CMD "kill"

// EWS manager
static ews_mgr manager;

static void ws_update_client(ews_ws_connection *c)
{
    int n = 0, nnn = 0;

    // Set meta data
    n = sprintf(ws_data_buffer, "Tf %u;b %u;s %u;g %lf;y %u", sensor_get_freq(), sensor_get_rf_band_width(), sensor_get_sample_rate(), sensor_get_gain(), sensor_get_buffer_size());

    DEBUG("ws_update_client %s\n", ws_data_buffer);

    // Send data
    nnn = ews_send(c, ws_data_buffer, n, WS_FR_OP_BIN);
    if (nnn < 0)
    {
        ERROR("Writing failed, error code == %d\n", nnn);
    }
}

static void ws_update_spectrum(ews_ws_connection *c)
{
    int n = 0, nn = 0, nnn = 0;

    struct timespec time;
    double time_spent;

    // Set meta data
    n = sprintf(ws_data_buffer, "S");

    timer_start(&time);

    // Write spectrum
    nn = dsp_spectrum_payload(ws_data_buffer + n, WS_BUFFER_SIZE - n);

    timer_end(&time, &time_spent);
    timer_log("PAYLOAD", time_spent);

    timer_start(&time);

    // Send data
    nnn = ews_send(c, ws_data_buffer, n + nn, WS_FR_OP_BIN);
    if (nnn < 0)
    {
        ERROR("Writing failed, error code == %d\n", nnn);
    }

    timer_end(&time, &time_spent);
    timer_log("SENDING_WS", time_spent);
}

static void ws_update_audio(ews_ws_connection *c)
{
    int n = 0, nn = 0, nnn = 0;

    // Set meta data
    n = sprintf(ws_data_buffer, "A   ");

    // Write audio
    nn = dsp_audio_payload(ws_data_buffer + n, WS_BUFFER_SIZE - n);

    // Check length
    if (n + nn <= 0)
    {
        return;
    }

    // Send data
    nnn = ews_send(c, ws_data_buffer, n + nn, WS_FR_OP_BIN);
    if (nnn < 0)
    {
        ERROR("Writing failed, error code == %d\n", nnn);
    }
}

static void ws_stats_data(ews_ws_connection *c)
{
    int n = 0, nnn = 0;

    // Set meta data
    n = sprintf(ws_data_buffer, "Df %lf;b %lf;r %lf;g %lf;a %lf;s %lf", timer_avg("GATHERING"), timer_avg("PROCESSING"), timer_avg("PAYLOAD"), timer_avg("SENDING_WS"), timer_avg("AUDIO"), timer_avg("SPECTRUM"));

    DEBUG("ws_stats_data %s\n", ws_data_buffer);

    // Send data
    nnn = ews_send(c, ws_data_buffer, n, WS_FR_OP_BIN);
    if (nnn < 0)
    {
        ERROR("Writing failed, error code == %d\n", nnn);
    }
}

static void ws_handler_data(ews_ws_connection *c)
{
    if (c->connection_data == NULL)
    {
        INFO("No session data\n");
        return;
    }

    struct per_session_data__rtl_ws *pss = (struct per_session_data__rtl_ws *)c->connection_data;

    if (pss->update_client == 1)
    {
        pss->update_client = 0;
        ws_update_client(c);
        return;
    }

    if (pss->send_data)
    {
        if (dsp_spectrum_available())
        {
            ws_update_spectrum(c);
            // return;
        }

        if (pss->audio_data == 1 && dsp_audio_available())
        {
            ws_update_audio(c);
            // return;
        }
    }
}

static void ws_handler_callback(ews_ws_connection *connection, char *data)
{
    int f = 0;
    int bw = 0;
    int sr = 0;
    int gain_mode = 0;
    int spectrum_gain = 0;
    char *in_buffer = NULL;

    struct per_session_data__rtl_ws *pss = (struct per_session_data__rtl_ws *)connection->connection_data;

    INFO("Got command: %s\n", data);

    if (strncmp(data, FREQ_CMD, strlen(FREQ_CMD)) == 0)
    {
        f = atoi(data + strlen(FREQ_CMD));
        INFO("Trying to tune to %d Hz...\n", f);
        sensor_set_frequency(f);
    }
    else if (strncmp(data, SAMPLE_RATE_CMD, strlen(SAMPLE_RATE_CMD)) == 0)
    {
        sr = atoi(data + strlen(SAMPLE_RATE_CMD));
        INFO("Trying to set sample rate to %d Hz...\n", sr);
        sensor_set_sample_rate(sr);
    }
    else if (strncmp(data, BAND_WIDTH_CMD, strlen(BAND_WIDTH_CMD)) == 0)
    {
        bw = atoi(data + strlen(BAND_WIDTH_CMD));
        INFO("Trying to set band width to %d Hz...\n", bw);
        sensor_set_rf_band_width(bw);
    }
    else if (strncmp(data, RF_GAIN_MODE_CMD, strlen(RF_GAIN_MODE_CMD)) == 0)
    {
        gain_mode = atoi(data + strlen(RF_GAIN_MODE_CMD));
        INFO("Spectrum gain mode set to %i\n", gain_mode);
        sensor_set_gain_mode(gain_mode);
    }
    else if (strncmp(data, RF_GAIN_CMD, strlen(RF_GAIN_CMD)) == 0)
    {
        spectrum_gain = atoi(data + strlen(RF_GAIN_CMD));
        INFO("Spectrum gain set to %d dB\n", spectrum_gain);
        sensor_set_gain(spectrum_gain);
    }
    else if (strncmp(data, START_AUDIO_CMD, strlen(START_AUDIO_CMD)) == 0)
    {
        dsp_audio_start();
        pss->audio_data = 1;
        INFO("Audio enabled\n");
    }
    else if (strncmp(data, STOP_AUDIO_CMD, strlen(STOP_AUDIO_CMD)) == 0)
    {
        dsp_audio_stop();
        pss->audio_data = 0;
        INFO("Audio disabled\n");
    }
    else if (strncmp(data, START_CMD, strlen(START_CMD)) == 0)
    {
        pss->send_data = 1;
        INFO("START\n");
        sensor_start();
    }
    else if (strncmp(data, STOP_CMD, strlen(STOP_CMD)) == 0)
    {
        pss->send_data = 0;
        INFO("STOP\n");
        sensor_stop();
    }
    else if (strncmp(data, KILL_CMD, strlen(KILL_CMD)) == 0)
    {
        INFO("Killing process..\n");
    }
    else
    {
        INFO("Unknown command!!!!\n");
    }

    free(in_buffer);

    // Something did change, update client
    pss->update_client = 1;
}

static ews_connection_response_status handle_http_request(ews_http_request *request, char *resp_data, int resp_data_length)
{
    // GET method
    if (strcmp(request->method, "GET") == 0)
    {
        return SERVE_STATIC_FILE;
    }

    if (strcmp(request->method, "GET") == 0 && strcmp(request->path, "/test") == 0)
    {
        return BAD_REQUEST_400;
    }

    if (strcmp(request->method, "POST") == 0 && strcmp(request->path, "/") == 0)
    {
        return BAD_REQUEST_400;
    }

    // POST
    if (strcmp(request->method, "POST") == 0)
    {
        return BAD_REQUEST_400;
    }

    return INTERNAL_ERROR;
}

static ews_connection_response_status handle_ws_request(ews_ws_connection *connection, char *data, int resp_data_length)
{
    switch (connection->event)
    {
    case ON_OPEN:
        printf("Web Socket Connection opened, addr: %s\n", connection->ip_address);
        INFO("MG_EV_WS_OPEN\n");

        // Set session data
        connection->connection_data = calloc(1, sizeof(struct per_session_data__rtl_ws));
        if (connection->connection_data != NULL)
        {
            ((struct per_session_data__rtl_ws *)connection->connection_data)->update_client = 1;
        }
        break;
    case ON_MESSAGE:
        printf("Web Socket message: %s, from: %s\n", data, connection->ip_address);
        ws_handler_callback(connection, data);
        break;
    case ON_CLOSE:
        printf("Web Socket Connection closed, addr: %s\n", connection->ip_address);
        if (connection->connection_data != NULL)
        {
            free(connection->connection_data);
            connection->connection_data = NULL;
        }
        break;
    default:
        break;
    }

    return OK_200;
}

static void ws_timer_fn(void *arg)
{
    INFO("ws_timer_fn\n");
    // Broadcast message to all connected websocket clients

    ews_mgr *mgr = (ews_mgr *)arg;
    if (mgr == NULL || mgr->ws_connections == NULL)
    {
        return;
    }

    // Traverse over all connections stored in the manager (array)
    for (int i = 0; i < EWS_MAX_WS_CONNECTIONS; i++)
    {
        ews_ws_connection *c = &mgr->ws_connections[i];
        if (c == NULL)
        {
            continue;
        }

        if (c->clientSocket == 0)
        {
            continue; // unused slot
        }

        INFO("ews_ws_connection connection exists\n");

        ws_handler_data(c);
    }
}

static void ws_stats_fn(void *arg)
{
    INFO("ws_stats_fn\n");
    // Broadcast message to all connected websocket clients

    ews_mgr *mgr = (ews_mgr *)arg;
    if (mgr == NULL || mgr->ws_connections == NULL)
    {
        return;
    }

    for (int i = 0; i < EWS_MAX_WS_CONNECTIONS; i++)
    {
        ews_ws_connection *c = &mgr->ws_connections[i];
        if (c == NULL)
        {
            continue;
        }
        if (c->clientSocket == 0)
        {
            continue;
        }
        ws_stats_data(c);
    }
}

void web_init()
{
    int error = 0;

    INFO("Initializing web server...\n");

    // Buffer
    ws_data_buffer = calloc(WS_BUFFER_SIZE, 1);

    // Initialize embedded web server
    error = ews_init(&manager, WEB_ADDRESS, WEB_ROOT, handle_http_request, handle_ws_request);
    if (error != 0)
    {
        printf("ews_init Error: %i\n", error);
        return;
    }

    INFO("Starting WS listener on %s/websocket\n", WEB_ADDRESS);

    // Timer worker for ws
    ews_timer_add(&manager, 100, 1, ws_timer_fn, &manager);
    ews_timer_add(&manager, 1000 * 60, 1, ws_stats_fn, &manager);

    // Create HTTP listener
    ews_start(&manager);

    INFO("Web server initialized\n");
}

void web_poll()
{
    // Delay in ms if nothing to do
    usleep(50 * 1000);
}

void web_close()
{
    INFO("Closing web server...\n");
    ews_stop(&manager);

    INFO("Releasing buffers...\n");
    free(ws_data_buffer);
}