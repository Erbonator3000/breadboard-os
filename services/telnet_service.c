/******************************************************************************
 * @file telnet_service.c
 *
 * @brief Telnet task. Tries to obtain an IP address trough DHCP and opens
 *        a port to listen to incoming telnet connections.
 *
 * @author Eero Prittinen
 *
 * @date 05-27-2024
 * 
 * @copyright Copyright (c) 2024 Eero Prittinen
 *            Released under the MIT License
 * 
 * SPDX-License-Identifier: MIT
 ******************************************************************************/

#include "hardware_config.h"
#include "rtos_utils.h"
#include "services.h"
#include "service_queues.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "cli_utils.h"

#include "pico/stdlib.h"

#include <stdlib.h> // For exit
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// Wiznet ioLibrary
#include "wizchip_conf.h"
#include "w5x00_spi.h"
#include "socket.h"
#include "dhcp.h"

#define DHCP_SOCKET 1
#define TCP_SOCKET 2

#define TCP_PORT 7775

#define TELNET_IAC 255 // Telnet Interpret As Command

#define min(x, y) ((x) > (y) ? (y) : (x))

wiz_NetInfo g_net_info = {
    .mac = {0x12, 0xab, 0x12, 0xab, 0x12, 0xab}, // MAC address
    .ip = {0, 0, 0, 0},                          // IP address, get from DHCP or set statically here
    .sn = {255, 255, 255, 0},                    // Subnet Mask
    .gw = {10, 69, 69, 100},                     // Gateway
    .dns = {8, 8, 8, 8},                         // DNS server
    .dhcp = NETINFO_DHCP
};

// Quick hack // TODO: get valus from library
#define OPT_SIZE                 312               /// Max OPT size of @ref RIP_MSG
#define RIP_MSG_SIZE             (236+OPT_SIZE)    /// Max size of @ref RIP_MSG
uint8_t dhcpBuf[RIP_MSG_SIZE];

TaskHandle_t handleTaskDhcp = NULL;
TaskHandle_t handleTaskTcp = NULL;

bool dhcpDone = false; // TODO: A bit hacky, use freertos stuff instead

static void ip_assign_cb(void)
{
    getIPfromDHCP(g_net_info.ip);
    getGWfromDHCP(g_net_info.gw);
    getSNfromDHCP(g_net_info.sn);
    getDNSfromDHCP(g_net_info.dns);
    ctlnetwork(CN_SET_NETINFO, (void*) &g_net_info);

    dhcpDone = true;
}

static void ip_update_cb(void)
{
    getIPfromDHCP(g_net_info.ip);
    getGWfromDHCP(g_net_info.gw);
    getSNfromDHCP(g_net_info.sn);
    getDNSfromDHCP(g_net_info.dns);
    // Do not try to take the SPI mutex here!
    // This callback is called from inside the DHCP_run(), which means spi is stillö reserved for use
    ctlnetwork(CN_SET_NETINFO, (void*) &g_net_info);
}

static void ip_conflict_cb(void)
{
    // This callback is called from inside the DHCP_run()
}

bool tcp_socket_connected(uint8_t tcp_socket)
{
  return getSn_SR(tcp_socket) == SOCK_ESTABLISHED;
}

static int tcp_rx(void *ctx, unsigned char *buffer, size_t len)
{
    if (!tcp_socket_connected(TCP_SOCKET)) {
      return -1; // TODO: proper return values
    }

    size_t received = 0;
    while (received < len) {
        uint16_t data_size = getSn_RX_RSR(TCP_SOCKET); // Get amount of data available
        if (data_size == 0) {
            return received; // Nothing more to get, return got data
        }
        int rec = recv(TCP_SOCKET, buffer, min(len - received, data_size));
        if (rec < 0) { // Other error
            return -1; // Error
        }
        received += rec;
    }
    return received;
}

typedef enum {
    TCP_SOCKET_STATUS_JUST_CONNECTED = 0x01,
    TCP_SOCKET_STATUS_CONNECTED = 0x02,
    TCP_SOCKET_STATUS_LISTEN_ERROR = 0x03,
    TCP_SOCKET_STATUS_DISCONNECTED = 0x04,
    TCP_SOCKET_STATUS_DISCONNECTING = 0x05,
    TCP_SOCKET_STATUS_DISCONNECTING_ERROR = 0x06,
    TCP_SOCKET_STATUS_CLOSED_ERROR = 0x07,
    TCP_SOCKET_STATUS_CLOSED = 0x08
} tcp_socket_status_t;

