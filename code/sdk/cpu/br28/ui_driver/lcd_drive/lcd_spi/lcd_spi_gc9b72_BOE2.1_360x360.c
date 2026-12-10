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

#define LCD_W 360
#define LCD_H 360
#define LCD_BLOCK_H 20
#define BUF_NUM 2

/* Preserve supplier register order, reverse-scan mapping (EC=87) and delays. */
static const u8 lcd_spi_gc9b72_cmdlist[] ALIGNED(4) = {
    _BEGIN_, 0xFE, _END_,
    _BEGIN_, 0xEF, _END_,
    _BEGIN_, 0x80, 0x19, _END_,
    _BEGIN_, 0x82, 0x09, _END_,
    _BEGIN_, 0x83, 0x03, _END_,
    _BEGIN_, 0x88, 0x00, _END_,
    _BEGIN_, 0x89, 0x38, _END_,
    _BEGIN_, 0x8A, 0x40, _END_,
    _BEGIN_, 0x8B, 0x0A, _END_,
    _BEGIN_, 0x8C, 0x00, _END_,
    _BEGIN_, 0x81, 0xFF, _END_,
    _BEGIN_, 0x84, 0xFF, _END_,
    _BEGIN_, 0x85, 0xFF, _END_,
    _BEGIN_, 0x86, 0xFF, _END_,
    _BEGIN_, 0x87, 0xFF, _END_,
    _BEGIN_, 0x8E, 0xFF, _END_,
    _BEGIN_, 0x8F, 0xFF, _END_,
    _BEGIN_, 0x98, 0x3E, _END_,
    _BEGIN_, 0x99, 0x3E, _END_,
    _BEGIN_, 0x7D, 0x72, _END_,
    _BEGIN_, 0x70, 0x02, 0x03, 0x03, 0x06, 0x03, 0x03, 0x09, 0x07, 0x09, 0x03, _END_,
    _BEGIN_, 0x90, 0x06, 0x06, 0x01, 0x01, _END_,
    _BEGIN_, 0x93, 0x02, 0xFF, 0x00, _END_,
    _BEGIN_, 0xCB, 0x02, _END_,
    _BEGIN_, 0xFB, 0x00, 0x00, _END_,
    _BEGIN_, 0xF6, 0xC0, _END_,
    _BEGIN_, 0x6C, 0x00, 0x00, 0x22, 0x00, 0xCC, 0x04, 0x58, _END_,
    _BEGIN_, 0xAA, 0x0B, 0x00, _END_,
    _BEGIN_, 0xEC, 0x87, _END_,
    _BEGIN_, 0xF9, 0x40, _END_,
    _BEGIN_, 0xEB, 0x01, 0x67, _END_,
    _BEGIN_, 0x74, 0x01, 0x60, 0x00, 0x00, 0x00, 0x00, _END_,
    _BEGIN_, 0xB5, 0x14, 0x14, 0x14, _END_,
    _BEGIN_, 0x6E, 0x0B, 0x0B, 0x09, 0x09, 0x13, 0x13, 0x11, 0x11, 0x16, 0x15, 0x01, 0x04, 0x00, 0x1E, 0x10, 0x00, 0x00, 0x10, 0x1E, 0x00, 0x04, 0x08, 0x15, 0x16, 0x12, 0x12, 0x14, 0x14, 0x0A, 0x0A, 0x0C, 0x0C, _END_,
    _BEGIN_, 0x60, 0x38, 0x1C, 0x13, 0x56, _END_,
    _BEGIN_, 0x61, 0xF8, 0x0A, 0x13, 0x56, _END_,
    _BEGIN_, 0x62, 0xF8, 0x0B, 0x13, 0x56, _END_,
    _BEGIN_, 0x63, 0x38, 0x1C, 0x13, 0x56, _END_,
    _BEGIN_, 0x64, 0x38, 0x20, 0x72, 0xF8, 0x13, 0x56, _END_,
    _BEGIN_, 0x65, 0x78, 0x1A, 0x70, 0x0B, 0x56, 0x13, _END_,
    _BEGIN_, 0x66, 0x38, 0x24, 0x72, 0xFC, 0x13, 0x56, _END_,
    _BEGIN_, 0x68, 0xB3, 0x08, 0x0E, 0x08, 0x0E, 0x0A, 0x0A, _END_,
    _BEGIN_, 0x69, 0xB3, 0x08, 0x0E, 0x08, 0x0E, 0x0A, 0x0A, _END_,
    _BEGIN_, 0x6A, 0x00, 0x00, _END_,
    _BEGIN_, 0x3A, 0x05, _END_,
    _BEGIN_, 0x36, 0x00, _END_,
    _BEGIN_, 0xB6, 0x00, 0x60, _END_,
    _BEGIN_, 0x7C, 0xB6, 0x29, _END_,
    _BEGIN_, 0xAC, 0x40, _END_,
    _BEGIN_, 0xC3, 0x1A, _END_,
    _BEGIN_, 0xC4, 0x24, _END_,
    _BEGIN_, 0xC9, 0x2F, _END_,
    _BEGIN_, 0xF0, 0x11, 0x17, 0x08, 0x06, 0x05, 0x38, _END_,
    _BEGIN_, 0xF1, 0x4D, 0x72, 0x72, 0x2D, 0x34, 0x8F, _END_,
    _BEGIN_, 0xF2, 0x11, 0x17, 0x08, 0x06, 0x05, 0x38, _END_,
    _BEGIN_, 0xF3, 0x4D, 0x72, 0x72, 0x2D, 0x34, 0x8F, _END_,
    _BEGIN_, 0xB4, 0x0A, _END_,
    _BEGIN_, 0x35, 0x00, _END_,
    _BEGIN_, 0xFE, _END_,
    _BEGIN_, 0xEE, _END_,
    _BEGIN_, 0x11, _END_,
    _BEGIN_, REGFLAG_DELAY, 20, _END_,
    _BEGIN_, 0x29, _END_,
    _BEGIN_, REGFLAG_DELAY, 20, _END_,
};

extern struct lcd_platform_data *lcd_get_platform_data(void);

/* The common reset pulse is shorter than the supplier's 50 ms low interval. */
static void lcd_spi_gc9b72_reset(void)
{
    struct lcd_platform_data *lcd_dat = lcd_get_platform_data();
    ASSERT(lcd_dat->pin_reset != NO_CONFIG_PORT, "GC9B72 reset pin not configured");
    gpio_set_die(lcd_dat->pin_reset, 1);
    gpio_direction_output(lcd_dat->pin_reset, 1);
    delay_2ms(50 / 2);
    gpio_direction_output(lcd_dat->pin_reset, 0);
    delay_2ms(50 / 2);
    gpio_direction_output(lcd_dat->pin_reset, 1);
    delay_2ms(120 / 2);
}

static void lcd_spi_gc9b72_entersleep(void)
{
    lcd_write_cmd(0x28, NULL, 0);
    delay_2ms(20 / 2);
    lcd_write_cmd(0x10, NULL, 0);
    delay_2ms(20 / 2);
}

static void lcd_spi_gc9b72_exitsleep(void)
{
    lcd_write_cmd(0x11, NULL, 0);
    delay_2ms(20 / 2);
    lcd_write_cmd(0x29, NULL, 0);
    delay_2ms(20 / 2);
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
