/*
 * ESP32-S3  +  RY35002A (3.5" 320x480, ST7796S)  -  DISPLAY SPEED TEST
 * ---------------------------------------------------------------------------
 * Landscape 480x320 (max resolution). Two parts:
 *   1. Fill benchmark  -> raw bus throughput at the configured i80 clock.
 *   2. Live 3-lane scope: dummy ECG / PPG / bioZ waveforms, redrawn as fast
 *      as the panel allows, with the achieved refresh rate logged each second.
 *
 * Signals are generated as continuous functions of time and sampled on each
 * signal's own grid, so the number of distinct data points on screen matches
 * the sample rate over the visible time window:
 *   ECG  @ 250 Hz, PPG @ 125 Hz, bioZ @ 64 Hz.
 *
 * Pin map / wiring: bsp_config.h (from the schematic).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "driver/ledc.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_st7796.h"

#include "bsp_config.h"

static const char *TAG = "lcd_speed";

/* ---- Orientation (landscape 480x320) ------------------------------------
 * The four landscape rotations differ only by the MX/MY mirror bits and are
 * applied at RUNTIME (see ORIENTS[] / apply_orient()).
 *
 * FIND_ORIENT 1 -> on boot, cycle all four showing a big "ORIENT n". Read the
 *                  one where the text is upright and NOT mirrored, put that
 *                  number in DEFAULT_ORIENT, then set FIND_ORIENT 0. */
#define SCR_W 480
#define SCR_H 320
#define FIND_ORIENT    1
#define DEFAULT_ORIENT 0

#define N_LANES     3
#define LANE_H      (SCR_H / N_LANES)     /* px per lane */
#define BAND_ROWS   40                    /* fill benchmark band height */

/* ---- Colors (RGB565) ---- */
#define RGB565(r, g, b) ((uint16_t)(((r) & 0xF8) << 8 | ((g) & 0xFC) << 3 | ((b) >> 3)))
#define C_BG      RGB565(0, 0, 0)
#define C_GRIDMIN RGB565(10, 10, 14)    /* minor grid (subtle on black) */
#define C_GRIDMAJ RGB565(45, 60, 45)    /* major grid (dim green, ECG-paper feel) */
#define C_TEXT    RGB565(235, 235, 235)
#define TEXT_SCALE 2
#define C_ECG   RGB565(0, 255, 90)      /* green  */
#define C_PPG   RGB565(0, 200, 255)     /* cyan   */
#define C_BIOZ  RGB565(255, 210, 0)     /* amber  */
#define C_RED   RGB565(255, 0, 0)
#define C_GREEN RGB565(0, 255, 0)
#define C_BLUE  RGB565(0, 0, 255)

/* ---- Signal sample rates ---- */
#define FS_ECG   250.0f
#define FS_PPG   125.0f
#define FS_BIOZ  64.0f

/* Time base: pixels per second of sweep. Higher = zoomed in (more pixels per
 * beat => sharper QRS). Each pixel column is its own continuous sample, so
 * there is no fixed sampling rate. */
#define PX_PER_SEC 320.0f
#define WINDOW_S   (SCR_W / PX_PER_SEC)

#define BPM        96.0f                  /* heart rate; raise to pack more beats */
#define HR_HZ      (BPM / 60.0f)
#define PI_F       3.14159265f

/* ---- Backlight PWM ---- */
#define BL_MODE  LEDC_LOW_SPEED_MODE
#define BL_TMR   LEDC_TIMER_0
#define BL_CH    LEDC_CHANNEL_0

static esp_lcd_panel_handle_t    s_panel = NULL;
static esp_lcd_panel_io_handle_t s_io    = NULL;
static uint16_t *s_fb = NULL;                 /* one-lane / band scratch (DMA) */
static SemaphoreHandle_t s_blit_done = NULL;
static float s_fps = 0.0f;

