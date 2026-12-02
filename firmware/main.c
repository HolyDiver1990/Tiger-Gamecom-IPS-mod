// game.com IPS mod — Pico 2 (RP2350) + ER-TFT3.92-1 (ST7796S, 8080 8-bit).
//
// Licensed under GPL-3.0 (see LICENSE). The LCD capture part (PIO programs,
// DMA setup, frame decoding and blending) comes from zwenergy/game.video,
// which is GPL-3.0: https://github.com/zwenergy/game.video
//
// Capture: zwenergy/game.video logic (PIO + DMA, 4-frame blending for grey
// levels), moved to GP16..GP21:
//   DAT0..DAT3 = GP16..GP19, DCLK = GP20, VSYNC = GP21 (all through 2.2k/3.3k dividers)
// Panel (same as the Watara build):
//   DB0..DB7 = GP0..GP7, WR = GP8, RD = GP9, DC = GP10, CS = GP11, RST = GP12
//
// Calibration over USB (serial, 115200 is ignored by USB CDC). One command per line:
//   x N   window X        y N   window Y
//   w N   image width     h N   image height
//   r N   rotation 0..3   f 0/1 outline frame around the image
//   t 0/1 test pattern instead of the game   i 0/1 invert grey levels
//   b 1..4 how many frames are blended into one picture (grey levels vs. ghosting)
//   s     save to flash   g     print current settings   B  reboot into BOOTSEL (USB drive)
// Every command answers with one line: "cfg x=.. y=.. w=.. h=.. r=.. f=.. t=.. i=.."
//
// LED: blinks while game.com frames arrive, stays on when there is no signal.

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/flash.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "pico/bootrom.h"
#include "captureVideo.pio.h"
#include "frameStart.pio.h"
#include "frameStartNotifier.pio.h"

// ---------------------------------------------------------------- game.com
#define GC_D0     16
#define GC_DCLK   20
#define GC_VSYNC  21
#define GC_W      200
#define GC_H      160
#define GC_RAW_WORDS ((GC_W * GC_H) / 32)          // 8 samples x 4 px per 32-bit word
#define FRAMEBLEND 4
#define VSYNC_WAIT_CNT (((GC_W * GC_H) / 4) - 40)  // as in game.video

static uint32_t rawFB[GC_RAW_WORDS * 2];
static uint32_t slotFB[FRAMEBLEND][GC_RAW_WORDS];
static uint32_t snapFB[FRAMEBLEND][GC_RAW_WORDS];   // stable copy for decoding
static volatile uint32_t last_slot = 0;
static uint8_t  curFB[GC_W * GC_H];                // 0..4 per pixel
static volatile uint32_t frames_captured = 0;
static PIO cap_pio = pio0;
static uint notifier_sm;

// ---------------------------------------------------------------- panel
#define LCD_W 320
#define LCD_H 320
#define PIN_WR 8
#define PIN_RD 9
#define PIN_DC 10
#define PIN_CS 11
#define PIN_RST 12
#define DATA_MASK 0xFFu

static inline uint16_t gray565(uint8_t v) {   // panel is inverted + BGR, as on Watara
    return (uint16_t)~(((uint16_t)(v & 0xF8) << 8) | ((uint16_t)(v & 0xFC) << 3) | (v >> 3));
}
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)~(((uint16_t)(b & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (r >> 3));
}
static inline void wr_pulse(void) {
    gpio_put(PIN_WR, 0);
    __asm volatile("nop; nop; nop; nop; nop; nop;");
    gpio_put(PIN_WR, 1);
}
static inline void bus(uint8_t v) { gpio_put_masked(DATA_MASK, v); }
static void lcd_cmd(uint8_t c) { gpio_put(PIN_DC, 0); bus(c); wr_pulse(); }
static void lcd_dat(uint8_t d) { gpio_put(PIN_DC, 1); bus(d); wr_pulse(); }
static void lcd_dat16(uint16_t d) { lcd_dat(d >> 8); lcd_dat(d & 0xFF); }
static inline void px(uint16_t c) { bus(c >> 8); wr_pulse(); bus(c & 0xFF); wr_pulse(); }

static void lcd_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    lcd_cmd(0x2A); lcd_dat16(x0); lcd_dat16(x1);
    lcd_cmd(0x2B); lcd_dat16(y0); lcd_dat16(y1);
    lcd_cmd(0x2C);
    gpio_put(PIN_DC, 1);
}

