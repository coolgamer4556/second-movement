/*
 * MIT License
 *
 * Copyright (c) 2026 Wesley Ellis
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <stdlib.h>
#include <string.h>
#include "tomato_face.h"
#include "watch.h"
#include "watch_utility.h"

#define MORNING_SECONDS    (15 * 60)
#define MORNING_SESSIONS   4
#define FOCUS_SECONDS      (25 * 60)
#define REST_SECONDS       (7  * 60)
#define TOTAL_SESSIONS     5

static uint32_t tomato_get_local_date_key(void) {
    watch_date_time_t dt = movement_get_local_date_time();
    return ((uint32_t)dt.unit.year << 9) | ((uint32_t)dt.unit.month << 5) | (uint32_t)dt.unit.day;
}

static bool tomato_morning_pending_today(const tomato_state_t *state) {
    return state->morning_done_date != tomato_get_local_date_key();
}

static void tomato_clear_light_double_press(tomato_state_t *state) {
    if (state->light_press_ticks > 0) {
        state->light_press_ticks = 0;
        if (state->is_active) {
            movement_request_tick_frequency(1);
        }
    }
}

static void tomato_schedule_target(tomato_state_t *state, uint32_t seconds) {
    state->target_ts = movement_get_utc_timestamp() + seconds;
    watch_date_time_t target_dt = watch_utility_date_time_from_unix_time(state->target_ts, 0);
    movement_schedule_background_task_for_face(state->watch_face_index, target_dt);
    if (state->is_active) {
        watch_set_indicator(WATCH_INDICATOR_BELL);
    }
}

static void tomato_full_reset(tomato_state_t *state) {
    tomato_clear_light_double_press(state);
    state->mode = TOMATO_READY;
    state->done_count = 0;

    if (tomato_morning_pending_today(state)) {
        state->kind = TOMATO_MORNING;
        state->remaining_seconds = MORNING_SECONDS;
    } else {
        state->kind = TOMATO_FOCUS;
        state->remaining_seconds = FOCUS_SECONDS;
    }

    movement_cancel_background_task_for_face(state->watch_face_index);
    if (state->is_active) {
        watch_clear_indicator(WATCH_INDICATOR_BELL);
    }
}

static void tomato_advance_interval(tomato_state_t *state) {
    tomato_clear_light_double_press(state);

    switch (state->kind) {
        case TOMATO_MORNING:
            state->done_count++;
            if (state->done_count >= MORNING_SESSIONS) {
                // Morning Timer complete (4 x 15m): mark completed today, stop statically on Pomodoro
                state->morning_done_date = tomato_get_local_date_key();
                movement_play_alarm();
                tomato_full_reset(state);
                return;
            }
            state->remaining_seconds = MORNING_SECONDS;
            break;

        case TOMATO_FOCUS:
            state->done_count++;
            if (state->done_count >= TOTAL_SESSIONS) {
                // Target met: 5 focus sessions (2 hours 5 minutes) complete!
                movement_play_alarm();
                tomato_full_reset(state);
                return;
            }
            // Transition into interspersed 7m rest block
            state->kind = TOMATO_REST;
            state->remaining_seconds = REST_SECONDS;
            break;

        case TOMATO_REST:
            // Rest ends, auto-chain into next Focus session
            state->kind = TOMATO_FOCUS;
            state->remaining_seconds = FOCUS_SECONDS;
            break;
    }

    // Chime to notify interval change
    movement_play_signal();

    // Auto-chain: if in RUN mode, schedule the next interval immediately
    if (state->mode == TOMATO_RUN) {
        tomato_schedule_target(state, state->remaining_seconds);
    }
}

static void tomato_draw(tomato_state_t *state) {
    if (!state->is_active) return;

    char buf[16];
    uint32_t remaining;
    uint8_t display_count;

    if (state->mode == TOMATO_RUN) {
        uint32_t now = movement_get_utc_timestamp();
        remaining = (state->target_ts > now) ? (state->target_ts - now) : 0;
    } else {
        remaining = state->remaining_seconds;
    }

    div_t result = div(remaining, 60);
    uint8_t min = (uint8_t)result.quot;
    uint8_t sec = (uint8_t)result.rem;

    switch (state->kind) {
        case TOMATO_MORNING:
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "MRN   ", "MN");
            display_count = state->done_count + 1;
            break;
        case TOMATO_FOCUS:
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "TOM FC", "FC");
            display_count = state->done_count;
            break;
        case TOMATO_REST:
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "TOM RS", "RS");
            display_count = state->done_count;
            break;
    }

    // Format: MM:SS CC (e.g., "1500 1" for MRN interval 1, "2500 0" for TOM)
    sprintf(buf, "%2d%02d%2d", min, sec, display_count);
    watch_display_text(WATCH_POSITION_BOTTOM, buf);
}

void tomato_face_setup(uint8_t watch_face_index, void ** context_ptr) {
    if (*context_ptr == NULL) {
        *context_ptr = malloc(sizeof(tomato_state_t));
        memset(*context_ptr, 0, sizeof(tomato_state_t));
        tomato_state_t *state = (tomato_state_t *)*context_ptr;
        state->mode = TOMATO_READY;
        state->kind = TOMATO_MORNING;
        state->remaining_seconds = MORNING_SECONDS;
        state->morning_done_date = 0;
        state->done_count = 0;
        state->light_press_ticks = 0;
        state->watch_face_index = watch_face_index;
        state->is_active = false;
    }
}

void tomato_face_activate(void *context) {
    tomato_state_t *state = (tomato_state_t *)context;
    state->is_active = true;
    state->light_press_ticks = 0;

    // If a new calendar day has begun while idle, bring back Morning Timer
    if (state->mode == TOMATO_READY &&
        state->kind != TOMATO_MORNING &&
        tomato_morning_pending_today(state)) {
        tomato_full_reset(state);
    }

    if (state->mode == TOMATO_RUN) {
        watch_set_indicator(WATCH_INDICATOR_BELL);
    } else {
        watch_clear_indicator(WATCH_INDICATOR_BELL);
    }

    watch_set_colon();
}

bool tomato_face_loop(movement_event_t event, void *context) {
    tomato_state_t *state = (tomato_state_t *)context;

    switch (event.event_type) {
        case EVENT_ACTIVATE:
            tomato_draw(state);
            break;

        case EVENT_TICK:
            if (state->light_press_ticks > 0) {
                state->light_press_ticks--;
                if (state->light_press_ticks == 0) {
                    movement_request_tick_frequency(1);
                }
            }
            if (state->mode == TOMATO_RUN) {
                uint32_t now = movement_get_utc_timestamp();
                if (now >= state->target_ts) {
                    tomato_advance_interval(state);
                }
            } else if (state->mode == TOMATO_READY &&
                       state->kind != TOMATO_MORNING &&
                       tomato_morning_pending_today(state)) {
                tomato_full_reset(state);
            }
            tomato_draw(state);
            break;

        case EVENT_LIGHT_BUTTON_UP:
            if (state->light_press_ticks == 0) {
                // First short press LIGHT: open ~500-750ms window for 2nd press.
                // (Single press still illuminates LED via movement_default_loop_handler on BUTTON_DOWN)
                state->light_press_ticks = 3;
                movement_request_tick_frequency(4);
            } else {
                // Second short press LIGHT within window: Start / Pause / Resume
                tomato_clear_light_double_press(state);
                switch (state->mode) {
                    case TOMATO_READY:
                        state->mode = TOMATO_RUN;
                        tomato_schedule_target(state, state->remaining_seconds);
                        break;
                    case TOMATO_RUN:
                        state->mode = TOMATO_PAUSE;
                        {
                            uint32_t now = movement_get_utc_timestamp();
                            state->remaining_seconds = (state->target_ts > now) ? (state->target_ts - now) : 0;
                        }
                        movement_cancel_background_task_for_face(state->watch_face_index);
                        watch_clear_indicator(WATCH_INDICATOR_BELL);
                        break;
                    case TOMATO_PAUSE:
                        state->mode = TOMATO_RUN;
                        tomato_schedule_target(state, state->remaining_seconds);
                        break;
                }
            }
            tomato_draw(state);
            break;

        case EVENT_LIGHT_LONG_PRESS:
            // Long Press LIGHT: Illuminate backlight
            tomato_clear_light_double_press(state);
            movement_illuminate_led();
            break;

        case EVENT_ALARM_BUTTON_UP:
            // Short Press ALARM: No action (skip disabled; start/pause is double-click LIGHT)
            tomato_clear_light_double_press(state);
            break;

        case EVENT_ALARM_LONG_PRESS:
            // Long Press ALARM: Restart tomato face as new
            tomato_full_reset(state);
            tomato_draw(state);
            break;

        case EVENT_BACKGROUND_TASK:
            // Fired by RTC interrupt when an interval expires in background/sleep
            if (state->mode == TOMATO_RUN) {
                uint32_t now = movement_get_utc_timestamp();
                if (now >= state->target_ts) {
                    tomato_advance_interval(state);
                }
            }
            if (state->is_active) {
                tomato_draw(state);
            }
            break;

        case EVENT_TIMEOUT:
            // Return to clock face after 60s inactivity if paused or ready
            if (state->mode != TOMATO_RUN) {
                movement_move_to_face(0);
            }
            break;

        default:
            movement_default_loop_handler(event);
            break;
    }

    return true;
}

void tomato_face_resign(void *context) {
    tomato_state_t *state = (tomato_state_t *)context;
    tomato_clear_light_double_press(state);
    state->is_active = false;
}