/* The four landscape rotations (swap_xy always true; MX/MY differ). */
static const struct { bool mx, my; } ORIENTS[4] = {
    { false, false },   /* 0 */
    { true,  false },   /* 1 */
    { false, true  },   /* 2 */
    { true,  true  },   /* 3 */
};
static void apply_orient(int i)
{
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, ORIENTS[i].mx, ORIENTS[i].my);
}

/* -------------------------------------------------------------------------- */
/* DMA-completion callback: fires when a color transfer finishes.             */
static bool IRAM_ATTR on_blit_done(esp_lcd_panel_io_handle_t io,
                                   esp_lcd_panel_io_event_data_t *ed, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_blit_done, &hp);
    return hp == pdTRUE;
}

/* Blit a rectangle and block until the DMA transfer completes (so the shared
 * buffer is safe to reuse and benchmark timing reflects real throughput). */
static void blit(int x0, int y0, int x1, int y1, const uint16_t *buf)
{
    esp_lcd_panel_draw_bitmap(s_panel, x0, y0, x1, y1, buf);
    xSemaphoreTake(s_blit_done, portMAX_DELAY);
}

static void fill_screen(uint16_t color)
{
    for (int i = 0; i < SCR_W * BAND_ROWS; i++) s_fb[i] = color;
    for (int y = 0; y < SCR_H; y += BAND_ROWS) {
        int rows = (y + BAND_ROWS > SCR_H) ? (SCR_H - y) : BAND_ROWS;
        blit(0, y, SCR_W, y + rows, s_fb);
    }
}

/* -------------------------------------------------------------------------- */
/* Backlight                                                                  */
static void backlight_on(void)
{
    ledc_timer_config_t t = {
        .speed_mode = BL_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = BL_TMR, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t c = {
        .gpio_num = PIN_LCD_BL, .speed_mode = BL_MODE, .channel = BL_CH,
        .timer_sel = BL_TMR, .duty = 255, .hpoint = 0,   /* full brightness */
    };
    ESP_ERROR_CHECK(ledc_channel_config(&c));
}

/* -------------------------------------------------------------------------- */
/* LCD bring-up (i80 16-bit, landscape)                                       */
static void lcd_init(void)
{
    esp_lcd_i80_bus_handle_t i80_bus = NULL;
    esp_lcd_i80_bus_config_t bus_cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dc_gpio_num = PIN_LCD_RS,
        .wr_gpio_num = PIN_LCD_WR,
        .bus_width = 16,
        .data_gpio_nums = PIN_LCD_DATA_LIST,
        .max_transfer_bytes = SCR_W * LANE_H * sizeof(uint16_t) + 64,
        .psram_trans_align = 64,
        .sram_trans_align = 4,
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_cfg, &i80_bus));

    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 4,
        .dc_levels = { .dc_cmd_level = 0, .dc_data_level = 1 },
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80_bus, &io_cfg, &s_io));

    esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_blit_done };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(s_io, &cbs, NULL));

    esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7796(s_io, &pcfg, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    esp_lcd_panel_invert_color(s_panel, false);   /* your panel: INVOFF = black is black */
    apply_orient(DEFAULT_ORIENT);
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    ESP_LOGI(TAG, "LCD ready, landscape %dx%d, i80 @ %d MHz",
             SCR_W, SCR_H, LCD_PCLK_HZ / 1000000);
}

/* -------------------------------------------------------------------------- */
/* Raw throughput benchmark                                                   */
static void benchmark(void)
{
    const uint16_t cols[3] = { C_RED, C_GREEN, C_BLUE };
    const int N = 60;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < N; i++) fill_screen(cols[i % 3]);
    int64_t t1 = esp_timer_get_time();

    float sec  = (t1 - t0) / 1e6f;
    float fps  = N / sec;
    float mbps = (float)N * SCR_W * SCR_H * 2 / sec / 1e6f;
    ESP_LOGI(TAG, "Fill benchmark: %.1f FPS  (%.1f MB/s)  [%d full frames in %.3f s]",
             fps, mbps, N, sec);
}

