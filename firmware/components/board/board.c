#include "board.h"

#include <math.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "soc/ledc_struct.h"
#include "esp_pm.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_rom_uart.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_sig_map.h"

static const char *TAG = "board";

// Factory record written by Qingping at 0x3D2000 (inside the stock `test` partition).
#define FACTORY_RECORD_ADDR 0x3D2000
#define FACTORY_RECORD_LEN 0x60

static uint8_t s_lcd_id = 1;
static char s_serial[17];
static bool s_have_record;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

static void adc_init(void) {
  adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_1};
  if (adc_oneshot_new_unit(&u, &s_adc) != ESP_OK) {
    s_adc = NULL;
    return;
  }
  adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
  adc_oneshot_config_channel(s_adc, ADC_CHANNEL_3, &c);
  // Line fitting from the eFuse reference; units without it (and the simulator) use the
  // nominal curve below instead.
  adc_cali_line_fitting_config_t cc = {.unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12,
                                       .bitwidth = ADC_BITWIDTH_12};
  if (adc_cali_create_scheme_line_fitting(&cc, &s_cali) != ESP_OK) {
    s_cali = NULL;
  }
}

// Hold the power latch as early as possible: before IDF's own init has finished, the
// unit would otherwise switch itself off when running on battery.
static void __attribute__((constructor)) board_latch_early(void) {
  esp_rom_gpio_pad_select_gpio(PIN_POWER_LATCH);
  esp_rom_gpio_connect_out_signal(PIN_POWER_LATCH, SIG_GPIO_OUT_IDX, false, false);
  REG_WRITE(GPIO_OUT_W1TS_REG, 1u << PIN_POWER_LATCH);
  REG_WRITE(GPIO_ENABLE_W1TS_REG, 1u << PIN_POWER_LATCH);
}

// Console back on UART0 (GPIO1 TX / GPIO3 RX). The stock bootloader (Qingping's IDF 4.0.3)
// logs on UART1 with TX routed to GPIO0, switches ROM printing to UART1 and turns GPIO1/GPIO3
// into plain GPIOs, so after it our UART0 log reaches no pin (docs/hardware.md). Undo all three:
// our log, the ROM's prints and panic output then come out on the usual UART0 pads. A no-op
// under our own bootloader (and in the simulator, which has no pin mux).
static void __attribute__((constructor)) board_console_pins(void) {
  esp_rom_output_set_as_console(0);
  PIN_FUNC_SELECT(PERIPHS_IO_MUX_U0TXD_U, FUNC_U0TXD_U0TXD);
  PIN_FUNC_SELECT(PERIPHS_IO_MUX_U0RXD_U, FUNC_U0RXD_U0RXD);
  PIN_INPUT_ENABLE(PERIPHS_IO_MUX_U0RXD_U);
  // GPIO0 (BOOT strap pad) no longer driven by UART1 TX.
  esp_rom_gpio_connect_out_signal(0, SIG_GPIO_OUT_IDX, false, false);
  REG_WRITE(GPIO_ENABLE_W1TC_REG, 1u << 0);
}

static void read_factory_record(void) {
  uint8_t rec[FACTORY_RECORD_LEN];
  if (esp_flash_read(NULL, rec, FACTORY_RECORD_ADDR, sizeof(rec)) != ESP_OK || rec[0] != 0x5A) {
    ESP_LOGW(TAG, "no factory record at 0x%X, assuming lcd_id 1", FACTORY_RECORD_ADDR);
    return;
  }
  s_have_record = true;
  s_lcd_id = rec[0x5D];
  uint8_t n = rec[0x4A];
  if (n > 16) {
    n = 16;
  }
  memcpy(s_serial, &rec[0x4B], n);
  s_serial[n] = 0;
  ESP_LOGI(TAG, "factory record: serial %s, lcd_id %u", s_serial, s_lcd_id);
}

// The LED PWM (LEDC on the APB clock) stops in light sleep: while the light is lit, light
// sleep is blocked. Without CONFIG_PM_ENABLE the lock is simply not created.
static esp_pm_lock_handle_t s_led_lock;
static bool s_led_locked;

static void led_init(void) {
  if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "led", &s_led_lock) != ESP_OK) {
    s_led_lock = NULL;
  }
  ledc_timer_config_t t = {
      .speed_mode = LEDC_LOW_SPEED_MODE,
      .duty_resolution = LEDC_TIMER_10_BIT,
      .timer_num = LEDC_TIMER_0,
      .freq_hz = 5000,
      .clk_cfg = LEDC_AUTO_CLK,
  };
  ledc_timer_config(&t);
  const int pins[3] = {PIN_LED_R, PIN_LED_G, PIN_LED_B};
  for (int i = 0; i < 3; i++) {
    ledc_channel_config_t c = {
        .gpio_num = pins[i],
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = (ledc_channel_t)i,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    ledc_channel_config(&c);
  }
}

void board_init(void) {
  gpio_config_t out = {
      .pin_bit_mask = (1ULL << PIN_POWER_LATCH) | (1ULL << PIN_RAIL_A) | (1ULL << PIN_RAIL_B),
      .mode = GPIO_MODE_OUTPUT,
  };
  gpio_config(&out);
  gpio_set_level(PIN_POWER_LATCH, 1);
  gpio_set_level(PIN_RAIL_A, 1);
  gpio_set_level(PIN_RAIL_B, 0);

  gpio_config_t in = {
      .pin_bit_mask = (1ULL << PIN_BUTTON) | (1ULL << PIN_USB) | (1ULL << PIN_CHARGE),
      .mode = GPIO_MODE_INPUT,
  };
  gpio_config(&in);

  led_init();
  adc_init();
  read_factory_record();
  ESP_LOGI(TAG, "usb %d, charging %d", board_usb_present(), board_charging());
}

