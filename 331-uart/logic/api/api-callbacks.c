#include "api/api.h"
#include "api/api-commands.h"
#include "led-task/led-task.h"
#include "button-task/button-task.h"
#include "pi-task/pi-task.h"
#include "edge-task/edge-task.h"
#include "uart-task/uart-task.h"
#include "block-task/block-task.h"
#include "logging/log.h"
#include "device/device.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include "firmware.h"
#include "device/device.h"
#include "profiling/profiling.h"
#include "systime/systime.h"
#include <stdio.h>

#define BLOCK_SIZE 64

#define SCOPE_SAMPLES PLATFORM_BLOCK_MAX
#define SCOPE_BAUD_MIN 9600
#define SCOPE_TEXT_MAX 4

static void cmd_help(const command_t *command);
static void cmd_info(const command_t *command);
static void cmd_uptime(const command_t *command);
static void cmd_pi_start(const command_t *command);
static void cmd_pi(const command_t *command);
static void cmd_profiling(const command_t *command);
static void cmd_profiling_reset(const command_t *command);
static void cmd_led_enable(const command_t *command);
static void cmd_led_disable(const command_t *command);
static void cmd_led_blink(const command_t *command);
static void cmd_led_period(const command_t *command);
static void cmd_button(const command_t *command);
static void cmd_edge(const command_t *command);
static void cmd_loop(const command_t *command);
static void cmd_echo(const command_t *command);
static void cmd_link(const command_t *command);
static void cmd_baud_shift(const command_t *command);
static void cmd_text(const command_t *command);
static void cmd_parity(const command_t *command);
static void cmd_block(const command_t *command);
static void cmd_scope(const command_t *command);

const api_command_t api_commands[] = {
    { "help", "list of commands", cmd_help},
    { "info", "device passport", cmd_info },
    { "uptime", "time since reset", cmd_uptime },
    { "pi_start", "start pi calculation: pi_start [terms]", cmd_pi_start },
    { "pi", "pi calculation state", cmd_pi },
    { "profiling", "superloop iteration: average and maximum", cmd_profiling },
    { "profiling_reset", "reset maximum iteration", cmd_profiling_reset },
    { "led_enable", "switch led to ON", cmd_led_enable},
    { "led_disable", "switch led to OFF", cmd_led_disable},
    { "led_blink", "switch led to BLINK", cmd_led_blink},
    { "led_period", "set led period in ms: led_period [period]", cmd_led_period},
    { "button", "button state and press count", cmd_button},
    { "edge", "rise and fall of the RC line: edge pp|od", cmd_edge },
    { "loop", "UART0 loopback: loop internal|pins", cmd_loop },
    { "echo", "text through UART0 and back: echo <text>", cmd_echo },
    { "link", "text from UART0 to UART1 and back: link <text>", cmd_link },
    { "baud_shift", "shift UART1 baud rate: baud_shift <percent>", cmd_baud_shift },
    { "text", "32 characters from UART1 to UART0", cmd_text },
    { "parity", "parity of UART0 and UART1: parity <rx> <tx>", cmd_parity },
    { "block", "64 bytes from UART1 to UART0: block irq|poll", cmd_block },
    { "scope", "UART0 line on ADC: scope <baud> <text>", cmd_scope },
};

static uint8_t block_tx_data[BLOCK_SIZE];
static bool block_use_irq = false;

const uint32_t api_command_count = sizeof(api_commands) / sizeof(api_commands[0]);

// строка команды text: ровно 32 символа, столько же мест в очереди приёма
static const char text_line[] = "0123456789ABCDEFGHIJKLMNOPQRSTUV";

// Состояние текущего замера scope для связи колбэков UART и DMA
static uint32_t scope_baud = 115200;
static uint8_t scope_rx_data[SCOPE_TEXT_MAX];
static size_t scope_rx_size = 0;
static uint32_t scope_rx_errors = 0;

// Число без знака из десятичной записи. false — в записи не только цифры
// или число не помещается в uint32_t.
static bool parse_u32(const char *text, uint32_t *value)
{
    // strtoul приняла бы и знак: из "-1" получилось бы 4294967295
    if (!isdigit((unsigned char)text[0]))
    {
        return false;
    }

    char *end;
    errno = 0;
    unsigned long number = strtoul(text, &end, 10);

    // после числа остались символы или число не поместилось
    if (*end != '\0' || errno == ERANGE || number > UINT32_MAX)
    {
        return false;
    }

    *value = (uint32_t)number;
    return true;
}