/* -------------------------------------------------------------------------- */
/* Synthetic waveforms (t in seconds)                                         */
static inline float gaussf(float x, float mu, float sig)
{
    float d = (x - mu) / sig;
    return expf(-0.5f * d * d);
}

static float ecg_wave(float t)                 /* ~ -0.3 .. 1.0 */
{
    float ph = t * HR_HZ; ph -= floorf(ph);
    return  0.08f * gaussf(ph, 0.150f, 0.022f)   /* P */
          - 0.13f * gaussf(ph, 0.223f, 0.012f)   /* Q */
          + 1.05f * gaussf(ph, 0.250f, 0.014f)   /* R */
          - 0.25f * gaussf(ph, 0.278f, 0.014f)   /* S */
          + 0.28f * gaussf(ph, 0.500f, 0.045f);  /* T */
}

static float ppg_wave(float t)                 /* 0 .. ~1.1 */
{
    float ph = t * HR_HZ; ph -= floorf(ph);
    return 0.90f * gaussf(ph, 0.20f, 0.055f)     /* systolic peak */
         + 0.35f * gaussf(ph, 0.48f, 0.060f);    /* dicrotic notch */
}

static float bioz_wave(float t)                /* ~ -1 .. 1 */
{
    float resp = 0.80f * sinf(2 * PI_F * 0.25f * t);   /* respiration 15/min */
    float card = 0.15f * sinf(2 * PI_F * HR_HZ * t);   /* cardiac ripple */
    return resp + card;
}

/* ---- Tiny 5x7 font (columns, bit0 = top) ------------------------------- */
static const uint8_t *glyph(char c)
{
    static const uint8_t SP[]={0,0,0,0,0},           DOT[]={0,0,0x40,0,0},
        D0[]={0x3E,0x51,0x49,0x45,0x3E}, D1[]={0x00,0x42,0x7F,0x40,0x00},
        D2[]={0x42,0x61,0x51,0x49,0x46}, D3[]={0x21,0x41,0x45,0x4B,0x31},
        D4[]={0x18,0x14,0x12,0x7F,0x10}, D5[]={0x27,0x45,0x45,0x45,0x39},
        D6[]={0x3C,0x4A,0x49,0x49,0x30}, D7[]={0x01,0x71,0x09,0x05,0x03},
        D8[]={0x36,0x49,0x49,0x49,0x36}, D9[]={0x06,0x49,0x49,0x29,0x1E},
        LB[]={0x7F,0x49,0x49,0x49,0x36}, LC[]={0x3E,0x41,0x41,0x41,0x22},
        LE[]={0x7F,0x49,0x49,0x49,0x41}, LF[]={0x7F,0x09,0x09,0x09,0x01},
        LG[]={0x3E,0x41,0x49,0x49,0x7A}, LH[]={0x7F,0x08,0x08,0x08,0x7F},
        LI[]={0x00,0x41,0x7F,0x41,0x00}, LO[]={0x3E,0x41,0x41,0x41,0x3E},
        LP[]={0x7F,0x09,0x09,0x09,0x06}, LS[]={0x46,0x49,0x49,0x49,0x31},
        LZ[]={0x61,0x51,0x49,0x45,0x43};
    switch (c) {
        case '0':return D0; case '1':return D1; case '2':return D2; case '3':return D3;
        case '4':return D4; case '5':return D5; case '6':return D6; case '7':return D7;
        case '8':return D8; case '9':return D9; case '.':return DOT;
        case 'B':return LB; case 'C':return LC; case 'E':return LE; case 'F':return LF;
        case 'G':return LG; case 'H':return LH; case 'I':return LI; case 'O':return LO;
        case 'P':return LP; case 'S':return LS; case 'Z':return LZ;
        default: return SP;
    }
}

