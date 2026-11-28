/*
 * Wokwi laboratory fixture. Drives physical pins only: HX711 bitstream,
 * the MPU6050 register subset used by DosePulse, a DAC and an SDA short.
 * HOST passively observes stimulus lines on the serial monitor TX wire.
 */
#include <wokwi-api.h>
#include <stdbool.h>
#include <stdint.h>

static struct {
    pin_t dt, dac, clamp, event;
    timer_t convert, motion_on, motion_off;
    uint32_t bits, boot_delay_ms, event_delay_us;
    int raw, ax, ay, az, gx, gy, gz;
    int pulse;
    bool ready, hx_absent, imu_absent;
    uint8_t reg;
    bool index_expected;
    char line[40];
    unsigned len;
    bool skip;
} f = {.az = 16384};

static void converted(void *arg) {
    (void)arg;
    if (f.hx_absent) return;
    f.ready = true;
    f.bits = (uint32_t)f.raw & 0xffffff;
    f.pulse = 0;
    pin_write(f.dt, LOW);
}

static void clock_edge(void *arg, pin_t pin, uint32_t level) {
    (void)arg;
    (void)pin;
    if (!f.ready) return;
    if (level == HIGH && f.pulse < 24) {
        pin_write(f.dt, (f.bits >> (23 - f.pulse++)) & 1u);
    } else if (level == HIGH && f.pulse == 24) {
        f.pulse++;
    } else if (level == LOW && f.pulse == 25) {
        pin_write(f.dt, HIGH);
        f.ready = false;
        timer_start(f.convert, 100000, false);
    }
}

static bool address(void *arg, uint32_t addr, bool read) {
    (void)arg;
    (void)addr;
    f.index_expected = !read;
    return !f.imu_absent && get_sim_nanos() / 1000000 >= f.boot_delay_ms;
}

static bool write_register(void *arg, uint8_t v) {
    (void)arg;
    if (f.index_expected) {
        f.reg = v;
        f.index_expected = false;
    } else {
        f.reg++;
    }
    return true;
}

static uint8_t read_register(void *arg) {
    (void)arg;
    uint8_t reg = f.reg++;
    int values[] = {f.ax, f.ay, f.az, -4260, f.gx, f.gy, f.gz};
    if (reg == 0x75) return 0x68;
    if (reg < 0x3b || reg >= 0x3b + 14) return 0;
    unsigned index = reg - 0x3b;
    return (uint16_t)values[index / 2] >> ((index & 1u) ? 0u : 8u);
}

static void motion_clear(void *arg) {
    (void)arg;
    f.ax = 0;
    pin_write(f.event, LOW);
}

static void motion_start(void *arg) {
    (void)arg;
    f.ax = 16384;
    pin_write(f.event, HIGH);
    timer_start(f.motion_off, 200000, false);
}

static void cs_fall(void *arg, pin_t pin, uint32_t level) {
    (void)arg;
    (void)pin;
    (void)level;
    if (f.event_delay_us) {
        timer_start(f.motion_on, f.event_delay_us, false);
        f.event_delay_us = 0;
    }
}

static bool parse(const char *line, int *out) {
    const char *p = line + 2;
    bool neg = *p == '-';
    if (neg) ++p;
    if (*p < '0' || *p > '9') return false;
    int v = 0;
    for (; *p >= '0' && *p <= '9' && v <= 32768; ++p) v = 10 * v + *p - '0';
    if (*p || v > 32768) return false;
    *out = neg ? -v : v;
    return true;
}

static void stimulus(const char *line) {
    int v;
    if (*line != '@' || !line[1] || !parse(line, &v)) return;
    switch (line[1]) {
    case 'e': if (v > 0) f.event_delay_us = (uint32_t)v; break;
    case 'm': f.raw = v; break; /* one unit = one HX711 count */
    case 'a': if (v >= 0 && v <= 4095) pin_dac_write(f.dac, 5.0f * v / 4095); break;
    case 'x': f.ax = v; pin_write(f.event, v != 0); break;
    case 'y': f.ay = v; break;
    case 'z': f.az = v; break;
    case 'g': f.gx = v; pin_write(f.event, v != 0); break;
    case 'j': f.gy = v; break;
    case 'k': f.gz = v; break;
    case 'h':
        f.hx_absent = v != 0;
        f.ready = false;
        pin_mode(f.dt, v ? INPUT : OUTPUT_HIGH);
        timer_stop(f.convert);
        if (!v) timer_start(f.convert, 100000, false);
        break;
    case 'i': f.imu_absent = v != 0; break;
    case 's': pin_mode(f.clamp, v ? OUTPUT_LOW : INPUT); break;
    default: break;
    }
}

static void serial_rx(void *arg, uint8_t byte) {
    (void)arg;
    if (byte == '\r') return;
    if (byte == '\n') {
        f.line[f.len] = '\0';
        if (!f.skip) stimulus(f.line);
        f.skip = false;
        f.len = 0;
    } else if (f.len < sizeof(f.line) - 1) {
        f.line[f.len++] = (char)byte;
    } else {
        f.skip = true;
    }
}

void chip_init(void) {
    f.dt = pin_init("DT", OUTPUT_HIGH);
    f.dac = pin_init("DAC", ANALOG);
    pin_dac_write(f.dac, 5.0f * 1820 / 4095); /* ADC1820 -> target 500 g */
    f.clamp = pin_init("CLAMP", INPUT);
    f.event = pin_init("EVENT", OUTPUT_LOW);
    pin_t sck = pin_init("SCK", INPUT_PULLDOWN);
    const pin_watch_config_t clocks = {.edge = BOTH, .pin_change = clock_edge};
    pin_watch(sck, &clocks);
    const timer_config_t conversion = {.callback = converted};
    f.convert = timer_init(&conversion);
    const timer_config_t on = {.callback = motion_start}, off = {.callback = motion_clear};
    f.motion_on = timer_init(&on);
    f.motion_off = timer_init(&off);
    const pin_watch_config_t cs = {.edge = FALLING, .pin_change = cs_fall};
    pin_watch(pin_init("SDCS", INPUT_PULLUP), &cs);
    f.boot_delay_ms = attr_read(attr_init("bootDelayMs", 0));
    timer_start(f.convert, 100000 + f.boot_delay_ms * 1000u, false);
    i2c_config_t imu = {
        .address = 0x68, .scl = pin_init("SCL", INPUT_PULLUP),
        .sda = pin_init("SDA", INPUT_PULLUP), .connect = address,
        .read = read_register, .write = write_register,
    };
    i2c_init(&imu);
    const uart_config_t host = {
        .tx = NO_PIN, .rx = pin_init("HOST", INPUT),
        .baud_rate = 115200, .rx_data = serial_rx,
    };
    uart_init(&host);
}