static bool parse_i32(const char *text, int32_t *value)
{
    // знак '-' или '+' перед первой цифрой, но не пробелы
    const char *digits = (text[0] == '-' || text[0] == '+') ? text + 1 : text;
    if (!isdigit((unsigned char)digits[0]))
    {
        return false;
    }

    char *end;
    errno = 0;
    long number = strtol(text, &end, 10);

    // Остались символы или число не поместилось в int32_t
    if (*end != '\0' || errno == ERANGE || number < INT32_MIN || number > INT32_MAX)
    {
        return false;
    }

    *value = (int32_t)number;
    return true;
}

static void cmd_help(const command_t *command)
{
    for (uint32_t i = 0; i < api_command_count; i++) 
    {
        printf("%-16s %s\n", api_commands[i].name, api_commands[i].help);
    }
    return;
}

static void cmd_info(const command_t *command)
{
    device_info_t info;
    
    device_get_info(&info);

    info.device_name = FIRMWARE_NAME;
    info.firmware_version = FIRMWARE_VERSION;
    info.device_project = FIRMWARE_PROJECT;
    info.device_repo = FIRMWARE_REPO;

    printf("name: %s\n", info.device_name);
    printf("version: %s\n", info.firmware_version);
    printf("project: %s\n", info.device_project);
    printf("repo: %s\n", info.device_repo);
    printf("board: %s\n", info.board_type);
    printf("serial: %s\n", info.serial_number);
    printf("chip: manufacturer 0x%03lx, part 0x%04lx, revision %lu\n", 
           info.chip_manufacturer, info.chip_part, info.chip_revision);
    printf("pico-sdk: %s\n", info.sdk_version);

    return;
}

static void cmd_uptime(const command_t *command)
{
    uint64_t ms = systime_us() / 1000;

    printf("uptime: %llu ms\n", ms);
    return;
}

// прикидка: за член ряда 4 операции с double, 175 + 110 + 190 + 110 = 585 тактов;
// 1 000 000 членов по 585 тактов при 125 МГц — около 4,7 с
const uint32_t CALC_PI_TERMS = 1000000;

static void cmd_pi_start(const command_t *command)
{
    uint32_t arg = CALC_PI_TERMS;
    
    if (command->argc > 1)
    {
        printf("error: usage pi_start [terms]\n");
        return;
    }

    if (command->argc == 1)
    {
        if (!parse_u32(command->argv[0], &arg))
        {
            printf("error: usage pi_start [terms]\n");
            return;
        }
    
        if (arg < 1)
        {
            printf("error: terms must be greater than 0\n");
            return;
        }
    }
    
    if(pi_task_start(arg))
        printf("pi: started, %lu terms\n", arg);
    else
        printf("error: pi is busy\n");

    return;
}

static void cmd_pi(const command_t *command)
{
    double result;
    unsigned int time_ms;
    
    pi_state_t state = pi_task_get_state();
    
    switch (state)
    {
        case PI_NOT_STARTED:
            printf("pi: not started\n");
            break;
            
        case PI_RUNNING:
            printf("pi: running\n");
            break;
            
        case PI_READY:
            if (pi_task_get_result(&result, &time_ms))
            {
                // Вывод строго по формату тестов приложения Б
                printf("pi: %f in %u ms\n", result, time_ms);
            }
            break;
    }
}

static void cmd_profiling(const command_t *command)
{
#if !PROFILING_ENABLED
    printf("profiling is disabled in this build\n");
#else
    profiling_result_t res;

    for (uint32_t i = 0; i < STOPWATCHES_COUNT; i++)
    {
        if (profiling_get(i, &res))
        {
            double mean_us = 0.0;
            if (res.count > 0) {
                mean_us = (double)res.total_us / res.count;
            }

            printf("%s count %lu mean %.2f us max %llu us\n", 
                   res.name, (unsigned long)res.count, mean_us, res.max_us);
        }
    }
#endif
}

static void cmd_profiling_reset(const command_t *command)
{

    #if !PROFILING_ENABLED
        printf("profiling is disabled in this build\n");
    #else
        profiling_reset(); 
        printf("profiling reset\n");
    #endif
}

static void cmd_led_enable(const command_t *command)
{
    led_task_set_state(LED_STATE_ON);
    
    led_state_t state = led_task_get_state();
    const char *name = led_task_get_state_name(state);
    uint32_t period = led_task_get_period_ms();

    printf("led: %s, period %u ms\n", name, (unsigned int)period);
    return;
}

