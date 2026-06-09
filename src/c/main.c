#include <pebble.h>
#include "synth.h"

#define MAX_TEXT    SYNTH_MAX_TEXT
#define NUM_PRESETS 1
#define NUM_PAGES   2   // preset + dictation page
#define DICT_PAGE   1

static const char *PRESETS[NUM_PRESETS] = {
    "Hello, I am Pebble",
};

// ── App state ──────────────────────────────────────────────────────────────
static Window *s_window;
static Layer  *s_canvas;

static bool s_speaking = false;
static int  s_page     = 0;
static char s_text[MAX_TEXT + 1];

static DictationSession *s_dictation = NULL;

static AppTimer *s_speak_timer = NULL;
static int s_ph_idx   = 0;
static int s_ph_count = 0;

// ── PCM sink: 256-byte chunks streamed to the speaker ──────────────────────
static int8_t s_pcm_chunk[256];
static int    s_chunk_pos   = 0;
static bool   s_stream_open = false;

static void prv_pcm_flush(void) {
    if (s_chunk_pos == 0 || !s_stream_open) { s_chunk_pos = 0; return; }
    int written = 0;
    while (written < s_chunk_pos && s_stream_open) {
        int n = (int)speaker_stream_write(s_pcm_chunk + written,
                                          (uint32_t)(s_chunk_pos - written));
        if (n > 0) written += n;
        else psleep(10);
    }
    s_chunk_pos = 0;
}

void synth_sink_sample(int8_t sample) {
    s_pcm_chunk[s_chunk_pos++] = sample;
    if (s_chunk_pos == 256) prv_pcm_flush();
}

// ── Speaking (timer-driven, one phoneme per callback) ──────────────────────
static void stop_speaking(void) {
    if (s_speak_timer) {
        app_timer_cancel(s_speak_timer);
        s_speak_timer = NULL;
    }
    s_chunk_pos   = 0;
    s_stream_open = false;
    s_speaking    = false;
    speaker_stream_close();
    if (s_canvas) layer_mark_dirty(s_canvas);
}

static void speak_timer_cb(void *ctx) {
    s_speak_timer = NULL;
    if (!s_speaking) return;

    if (s_ph_idx >= s_ph_count) {
        prv_pcm_flush();
        stop_speaking();
        return;
    }

    // Renders ~60-160ms of audio; speaker_stream_write blocks once the
    // stream buffer is full, which paces playback for us.
    synth_render_phoneme(s_ph_idx);
    s_ph_idx++;

    s_speak_timer = app_timer_register(5, speak_timer_cb, NULL);
}

static void speak_string(const char *str) {
    stop_speaking();
    if (!speaker_stream_open(SpeakerPcmFormat_8kHz_8bit, 80)) {
        APP_LOG(APP_LOG_LEVEL_ERROR, "speaker_stream_open failed");
        return;
    }
    s_stream_open = true;
    s_speaking    = true;
    s_ph_idx      = 0;
    s_ph_count    = synth_prepare(str);
    layer_mark_dirty(s_canvas);

    s_speak_timer = app_timer_register(5, speak_timer_cb, NULL);
}

// ── Layout (emery 200x228) ─────────────────────────────────────────────────
#define MAC_X   60
#define MAC_Y   28
#define MAC_W   80
#define MAC_H   85
#define SCRT_X  (MAC_X + 8)
#define SCRT_Y  (MAC_Y + 8)
#define SCRT_W  64
#define SCRT_H  50

// ── Draw Happy Mac ─────────────────────────────────────────────────────────
static void draw_happy_mac(GContext *ctx) {
    graphics_context_set_fill_color(ctx, GColorLightGray);
    graphics_fill_rect(ctx, GRect(MAC_X, MAC_Y, MAC_W, MAC_H), 8, GCornersAll);
    graphics_context_set_stroke_color(ctx, GColorDarkGray);
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_round_rect(ctx, GRect(MAC_X, MAC_Y, MAC_W, MAC_H), 8);

    graphics_context_set_fill_color(ctx, GColorOxfordBlue);
    graphics_fill_rect(ctx, GRect(SCRT_X, SCRT_Y, SCRT_W, SCRT_H), 3, GCornersAll);

    int eye_y  = SCRT_Y + 14;
    int eye_lx = SCRT_X + 14;
    int eye_rx = SCRT_X + SCRT_W - 14;
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_circle(ctx, GPoint(eye_lx, eye_y), 5);
    graphics_fill_circle(ctx, GPoint(eye_rx, eye_y), 5);
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_circle(ctx, GPoint(eye_lx + 1, eye_y + 1), 3);
    graphics_fill_circle(ctx, GPoint(eye_rx + 1, eye_y + 1), 3);

    int mouth_y  = SCRT_Y + 33;
    int mouth_cx = SCRT_X + SCRT_W / 2;
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_context_set_stroke_width(ctx, 2);
    GPoint smile[] = {
        {mouth_cx - 16, mouth_y},
        {mouth_cx -  8, mouth_y + 5},
        {mouth_cx,      mouth_y + 7},
        {mouth_cx +  8, mouth_y + 5},
        {mouth_cx + 16, mouth_y},
    };
    for (int i = 0; i < 4; i++) graphics_draw_line(ctx, smile[i], smile[i + 1]);

    int slot_y = MAC_Y + MAC_H - 16;
    graphics_context_set_fill_color(ctx, GColorDarkGray);
    graphics_fill_rect(ctx, GRect(MAC_X + MAC_W / 2 - 20, slot_y, 40, 5), 2, GCornersAll);

    graphics_context_set_fill_color(ctx, s_speaking ? GColorGreen : GColorDarkGray);
    graphics_fill_circle(ctx, GPoint(MAC_X + MAC_W - 10, slot_y + 2), 2);
}