tcp_socket_status_t tcpSocketGetStatus(uint8_t tcp_socket)
{
    uint8_t res = getSn_SR(tcp_socket);
    if (res == SOCK_ESTABLISHED) {
        if (getSn_IR(tcp_socket) & Sn_IR_CON) { // Just connected event
            getSn_DIPR(tcp_socket, g_net_info.ip);
            uint16_t port = getSn_DPORT(tcp_socket);
            setSn_IR(tcp_socket, Sn_IR_CON);  // Clear socket connected event
            return TCP_SOCKET_STATUS_JUST_CONNECTED;
        }
        return TCP_SOCKET_STATUS_CONNECTED;
    } else if (res == SOCK_INIT) {
        if ((listen(tcp_socket)) != SOCK_OK) {
            return TCP_SOCKET_STATUS_LISTEN_ERROR;
        }
    } else if (res == SOCK_CLOSE_WAIT) {
        res = disconnect(tcp_socket);
        if (res  == SOCK_OK) {
            return TCP_SOCKET_STATUS_DISCONNECTED;
        } else if (res  == SOCK_BUSY) {
            return TCP_SOCKET_STATUS_DISCONNECTING;
        } else {
            return TCP_SOCKET_STATUS_DISCONNECTING_ERROR;
        }
    } else if (res == SOCK_CLOSED) {
        int32_t ret = socket(tcp_socket, Sn_MR_TCP, TCP_PORT, 0x00); // Open TCP socket
        if (ret != tcp_socket) {
            return TCP_SOCKET_STATUS_CLOSED_ERROR;
        }
        return TCP_SOCKET_STATUS_CLOSED;
    }
    return TCP_SOCKET_STATUS_CLOSED;
}

static int tcp_tx(const unsigned char *buf, size_t len)
{
    if (!tcp_socket_connected(TCP_SOCKET)) {
        return -1;
    }
    char *data = (char *) buf;
    int sent = 0;
    while (sent < len) {
        int32_t ret = send(TCP_SOCKET, data + sent, min(len - sent, 10)); // TODO: Figure out throttling
        if (ret <= 0) {
            printf("tcp socket %u send returned error: %ld\n", TCP_SOCKET, ret);
            return ret;
        }
        sent += ret;
    }
    return sent;
}

// Wrapper for directly printing to tcp connection
static void tcp_print(const char *str)
{
    tcp_tx(str, strlen(str));
}

// ush_io_interface_write_char wrapper
int telnet_rx(struct ush_object *self, char *ch)
{
    static char previous = 0x00;
    int ret = tcp_rx(NULL, ch, 1);
    if (ret <= 0) {
        *ch = NOCHAR;
        return 0;
    }
    
    if (previous == TELNET_IAC) { // Telnet special character
        previous = *ch;
        if (*ch != TELNET_IAC) { // Otherwise escaped TELNET_IAC (0xff), act nortmally
            *ch = NOCHAR; // Ignore for now
            return 0;
        }
    }
    previous = *ch;
    return 1;
}

 // ush_io_interface_read_char wrapper fopr tcp
static int telnet_tx(struct ush_object *self, char ch)
{
    tcp_tx(&ch, 1);
}

// I/O interface descriptor
static const struct ush_io_interface ush_iface = {
    .read = telnet_rx,
    .write = telnet_tx,
};

static char ush_in_buf[BUF_IN_SIZE];
static char ush_out_buf[BUF_OUT_SIZE];

// microshell instance handler for cli service
static struct ush_object ush;

// microshell custom prompt formatting structure - defined in shell.h
static const struct ush_prompt_format ush_prompt = {
    .prompt_prefix = SHELL_PROMPT_PREFIX,
    .prompt_space = SHELL_PROMPT_SPACE,
    .prompt_suffix = SHELL_PROMPT_SUFFIX
};

// microshell descriptor
static const struct ush_descriptor ush_desc = {
    .io = &ush_iface,                           // I/O interface pointer
    .input_buffer = ush_in_buf,                 // working input buffer
    .input_buffer_size = sizeof(ush_in_buf),    // working input buffer size
    .output_buffer = ush_out_buf,               // working output buffer
    .output_buffer_size = sizeof(ush_out_buf),  // working output buffer size
    .path_max_length = PATH_MAX_SIZE,           // path maximum length (stack)
    .hostname = xstr(HOST_NAME),                // hostname (in prompt) - defined in hardware_config.h
    .prompt_format = &ush_prompt                // custom prompt formatting
};


static void prvTelnetTask(void *pvParameters); // entry function for this service, implementation below
TaskHandle_t telnetTask; // FreeRTOS task handle for this service
QueueHandle_t telnet_print_queue;