static void cmd_led_disable(const command_t *command)
{
    led_task_set_state(LED_STATE_OFF);

    led_state_t state = led_task_get_state();
    const char *name = led_task_get_state_name(state);
    uint32_t period = led_task_get_period_ms();
    
    printf("led: %s, period %u ms\n", name, (unsigned int)period);
    return;
}

static void cmd_led_blink(const command_t *command)
{
    led_task_set_state(LED_STATE_BLINK);

    led_state_t state = led_task_get_state();
    const char *name = led_task_get_state_name(state);
    uint32_t period = led_task_get_period_ms();

    printf("led: %s, period %u ms\n", name, (unsigned int)period);
    return;
}

static void cmd_led_period(const command_t *command)
{
    uint32_t period_ms;

    if (command->argc != 1 || !parse_u32(command->argv[0], &period_ms))
    {
        printf("error: usage led_period <period_ms>\n");
        return;
    }

    // годится ли такой период, решает задача светодиода
    if (!led_task_set_period_ms(period_ms))
    {
        printf("error: period_ms must be greater than 0\n");
        return;
    }

    led_state_t state = led_task_get_state();
    const char *name = led_task_get_state_name(state);
    uint32_t period = led_task_get_period_ms();


    printf("led: %s, period %u ms\n", name, (unsigned int)period);
}

static void cmd_button(const command_t *command)
{
    printf("button: %s, presses %u\n", button_task_is_pressed()?"pressed":"released",  button_task_get_press_count());
}

static void print_edge(platform_line_mode_t mode, bool ok, uint32_t rise_us, uint32_t fall_us)
{
    const char *mode_str = (mode == PLATFORM_LINE_PUSH_PULL) ? "pp" : "od";

    if (!ok)
    {
        printf("edge %s: timeout\n", mode_str);
        return;
    }

    float rise_ms = (float) rise_us / 1000;
    float fall_ms = (float) fall_us / 1000;

    printf("edge %s: rise %.1f ms, fall %.1f ms\n",
           mode_str, rise_ms, fall_ms);
}

static void cmd_edge(const command_t *command)
{
    if (command->argc != 1)
    {
        printf("error: usage edge pp|od\n");
        return;
    }

    const char *arg = command->argv[0];
    platform_line_mode_t mode;

    if (arg[0] == 'p' && arg[1] == 'p' && arg[2] == '\0')
    {
        mode = PLATFORM_LINE_PUSH_PULL;
    }
    else if (arg[0] == 'o' && arg[1] == 'd' && arg[2] == '\0')
    {
        mode = PLATFORM_LINE_OPEN_DRAIN;
    }
    else
    {
        printf("error: usage edge pp|od\n");
        return;
    }

    if (!edge_task_start(mode, print_edge))
    {
        printf("error: edge is busy\n");
    }
}

static void print_bytes(const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        unsigned char ch = data[i];
        putchar(isprint(ch) ? ch : '.');
    }
}

static void print_errors(uint32_t errors)
{
    if (errors == 0)
    {
        printf("err: none");
        return;
    }

    printf("err:");
    if (errors & (1u << 0)) printf(" FE");
    if (errors & (1u << 1)) printf(" PE");
    if (errors & (1u << 2)) printf(" BE");
    if (errors & (1u << 3)) printf(" OE");
}

static void print_echo(const uint8_t *data, size_t size, uint32_t errors)
{
    printf("rx: ");
    print_bytes(data, size);
    printf(" ");
    print_errors(errors);
    printf("\n");
}

static void cmd_loop(const command_t *command)
{
    if (command->argc != 1)
    {
        printf("error: usage loop internal|pins\n");
        return;
    }

    const char *arg = command->argv[0];
    if (strcmp(arg, "internal") == 0)
    {
        platform_uart_loop_set(true);
        printf("loop: internal\n");
    }
    else if (strcmp(arg, "pins") == 0)
    {
        platform_uart_loop_set(false);
        printf("loop: pins\n");
    }
    else
    {
        printf("error: usage loop internal|pins\n");
    }
}

