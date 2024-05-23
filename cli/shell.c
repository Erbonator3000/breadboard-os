/******************************************************************************
 * @file shell.h
 *
 * @brief Microshell instance definition, settings, & wrapper functions to use
 *        at CLI application level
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

#include <stdio.h>
#include <string.h>
#include <microshell.h>
#include "hardware_config.h"
#include "shell.h"
#include "services.h"
#include "service_queues.h"
#include "FreeRTOS.h"
#include "queue.h"
#include "rtos_utils.h"

// declare the extern functions to build the global directory structure - defined in individual source files
extern void shell_commands_add(struct ush_object *self);
extern void shell_root_mount(struct ush_object *self);
extern void shell_dev_mount(struct ush_object *self);
extern void shell_bin_mount(struct ush_object *self);
extern void shell_proc_mount(struct ush_object *self);
extern void shell_etc_mount(struct ush_object *self);
extern void shell_lib_mount(struct ush_object *self);
extern void shell_mnt_mount(struct ush_object *self);

void shell_init(struct ush_object *self, const struct ush_descriptor *ush_desc)
{
    // initialize microshell instance
    ush_init(self, ush_desc);

    // add commands
    shell_commands_add(self);

    // mount nodes (root must be first) - order printed with 'ls' follows reverse
    // of this mount order - if nodes are mounted on the fly later, they will
    // be on the top
    shell_root_mount(self);
    shell_lib_mount(self);
    shell_dev_mount(self);
    shell_proc_mount(self);
    shell_bin_mount(self);
    shell_etc_mount(self);
    shell_mnt_mount(self);
    // note that /mnt is currently mounted by storagemanager service
}

void shell_service(struct ush_object *self)
{
    ush_service(self);
}

void shell_print(struct ush_object *self, char *buf)
{
    // print buffer using microshell interface
    ush_print(self, buf);
    // wait until printing is finished to exit function (blocking)
    while(shell_is_printing(self)) {}
}

void shell_print_slow(struct ush_object *self, const char *buf) {
    uint16_t string_index = 0;
    char char_buf[2];
    bool end_of_string = false;

    // move through the print buffer one character at a time
    while (!end_of_string) {
        char_buf[0] = buf[string_index]; // copy current char into print buffer
        char_buf[1] = '\0'; // terminate the single char as a string
        if (buf[string_index] == '\n') { // upon newline block printing for specified delay time
            string_index++;
            task_delay_ms(SLOW_PRINT_LINE_DELAY_MS);
        }
        else if (buf[string_index] == '\0') { // end of print buffer
            end_of_string = true;
        }
        else {
            string_index++;
            task_delay_ms(SLOW_PRINT_CHAR_DELAY_MS);
        }
        if (!end_of_string) {
            ush_print(self, char_buf);
            while(shell_is_printing(self)) {}
        }
    }
}

bool shell_is_printing(struct ush_object *self)
{
    // check if microshell is currently in writing state
    if (self->state == USH_STATE_WRITE_CHAR) {
        ush_service(self); // keep servicing the shell if it is still writing chars
        return true;
    } else {
        return false;
    }
}

char * timestamp(void)
{
    static char timestamp_msg[TIMESTAMP_LEN]; // 14 bytes plus spaces and brackets, ~3 years before rollover
    snprintf(timestamp_msg, TIMESTAMP_LEN, "[%llu\t] ", get_time_us());
    return timestamp_msg;
}