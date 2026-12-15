/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Unicode console output
 */

#pragma once

/* Input is an array of UTF-16 WCHARs. InputBufferLength is in bytes. */
#define IOCTL_CONSOLE_WRITE_UNICODE CTL_CODE(FILE_DEVICE_SCREEN, 0x823, METHOD_BUFFERED, FILE_WRITE_ACCESS)
