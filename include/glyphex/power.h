/*
 * GlyphexOS - power: Ricoh RC5T619 PMIC (regulators, charger, fuel gauge,
 * RTC, power-off), buttons, Hall sensor and LED.
 */
#ifndef GLYPHEX_POWER_H
#define GLYPHEX_POWER_H

#include <stdint.h>
#include <stdbool.h>
#include <glyphex/time.h>

struct battery_info {
    bool     valid;
    int      percent;            /* fuel gauge SOC */
    int      voltage_mv;
    int      current_ma;         /* negative while discharging */
    int      temp_dc;            /* tenths of a degree C */
    int      full_mah, remain_mah;
    int      minutes_to_empty;   /* -1 unknown */
    bool     usb_power, adapter_power, charging, charge_full, present;
    uint8_t  chgstate;
};

int  rc5t619_init(void);
bool rc5t619_present(void);
int  rc5t619_read_battery(struct battery_info *bi);
const char *rc5t619_charge_state_name(uint8_t chgstate);
int  rc5t619_rtc_read(struct ktm *t);       /* 0 if the time is valid */
int  rc5t619_rtc_write(const struct ktm *t);
void rc5t619_log_regulators(void);
int  rc5t619_prepare_power_off(void);   /* shutdown step 1, logged */
void rc5t619_power_off(void);           /* step 2: returns only if the power stayed on */
uint8_t rc5t619_poweroff_history(void); /* POFFHIS at boot: bit 0 = power button held 10 s */
int  rc5t619_read_reg(uint8_t reg, uint8_t *val);
/* Deep sleep: let the power key raise the PMIC interrupt (GPIO5_IO11), which
 * stays low until disarmed. arm() returns false if the line cannot be used;
 * disarm() reports whether the key was pressed meanwhile and restores the
 * interrupt enables. */
bool rc5t619_sleep_voltages(int soc_mv);          /* what the PMIC supplies while the SoC is in deep sleep */
bool rc5t619_key_wake_arm(void);
void rc5t619_key_wake_disarm(bool *pressed);
/* Number of enabled DC/DC converters and LDOs (for the power report). */
void rc5t619_count_enabled(int *dcdc, int *ldo);
/* Charger state register only (cheap; for change detection). */
int  rc5t619_read_chgstate(uint8_t *chg);
void rc5t619_set_usb_current(int ma);
void rc5t619_set_charging(bool on);        /* pause / resume charging (charge limit, temperature) */      /* input current limit for USB power */
bool usb_vbus_present(void);               /* drivers/usb/usb_msc.c: cable in (SoC VBUS detector) */

/* Buttons, Hall sensor, LED */
void buttons_init(void);
bool power_button_pressed(void);
bool cover_closed(void);
void led_set(bool on);
void led_heartbeat_start(void);
void led_set_blinks(int n);       /* heartbeat code: 2 OK, 3 no SD/log, 4 no display, 5 both */
void led_heartbeat_stop(void);
bool led_heartbeat_running(void);

/* Events from buttons (delivered to the UI). */
enum input_event_type { EV_NONE, EV_POWER_SHORT, EV_POWER_LONG, EV_COVER_CLOSED, EV_COVER_OPENED,
                        EV_TOUCH_DOWN, EV_TOUCH_MOVE, EV_TOUCH_UP,
                        EV_BATTERY /* battery percentage or charging state changed */,
                        EV_POWER_HOLD,    /* held 2 s: release = power off (EV_POWER_LONG), keep holding = restart */
                        EV_POWER_RESTART  /* held 7 s */ };
struct input_event {
    uint8_t  type;
    uint8_t  id;                 /* touch contact id */
    uint16_t x, y;               /* display coordinates (portrait) */
    uint16_t raw_x, raw_y;       /* controller coordinates */
    uint16_t pressure;
    uint32_t time_ms;
};
void input_init(void);
void input_post(const struct input_event *ev);
bool input_wait(struct input_event *ev, uint32_t timeout_ms);

#endif
