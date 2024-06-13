/******************************************************************************
 * @file cli_service.c
 *
 * @brief CLI service implementation and FreeRTOS task creation.
 *
 * @author Cavin McKinley (MCKNLY LLC)
 *
 * @date 02-14-2024
 * 
 * @copyright Copyright (c) 2024 Cavin McKinley (MCKNLY LLC)
 *            Released under the MIT License
 * 
 * SPDX-License-Identifier: MIT
 ******************************************************************************/

#include <microshell.h>
#include <string.h>
#include "hardware_config.h"
#include "rtos_utils.h"
#include "shell.h"
#include "cli_utils.h"
#include "services.h"
#include "service_queues.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#define PRINT_MOTD_AT_BOOT true


// microshell character read interface
static int ush_read(struct ush_object *self, char *ch)
{
    char inchar = NOCHAR;
    if (CLI_USE_USB) {
        inchar = cli_usb_getc();  // CLI over USB get single char
    }
    else {
        inchar = cli_uart_getc(); // CLI over UART get single char
    }
    if(inchar != NOCHAR) {
        *ch = inchar;
        return 1;
    }
    return 0;
}

// microshell character write interface
static int ush_write(struct ush_object *self, char ch)
{
    if (CLI_USE_USB) {
        return cli_usb_putc(ch);  // CLI over USB put single char
    }
    else {
        return cli_uart_putc(ch); // CLI over UART put single char
    }
}

// I/O interface descriptor
static const struct ush_io_interface ush_iface = {
    .read = ush_read,
    .write = ush_write,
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

static void prvCliTask(void *pvParameters); // microshell cli task
TaskHandle_t xShellTask;
QueueHandle_t print_queue;

// main service function, creates FreeRTOS task from prvCliTask
BaseType_t cli_service(void)
{
    BaseType_t xReturn;
    print_queue = xQueueCreate(PRINT_QUEUE_DEPTH, PRINT_QUEUE_ITEM_SIZE);
    if (print_queue == NULL) {
      return pdFAIL;
    }
    print_queue_add(&print_queue);

    shell_init(&ush, &ush_desc); // init microshell cli

    // spawn the cli task
    xReturn = xTaskCreate(
        prvCliTask,
        xstr(SERVICE_NAME_CLI),
        STACK_CLI,
        NULL,
        PRIORITY_CLI,
        &xShellTask
    );

    // print timestamp value
    cli_uart_puts(timestamp());

    if (xReturn == pdPASS) {
        cli_uart_puts("CLI service started\r\n");
    }
    else {
        cli_uart_puts("Error starting the CLI service\r\n");
    }

    return xReturn;
}

// FreeRTOS task created by cli_service
static void prvCliTask(void *pvParameters)
{
    char print_string[PRINT_QUEUE_ITEM_SIZE];
    extern const char *bbos_header_ascii;

    // delay CLI startup to allow taskmanager to finish with its startup status prints
    vTaskDelay(DELAY_TASKMAN * 2);

    // print MOTD for additional YouTube likes
    if (PRINT_MOTD_AT_BOOT) {
        // initialize toasty graphics - make sure your MCU is liquid cooled...
        cli_uart_puts(timestamp());
        cli_uart_puts("Initializing toasty graphics");
        for (int i = 0; i < 10; i++) {
            wait_here_us(2E5); // waste a bunch of cycles for no reason
            cli_uart_putc('.');
        }
        cli_uart_puts("\r\n");
        print_motd(&ush);
    }

    // copy the CLI ASCII header into RAM
    char *cli_header = pvPortMalloc(strlen(bbos_header_ascii+1));
    strcpy(cli_header, bbos_header_ascii);
    // print the ASCII header before dropping into the CLI
    shell_print(&ush, cli_header);
    // free up the RAM
    vPortFree(cli_header);

    while(true) {
        // peek into the print queue to see if an item is available
        if (xQueuePeek(print_queue, (void *)&print_string, 0) == pdTRUE) {
            // only pull an item from the queue if microshell is available to process it
            // note that if any characters have been entered at the prompt, it will
            // block prints from the queue so as not to interfere with user input
            if (ush.state == USH_STATE_READ_CHAR && ush.in_pos == 0) {
                if (xQueueReceive(print_queue, (void *)&print_string, 0) == pdTRUE) { // TODO: Make all the shells receive this queue
                    shell_print(&ush, print_string);
                }
            }
        }

        shell_service(&ush); // the main cli service gets called forever in a loop

        // update this task's schedule
        task_sched_update(REPEAT_CLI, DELAY_CLI);
    }
}