// ── Canvas draw ────────────────────────────────────────────────────────────
static void canvas_update_proc(Layer *layer, GContext *ctx) {
    GRect b = layer_get_bounds(layer);

    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, b, 0, GCornerNone);

    graphics_context_set_text_color(ctx, GColorChromeYellow);
    graphics_draw_text(ctx, "PEBBLE TALK",
        fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
        GRect(0, 4, b.size.w, 22),
        GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);

    draw_happy_mac(ctx);

    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, s_text,
        fonts_get_system_font(FONT_KEY_GOTHIC_14),
        GRect(6, MAC_Y + MAC_H + 5, b.size.w - 12, 56),
        GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);

    const char *hint;
    GColor hint_color;
    if (s_speaking) {
        hint = "Speaking...";
        hint_color = GColorGreen;
    } else if (s_page == DICT_PAGE) {
        hint = "SEL=DICTATE  UP/DN=NEXT";
        hint_color = GColorCeleste;
    } else {
        hint = "SEL=SPEAK  UP/DN=NEXT";
        hint_color = GColorDarkGray;
    }
    graphics_context_set_text_color(ctx, hint_color);
    graphics_draw_text(ctx, hint,
        fonts_get_system_font(FONT_KEY_GOTHIC_14),
        GRect(0, 210, b.size.w, 16),
        GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
}

// ── Page handling ──────────────────────────────────────────────────────────
static void update_text(void) {
    if (s_page == DICT_PAGE) {
        snprintf(s_text, sizeof(s_text), "%s", "Click middle button\nfor dictation");
    } else {
        snprintf(s_text, sizeof(s_text), "%s", PRESETS[s_page]);
    }
}

// ── Dictation ──────────────────────────────────────────────────────────────
static AppTimer *s_status_timer = NULL;

static void status_timer_cb(void *ctx) {
    s_status_timer = NULL;
    update_text();
    layer_mark_dirty(s_canvas);
}

// Shows a transient message in the text area, restored after 3s
static void show_status(const char *msg) {
    snprintf(s_text, sizeof(s_text), "%s", msg);
    layer_mark_dirty(s_canvas);
    if (s_status_timer) app_timer_cancel(s_status_timer);
    s_status_timer = app_timer_register(3000, status_timer_cb, NULL);
}

static void dictation_cb(DictationSession *session, DictationSessionStatus status,
                         char *transcription, void *ctx) {
    if (status == DictationSessionStatusSuccess && transcription && transcription[0]) {
        speak_string(transcription);
    } else if (status != DictationSessionStatusFailureTranscriptionRejected) {
        // User-cancelled stays silent; real failures get feedback
        show_status("Dictation failed\ntry again");
    }
}

// ── Buttons ────────────────────────────────────────────────────────────────
static void select_click(ClickRecognizerRef r, void *ctx) {
    if (s_speaking) {
        stop_speaking();
    } else if (s_page == DICT_PAGE) {
        if (s_dictation) {
            dictation_session_start(s_dictation);
        } else {
            show_status("Dictation unavailable\ncheck phone connection");
        }
    } else {
        speak_string(s_text);
    }
}

static void up_click(ClickRecognizerRef r, void *ctx) {
    if (s_speaking) return;
    s_page = (s_page + NUM_PAGES - 1) % NUM_PAGES;
    update_text();
    layer_mark_dirty(s_canvas);
}

static void down_click(ClickRecognizerRef r, void *ctx) {
    if (s_speaking) return;
    s_page = (s_page + 1) % NUM_PAGES;
    update_text();
    layer_mark_dirty(s_canvas);
}

static void click_config_provider(void *ctx) {
    window_single_click_subscribe(BUTTON_ID_SELECT, select_click);
    window_single_click_subscribe(BUTTON_ID_UP, up_click);
    window_single_click_subscribe(BUTTON_ID_DOWN, down_click);
}

// ── Window ─────────────────────────────────────────────────────────────────
static void window_load(Window *win) {
    Layer *root = window_get_root_layer(win);
    GRect b = layer_get_bounds(root);
    s_canvas = layer_create(b);
    layer_set_update_proc(s_canvas, canvas_update_proc);
    layer_add_child(root, s_canvas);
}

static void window_unload(Window *win) {
    stop_speaking();
    layer_destroy(s_canvas);
    s_canvas = NULL;
}

// ── Init / Deinit ──────────────────────────────────────────────────────────
static void init(void) {
    update_text();

    s_dictation = dictation_session_create(MAX_TEXT + 1, dictation_cb, NULL);

    s_window = window_create();
    window_set_background_color(s_window, GColorBlack);
    window_set_window_handlers(s_window, (WindowHandlers){
        .load   = window_load,
        .unload = window_unload,
    });
    window_set_click_config_provider(s_window, click_config_provider);
    window_stack_push(s_window, true);
}

static void deinit(void) {
    if (s_dictation) dictation_session_destroy(s_dictation);
    window_destroy(s_window);
}

int main(void) { init(); app_event_loop(); deinit(); }
