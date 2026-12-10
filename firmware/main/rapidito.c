/*
  RAPIDITO [Tiempo-Reaccion] - Prueba para protoboard (ESP-IDF, lenguaje C)
  Placa: ESP32 DevKit V1 (30 pines)

  Botones (pull-up interno, el otro lado a GND):
    RESP  = GPIO32  (interrupcion por flanco de bajada)
    START = GPIO33
    RESET = GPIO25
    MODE  = GPIO26
  Salidas:
    BUZZER   = GPIO27 (via transistor)
    LED_MODE = GPIO5
    Barra LED 1..10 = 23,22,21,19,18,17,16,4,14,13

  Funcionamiento:
    MODE  : cambia el estimulo (LED -> BUZZER -> AMBOS), solo en reposo.
    START : inicia la prueba. Espera aleatoria 1-5 s, activa el estimulo y
            toma el tiempo inicial.
    RESP  : la ISR toma el tiempo, apaga el estimulo y marca el resultado.
    RESET : cancela la prueba y vuelve a reposo.
    LED_MODE: fijo = LED, parpadeo 1 Hz = BUZZER, parpadeo 4 Hz = AMBOS.
  Resultados por el monitor serie a 115200 baudios.
*/

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

/* ---------- Pines ---------- */
#define PIN_RESP      GPIO_NUM_32
#define PIN_START     GPIO_NUM_33
#define PIN_RESET     GPIO_NUM_25
#define PIN_MODE      GPIO_NUM_26
#define PIN_BUZZER    GPIO_NUM_27
#define PIN_LED_MODE  GPIO_NUM_5
static const gpio_num_t PIN_BAR[10] = {23, 22, 21, 19, 18, 17, 16, 4, 14, 13};

/* ---------- Parametros de la prueba ---------- */
#define DELAY_MIN_MS  1000        /* retardo aleatorio minimo */
#define DELAY_MAX_MS  5000        /* retardo aleatorio maximo */
#define REACT_MIN_US  1000        /* 1 ms */
#define REACT_MAX_US  5000000     /* 5 s */
#define DEBOUNCE_MS   30          /* anti-rebote de START, RESET, MODE */

/* ---------- Estado ---------- */
typedef enum { IDLE, WAITING, STIMULUS, DONE, FALSE_START } state_t;

static volatile state_t  state = IDLE;
static volatile int64_t  t0 = 0;        /* activacion del estimulo (us) */
static volatile int64_t  tReact = 0;    /* tiempo de reaccion (us) */
static volatile uint32_t stimMask = 0;  /* GPIO que forman el estimulo */
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t barMask = 0;
static int      mode = 0;               /* 0 = LED, 1 = BUZZER, 2 = AMBOS */
static uint32_t tTrigger = 0;           /* ms en que se dispara el estimulo */
static uint32_t tStimStart = 0;         /* ms al activar el estimulo */

static const char *MODE_NAMES[] = {"LED (barra)", "BUZZER", "AMBOS"};

static uint32_t millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* ---------- ISR del boton de respuesta ---------- */
static void IRAM_ATTR isr_resp(void *arg)
{
    int64_t now = esp_timer_get_time();     /* primero se captura el tiempo */

    portENTER_CRITICAL_ISR(&mux);
    if (state == STIMULUS) {
        REG_WRITE(GPIO_OUT_W1TC_REG, stimMask);   /* apaga el estimulo */
        tReact = now - t0;
        state = DONE;                       /* los rebotes se ignoran */
    } else if (state == WAITING) {
        state = FALSE_START;                /* pulso antes del estimulo */
    }
    portEXIT_CRITICAL_ISR(&mux);
}

/* ---------- Anti-rebote por software (START, RESET, MODE) ---------- */
enum { BTN_START = 0, BTN_RESET = 1, BTN_MODE = 2 };
static const gpio_num_t BTN_PINS[3] = {PIN_START, PIN_RESET, PIN_MODE};
static bool     btnLastRaw[3] = {true, true, true};
static bool     btnStable[3]  = {true, true, true};
static uint32_t btnChange[3]  = {0, 0, 0};

/* Devuelve true una sola vez por pulsacion (flanco de bajada estable) */
static bool pressed(int i)
{
    bool raw = gpio_get_level(BTN_PINS[i]);
    uint32_t now = millis();

    if (raw != btnLastRaw[i]) {
        btnLastRaw[i] = raw;
        btnChange[i] = now;
    }
    if ((now - btnChange[i]) > DEBOUNCE_MS && raw != btnStable[i]) {
        btnStable[i] = raw;
        if (!raw) {
            return true;
        }
    }
    return false;
}

