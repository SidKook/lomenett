// lomenett_ch32_power.c -- CH32V003 power supervisor for Lomenett V3.6.
// State machine is in supervisor.h (tested by sim/).
//
// Pins:
//   PA2  select button, active low
//   PA1  button mirror / ack out -> RP GP11
//   PC1  ready in <- RP GP18 (active high, floating input: see below)
//   PC2  AP3015A SHDN (VBAT, OLED panel)
//   PC4  RT9013 EN (3V3, RP + OLED logic)
//
// PC4 is never driven low: RT_EN1 may be solder-bridged high for debugging,
// and driving against it killed a CH32. On = drive high, off = pull-down.
// "Bridged" (EN reads high while off) means: boot as if powered, never sleep.
//
// Standby (wakes on button) kills SWIO, so it is skipped when bridged, in the
// first 10 s after reset, if the button was held at power-on, or when not idle.
//
// Wake report: the boot ack is 150 ms + 20 ms per wake from standby since the
// last power-on (supervisor.h, SUP_WAKE_REPORT_*). The RP times it and shows
// "CH32 woke N times". 0 = never slept, 1 = slept until the power-on press.
//
// READY: the RP always drives GP18 (low = idle, high = signal). The GP18-PC1
// link on this board is weak (high resistance): it can't beat our 45k pull,
// but it does drive a floating input (bench tests: LINK_TEST, ECHO_FLOAT_TEST).
// So while 3V3 is on, PC1 is a FLOATING input; while off, a pull-down (the RP
// is unpowered and must not be fed). A level only counts after it has been
// stable for READY_STABLE_TICKS (a floating line must never fake a pulse),
// and nothing counts until PC1 has read idle low for READY_ARM_TICKS since the
// rail came on (a booting RP isn't driving yet).

#define READY_STABLE_TICKS  3   // 3 x 5 ms = 15 ms steady before a level counts (RP pulses are 150 ms)
#define READY_ARM_TICKS    20   // 20 x 5 ms = 100 ms idle low before signals count

// Diagnostic builds (define one at the top to build it; never ship them):
//   LINK_TEST        CH32 drives PC1 low / releases every 500 ms, MIRROR blinks in step (RP: linktest)
//   ECHO_FLOAT_TEST  MIRROR copies PC1 read as a floating input (RP: readytest)
//   SLEEP_TEST       the wake press does NOT count, so power-on takes 6 presses
//                    if the CH32 really slept, 5 if it never went to standby

#include "ch32fun.h"
#include "supervisor.h"

#define PIN_BUTTON       PA2
#define PIN_MIRROR_OUT   PA1
#define PIN_READY_IN     PC1
#define PIN_VBAT_ENABLE  PC2
#define PIN_3V3_ENABLE   PC4