// MADCTL per rotation. 0x40 is the orientation of the Watara build
// (FPC at the bottom = picture upright).
static const uint8_t madctl_rot[4] = {0x40, 0x20, 0x80, 0xE0};

static void lcd_init(void) {
    for (int g = 0; g <= 7; g++) { gpio_init(g); gpio_set_dir(g, GPIO_OUT); gpio_put(g, 0); }
    const uint pins[] = {PIN_WR, PIN_RD, PIN_DC, PIN_CS, PIN_RST};
    const int lvl[]   = {1, 1, 0, 0, 1};
    for (int i = 0; i < 5; i++) { gpio_init(pins[i]); gpio_set_dir(pins[i], GPIO_OUT); gpio_put(pins[i], lvl[i]); }
    gpio_put(PIN_RST, 0); sleep_ms(20);
    gpio_put(PIN_RST, 1); sleep_ms(120);
    lcd_cmd(0x11); sleep_ms(120);
    lcd_cmd(0x3A); lcd_dat(0x55);
    lcd_cmd(0x29); sleep_ms(20);
}

static void lcd_fill(uint16_t c) {
    lcd_window(0, 0, LCD_W - 1, LCD_H - 1);
    for (uint32_t n = 0; n < LCD_W * LCD_H; n++) px(c);
}

// ---------------------------------------------------------------- settings
#define CFG_MAGIC 0x47434951u   // "GCIQ" (v2: + blend)
typedef struct {
    uint32_t magic;
    int16_t x, y, w, h;
    uint8_t rot, frame, test, inv, blend;
} cfg_t;

static cfg_t cfg;
#define CFG_FLASH_OFS (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

static void cfg_defaults(void) {
    cfg.magic = CFG_MAGIC;
    cfg.w = 300; cfg.h = 240;                 // 1.5x of 200x160
    cfg.x = (LCD_W - cfg.w) / 2; cfg.y = (LCD_H - cfg.h) / 2;
    cfg.rot = 0; cfg.frame = 0; cfg.test = 0; cfg.inv = 0; cfg.blend = 4;
}

static void cfg_clamp(void) {
    if (cfg.w < 50) cfg.w = 50;
    if (cfg.h < 40) cfg.h = 40;
    if (cfg.w > LCD_W) cfg.w = LCD_W;
    if (cfg.h > LCD_H) cfg.h = LCD_H;
    if (cfg.x < 0) cfg.x = 0;
    if (cfg.y < 0) cfg.y = 0;
    if (cfg.x + cfg.w > LCD_W) cfg.x = LCD_W - cfg.w;
    if (cfg.y + cfg.h > LCD_H) cfg.y = LCD_H - cfg.h;
    cfg.rot &= 3;
    if (cfg.blend < 1 || cfg.blend > FRAMEBLEND) cfg.blend = FRAMEBLEND;
    cfg.frame = !!cfg.frame; cfg.test = !!cfg.test; cfg.inv = !!cfg.inv;
}

static void cfg_load(void) {
    const cfg_t *f = (const cfg_t *)(XIP_BASE + CFG_FLASH_OFS);
    if (f->magic == CFG_MAGIC) cfg = *f; else cfg_defaults();
    cfg_clamp();
}

static void flash_write_cb(void *p) {
    static uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof page);
    memcpy(page, p, sizeof(cfg_t));
    flash_range_erase(CFG_FLASH_OFS, FLASH_SECTOR_SIZE);
    flash_range_program(CFG_FLASH_OFS, page, FLASH_PAGE_SIZE);
}

static bool cfg_save(void) {
    return flash_safe_execute(flash_write_cb, &cfg, 500) == PICO_OK;
}

static void cfg_print(void) {
    printf("cfg x=%d y=%d w=%d h=%d r=%d f=%d t=%d i=%d b=%d\n",
           cfg.x, cfg.y, cfg.w, cfg.h, cfg.rot, cfg.frame, cfg.test, cfg.inv, cfg.blend);
}

