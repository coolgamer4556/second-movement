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

#include <stdio.h>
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
#define DOUBLE_PRESS_TICKS 3

static uint32_t tomato_get_local_day_key(void) {
    watch_date_time_t dt = movement_get_local_date_time();
    return ((uint32_t)dt.unit.year << 9) | ((uint32_t)dt.unit.month << 5) | (uint32_t)dt.unit.day;
}

static void tomato_update_tick_frequency(tomato_state_t *state) {
    if (!state->is_active) return;
    if (state->light_press_ticks > 0 || state->alarm_press_ticks > 0) {
        movement_request_tick_frequency(4);
    } else {
        movement_request_tick_frequency(1);
    }
}

static void tomato_clear_double_presses(tomato_state_t *state) {
    if (state->light_press_ticks > 0 || state->alarm_press_ticks > 0) {
        state->light_press_ticks = 0;
        state->alarm_press_ticks = 0;
        tomato_update_tick_frequency(state);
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

static void tomato_enter_pomodoro_ready(tomato_state_t *state) {
    state->mode = TOMATO_READY;
    state->kind = TOMATO_FOCUS;
    state->remaining_seconds = FOCUS_SECONDS;
    state->focus_session = 1;
    movement_cancel_background_task_for_face(state->watch_face_index);
    if (state->is_active) {
        watch_clear_indicator(WATCH_INDICATOR_BELL);
    }
}

static void tomato_full_reset(tomato_state_t *state) {
    tomato_clear_double_presses(state);
    state->mode = TOMATO_READY;
    state->focus_session = 1;

    if (state->morning_completed_day != tomato_get_local_day_key()) {
        state->kind = TOMATO_MORNING;
        state->morning_interval = 1;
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

static void tomato_check_new_day(tomato_state_t *state) {
    if (state->mode == TOMATO_READY &&
        state->kind == TOMATO_FOCUS &&
        state->focus_session == 1 &&
        state->morning_completed_day != tomato_get_local_day_key()) {
        state->kind = TOMATO_MORNING;
        state->morning_interval = 1;
        state->remaining_seconds = MORNING_SECONDS;
    }
}

static void tomato_advance_interval(tomato_state_t *state) {
    tomato_clear_double_presses(state);

    switch (state->kind) {
        case TOMATO_MORNING:
            if (state->morning_interval < MORNING_SESSIONS) {
                state->morning_interval++;
                state->remaining_seconds = MORNING_SECONDS;
            } else {
                // Morning Timer (4 x 15m) complete for today -> static WRK FC 25:00  1
                state->morning_completed_day = tomato_get_local_day_key();
                movement_play_alarm();
                tomato_enter_pomodoro_ready(state);
                return;
            }
            break;

        case TOMATO_FOCUS:
            if (state->focus_session >= TOTAL_SESSIONS) {
                // Target met: 5 focus sessions (2h 05m) complete
                movement_play_alarm();
                tomato_full_reset(state);
                return;
            }
            state->kind = TOMATO_REST;
            state->remaining_seconds = REST_SECONDS;
            break;

        case TOMATO_REST:
            // Count up when returning to the 25-minute focus timer
            state->focus_session++;
            state->kind = TOMATO_FOCUS;
            state->remaining_seconds = FOCUS_SECONDS;
            break;
    }

    // Beep to notify interval change
    movement_play_signal();

    // Auto-chain: if in RUN mode, schedule the next interval immediately
    if (state->mode == TOMATO_RUN) {
        tomato_schedule_target(state, state->remaining_seconds);
    }
}

static void tomato_skip(tomato_state_t *state) {
    if (state->mode == TOMATO_RUN) {
        movement_cancel_background_task_for_face(state->watch_face_index);
        tomato_advance_interval(state);
    } else {
        // Skip while Paused or Ready advances interval without starting countdown
        switch (state->kind) {
            case TOMATO_MORNING:
                if (state->morning_interval < MORNING_SESSIONS) {
                    state->morning_interval++;
                    state->remaining_seconds = MORNING_SECONDS;
                } else {
                    state->morning_completed_day = tomato_get_local_day_key();
                    tomato_enter_pomodoro_ready(state);
                    return;
                }
                break;

            case TOMATO_FOCUS:
                if (state->focus_session >= TOTAL_SESSIONS) {
                    tomato_full_reset(state);
                    return;
                }
                state->kind = TOMATO_REST;
                state->remaining_seconds = REST_SECONDS;
                break;

            case TOMATO_REST:
                state->focus_session++;
                state->kind = TOMATO_FOCUS;
                state->remaining_seconds = FOCUS_SECONDS;
                break;
        }

        state->mode = TOMATO_READY;
        movement_cancel_background_task_for_face(state->watch_face_index);
        if (state->is_active) {
            watch_clear_indicator(WATCH_INDICATOR_BELL);
        }
    }
}

static void tomato_draw(tomato_state_t *state) {
    if (!state->is_active) return;

    char buf[16];
    uint32_t remaining;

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
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "MRN   ", "MR");
            break;
        case TOMATO_FOCUS:
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "WRK FC", "FC");
            break;
        case TOMATO_REST:
            watch_display_text_with_fallback(WATCH_POSITION_TOP, "WRK RS", "RS");
            break;
    }

    uint8_t display_count = (state->kind == TOMATO_MORNING)
                            ? state->morning_interval
                            : state->focus_session;

    // Format: MM:SS CC (e.g., "1500 1" for MRN, "2500 1" for WRK)
    sprintf(buf, "%2d%02d%2d", min, sec, display_count);
    watch_display_text(WATCH_POSITION_BOTTOM, buf);
}

void tomato_face_setup(uint8_t watch_face_index, void ** context_ptr) {
    if (*context_ptr == NULL) {
        *context_ptr = malloc(sizeof(tomato_state_t));
        memset(*context_ptr, 0, sizeof(tomato_state_t));
        tomato_state_t *state = (tomato_state_t *)*context_ptr;
        state->watch_face_index = watch_face_index;
        state->is_active = false;
        state->morning_completed_day = 0;
        tomato_full_reset(state);
    }
}

void tomato_face_activate(void *context) {
    tomato_state_t *state = (tomato_state_t *)context;
    state->is_active = true;
    state->light_press_ticks = 0;
    state->alarm_press_ticks = 0;

    tomato_check_new_day(state);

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
                    tomato_update_tick_frequency(state);
                }
            }
            if (state->alarm_press_ticks > 0) {
                state->alarm_press_ticks--;
                if (state->alarm_press_ticks == 0) {
                    tomato_update_tick_frequency(state);
                }
            }
            if (state->mode == TOMATO_RUN) {
                uint32_t now = movement_get_utc_timestamp();
                if (now >= state->target_ts) {
                    tomato_advance_interval(state);
                }
            } else {
                tomato_check_new_day(state);
            }
            tomato_draw(state);
            break;

        case EVENT_LIGHT_BUTTON_UP:
            // Cancel any pending ALARM double-click window
            if (state->alarm_press_ticks > 0) {
                state->alarm_press_ticks = 0;
            }
            if (state->light_press_ticks == 0) {
                // First short press LIGHT: open ~500-750ms window (LED already lit on BUTTON_DOWN)
                state->light_press_ticks = DOUBLE_PRESS_TICKS;
                tomato_update_tick_frequency(state);
            } else {
                // Second short press LIGHT within window: Start / Pause / Resume
                tomato_clear_double_presses(state);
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
            tomato_clear_double_presses(state);
            movement_illuminate_led();
            break;

        case EVENT_ALARM_BUTTON_UP:
            // Cancel any pending LIGHT double-click window
            if (state->light_press_ticks > 0) {
                state->light_press_ticks = 0;
            }
            if (state->alarm_press_ticks == 0) {
                // First short press ALARM: open ~500-750ms window
                state->alarm_press_ticks = DOUBLE_PRESS_TICKS;
                tomato_update_tick_frequency(state);
            } else {
                // Second short press ALARM within window: Skip to next interval
                tomato_clear_double_presses(state);
                tomato_skip(state);
                tomato_draw(state);
            }
            break;

        case EVENT_ALARM_LONG_PRESS:
            // Long Press ALARM: Full reset (returns to MRN if not done today, or WRK FC 25:00  1 if MRN done today)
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
    tomato_clear_double_presses(state);
    state->is_active = false;
}
