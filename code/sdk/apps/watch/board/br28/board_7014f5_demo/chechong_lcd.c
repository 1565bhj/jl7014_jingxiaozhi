#include "app_config.h"

#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "asm/gpio.h"
#include "asm/spi.h"
#include "asm/timer.h"
#include "chechong_lcd.h"
#include "ui/lcd_spi/lcd_gc9b72_boe2_1.h"

#if TCFG_CC_LCD_ENABLE

#if !TCFG_HW_SPI1_ENABLE || TCFG_UI_ENABLE || TCFG_SPI_LCD_ENABLE
#error "GC9B72 SPI1 test requires SPI1 enabled and the UI/IMD path disabled"
#endif

enum { WIDTH = GC9B72_WIDTH, HEIGHT = GC9B72_HEIGHT,
       ROWS_PER_TICK = 4, DRAW_PERIOD_MS = 10 };
enum lcd_phase { RESET_LOW, RESET_RELEASE, CONFIGURE_PANEL, DRAW, READY };
enum lcd_frame { RED, GREEN, BLUE, CHART };

/* Include the command in bytes[0], so even parameterless commands have data.
 * Delay entries are interpreted by lcd_tick, never as busy waits in a timer.
 */
static const struct {
    u8 size;
    u8 delay_ms;
    u8 bytes[33];
} panel_init[] = {
#define GC9B72_SPI_CMD(...) {sizeof((u8[]){__VA_ARGS__}), 0, {__VA_ARGS__}},
#define GC9B72_SPI_DELAY(ms) {0, ms, {0}},
    GC9B72_INIT_SEQUENCE(GC9B72_SPI_CMD, GC9B72_SPI_DELAY)
#undef GC9B72_SPI_CMD
#undef GC9B72_SPI_DELAY
};

static const u16 colors[] = {0xf800, 0x07e0, 0x001f};
static const char *const frame_names[] = {"RED", "GREEN", "BLUE", "CHART"};
static u8 line[WIDTH * 2] __attribute__((aligned(4)));
static enum lcd_phase phase;
static enum lcd_frame frame;
static u16 next_row;
static u16 init_index;
static u16 timer_id;
static u8 spi_is_open;
static u32 wait_start_ms;
static u16 wait_ms;

/* The caller holds CS low through the command and all of its data. */
static int send_command(u8 cmd, const u8 *data, unsigned count)
{
    gpio_set_output_value(TCFG_CC_LCD_DC, 0);
    int err = spi_send_byte(SPI1, cmd);
    gpio_set_output_value(TCFG_CC_LCD_DC, 1);
    for (unsigned i = 0; !err && i < count; ++i) {
        err = spi_send_byte(SPI1, data[i]);
    }
    return err;
}

static int set_window(u16 x, u16 y, u16 width, u16 height)
{
    u16 last_x = x + width - 1;
    u16 last_y = y + height - 1;
    const u8 columns[] = {x >> 8, x & 0xff, last_x >> 8, last_x & 0xff};
    const u8 rows[] = {y >> 8, y & 0xff, last_y >> 8, last_y & 0xff};
    int err = send_command(0x2a, columns, sizeof(columns));
    return err ? err : send_command(0x2b, rows, sizeof(rows));
}

static int configure_panel(u16 *delay)
{
    while (init_index < ARRAY_SIZE(panel_init)) {
        unsigned i = init_index++;
        if (panel_init[i].delay_ms) {
            *delay = panel_init[i].delay_ms;
            return 0;
        }
        int err = send_command(panel_init[i].bytes[0],
                               &panel_init[i].bytes[1], panel_init[i].size - 1);
        if (err) {
            return err;
        }
    }
    phase = DRAW;
    return 0;
}

static void make_line(u16 y)
{
    for (unsigned x = 0; x < WIDTH; ++x) {
        u16 pixel;
        if (frame != CHART) {
            pixel = colors[frame];
        } else if (x < 2 || x >= WIDTH - 2 || y < 2 || y >= HEIGHT - 2) {
            pixel = 0xffff;       /* two-pixel outline shows the full window */
        } else if (x >= 18 && x < 44 && y >= 18 && y < 50 && (x < 24 || y >= 44)) {
            pixel = 0xffff;       /* upright L in the top left */
        } else if (x >= WIDTH - 44 && x < WIDTH - 18 &&
                   y >= HEIGHT - 44 && y < HEIGHT - 18) {
            pixel = 0xffff;       /* square in the bottom right */
        } else if ((x >= WIDTH / 2 - 2 && x < WIDTH / 2 + 2) ||
                   (y >= HEIGHT / 2 - 2 && y < HEIGHT / 2 + 2)) {
            pixel = 0x0000;       /* black centre cross shows axis placement */
        } else {
            pixel = colors[x / (WIDTH / 3)];
        }
        line[2 * x] = pixel >> 8;
        line[2 * x + 1] = pixel & 0xff;
    }
}

/* spi_dma_send waits for completion in cpu/br28/spi.c. Do not replace it with
 * the asynchronous ISR API without adding source-buffer lifetime management.
 */
static int send_line(const u8 *data, unsigned bytes)
{
    /* Staging keeps arbitrary source rows aligned for DMA and skips padding. */
    if (data != line) {
        memcpy(line, data, bytes);
    }
    int sent = spi_dma_send(SPI1, line, bytes);
    return sent == bytes ? 0 : (sent < 0 ? sent : -EIO);
}

static int draw_rows(void)
{
    u16 end = next_row + ROWS_PER_TICK;
    if (end > HEIGHT) {
        end = HEIGHT;
    }
    int err = set_window(0, next_row, WIDTH, end - next_row);
    if (!err) {
        err = send_command(0x2c, NULL, 0);
    }
    for (; !err && next_row < end; ++next_row) {
        make_line(next_row);
        err = send_line(line, sizeof(line));
    }
    return err;
}