// ---------------------------------------------------------------- capture
static void capture_init(void) {
    for (uint p = GC_D0; p <= GC_VSYNC; p++) gpio_disable_pulls(p);   // dividers drive the pins

    uint off_cap = pio_add_program(cap_pio, &captureVideo_program);
    uint sm_cap = pio_claim_unused_sm(cap_pio, true);
    uint off_fs = pio_add_program(cap_pio, &frameStart_program);
    uint sm_fs = pio_claim_unused_sm(cap_pio, true);
    uint off_nt = pio_add_program(cap_pio, &frameStartNotifier_program);
    notifier_sm = pio_claim_unused_sm(cap_pio, true);

    int fill = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(fill);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, pio_get_dreq(cap_pio, sm_cap, false));
    dma_channel_configure(fill, &c, rawFB, &cap_pio->rxf[sm_cap],
                          dma_encode_endless_transfer_count(), false);

    int reset = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config(reset);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(cap_pio, sm_fs, false));
    dma_channel_configure(reset, &c, &dma_hw->ch[fill].write_addr, &cap_pio->rxf[sm_fs],
                          dma_encode_endless_transfer_count(), false);

    dma_start_channel_mask((1u << fill) | (1u << reset));

    frameStart_program_init(cap_pio, sm_fs, off_fs);
    frameStartNotifier_program_init(cap_pio, notifier_sm, off_nt);
    pio_sm_put(cap_pio, sm_fs, (uint32_t)rawFB);
    pio_sm_put(cap_pio, sm_fs, VSYNC_WAIT_CNT);
    pio_sm_put(cap_pio, notifier_sm, VSYNC_WAIT_CNT);
    captureVideo_program_init(cap_pio, sm_cap, off_cap, GC_D0);
}

// Core 1: copy every finished frame out of the DMA buffer right away,
// before the next frame overwrites it.
static void core1_main(void) {
    multicore_lockout_victim_init();
    uint slot = 0;
    while (true) {
        if (!pio_sm_is_rx_fifo_empty(cap_pio, notifier_sm)) {
            memcpy(slotFB[slot], rawFB, GC_RAW_WORDS * 4);
            pio_sm_get(cap_pio, notifier_sm);
            last_slot = slot;
            slot = (slot + 1) % FRAMEBLEND;
            frames_captured++;
        }
    }
}

// Decode the 4 captured frames into curFB (0..4 per pixel). Data comes
// column by column: each DCLK = 4 vertical pixels, 40 DCLKs per column.
static void decode(void) {
    // Take the newest cfg.blend frames, copied right after a frame arrived so
    // core 1 cannot overwrite them while we decode.
    uint32_t newest = last_slot;
    for (uint k = 0; k < cfg.blend; k++)
        memcpy(snapFB[k], slotFB[(newest + FRAMEBLEND - k) % FRAMEBLEND], GC_RAW_WORDS * 4);
    memset(curFB, 0, sizeof curFB);
    for (uint b = 0; b < cfg.blend; b++) {
        uint x = 0, y = 0, rot = 0;
        for (uint s = 0; s < GC_RAW_WORDS; s++) {
            uint32_t smp = ~snapFB[b][s];
            for (uint g = 0; g < 8; g++) {
                uint32_t grp = smp >> (g * 4);
                if (x < GC_W) {
                    uint8_t *p = &curFB[x + y * GC_W];
                    p[0]        += (grp >> 0) & 1;
                    p[GC_W]     += (grp >> 1) & 1;
                    p[2 * GC_W] += (grp >> 2) & 1;
                    p[3 * GC_W] += (grp >> 3) & 1;
                }
                if (rot < 39) { rot++; y += 4; } else { rot = 0; y = 0; x++; }
            }
        }
    }
}

// ---------------------------------------------------------------- render
static uint16_t pal[FRAMEBLEND + 1];
static uint8_t col_src[LCD_W], row_src[LCD_H];

static void render_setup(void) {
    for (int i = 0; i <= FRAMEBLEND; i++) {   // linear grey ramp over 0..blend
        int v = i >= cfg.blend ? 255 : (i * 255) / cfg.blend;
        pal[i] = gray565(cfg.inv ? 255 - v : v);
    }
    for (int dx = 0; dx < cfg.w; dx++) col_src[dx] = (uint8_t)((dx * GC_W) / cfg.w);
    for (int dy = 0; dy < cfg.h; dy++) row_src[dy] = (uint8_t)((dy * GC_H) / cfg.h);
    lcd_cmd(0x36); lcd_dat(madctl_rot[cfg.rot]);
    lcd_fill(gray565(0));
    if (cfg.frame) {   // 1-px outline just outside the image
        uint16_t c = rgb565(255, 0, 0);
        int x0 = cfg.x - 1, y0 = cfg.y - 1, x1 = cfg.x + cfg.w, y1 = cfg.y + cfg.h;
        if (y0 >= 0) { lcd_window(cfg.x, y0, cfg.x + cfg.w - 1, y0); for (int i = 0; i < cfg.w; i++) px(c); }
        if (y1 < LCD_H) { lcd_window(cfg.x, y1, cfg.x + cfg.w - 1, y1); for (int i = 0; i < cfg.w; i++) px(c); }
        if (x0 >= 0) { lcd_window(x0, cfg.y, x0, cfg.y + cfg.h - 1); for (int i = 0; i < cfg.h; i++) px(c); }
        if (x1 < LCD_W) { lcd_window(x1, cfg.y, x1, cfg.y + cfg.h - 1); for (int i = 0; i < cfg.h; i++) px(c); }
    }
}