int main(void)
{
    SystemInit();
    funGpioInitAll();

    // Pins this firmware doesn't use. Reset leaves them as floating digital
    // inputs, which leak in standby (an input drifting mid-rail conducts).
    // Set once here: nothing reconfigures them and GPIO config holds in standby.
    //   PC0  BAT_REF: battery divider (~VBAT/2) shared with RP GP26. A pull
    //        would skew the RP's battery reading, so analog (input buffer off).
    //   PC3 (M2_EN), PC5 (M1_EN), PC6, PC7, PD0, PD2..PD6: not connected on
    //        the board, so pull-down.
    //   PD1 (SWIO) and PD7 (NRST, tied to TOUT) are left alone.
    funPinMode(PC0, GPIO_CFGLR_IN_ANALOG);
    static const uint8_t unused_pins[] = { PC3, PC5, PC6, PC7, PD0, PD2, PD3, PD4, PD5, PD6 };
    for (uint8_t i = 0; i < sizeof(unused_pins); i++) {
        funPinMode(unused_pins[i], GPIO_CFGLR_IN_PUPD);
        funDigitalWrite(unused_pins[i], FUN_LOW);    // ODR low = pull-down
    }

    funPinMode(PIN_BUTTON, GPIO_CFGLR_IN_PUPD);
    funDigitalWrite(PIN_BUTTON, FUN_HIGH);           // pull-up

    funPinMode(PIN_MIRROR_OUT, GPIO_CFGLR_OUT_2Mhz_PP);
    funDigitalWrite(PIN_MIRROR_OUT, FUN_LOW);

    funPinMode(PIN_READY_IN, GPIO_CFGLR_IN_PUPD);
    funDigitalWrite(PIN_READY_IN, FUN_LOW);          // pull-down until 3V3 is on

    funPinMode(PIN_VBAT_ENABLE, GPIO_CFGLR_OUT_2Mhz_PP);
    funDigitalWrite(PIN_VBAT_ENABLE, FUN_LOW);

    funPinMode(PIN_3V3_ENABLE, GPIO_CFGLR_IN_PUPD);
    funDigitalWrite(PIN_3V3_ENABLE, FUN_LOW);        // pull-down = rail off
    Delay_Ms(2);
    int rail_bridged = (funDigitalRead(PIN_3V3_ENABLE) == FUN_HIGH);
    int button_held_at_reset = (funDigitalRead(PIN_BUTTON) == FUN_LOW);

    // Wake on falling edge of PA2 (EXTI2 event), deep sleep = standby.
    RCC->APB1PCENR |= RCC_APB1Periph_PWR;
    RCC->APB2PCENR |= RCC_AFIOEN;
    AFIO->EXTICR   &= ~(uint32_t)(0b11 << (2*2));    // EXTI2 <- port A
    EXTI->EVENR    |= EXTI_Line2;
    EXTI->FTENR    |= EXTI_Line2;
    PWR->CTLR      |= PWR_CTLR_PDDS;

    supervisor_t supervisor;
    supervisor_init(&supervisor, rail_bridged);
    supervisor.sleep_disabled = button_held_at_reset;

    uint32_t now_ms = 0;
    uint8_t ready_listening = 0;     // PC1 is a floating input (3V3 on)
    uint8_t ready_raw_last = 0;      // last raw read
    uint8_t ready_stable_ticks = 0;  // loops the raw read has been unchanged
    uint8_t ready_level = 0;         // debounced level
    uint8_t ready_armed = 0;         // saw idle low long enough since the rail came on
    while (1) {
        // READY mode follows the rail (switched last loop, so it has settled).
        uint8_t ready_asserted = 0;
        if (ready_listening) {
            uint8_t raw_high = (funDigitalRead(PIN_READY_IN) == FUN_HIGH);
            if (raw_high == ready_raw_last) {
                if (ready_stable_ticks < 255) ready_stable_ticks++;
            } else {
                ready_raw_last = raw_high;
                ready_stable_ticks = 0;
            }
            if (ready_stable_ticks >= READY_STABLE_TICKS) ready_level = raw_high;
            if (!ready_armed) {
                if (!ready_level && ready_stable_ticks >= READY_ARM_TICKS) ready_armed = 1;
            } else {
                ready_asserted = ready_level;
            }
        }
#if defined(LINK_TEST) || defined(ECHO_FLOAT_TEST)
        ready_asserted = 0;                          // diagnostic builds: PC1 never counts as a request
#endif

        supervisor_inputs_t inputs;
        inputs.button_pressed  = (funDigitalRead(PIN_BUTTON) == FUN_LOW);
        inputs.ready_line_high = ready_asserted;
        inputs.now_ms          = now_ms;

        supervisor_tick(&supervisor, &inputs);

#if defined(LINK_TEST)
        // The CH32 TALKS on PC1: every 500 ms pull it hard low (MIRROR high),
        // then let it float (MIRROR low). The RP only listens on GP18.
        if (ready_listening && ((now_ms / 500) & 1)) {
            funPinMode(PIN_READY_IN, GPIO_CFGLR_OUT_2Mhz_PP);
            funDigitalWrite(PIN_READY_IN, FUN_LOW);
            funDigitalWrite(PIN_MIRROR_OUT, FUN_HIGH);
        } else {
            funPinMode(PIN_READY_IN, ready_listening ? GPIO_CFGLR_IN_FLOAT : GPIO_CFGLR_IN_PUPD);
            funDigitalWrite(PIN_MIRROR_OUT, FUN_LOW);
        }
#elif defined(ECHO_FLOAT_TEST)
        // MIRROR shows the raw PC1 level (no button, no acks).
        funDigitalWrite(PIN_MIRROR_OUT, ready_listening && funDigitalRead(PIN_READY_IN) == FUN_HIGH ? FUN_HIGH : FUN_LOW);
#else
        funDigitalWrite(PIN_MIRROR_OUT,  supervisor.out.mirror_line ? FUN_HIGH : FUN_LOW);
#endif
        funDigitalWrite(PIN_VBAT_ENABLE, supervisor.out.vbat_enable ? FUN_HIGH : FUN_LOW);
        if (supervisor.out.rail_3v3_enable) {
            funPinMode(PIN_3V3_ENABLE, GPIO_CFGLR_OUT_2Mhz_PP);
            funDigitalWrite(PIN_3V3_ENABLE, FUN_HIGH);
            supervisor_note_rt_en(&supervisor, 0);   // driven: just resets the counts
        } else {
            funPinMode(PIN_3V3_ENABLE, GPIO_CFGLR_IN_PUPD);
            funDigitalWrite(PIN_3V3_ENABLE, FUN_LOW);
            // Re-detect the bridge from settled readings while off.
            supervisor_note_rt_en(&supervisor, funDigitalRead(PIN_3V3_ENABLE) == FUN_HIGH);
        }
        if (supervisor.out.rail_3v3_enable != ready_listening) {
            ready_listening = supervisor.out.rail_3v3_enable;
            ready_raw_last = ready_stable_ticks = ready_level = ready_armed = 0;   // re-arm on every rail change
            if (ready_listening) {
                funPinMode(PIN_READY_IN, GPIO_CFGLR_IN_FLOAT);
            } else {
                funPinMode(PIN_READY_IN, GPIO_CFGLR_IN_PUPD);
                funDigitalWrite(PIN_READY_IN, FUN_LOW);
            }
        }

        // Decision lives in supervisor.h so sim/ tests the same code.
        if (supervisor_should_enter_standby(&supervisor, now_ms)) {
            // Outputs are all low in SUP_OFF and hold through standby.
            supervisor_prepare_for_sleep(&supervisor);
            PFIC->SCTLR |= (1 << 2);                 // SLEEPDEEP
            __WFE();                                 // ch32fun flushes stale events first
            PFIC->SCTLR &= ~(1 << 2);
            SystemInit();
            supervisor_woke_from_sleep(&supervisor, now_ms);
#if defined(SLEEP_TEST)
            supervisor.gesture_press_count = 0;      // wake press doesn't count: 6 presses = it slept
#endif
            continue;
        }

        Delay_Ms(SUP_TICK_MS);
        now_ms += SUP_TICK_MS;
    }
}