static void cancel_timer(void)
{
    if (timer_id) {
        sys_timer_del(timer_id);
        timer_id = 0;
    }
}

static void release_bus(void)
{
    cancel_timer();
    gpio_direction_output(TCFG_CC_LCD_CS, 1);
    if (spi_is_open) {
        spi_close(SPI1);
        spi_is_open = 0;
    }
}

void chechong_lcd_stop(void)
{
    release_bus();
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    gpio_direction_output(TCFG_CC_LCD_RESET, 0);
}

int chechong_lcd_is_ready(void)
{
    return spi_is_open && phase == READY;
}

int chechong_lcd_write_rect(u16 x, u16 y, u16 width, u16 height,
                            const void *pixels, u32 stride)
{
    if (!spi_is_open) {
        return -ENODEV;
    }
    if (phase != READY) {
        return -EBUSY;
    }
    if (!pixels || !width || !height || x >= WIDTH || y >= HEIGHT ||
        width > WIDTH - x || height > HEIGHT - y || stride < width * 2u ||
        (height > 1 && stride > (0xffffffffu - width * 2u) / (height - 1))) {
        return -EINVAL;
    }
    gpio_set_output_value(TCFG_CC_LCD_CS, 0);
    int err = set_window(x, y, width, height);
    if (!err) {
        err = send_command(0x2c, NULL, 0);
    }
    const u8 *src = pixels;
    for (unsigned row = 0; !err && row < height; ++row) {
        err = send_line(src + row * stride, width * 2u);
    }
    gpio_set_output_value(TCFG_CC_LCD_CS, 1);
    if (err) {
        printf("[LCD] rectangle write failed: %d\n", err);
        chechong_lcd_stop();
    }
    return err;
}

static void lcd_tick(void *priv)
{
    u16 delay = DRAW_PERIOD_MS;
    int err = 0;
    /* Measure from the completed operation, including across counter wrap. */
    if (!timer_id || (u32)(timer_get_ms() - wait_start_ms) < wait_ms) {
        return;
    }
    gpio_set_output_value(TCFG_CC_LCD_CS, 0);
    switch (phase) {
    case RESET_LOW:
        gpio_set_output_value(TCFG_CC_LCD_RESET, 0);
        phase = RESET_RELEASE;
        delay = GC9B72_RESET_LOW_MS;
        break;
    case RESET_RELEASE:
        gpio_set_output_value(TCFG_CC_LCD_RESET, 1);
        phase = CONFIGURE_PANEL;
        delay = GC9B72_RESET_RELEASE_MS;
        break;
    case CONFIGURE_PANEL:
        err = configure_panel(&delay);
        break;
    case DRAW:
        err = draw_rows();
        break;
    case READY:
        gpio_set_output_value(TCFG_CC_LCD_CS, 1);
        return;
    }
    gpio_set_output_value(TCFG_CC_LCD_CS, 1);
    if (err) {
        printf("[LCD] SPI error %d at init %u row %u\n", err, init_index, next_row);
        chechong_lcd_stop();
        return;
    }
    if (next_row == HEIGHT) {
        printf("[LCD] frame sent: %s\n", frame_names[frame]);
        if (frame == RED) {
            gpio_set_output_value(TCFG_CC_LCD_BACKLIGHT, 1);
        }
        if (frame == CHART) {
            phase = READY;
            cancel_timer();       /* keep SPI open for subsequent rectangle writes */
            puts("[LCD] GC9B72 ready: RGB bars, white border, top-left L, bottom-right square\n");
            return;
        }
        ++frame;
        next_row = 0;
        delay = 1500;
    }
    wait_start_ms = timer_get_ms();
    wait_ms = delay;
}

void chechong_lcd_start(void)
{
    if (spi_is_open || timer_id) {
        return;
    }
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    gpio_direction_output(TCFG_CC_LCD_CS, 1);
    gpio_direction_output(TCFG_CC_LCD_DC, 1);
    gpio_set_die(TCFG_CC_LCD_RESET, 1);
    gpio_direction_output(TCFG_CC_LCD_RESET, 1);
    if (spi_open(SPI1)) {
        puts("[LCD] SPI1 open failed\n");
        chechong_lcd_stop();
        return;
    }
    spi_is_open = 1;
    phase = RESET_LOW;
    frame = RED;
    next_row = 0;
    init_index = 0;
    wait_start_ms = timer_get_ms();
    wait_ms = GC9B72_RESET_HIGH_MS;
    timer_id = sys_timer_add(NULL, lcd_tick, DRAW_PERIOD_MS);
    if (!timer_id) {
        puts("[LCD] timer allocation failed\n");
        chechong_lcd_stop();
        return;
    }
    printf("[LCD] GC9B72 %ux%u SPI1 %uHz RGB565 MSB-first\n",
           (unsigned)WIDTH, (unsigned)HEIGHT, (unsigned)spi_get_baud(SPI1));
}
#else
/* Keep reset/PG3 available for GPS when the display path is disabled. */
void chechong_lcd_start(void)
{
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    puts("[LCD] SPI1 display disabled\n");
}

void chechong_lcd_stop(void)
{
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
}

int chechong_lcd_is_ready(void)
{
    return 0;
}

int chechong_lcd_write_rect(u16 x, u16 y, u16 width, u16 height,
                            const void *pixels, u32 stride)
{
    return -ENODEV;
}
#endif /* TCFG_CC_LCD_ENABLE */
#endif /* CONFIG_BOARD_CHECHONG */
