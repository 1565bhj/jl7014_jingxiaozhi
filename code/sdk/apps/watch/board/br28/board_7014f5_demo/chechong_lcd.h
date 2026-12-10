#ifndef CHECHONG_LCD_H
#define CHECHONG_LCD_H

#include "typedef.h"

/* Start the asynchronous reset/init and RED/GREEN/BLUE/CHART bring-up test. */
void chechong_lcd_start(void);
void chechong_lcd_stop(void);
int chechong_lcd_is_ready(void);

/* Synchronous write after the test finishes. RGB565 bytes are MSB first;
 * stride is in bytes and may include row padding. Calls must be serialized
 * with start/stop by the caller, from task context. Returns 0 or negative errno.
 * The source buffer is reusable when this function returns (DMA has finished).
 */
int chechong_lcd_write_rect(u16 x, u16 y, u16 width, u16 height,
                            const void *pixels, u32 stride);

#endif