// TODO: Add to services.h
BaseType_t telnet_service(void)
{
    BaseType_t xReturn;
    telnet_print_queue = xQueueCreate(PRINT_QUEUE_DEPTH, PRINT_QUEUE_ITEM_SIZE);
    if (telnet_print_queue == NULL) {
        return pdFAIL;
    }
    print_queue_add(&telnet_print_queue);

    xReturn = xTaskCreate(
        prvTelnetTask,                  // main function of this service, defined below
        xstr(SERVICE_NAME_TELNET),       // name defined in services.h
        STACK_TELNET,                    // stack size defined in services.h
        NULL,                         // parameters passed to created task (not used)
        PRIORITY_TELNET,                 // priority of this service, defined in services.h
        &telnetTask                    // FreeRTOS task handle
    );

    cli_uart_puts(timestamp());

    if (xReturn == pdPASS) {
        cli_uart_puts("Telnet service started\r\n");
    }
    else {
        cli_uart_puts("Error starting the telnet service\r\n");
    }

    return xReturn;
}

// TODO: How to free allocated memopry in cvase of task delete??? Maybe can't, just use static or allocate once (first run)
// Maybe make additional task that checks if the main task still exists and if not then  frees everything and deletes itself

// But first do with static allocations
static void prvTelnetTask(void *pvParameters)
{
    shell_init(&ush, &ush_desc); // init microshell cli

    wizchip_spi_initialize();
    wizchip_cris_initialize();
    wizchip_reset();
    wizchip_initialize();
    wizchip_check();
    network_initialize(g_net_info);

    /* DHCP Process */
    DHCP_init(DHCP_SOCKET, dhcpBuf);
    reg_dhcp_cbfunc(ip_assign_cb, ip_update_cb, ip_conflict_cb);
    if (g_net_info.dhcp != NETINFO_DHCP) {
        vTaskDelete(NULL);
        return;
    }

    // TODO: Maintain the dhcp
    while (true) {
        DHCP_run();
        task_sched_update(REPEAT_TELNET, 1);
        if (dhcpDone) break;
    }

    int8_t sockret = socket(TCP_SOCKET, Sn_MR_TCP, TCP_PORT, SF_IO_NONBLOCK);
    if (sockret != TCP_SOCKET) {
        vTaskDelete(NULL);
        return;
    }

    while (true) {
        DHCP_run();
        tcp_socket_status_t tcpStatus = tcpSocketGetStatus(TCP_SOCKET);
        if (tcpStatus == TCP_SOCKET_STATUS_JUST_CONNECTED) {
            cli_print_timestamped("\r\nTelnet connected\r\n"); // Print to other CLI 
            // initialize toasty graphics - make sure your MCU is liquid cooled...
            tcp_print("\r\n");

            tcp_tx(timestamp(), TIMESTAMP_LEN);
            tcp_print("Initializing toasty graphics");
            for (int i = 0; i < 10; i++) {
                wait_here_us(2E5); // waste a bunch of cycles for no reason
                tcp_print(".");
            }
            tcp_print("\r\n");
            extern const char *motd_ascii;
            tcp_print(motd_ascii);
            // copy the CLI ASCII header into RAM
            extern const char *bbos_header_ascii;
            char *cli_header = pvPortMalloc(strlen(bbos_header_ascii+1));
            strcpy(cli_header, bbos_header_ascii);
            // print the ASCII header before dropping into the CLI
            shell_print(&ush, cli_header);
            // free up the RAM
            vPortFree(cli_header);
        } else if (tcpStatus == TCP_SOCKET_STATUS_CONNECTED) {
            char print_string[PRINT_QUEUE_ITEM_SIZE];
            if (xQueuePeek(telnet_print_queue, (void *)&print_string, 0) == pdTRUE) {
                // only pull an item from the queue if microshell is available to process it
                // note that if any characters have been entered at the prompt, it will
                // block prints from the queue so as not to interfere with user input
                if (ush.state == USH_STATE_READ_CHAR && ush.in_pos == 0) { // TODO: Make all the shells receive this queue
                    if (xQueueReceive(telnet_print_queue, (void *)&print_string, 0) == pdTRUE) {
                        shell_print(&ush, print_string);
                    }
                }
            }
            shell_service(&ush); // the main cli service gets called forever in a loop

        } else if (tcpStatus == TCP_SOCKET_STATUS_DISCONNECTED) {
            cli_print_timestamped("Telnet disconnected\r\n");
        }
    task_sched_update(REPEAT_TELNET, 1);
    }
}