static void render_game(void) {
    lcd_window(cfg.x, cfg.y, cfg.x + cfg.w - 1, cfg.y + cfg.h - 1);
    for (int dy = 0; dy < cfg.h; dy++) {
        const uint8_t *row = &curFB[row_src[dy] * GC_W];
        for (int dx = 0; dx < cfg.w; dx++) px(pal[row[col_src[dx]]]);
    }
}

// Test pattern in game.com coordinates (200x160), scaled like the game:
// grid every 20 source px, white border, corner marks, grey ramp.
static void render_test(void) {
    lcd_window(cfg.x, cfg.y, cfg.x + cfg.w - 1, cfg.y + cfg.h - 1);
    for (int dy = 0; dy < cfg.h; dy++) {
        int sy = row_src[dy];
        for (int dx = 0; dx < cfg.w; dx++) {
            int sx = col_src[dx];
            uint16_t c;
            if (sx == 0 || sy == 0 || sx == GC_W - 1 || sy == GC_H - 1) c = gray565(255);
            else if (sx < 16 && sy < 16) c = rgb565(255, 0, 0);            // top-left: red
            else if (sx >= GC_W - 16 && sy < 16) c = rgb565(0, 255, 0);    // top-right: green
            else if (sy >= 60 && sy < 100 && sx >= 25 && sx < 175) c = pal[(sx - 25) / 30];
            else if (sx % 20 == 0 || sy % 20 == 0) c = gray565(90);
            else c = gray565(0);
            px(c);
        }
    }
}

// ---------------------------------------------------------------- commands
static char line[32];
static int line_len = 0;

static void handle_line(void) {
    line[line_len] = 0;
    line_len = 0;
    char cmd = line[0];
    int v = atoi(line + 1);
    bool redraw = true;
    switch (cmd) {
        case 'x': cfg.x = v; break;
        case 'y': cfg.y = v; break;
        case 'w': cfg.w = v; break;
        case 'h': cfg.h = v; break;
        case 'r': cfg.rot = v; break;
        case 'f': cfg.frame = v; break;
        case 't': cfg.test = v; break;
        case 'i': cfg.inv = v; break;
        case 'b': cfg.blend = v; break;
        case 'd': cfg_defaults(); break;
        case 's': redraw = false; printf(cfg_save() ? "saved\n" : "save failed\n"); break;
        case 'g': redraw = false; break;
        case 'B': printf("bootsel\n"); sleep_ms(100); reset_usb_boot(0, 0); break;
        default: return;
    }
    if (redraw) { cfg_clamp(); render_setup(); }
    cfg_print();
}

static void poll_usb(void) {
    int ch;
    while ((ch = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT) {
        if (ch == '\n' || ch == '\r') { if (line_len) handle_line(); }
        else if (line_len < (int)sizeof line - 1) line[line_len++] = (char)ch;
    }
}

// ---------------------------------------------------------------- main
int main(void) {
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(2);
    set_sys_clock_khz(240000, true);   // same speed the Watara build ran the panel at
    stdio_init_all();

    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_LED_PIN, 1);

    cfg_load();
    lcd_init();
    render_setup();

    capture_init();
    multicore_launch_core1(core1_main);

    uint32_t last = 0, last_seen_ms = 0;
    while (true) {
        poll_usb();
        uint32_t now = to_ms_since_boot(get_absolute_time());
        uint32_t fc = frames_captured;
        bool signal = (fc != last);
        if (signal) { last = fc; last_seen_ms = now; }

        if (cfg.test) {
            render_test();
        } else if (signal) {
            decode();
            render_game();
        }

        // LED: blink ~2 Hz while frames arrive, solid when there is no signal.
        bool alive = (now - last_seen_ms) < 300;
        gpio_put(PICO_DEFAULT_LED_PIN, alive ? ((now / 250) & 1) : 1);
    }
}
