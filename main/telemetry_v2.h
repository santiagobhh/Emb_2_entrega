#ifndef TELEMETRY_V2_H
#define TELEMETRY_V2_H

#include "roaster_fsm.h"
#include "sensor_bme280.h"
#include "freertos/event_groups.h"

#define TELEMETRY_STACK_TASK_COUNT 9

typedef struct {
    bool valid;
    bool osf;
    float temp_c;
} telemetry_rtc_t;

typedef struct {
    int64_t epoch;
    const char *source;
} telemetry_clock_t;

telemetry_clock_t telemetry_v2_capture_time(void);
bool telemetry_v2_temperature_valid(const roaster_telemetry_t *sample);
void telemetry_v2_enqueue_sample(const roaster_telemetry_t *sample, EventBits_t bits,
                                 const telemetry_rtc_t *rtc, const bme280_sample_t *ambient,
                                 const unsigned *stack_bytes, telemetry_clock_t clock);
void telemetry_v2_enqueue_event_at(const char *event, const char *state, float temp_c,
                                   bool tc_fresh, telemetry_clock_t clock);
void telemetry_v2_enqueue_event(const char *event, const char *state,
                                const roaster_telemetry_t *sample);

#endif