uint8_t board_lcd_id(void) {
  return s_lcd_id;
}

const char *board_serial(void) {
  return s_serial;
}

bool board_has_factory_record(void) {
  return s_have_record;
}

bool board_usb_present(void) {
  return gpio_get_level(PIN_USB) == 0;
}

bool board_charging(void) {
  return board_usb_present() && gpio_get_level(PIN_CHARGE) == 0;
}

bool board_button_pressed(void) {
  return gpio_get_level(PIN_BUTTON) == 0;
}

int board_battery_mv(void) {
  int raw = 0, mv = 0;
  if (!s_adc || adc_oneshot_read(s_adc, ADC_CHANNEL_3, &raw) != ESP_OK) {
    return 0;
  }
  if (!s_cali || adc_cali_raw_to_voltage(s_cali, raw, &mv) != ESP_OK) {
    mv = raw * 2963 / 4095 + 142;  // nominal 12 dB curve
  }
  return mv * 2;  // 1:2 divider
}

void board_pm_power(bool on) {
  gpio_set_level(PIN_RAIL_B, on ? 0 : 1);  // fan runs with RAIL_B low
}

static void led_lock(bool lit) {
  if (s_led_lock && lit != s_led_locked) {
    s_led_locked = lit;
    lit ? esp_pm_lock_acquire(s_led_lock) : esp_pm_lock_release(s_led_lock);
  }
}

// ----------------------------------------------------------------------------- rainbow
// While an update installs the light goes round the colour wheel, stepped by a hardware timer
// whose interrupt runs from IRAM and writes the LED controller's registers itself: it keeps going
// while flash writes stall the CPU's cached code (the UI task, esp_timer, the LEDC driver).
#define RB_TICK_US 5000  // 200 steps a second
#define RB_STEP 3        // of 1536 per lap: a lap in 2.56 s
static gptimer_handle_t s_rb_timer;
static volatile bool s_rb_on;
static DRAM_ATTR uint16_t s_gamma[256];  // linear 0..255 -> duty 0..1023 (gamma 2.5)
static DRAM_ATTR volatile uint32_t s_rb_hue, s_rb_level;

static IRAM_ATTR void rb_set(int ch, uint32_t duty) {
  volatile ledc_dev_t *hw = &LEDC;
  if (hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_start) return;  // the last change still pending
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].duty.duty = duty << 4;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_inc = 1;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_num = 1;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_cycle = 1;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_scale = 0;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf0.sig_out_en = 1;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf1.duty_start = 1;
  hw->channel_group[LEDC_LOW_SPEED_MODE].channel[ch].conf0.low_speed_update = 1;
}

static IRAM_ATTR bool rb_tick(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *arg) {
  uint32_t h = (s_rb_hue + RB_STEP) % 1536, f = h & 255, k = s_rb_level, c[3];
  s_rb_hue = h;
  // one sextant per colour pair; ifs, not a switch: its jump table would sit in flash
  uint32_t s = h >> 8;
  if (s == 0) c[0] = 255, c[1] = f, c[2] = 0;
  else if (s == 1) c[0] = 255 - f, c[1] = 255, c[2] = 0;
  else if (s == 2) c[0] = 0, c[1] = 255, c[2] = f;
  else if (s == 3) c[0] = 0, c[1] = 255 - f, c[2] = 255;
  else if (s == 4) c[0] = f, c[1] = 0, c[2] = 255;
  else c[0] = 255, c[1] = 0, c[2] = 255 - f;
  for (int i = 0; i < 3; i++) rb_set(i, s_gamma[c[i] * k / 255]);
  return false;
}

static void rb_stop(void) {
  if (s_rb_on) {
    gptimer_stop(s_rb_timer);
    s_rb_on = false;
  }
}

void board_led_rainbow(uint8_t level) {
  if (!level) {
    board_led(0, 0, 0);
    return;
  }
  s_rb_level = level;
  if (s_rb_on) return;
  if (!s_rb_timer) {
    for (int i = 0; i < 256; i++) {
      float x = i / 255.0f;
      s_gamma[i] = (uint16_t)(1023.0f * x * x * sqrtf(x) + 0.5f);
    }
    gptimer_config_t tc = {.clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000};
    gptimer_alarm_config_t ac = {.alarm_count = RB_TICK_US, .flags.auto_reload_on_alarm = true};
    gptimer_event_callbacks_t cb = {.on_alarm = rb_tick};
    if (gptimer_new_timer(&tc, &s_rb_timer) != ESP_OK || gptimer_set_alarm_action(s_rb_timer, &ac) != ESP_OK ||
        gptimer_register_event_callbacks(s_rb_timer, &cb, NULL) != ESP_OK || gptimer_enable(s_rb_timer) != ESP_OK) {
      ESP_LOGW(TAG, "rainbow timer unavailable");
      s_rb_timer = NULL;
      return;
    }
  }
  led_lock(true);
  s_rb_on = gptimer_start(s_rb_timer) == ESP_OK;
}

void board_led(uint8_t r, uint8_t g, uint8_t b) {
  rb_stop();
  const uint8_t v[3] = {r, g, b};
  led_lock(r || g || b);
  for (int i = 0; i < 3; i++) {
    uint32_t duty = (uint32_t)v[i] * 1023 / 255;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)i, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)i);
  }
}

void board_power_off(void) {
  ESP_LOGW(TAG, "power off");
  board_led(0, 0, 0);
  gpio_set_level(PIN_RAIL_A, 0);
  gpio_set_level(PIN_POWER_LATCH, 0);
}
