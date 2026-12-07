#ifndef GPGPU_SD_H
#define GPGPU_SD_H

/*
 * The SD card launcher of the monitor: programs, their arguments and their
 * data files come from the card instead of the UART.
 *
 *   0:/apps.txt   the manifest: one [app] block per program (see apps.txt in
 *                 tools/sd/ for the format)
 *   0:/menu.elf   the menu program; the monitor runs it, it draws the list
 *                 on HDMI and returns the choice as its exit status
 *   0:/<p>.elf    the programs (software programs:<p>:host, <p>_a9.elf)
 *   0:/<data>     data files loaded into DDR before a program starts
 *
 * A program is read from the card every time it runs, so its .data starts
 * fresh. A data file stays in DDR while nothing else is loaded there.
 */

#include "xil_types.h"

/* The menu's exit statuses. */
#define GPGPU_SD_MENU_MONITOR 99   /* leave the menu for the UART monitor */
#define GPGPU_SD_MENU_RUN     100  /* 100 + n: run program n of the manifest */

/* Mount the card and read the manifest. Returns the number of programs, or
 * -1 without a card or manifest. */
int gpgpu_sd_init(void);

/* Print the manifest. */
void gpgpu_sd_list(void);

/* Load program n (and its data file) from the card and run it. Returns its
 * exit status, or -1 if it could not be loaded. */
int gpgpu_sd_run(u32 n);

/* Run menu.elf, then the program it returns, then the menu again, until the
 * menu returns GPGPU_SD_MENU_MONITOR or fails. */
void gpgpu_sd_menu(void);

#endif /* GPGPU_SD_H */