/* ---------- LED indicador de modo ---------- */
static void update_mode_led(void)
{
    bool on;

    if (mode == 0) {
        on = true;                       /* fijo */
    } else if (mode == 1) {
        on = (millis() % 1000) < 500;    /* 1 Hz */
    } else {
        on = (millis() % 250) < 125;     /* 4 Hz */
    }
    gpio_set_level(PIN_LED_MODE, on);
}

static uint32_t build_stim_mask(void)
{
    uint32_t m = 0;

    if (mode == 0 || mode == 2) m |= barMask;
    if (mode == 1 || mode == 2) m |= (1UL << PIN_BUZZER);
    return m;
}

static void stimulus_off(void)
{
    REG_WRITE(GPIO_OUT_W1TC_REG, barMask | (1UL << PIN_BUZZER));
}

/* ---------- Configuracion inicial ---------- */
static void setup(void)
{
    /* Todos los pines de la barra son menores que 32 */
    for (int i = 0; i < 10; i++) {
        barMask |= (1UL << PIN_BAR[i]);
    }

    gpio_config_t outputs = {
        .pin_bit_mask = (uint64_t)barMask | (1ULL << PIN_BUZZER) |
                        (1ULL << PIN_LED_MODE),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&outputs));
    stimulus_off();

    gpio_config_t buttons = {
        .pin_bit_mask = (1ULL << PIN_RESP) | (1ULL << PIN_START) |
                        (1ULL << PIN_RESET) | (1ULL << PIN_MODE),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&buttons));

    ESP_ERROR_CHECK(gpio_set_intr_type(PIN_RESP, GPIO_INTR_NEGEDGE));
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_RESP, isr_resp, NULL));

    printf("RAPIDITO listo.\n");
    printf("Modo actual: %s\n", MODE_NAMES[mode]);
    printf("MODE: cambiar estimulo | START: iniciar | RESET: cancelar\n");
}

/* ---------- Maquina de estados ---------- */
static void loop(void)
{
    switch (state) {

    case IDLE:
        update_mode_led();
        if (pressed(BTN_MODE)) {
            mode = (mode + 1) % 3;
            printf("Modo: %s\n", MODE_NAMES[mode]);
        }
        if (pressed(BTN_START)) {
            stimMask = build_stim_mask();
            uint32_t wait = DELAY_MIN_MS +
                            esp_random() % (DELAY_MAX_MS - DELAY_MIN_MS + 1);
            tTrigger = millis() + wait;
            state = WAITING;
            printf("Preparado... (%s). Espera el estimulo.\n", MODE_NAMES[mode]);
        }
        break;

    case WAITING:
        if (pressed(BTN_RESET)) {
            state = IDLE;
            printf("Prueba cancelada.\n");
            break;
        }
        if ((int32_t)(millis() - tTrigger) >= 0) {
            /* Seccion critica: la ISR no puede interrumpir el arranque */
            portENTER_CRITICAL(&mux);
            if (state == WAITING) {
                REG_WRITE(GPIO_OUT_W1TS_REG, stimMask);
                t0 = esp_timer_get_time();
                tStimStart = millis();
                state = STIMULUS;
            }
            portEXIT_CRITICAL(&mux);
        }
        break;

    case STIMULUS:
        if (pressed(BTN_RESET)) {
            stimulus_off();
            state = IDLE;
            printf("Prueba cancelada.\n");
            break;
        }
        if ((millis() - tStimStart) > (REACT_MAX_US / 1000)) {
            stimulus_off();
            state = IDLE;
            printf("Sin respuesta (tiempo agotado, > 5 s).\n");
        }
        break;

    case DONE: {
        int64_t us = tReact;

        if (us < REACT_MIN_US || us > REACT_MAX_US) {
            printf("Lectura invalida: %" PRId64 " us (fuera de 1 ms - 5 s)\n", us);
        } else {
            printf("Tiempo de reaccion: %" PRId64 " us  (%.3f ms)\n", us, us / 1000.0);
        }
        delay_ms(DEBOUNCE_MS * 2);       /* deja pasar los rebotes */
        state = IDLE;
        break;
    }

    case FALSE_START:
        printf("Salida en falso: pulsaste antes del estimulo.\n");
        delay_ms(DEBOUNCE_MS * 2);
        state = IDLE;
        break;
    }
}

void app_main(void)
{
    setup();
    while (true) {
        loop();
        vTaskDelay(1);  /* 1 tick: cede el procesador (evita el watchdog) */
    }
}