/* Draw text into an arbitrary buffer of size bw x bh. */
static void draw_text_buf(uint16_t *buf, int bw, int bh, int x, int y,
                          const char *s, uint16_t col, int sc)
{
    for (; *s; s++) {
        const uint8_t *g = glyph(*s);
        for (int cx = 0; cx < 5; cx++)
            for (int cy = 0; cy < 7; cy++)
                if (g[cx] & (1 << cy))
                    for (int i = 0; i < sc; i++)
                        for (int j = 0; j < sc; j++) {
                            int px = x + cx * sc + i, py = y + cy * sc + j;
                            if (px >= 0 && px < bw && py >= 0 && py < bh)
                                buf[py * bw + px] = col;
                        }
        x += 6 * sc;
    }
}

/* ---- Grid ---------------------------------------------------------------
 * Uniform graph paper. Vertical lines anchored at x=0; horizontal lines
 * centred on the lane midline (so the baseline IS a major line - no stray
 * bold line next to the grid). y is lane-local (0..LANE_H-1). */
#define GRID_MINOR 10
#define GRID_MAJOR 50
static inline uint16_t grid_px(int x, int y)
{
    int dy = y - (LANE_H / 2);
    if (dy < 0) dy = -dy;
    if ((x % GRID_MAJOR) == 0 || (dy % GRID_MAJOR) == 0) return C_GRIDMAJ;
    if ((x % GRID_MINOR) == 0 || (dy % GRID_MINOR) == 0) return C_GRIDMIN;
    return C_BG;
}

/* ---- Lane table ---------------------------------------------------------- */
typedef struct {
    uint16_t color;
    float (*fn)(float);
    float gain, dc;
    const char *label;
} lane_t;

static const lane_t LANES[N_LANES] = {
    { C_ECG,  ecg_wave,  0.42f, 0.00f, "ECG"  },
    { C_PPG,  ppg_wave,  0.34f, 0.45f, "PPG"  },
    { C_BIOZ, bioz_wave, 0.42f, 0.00f, "BIOZ" },
};

#define ERASE_AHEAD 16    /* width of the moving blank gap ahead of the cursor */

static int  g_last_y[N_LANES];
static long g_last_col = -1;

static inline int sample_y(const lane_t *p, double tcol)
{
    float v = p->fn((float)tcol);            /* continuous, one sample per pixel */
    int y = (int)(LANE_H / 2 - (v - p->dc) * p->gain * LANE_H);
    if (y < 0)          y = 0;
    if (y > LANE_H - 1)  y = LANE_H - 1;
    return y;
}

/* Fill s_fb[0..LANE_H-1] with the grid for one column, then overlay pixels. */
static void column_grid(int x)
{
    for (int y = 0; y < LANE_H; y++) s_fb[y] = grid_px(x, y);
}

/* Advance the sweep by one column: draw the new sample and blank the gap. */
static void draw_column(long col)
{
    int  x    = (int)(col % SCR_W);
    bool cont = (col == g_last_col + 1) && (x != 0);
    double tcol = (double)col / PX_PER_SEC;

    for (int L = 0; L < N_LANES; L++) {
        int y  = sample_y(&LANES[L], tcol);
        int y0 = cont ? g_last_y[L] : y;
        int a = y0 < y ? y0 : y, b = y0 < y ? y : y0;
        column_grid(x);
        for (int yy = a; yy <= b; yy++) s_fb[yy] = LANES[L].color;
        blit(x, L * LANE_H, x + 1, L * LANE_H + LANE_H, s_fb);
        g_last_y[L] = y;
    }

    int xe = (int)((col + ERASE_AHEAD) % SCR_W);     /* blank gap ahead */
    for (int L = 0; L < N_LANES; L++) {
        column_grid(xe);
        blit(xe, L * LANE_H, xe + 1, L * LANE_H + LANE_H, s_fb);
    }
    g_last_col = col;
}

