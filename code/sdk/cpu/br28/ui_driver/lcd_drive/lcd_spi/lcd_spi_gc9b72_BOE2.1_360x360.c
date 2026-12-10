#include "app_config.h"

#if defined(TCFG_LCD_SPI_GC9B72_ENABLE) && TCFG_LCD_SPI_GC9B72_ENABLE

/*
 * BOE 2.1-inch GC9B72, 360x360, reverse scan, RGB565.
 * Source: BOE2.1+GC9B72_反扫_20251231_SPI&QSPI_MCU_1+2H1V.txt.
 * This port uses four-wire, single-data-line SPI through IMD (not generic SPI1).
 * QSPI/MCU transports and the supplier's RGB porch/PCLK settings are not used.
 * Before enabling, configure board LCD pins, LCD_LOGO "gc9b72" and the UI path.
 */
#define LCD_DRIVE_CONFIG SPI_4WIRE_RGB565_1T8B

#include "asm/imd.h"
#include "asm/imb.h"
#include "asm/gpio.h"
#include "includes.h"
#include "ui/ui_api.h"
#include "ui/lcd_spi/lcd_gc9b72_boe2_1.h"

#define LCD_W GC9B72_WIDTH
#define LCD_H GC9B72_HEIGHT
#define LCD_BLOCK_H 20
#define BUF_NUM 2

/* Preserve supplier register order, reverse-scan mapping (EC=87) and delays. */
static const u8 lcd_spi_gc9b72_cmdlist[] ALIGNED(4) = {
#define GC9B72_IMD_CMD(...) _BEGIN_, __VA_ARGS__, _END_,
#define GC9B72_IMD_DELAY(ms) _BEGIN_, REGFLAG_DELAY, ms, _END_,
    GC9B72_INIT_SEQUENCE(GC9B72_IMD_CMD, GC9B72_IMD_DELAY)
#undef GC9B72_IMD_CMD
#undef GC9B72_IMD_DELAY
};

extern struct lcd_platform_data *lcd_get_platform_data(void);

/* The common reset pulse is shorter than the supplier's 50 ms low interval. */
static void lcd_spi_gc9b72_reset(void)
{
    struct lcd_platform_data *lcd_dat = lcd_get_platform_data();
    ASSERT(lcd_dat->pin_reset != NO_CONFIG_PORT, "GC9B72 reset pin not configured");
    gpio_set_die(lcd_dat->pin_reset, 1);
    gpio_direction_output(lcd_dat->pin_reset, 1);
    delay_2ms(GC9B72_RESET_HIGH_MS / 2);
    gpio_direction_output(lcd_dat->pin_reset, 0);
    delay_2ms(GC9B72_RESET_LOW_MS / 2);
    gpio_direction_output(lcd_dat->pin_reset, 1);
    delay_2ms(GC9B72_RESET_RELEASE_MS / 2);
}

static void lcd_spi_gc9b72_entersleep(void)
{
    lcd_write_cmd(0x28, NULL, 0);
    delay_2ms(GC9B72_SLEEP_DELAY_MS / 2);
    lcd_write_cmd(0x10, NULL, 0);
    delay_2ms(GC9B72_SLEEP_DELAY_MS / 2);
}

static void lcd_spi_gc9b72_exitsleep(void)
{
    lcd_write_cmd(0x11, NULL, 0);
    delay_2ms(GC9B72_SLEEP_DELAY_MS / 2);
    lcd_write_cmd(0x29, NULL, 0);
    delay_2ms(GC9B72_SLEEP_DELAY_MS / 2);
}

static struct imd_param lcd_spi_gc9b72_param = {
    .scr_x = 0,
    .scr_y = 0,
    .scr_w = LCD_W,
    .scr_h = LCD_H,
    .in_width = LCD_W,
    .in_height = LCD_H,
    .in_format = OUTPUT_FORMAT_RGB565,
    .lcd_width = LCD_W,
    .lcd_height = LCD_H,
    .lcd_type = LCD_TYPE_SPI,
    .buffer_num = BUF_NUM,
    .buffer_size = LCD_W * LCD_BLOCK_H * 2,
    .fps = 60,
    .spi = {
        .spi_mode = SPI_IF_MODE(LCD_DRIVE_CONFIG),
        .pixel_type = PIXEL_TYPE(LCD_DRIVE_CONFIG),
        .out_format = OUT_FORMAT(LCD_DRIVE_CONFIG),
        .port = SPI_PORTA,
        .spi_dat_mode = SPI_MODE_UNIDIR,
    },
    .debug_mode_en = false,
    /* The panel outputs TE; waiting stays disabled until board TE is wired. */
    .te_en = false,
};

REGISTER_LCD_DEVICE(gc9b72) = {
    .logo = "gc9b72",
    .row_addr_align = 1,
    .column_addr_align = 1,
    .lcd_cmd = (void *)&lcd_spi_gc9b72_cmdlist,
    .cmd_cnt = sizeof(lcd_spi_gc9b72_cmdlist),
    .param = (void *)&lcd_spi_gc9b72_param,
    .reset = lcd_spi_gc9b72_reset,
    /* Use the common board backlight/PWM implementation. */
    .backlight_ctrl = NULL,
    .entersleep = lcd_spi_gc9b72_entersleep,
    .exitsleep = lcd_spi_gc9b72_exitsleep,
};

#endif /* TCFG_LCD_SPI_GC9B72_ENABLE */