static void cmd_echo(const command_t *command)
{
    if (command->argc != 1)
    {
        printf("error: usage echo <text>\n");
        return;
    }

    const char *text = command->argv[0];
    size_t len = strlen(text);

    if (len > 32)
    {
        printf("error: text longer than 32\n");
        return;
    }

    if (!uart_task_start(PLATFORM_UART0, PLATFORM_UART0, (const uint8_t *)text, len, print_echo))
    {
        printf("error: uart is busy\n");
    }
}

static void print_link_back(const uint8_t *data, size_t size, uint32_t errors)
{
    printf("1->0: ");
    print_bytes(data, size);
    printf(" ");
    print_errors(errors);
    printf("\n");
}

static void print_link_forth(const uint8_t *data, size_t size, uint32_t errors)
{
    printf("0->1: ");
    print_bytes(data, size);
    printf(" ");
    print_errors(errors);
    printf("\n");

    // Возвращаем принятые байты обратно по каналу UART1 -> UART0
    if (!uart_task_start(PLATFORM_UART1, PLATFORM_UART0, data, size, print_link_back))
    {
        printf("error: uart is busy\n");
    }
}
// UART0 -> UART1 -> UART0
static void cmd_link(const command_t *command)
{
    if (command->argc != 1)
    {
        printf("error: usage link <text>\n");
        return;
    }

    const char *text = command->argv[0];
    size_t len = strlen(text);

    if (len > 32)
    {
        printf("error: text longer than 32\n");
        return;
    }

    if (!uart_task_start(PLATFORM_UART0, PLATFORM_UART1, (const uint8_t *)text, len, print_link_forth))
    {
        printf("error: uart is busy\n");
    }
}
//сдвиг скорости UART1
static void cmd_baud_shift(const command_t *command)
{
    int32_t percent = 0;

    if (command->argc != 1 || !parse_i32(command->argv[0], &percent))
    {
        printf("error: usage baud_shift <percent>\n");
        return;
    }

    if (percent < -50 || percent > 50)
    {
        printf("error: percent must be -50..50\n");
        return;
    }

    uint32_t target_baud = (uint32_t)(115200 * (100 + percent) / 100);
    uint32_t actual_baud = platform_uart_baud_set(PLATFORM_UART1, target_baud);

    printf("baud_shift: uart1 %lu baud\n", (unsigned long)actual_baud);
}

static void print_text(const uint8_t *data, size_t size, uint32_t errors)
{
    printf("text: %lu chars ", (unsigned long)size);
    print_bytes(data, size);
    printf(" ");
    print_errors(errors);
    printf("\n");
}
// передача 32 символов UART1 -> UART0
static void cmd_text(const command_t *command)
{
    (void)command;

    // sizeof(text_line) - 1 равно ровно 32 байтам (без завершающего '\0')
    if (!uart_task_start(PLATFORM_UART1, PLATFORM_UART0, (const uint8_t *)text_line, sizeof(text_line) - 1, print_text))
    {
        printf("error: uart is busy\n");
    }
}

static bool parse_parity_arg(const char *str, platform_parity_t *out_parity)
{
    if (strcmp(str, "none") == 0)
    {
        *out_parity = PLATFORM_PARITY_NONE;
        return true;
    }
    if (strcmp(str, "even") == 0)
    {
        *out_parity = PLATFORM_PARITY_EVEN;
        return true;
    }
    if (strcmp(str, "odd") == 0)
    {
        *out_parity = PLATFORM_PARITY_ODD;
        return true;
    }
    return false;
}
// настройка чётности UART0 и UART1
static void cmd_parity(const command_t *command)
{
    platform_parity_t p0, p1;

    if (command->argc != 2 ||
        !parse_parity_arg(command->argv[0], &p0) ||
        !parse_parity_arg(command->argv[1], &p1))
    {
        printf("error: usage parity none|even|odd none|even|odd\n");
        return;
    }

    platform_uart_parity_set(PLATFORM_UART0, p0);
    platform_uart_parity_set(PLATFORM_UART1, p1);

    printf("parity: uart0 %s, uart1 %s\n", command->argv[0], command->argv[1]);
}

// Колбэкк завершения передачи блока 64 байта UART1 -> UART0
static void print_block(const uint8_t *data, size_t size, uint32_t errors)
{
    // Прерывание приёма запретить после завершения обмена
    platform_uart_rx_irq_set(false);

    const char *mode_str = block_use_irq ? "irq" : "poll";

    // match — байты есть (size > 0) и совпадают с первыми байтами переданного блока
    bool is_match = (size > 0) && (memcmp(data, block_tx_data, size) == 0);

    printf("block %s: %lu/%d %s, ",
           mode_str,
           (unsigned long)size,
           BLOCK_SIZE,
           is_match ? "match" : "mismatch");
    print_errors(errors);
    printf("\n");
}