/* Static overlays: a small label box per lane, plus the update-rate box. */
static void draw_label(int lane, const char *txt)
{
    const int W = 112, H = 16;
    for (int i = 0; i < W * H; i++) s_fb[i] = C_BG;
    draw_text_buf(s_fb, W, H, 3, 3, txt, C_TEXT, 2);
    blit(2, lane * LANE_H + 2, 2 + W, lane * LANE_H + 2 + H, s_fb);
}

static void draw_rate(void)
{
    const int W = 108, H = 16;
    char b[20];
    snprintf(b, sizeof(b), "%.0f COL/S", s_fps);
    for (int i = 0; i < W * H; i++) s_fb[i] = C_BG;
    draw_text_buf(s_fb, W, H, 3, 3, b, C_TEXT, 2);
    blit(SCR_W - 2 - W, 2, SCR_W - 2, 2 + H, s_fb);
}

static void draw_scene(void)
{
    for (int L = 0; L < N_LANES; L++) {
        for (int y = 0; y < LANE_H; y++)
            for (int x = 0; x < SCR_W; x++) s_fb[y * SCR_W + x] = grid_px(x, y);
        blit(0, L * LANE_H, SCR_W, L * LANE_H + LANE_H, s_fb);
    }
    for (int L = 0; L < N_LANES; L++) draw_label(L, LANES[L].label);
}

/* One-time helper: cycle the 4 landscape rotations with a big label so you
 * can read which one is upright and un-mirrored. */
static void find_orient(void)
{
    for (int i = 0; i < 4; i++) {
        apply_orient(i);
        fill_screen(C_BG);
        for (int k = 0; k < SCR_W * LANE_H; k++) s_fb[k] = C_BG;
        char b[16];
        snprintf(b, sizeof(b), "ORIENT %d", i);
        int sc = 4, w = (int)strlen(b) * 6 * sc;
        draw_text_buf(s_fb, SCR_W, LANE_H, (SCR_W - w) / 2, (LANE_H - 7 * sc) / 2,
                      b, C_TEXT, sc);
        int y0 = (SCR_H - LANE_H) / 2;
        blit(0, y0, SCR_W, y0 + LANE_H, s_fb);
        ESP_LOGI(TAG, "showing ORIENT %d (mx=%d my=%d)", i, ORIENTS[i].mx, ORIENTS[i].my);
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
    apply_orient(DEFAULT_ORIENT);
}

/* -------------------------------------------------------------------------- */
void app_main(void)
{
    s_blit_done = xSemaphoreCreateBinary();
    s_fb = heap_caps_malloc(SCR_W * LANE_H * sizeof(uint16_t),
                            MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(s_fb);

    backlight_on();
    lcd_init();

#if FIND_ORIENT
    find_orient();     /* cycles ORIENT 0..3 on screen, then applies DEFAULT_ORIENT */
#endif

    fill_screen(C_BG);
    benchmark();

    /* Draw the static grid + labels once; the cursor updates columns on top. */
    draw_scene();
    for (int L = 0; L < N_LANES; L++) g_last_y[L] = LANE_H / 2;
    g_last_col = -1;

    double  t0 = esp_timer_get_time() / 1e6;
    int64_t t_rate = esp_timer_get_time(), t_label = t_rate;
    long    col_mark = 0;

    while (1) {
        long target = (long)((esp_timer_get_time() / 1e6 - t0) * PX_PER_SEC);
        bool drew = false;
        while (g_last_col < target) { draw_column(g_last_col + 1); drew = true; }

        int64_t now = esp_timer_get_time();
        if (now - t_label >= 150000) {                 /* refresh overlays */
            for (int L = 0; L < N_LANES; L++) draw_label(L, LANES[L].label);
            draw_rate();
            t_label = now;
        }
        if (now - t_rate >= 1000000) {                 /* measured column rate */
            s_fps = (g_last_col - col_mark) * 1e6f / (now - t_rate);
            ESP_LOGI(TAG, "sweep: %.0f columns/s", s_fps);
            col_mark = g_last_col;
            t_rate = now;
        }
        if (!drew) vTaskDelay(1);                       /* yield when idle */
    }
}
