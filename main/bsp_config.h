/*
 * bsp_config.h  -  Board pin map for ESP32-S3 + RY35002A (3.5" 320x480) + GT911 CTP
 *
 * All values taken directly from SCH_Schematic2_1 (FPC1 = 40-pin LCD, FPC2 = 6-pin CTP).
 *
 * LCD interface  : i8080 (Intel 8080) 16-bit parallel MCU bus.
 *                  Strapped on the panel FPC: IM2=0, IM1=1, IM0=0
 *                  -> MIPI-DBI Type B 16-bit bus  (see datasheet NOTE1).
 * Touch interface: I2C (GT911).
 */
#pragma once

/* Driver IC: ST7796S (RY35002A -V3), confirmed on hardware.
 * ======================================================================== */
/*  Panel geometry (native / portrait)                                      */
/* ======================================================================== */
#define LCD_H_RES           320
#define LCD_V_RES           480

/* i80 write-strobe (WR) clock. One 16-bit WR cycle = 1 pixel.
 * Pushed to 40 MHz for the speed test. If you see snow/tearing over the FPC,
 * step down: 30e6 -> 20e6. The firmware logs the achieved FPS at boot. */
#define LCD_PCLK_HZ         (40 * 1000 * 1000)

/* Color depth transferred over the bus (RGB565). */
#define LCD_BITS_PER_PIXEL  16

/* ======================================================================== */
/*  LCD control lines (FPC1)                                                */
/* ======================================================================== */
#define PIN_LCD_WR          10   /* FPC1-34  /WR  (i80 write strobe = pclk) */
#define PIN_LCD_RS          11   /* FPC1-35  RS   (D/C : data/command)      */
#define PIN_LCD_CS          3    /* FPC1-36  /CS                            */
#define PIN_LCD_RST         47   /* FPC1-8   /RESET                         */
#define PIN_LCD_BL          6    /* Backlight enable (active HIGH, S8050)   */
#define PIN_LCD_RD          (-1) /* /RD tied to 3V3 via R31 - not wired     */

/* Backlight polarity: NPN transistor -> drive HIGH = LED on. */
#define LCD_BL_ON_LEVEL     1

/* ======================================================================== */
/*  LCD 16-bit data bus  DB0..DB15  (FPC1)                                  */
/*  NOTE: DB9=GPIO43 and DB10=GPIO44 are the default UART0 TX/RX pins.      */
/*        The console is therefore moved to USB-Serial-JTAG (see            */
/*        sdkconfig.defaults) so these pins are free for the LCD.           */
/* ======================================================================== */
#define PIN_LCD_DB0         1
#define PIN_LCD_DB1         2
#define PIN_LCD_DB2         12
#define PIN_LCD_DB3         13
#define PIN_LCD_DB4         14
#define PIN_LCD_DB5         15
#define PIN_LCD_DB6         16
#define PIN_LCD_DB7         17
#define PIN_LCD_DB8         18
#define PIN_LCD_DB9         43   /* = U0TXD */
#define PIN_LCD_DB10        44   /* = U0RXD */
#define PIN_LCD_DB11        21
#define PIN_LCD_DB12        38
#define PIN_LCD_DB13        39
#define PIN_LCD_DB14        45   /* strapping pin (usable as output)        */
#define PIN_LCD_DB15        46   /* strapping pin (usable as output)        */

#define PIN_LCD_DATA_LIST { \
    PIN_LCD_DB0,  PIN_LCD_DB1,  PIN_LCD_DB2,  PIN_LCD_DB3,  \
    PIN_LCD_DB4,  PIN_LCD_DB5,  PIN_LCD_DB6,  PIN_LCD_DB7,  \
    PIN_LCD_DB8,  PIN_LCD_DB9,  PIN_LCD_DB10, PIN_LCD_DB11, \
    PIN_LCD_DB12, PIN_LCD_DB13, PIN_LCD_DB14, PIN_LCD_DB15 }

/* ======================================================================== */
/*  Capacitive touch panel GT911 (FPC2)                                     */
/* ======================================================================== */
#define PIN_CTP_SCL         9    /* CPT2_SCL */
#define PIN_CTP_SDA         8    /* CPT3_SDA */
#define PIN_CTP_INT         42   /* CPT4_INT */
#define PIN_CTP_RST         7    /* CPT5_RST */

#define CTP_I2C_HZ          (100 * 1000)   /* 100k is safest with weak/FPC pull-ups */