static void cmd_block(const command_t *command)
{
    if (command->argc != 1)
    {
        printf("error: usage block irq|poll\n");
        return;
    }

    const char *arg = command->argv[0];
    if (strcmp(arg, "irq") == 0)
    {
        block_use_irq = true;
    }
    else if (strcmp(arg, "poll") == 0)
    {
        block_use_irq = false;
    }
    else
    {
        printf("error: usage block irq|poll\n");
        return;
    }

    // Заполнить блок номерами 0..63
    for (uint8_t i = 0; i < BLOCK_SIZE; i++)
    {
        block_tx_data[i] = i;
    }

    // Включить или выключить прерывание приёма UART0 согласно аргументу
    platform_uart_rx_irq_set(block_use_irq);

    // Запустить обмен UART1 -> UART0
    if (!uart_task_start(PLATFORM_UART1, PLATFORM_UART0, block_tx_data, BLOCK_SIZE, print_block))
    {
        platform_uart_rx_irq_set(false);
        printf("error: uart is busy\n");
    }
}

// Колбэк завершения обмена по UART (выполнится, когда UART1 примет символы)
static void print_scope_rx(const uint8_t *data, size_t size, uint32_t errors)
{
    scope_rx_size = (size <= SCOPE_TEXT_MAX) ? size : SCOPE_TEXT_MAX;
    if (scope_rx_size > 0)
    {
        memcpy(scope_rx_data, data, scope_rx_size);
    }
    scope_rx_errors = errors;
}

// Колбэк завершения захвата блока АЦП через DMA
static void print_scope(const uint16_t *samples, uint32_t count, uint32_t time_us)
{
    (void)time_us;

    // Вернуть обоим модулям UART стандартную скорость 115200 бит/с
    platform_uart_baud_set(PLATFORM_UART0, 115200);
    platform_uart_baud_set(PLATFORM_UART1, 115200);

    // Вывести заголовок осциллограммы и итог приёма UART1
    printf("scope: %lu samples, %u Hz, %lu baud, uart1 ",
           (unsigned long)count,
           PLATFORM_SAMPLE_RATE_HZ,
           (unsigned long)scope_baud);
    print_bytes(scope_rx_data, scope_rx_size);
    printf(" ");
    print_errors(scope_rx_errors);
    printf("\n");

    // Вывести сырые отсчёты АЦП по 16 штук в строке через пробел
    for (uint32_t i = 0; i < count; i++)
    {
        printf("%u", samples[i]);

        if ((i + 1) % 16 == 0 || i + 1 == count)
        {
            printf("\n");
        }
        else
        {
            printf(" ");
        }
    }

    // Конец осциллограммы
    printf("scope: end\n");
}

// Обработчик консольной команды scope <baud> <text>
static void cmd_scope(const command_t *command)
{
    uint32_t baud = 0;

    // Проверка аргументов: скорость 9600..115200 и текст длиной 1..4 символа
    if (command->argc != 2 ||
        !parse_u32(command->argv[0], &baud) ||
        baud < SCOPE_BAUD_MIN || baud > 115200)
    {
        printf("error: usage scope <baud> <text>\n");
        return;
    }

    const char *text = command->argv[1];
    size_t len = strlen(text);
    if (len == 0 || len > SCOPE_TEXT_MAX)
    {
        printf("error: usage scope <baud> <text>\n");
        return;
    }


    // Сбросить буфер приёма и выставить заданную скорость обоим портам
    scope_baud = baud;
    scope_rx_size = 0;
    scope_rx_errors = 0;

    platform_uart_baud_set(PLATFORM_UART0, baud);
    platform_uart_baud_set(PLATFORM_UART1, baud);

    // Захват блока АЦП, если АЦП занят — откатить скорость обратно
    if (!block_task_start(SCOPE_SAMPLES, print_scope))
    {
        platform_uart_baud_set(PLATFORM_UART0, 115200);
        platform_uart_baud_set(PLATFORM_UART1, 115200);
        printf("error: adc busy\n");
        return;
    }

    // Параллельная передача текста UART0 -> UART1
    uart_task_start(PLATFORM_UART0, PLATFORM_UART1, (const uint8_t *)text, len, print_scope_rx);
}