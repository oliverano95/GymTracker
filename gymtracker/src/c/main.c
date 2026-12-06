#include <pebble.h>

// ========================================================================= //
//                            1. MACROS & DEFINES                            //
// ========================================================================= //
#define MAX_EXERCISES 15
#define MAX_SLOTS 7
#define EXPORT_BUF_SIZE 2048
#define MAX_HR_SERIES 180

// Shown in the Settings window header so the build on the wrist is obvious at a
// glance (useful when testing a sideloaded build or an App Store update).
// MUST match "version" in package.json -- tests/test-version.js checks it.
#define APP_VERSION "7.1.4"

#define STORAGE_KEY_BASE   100
#define SETTINGS_KEY_BASE  200
#define ACTIVE_STATE_KEY   300
#define ACTIVE_EX_BASE     400
#define ROUTINE_EX_BASE    1000
#define V5_MIGRATION_KEY   500
#define GHOST_KEY_BASE     800
#define LAST_COMPLETED_KEY_BASE 900

// v7.0.0 keys (kept out of the ranges above so nothing is remapped).
#define V7_SHORTCUT_MIGRATION_KEY   940
#define PROTO_VERSION_KEY           941
// Staged workout report: "<len>" + the payload, so an unacknowledged report can
// be resent on reconnect/boot instead of being lost with Bluetooth.
#define REPORT_STAGED_LEN_KEY       942
#define REPORT_STAGED_BUF_KEY       943   // occupies 943..(943 + chunks)
#define REPORT_STAGED_CHUNKS        4     // 4 x 256B = 1024B staged report
// v8 (protocol 2) sync bookkeeping — see the sequence-number block below.
#define SYNC_SEQ_PHONE_KEY          948   // newest library sequence applied
#define SYNC_EPOCH_ACK_KEY          949   // library epoch applied with it
// v7.1.4: "Voice Note" (old action index 6) was removed from the shortcut
// action list, so actions from 7 up shifted down one slot.
#define V714_SHORTCUT_MIGRATION_KEY 950

#define NUM_VARIATIONS 9

// ========================================================================= //
// v8 wire protocol (see docs/protocol.md)                                  //
// ------------------------------------------------------------------------- //
// '<VER>|<TYPE>|<id>|<seq>/<total>|<body>'                                 //
// Everything travels as pipe-delimited text so the watch needs no JSON     //
// parser. The envelope makes each message self-describing, carrying a      //
// protocol version, a message id (for ACK) and chunk sequencing.           //
//                                                                          //
// There are exactly TWO routine transfers, and neither needs staging:      //
//   T  library  phone -> watch : every routine, one '|' segment each      //
//   W  report   watch -> phone : one workout report                       //
// plus two int-sized dict messages: progression settings (phone -> watch)  //
// and HELLO (sequence | epoch, both directions). Stateless beyond that.    //
// ========================================================================= //
#define PROTO_VERSION          2
#define PROTO_CHUNK_PAYLOAD    512   // body chars per chunk (inbox/outbox are 2048)
// Reassembly buffer size. A 'T' library is at most 7 routines x 1300 chars
// (MAX_ROUTINE_LEN in the config page), i.e. 8 x 512 = 4096 bytes.
#define PROTO_MAX_CHUNKS       8
#define PROTO_MAX_RETRIES      3
#define PROTO_IN_BUF_SIZE      (PROTO_CHUNK_PAYLOAD * PROTO_MAX_CHUNKS)

// Settings key offsets – named constants so inserting a new setting
// never silently remaps existing saved data.          FIX: named offsets
typedef enum {
  SK_SET_REST      =  0,
  SK_EX_REST       =  1,
  SK_SET_VIBE      =  2,
  SK_EX_VIBE       =  3,
  SK_REST_VIBE     =  4,
  SK_THEME_COLOR   =  5,
  SK_WEIGHT_UNIT   =  6,
  SK_LONG_PRESS    =  7,
  SK_DROP_PCT      =  8,
  SK_SUPER_REST    =  9,
  SK_PROG_MODE     = 10,
  SK_WEIGHT_INC    = 11,
  SK_DROP_REST     = 12,
  SK_LAST_SLOT     = 13,
  SK_DARK_MODE     = 14,
  SK_SHORTCUT_UP   = 15,
  SK_SHORTCUT_DOWN = 16,
  SK_SHORTCUT_SEL  = 17,
  SK_DYNAMIC_HR    = 18,
  SK_ENABLE_GHOST  = 19,
  SK_ENABLE_SENS   = 20,
  SK_NOTE_TOAST    = 21,
  SK_HR_RATE       = 22,
  SK_SWAP_UI       = 23,
  SK_PREFILL_MODE  = 24,
} SettingsKey;

// ========================================================================= //
//                           2. DATA STRUCTURES                              //
// ========================================================================= //
typedef struct {
  char name[32];
  int  total_exercises;
} RoutineHeader;

typedef struct {
  char routine_name[32];
  int  total_exercises;
  int  total_workout_sets;
  int  curr_ex_idx;
  int  workout_sec;
  int  current_slot;
  int  peak_hr;
  int  total_hr;
  int  hr_samples;
} ActiveState;

typedef struct {
  char name[32];
  char comment[32];
  int  target_weight;
  int  actual_weight[10];
  int  target_sets;
  int  target_reps;
  int  modifier;
  int  current_set;
  int  actual_reps[10];
  bool dirty;
  // v7.1.4: sets bolted on by "Add Set" during THIS workout only. Kept next to
  // `target_sets` (which already includes them, so the session, the progress
  // bar and the report see them) and taken back off before the exercise is
  // written to its routine slot, so the routine definition is untouched.
  //
  // It reuses the 3 bytes of tail padding that `dirty` (a bool) left in front
  // of the struct's alignment, so sizeof(Exercise) stays 168 bytes. That
  // matters: persisted records are blobs written with sizeof(Exercise), and
  // persist_read_data() leaves the tail of the buffer untouched when the
  // stored blob is shorter. A field appended past the old end would therefore
  // read garbage from old records -- and the routine write-back subtracts
  // this value from target_sets.
  uint8_t session_extra_sets;
} Exercise;

// One sample in the session HR time-series (elapsed seconds + BPM).
typedef struct {
  uint16_t elapsed_sec;
  uint8_t  bpm;
} HRSample;

typedef struct {
  int set_rest_sec;
  int ex_rest_sec;
  int super_rest_sec;
  int drop_rest_sec;
  int set_vibe;
  int ex_vibe;
  int rest_vibe;
  int theme_color_idx;
  int weight_unit_idx;
  int long_press_ms;
  int drop_set_pct;
  int last_routine_slot;
  int dark_mode;
  int shortcut_up;
  int shortcut_down;
  int shortcut_select;
  int dynamic_hr_target;
  int progression_mode;
  int weight_increment;
  int enable_ghost;
  int enable_sensation;
  int hr_sample_rate;
  int swap_reps_weight;
  int note_toast_mode;
  int prefill_mode;
} AppSettings;

typedef struct {
  bool active;
  bool has_resume;
  bool is_paused;
  bool is_resting;
  bool is_timed_active;
  int rest_seconds_remaining;
  char routine_name[32];
  Exercise exercises[MAX_EXERCISES];
  int total_exercises;
  int total_workout_sets;
  int current_slot;
  int curr_ex_idx;
  int workout_sec;
  int peak_hr;
  int total_hr;
  int hr_samples;
  int last_workout_sec;
  int edit_mode;
  int temp_reps;
  int temp_weight;
  int sensation;
  int cached_completed_sets; // OPT #4: cached to avoid per-second loop
  int completed_sets[MAX_EXERCISES]; // jump-safe per-exercise completion
  bool hr_supported;         // OPT #2: checked once at workout start
  bool is_24h;               // OPT #8: cached once at workout start
  int note_toast_prev_ex_idx;
} WorkoutState;

typedef struct {
  char slot_names[MAX_SLOTS][32];
  int  slot_counts[MAX_SLOTS];
  int  last_completed[MAX_SLOTS];
  int  active_slots;
  int  slot_to_edit;
  int  target_swap_slot;
  int  exercise_to_edit;
} AppStorage;

typedef struct {
  int line1_y;
  int line2_y;
  int labels_y;
  int actual_y;
  int target_y;
  int highlight_box_width;
} UIGeometry;

typedef struct {
  Window *main_window, *settings_window, *workout_window, *help_window, *confirm_window;
  Window *summary_window, *variation_window, *exit_window, *sensation_window;
  Window *action_window, *inspector_window, *mega_window, *jump_window;
  Window *ex_action_window;

  MenuLayer *menu_layer, *settings_menu_layer, *variation_menu_layer;
  MenuLayer *sensation_menu_layer, *inspector_menu_layer, *jump_menu_layer;
  SimpleMenuLayer *action_menu_layer, *mega_menu_layer, *ex_action_menu_layer;

  Layer *main_header_bg, *settings_header_bg, *progress_layer, *workout_bg_layer;
  Layer *summary_bg_layer, *rest_overlay_layer, *highlight_layer;
  Layer *note_toast_layer, *note_toast_text_layer, *note_toast_acc_layer;

  Animation *box_anim;
  Animation *rest_anim;
  Animation *note_toast_anim;

  AppTimer *note_toast_dismiss_timer;
  AppTimer *note_toast_scroll_timer;
  char note_toast_text[32];
  int16_t note_toast_text_width;
  int16_t note_toast_scroll_offset;
  int16_t note_toast_scroll_pause_until;
  bool note_toast_visible;

  TextLayer *main_header_text, *settings_header_text, *timer_layer, *clock_layer;
  TextLayer *settings_version_text;
  TextLayer *exercise_layer, *next_exercise_layer, *set_layer, *label_reps_layer;
  TextLayer *label_weight_layer, *target_reps_layer, *target_weight_layer;
  TextLayer *actual_reps_layer, *actual_weight_layer, *help_text_layer;

  #if !defined(PBL_ROUND)
  TextLayer *hr_layer;
  #endif

  TextLayer *confirm_text_layer, *sum_title_layer, *sum_info_layer, *exit_text_layer;
  TextLayer *rest_title_layer, *rest_time_layer, *rest_skip_layer, *rest_prep_layer;
  TextLayer *beat_layer, *missed_layer, *accuracy_layer, *density_layer;

  SimpleMenuSection action_menu_sections[1];
  SimpleMenuItem action_menu_items[3];
  SimpleMenuSection mega_menu_sections[1];
  SimpleMenuItem mega_menu_items[9];
  SimpleMenuSection ex_action_menu_sections[1];
  SimpleMenuItem ex_action_menu_items[3];
} AppUI;

typedef struct {
  AppSettings settings;
  WorkoutState state;
  AppStorage   storage;
  UIGeometry   geom;
  AppUI        ui;
} GymTrackerApp;

// ========================================================================= //
//                            3. GLOBAL STATE                                //
// ========================================================================= //
static GymTrackerApp s_app = {
  .settings = {
    .set_rest_sec = 60, .ex_rest_sec = 90, .super_rest_sec = 15, .drop_rest_sec = 5,
    .set_vibe = 1, .ex_vibe = 3, .rest_vibe = 2, .theme_color_idx = 0, .weight_unit_idx = 0,
    .long_press_ms = 500, .drop_set_pct = 20, .last_routine_slot = 0, .dark_mode = 0,
    .shortcut_up = 1, .shortcut_down = 2, .shortcut_select = 4, .dynamic_hr_target = 0,
    .progression_mode = -1, .weight_increment = 2, .enable_ghost = 1, .enable_sensation = 1,
    .hr_sample_rate = 1, .swap_reps_weight = 0, .note_toast_mode = 0, .prefill_mode = 0
  },
  .state = {
    .active = false, .has_resume = false, .is_paused = false, .is_resting = false,
    .is_timed_active = false, .rest_seconds_remaining = 0, .routine_name = "No Routine",
    .total_exercises = 0, .total_workout_sets = 0, .current_slot = 0, .curr_ex_idx = 0,
    .workout_sec = 0, .peak_hr = 0, .total_hr = 0, .hr_samples = 0, .last_workout_sec = 0,
    .edit_mode = 0, .temp_reps = 0, .temp_weight = 0, .sensation = 3
  },
  .storage = {
    .active_slots = 0, .slot_to_edit = -1, .target_swap_slot = -1
  },
  .geom = {
    .line1_y = 0, .line2_y = 0, .labels_y = 0, .actual_y = 0, .target_y = 0,
    .highlight_box_width = 0
  }
};

static char s_shared_text_buffer[256];

// ========================================================================= //
// Per-set HR (peak/avg during each set's active window) + HR time-series.  //
// Kept as file-scope statics (not part of the persisted Exercise/State      //
// structs) so adding HR data does not require a persistence migration.      //
// ========================================================================= //
static uint16_t s_set_peak_hr[MAX_EXERCISES][10];
static uint32_t s_set_hr_sum[MAX_EXERCISES][10];
static uint16_t s_set_hr_count[MAX_EXERCISES][10];
static HRSample  s_hr_series[MAX_HR_SERIES];
static int       s_hr_series_count = 0;

// (v7.0.0) The old s_sync_out_buf "routine echo" buffer is gone: routine
// definitions no longer travel watch -> phone. See section 9b for the
// protocol buffers that replaced it.

static void reset_set_hr(int ex_idx, int set_idx) {
  if (ex_idx < 0 || ex_idx >= MAX_EXERCISES) return;
  if (set_idx < 0 || set_idx >= 10) return;
  s_set_peak_hr[ex_idx][set_idx] = 0;
  s_set_hr_sum[ex_idx][set_idx]   = 0;
  s_set_hr_count[ex_idx][set_idx] = 0;
}

static void reset_all_set_hr(void) {
  for (int e = 0; e < MAX_EXERCISES; e++) {
    for (int s = 0; s < 10; s++) {
      s_set_peak_hr[e][s] = 0;
      s_set_hr_sum[e][s]   = 0;
      s_set_hr_count[e][s] = 0;
    }
  }
  s_hr_series_count = 0;
}

static const char *s_sensation_titles[] = {"Unstoppable", "Strong", "Normal", "Exhausted", "Struggled"};
static const char *s_sensation_subs[]   = {"Felt amazing!", "Hit targets well", "Got work done", "Completely drained", "Felt weak/off"};
static const char *s_variations[]       = {
  "None (Clear)", "(Seated)", "(Standing)", "(Dumbbell)", "(Barbell)",
  "(Cable)", "(Machine)", "(Single Arm)", "(Single Leg)"
};

static int s_timer_edit_row = 0;
static int s_timer_edit_val = 0;
static Window *s_timer_edit_window = NULL;
static TextLayer *s_timer_title_layer;
static TextLayer *s_timer_value_layer;
static TextLayer *s_timer_hints_layer;

// ========================================================================= //
//                        4. FORWARD DECLARATIONS                            //
// ========================================================================= //
static void push_settings_window(void);
static void push_help_window(void);
static void push_confirm_window(void);
static void push_exit_window(void);
static void push_sensation_window(void);
static void push_summary_window(void);
static void push_variation_window(void);
static void push_inspector_window(void);
static void push_action_window(void);
static void push_workout_window(void);
static void push_mega_window(void);
static void push_jump_window(void);

static void set_rest_overlay_state(bool is_resting, bool animated);
static void tick_handler(struct tm *tick_time, TimeUnits units_changed);
static void update_workout_ui(bool animate_box);
static void skip_rest(void);
static void swap_exercise(void);
static int  resolve_jump_anchor(int idx);
static void jump_to_exercise(int target_idx);
static void perform_true_skip(void);
static void perform_finish_set(void);
static void perform_skip_set(void);
static void execute_shortcut(int action_idx);
static void start_workout_from_slot(int slot_idx);
static void init_temp_values(Exercise *ex);

static void show_note_toast(void);
static void hide_note_toast(bool animated);
static void note_toast_dismiss_cb(void *ctx);
static void note_toast_scroll_cb(void *ctx);
static void update_note_toast_visibility(void);
static void note_toast_text_update_proc(Layer *layer, GContext *ctx);
static void note_toast_bg_update_proc(Layer *layer, GContext *ctx);
static void note_toast_acc_update_proc(Layer *layer, GContext *ctx);
static void note_toast_anim_stopped_handler(Animation *animation, bool finished, void *ctx);
static void trigger_manual_note_toast(void);

static void settings_window_load(Window *window);
static void settings_window_unload(Window *window);
static void help_window_load(Window *window);
static void help_window_unload(Window *window);
static void confirm_window_load(Window *window);
static void confirm_window_unload(Window *window);
static void confirm_click_provider(void *context);
static void exit_window_load(Window *window);
static void exit_window_unload(Window *window);
static void exit_click_provider(void *context);
static void sensation_window_load(Window *window);
static void sensation_window_unload(Window *window);
static void summary_window_load(Window *window);
static void summary_window_unload(Window *window);
static void summary_click_provider(void *context);
static void variation_window_load(Window *window);
static void variation_window_unload(Window *window);
static void inspector_window_load(Window *window);
static void inspector_window_unload(Window *window);
static void action_window_load(Window *window);
static void action_window_unload(Window *window);
static void mega_window_load(Window *window);
static void mega_window_unload(Window *window);
static void jump_window_load(Window *window);
static void jump_window_unload(Window *window);
static void workout_window_load(Window *window);
static void workout_window_unload(Window *window);
static void wo_click_provider(void *context);
static void main_window_load(Window *window);
static void main_window_unload(Window *window);
static void menu_select_long_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *data);
static uint16_t menu_get_num_rows_callback(MenuLayer *menu_layer, uint16_t section_index, void *data);
static void menu_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data);
static void menu_select_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *data);
static void inbox_received_callback(DictionaryIterator *iterator, void *context);
static int  get_completed_sets(void);
static int  find_next_incomplete(void);
static void refresh_directory(void);
static void save_routine_to_slot(int slot_idx);

static void push_ex_action_window(void);
static void push_timer_edit_window(void);

// v8 protocol helpers
static void proto_send(const char *type, const char *body);
static void proto_send_ack(const char *id);
static void proto_note_version(int ver);
static void proto_send_hello(void);
static void report_stage_and_send(void);
static void report_retry_staged(void);
static void report_clear_staged(void);

// v9 per-routine sync ('U' upsert, 'D' delete). Declared here because
// proto_dispatch() is defined before them.
static bool handle_routine_upsert(char *body);
static bool handle_routine_delete(char *body);
static bool library_apply_segment(const char *seg, int len, int slot_idx);
static bool slot_was_upserted(const char *name);
static void set_upsert_flag(int slot, bool on);
static void move_upsert_flag(int from, int to);

// Referenced by code that is defined before section 9b.
static void save_setting(SettingsKey key, int value);
static char *report_stage_buf;

// ========================================================================= //
// SYNC SCRATCH ARENA                                                        //
// ------------------------------------------------------------------------- //
// The library, the workout report and the inbound reassembly buffer are the  //
// three biggest strings in the app, and they are never live at the same time: //
// a library sync only happens when no workout is running, and the summary is //
// built only after the workout is over. They therefore share one arena       //
// instead of costing 2 KB each — which is what makes room for the 4 KB       //
// reassembly buffer on 64 KB hardware (flint).
//
// Rule of thumb when touching this code: any handler that has been given the
// arena by proto_dispatch() owns it until it returns, and must copy anything
// it needs to keep into persist or into a small buffer of its own.
// ========================================================================= //
#define ARENA_SIZE (PROTO_IN_BUF_SIZE + EXPORT_BUF_SIZE)
static char s_sync_buf[ARENA_SIZE];

// ========================================================================= //
//                           5. CORE UTILITIES                               //
// ========================================================================= //

// FIX #11: Cache dark-theme result, updated once per minute by tick_handler.
static bool s_dark_theme_cache = false;

// v7.0.0: the shortcut action list lost "Add Ex. (Voice)" (old index 7), so
// every action from there on moved down one slot. Old 8 (Add Set) -> 7,
// old 9 (Jump) -> 8, and the now-meaningless old 7 (voice add) falls back to
// Finish Set (4) rather than silently becoming a different action.
static int migrate_shortcut_index(int old_idx) {
  if (old_idx == 7) return 4;     // removed feature -> safe default
  if (old_idx > 7)  return old_idx - 1;
  return old_idx;                 // 0..6 unchanged
}

// v7.1.4: "Voice Note" (index 6) was removed, so every action from there on
// moved down one slot. Old 7 (Add Set) -> 6, old 8 (Jump) -> 7, and a stored
// 6 (the removed voice note) falls back to Finish Set (4) rather than silently
// becoming a different action. Runs after the v7.0.0 migration above, so the
// indices seen here are already in the v7.0.0 numbering.
static int migrate_shortcut_index_714(int old_idx) {
  if (old_idx == 6) return 4;     // removed feature -> safe default
  if (old_idx > 6)  return old_idx - 1;
  return old_idx;                 // 0..5 unchanged
}

static void update_dark_theme_cache(struct tm *tick_time) {
  if (s_app.settings.dark_mode == 1) {
    s_dark_theme_cache = true;
  } else if (s_app.settings.dark_mode == 2) {
    s_dark_theme_cache = tick_time
      ? (tick_time->tm_hour >= 20 || tick_time->tm_hour <= 7)
      : false;
  } else {
    s_dark_theme_cache = false;
  }
}

// is_dark_theme() now reads the cache – safe to call from draw callbacks.
static bool is_dark_theme(void) {
  return s_dark_theme_cache;
}

static GColor get_bg_color(void)   { return is_dark_theme() ? GColorBlack : GColorWhite; }
static GColor get_text_color(void) { return is_dark_theme() ? GColorWhite : GColorBlack; }

static TextLayer *build_text_layer(GRect bounds, const char *font_key, GColor text_color,
                                   GTextAlignment alignment, Layer *parent) {
  TextLayer *tl = text_layer_create(bounds);
  text_layer_set_font(tl, fonts_get_system_font(font_key));

  if (is_dark_theme()) {
    if (gcolor_equal(text_color, GColorBlack))
      text_color = GColorWhite;
    else if (gcolor_equal(text_color, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack)))
      text_color = PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);
    else if (gcolor_equal(text_color, PBL_IF_COLOR_ELSE(GColorCobaltBlue, GColorBlack)))
      text_color = PBL_IF_COLOR_ELSE(GColorPictonBlue, GColorWhite);
  }

  text_layer_set_text_color(tl, text_color);
  text_layer_set_background_color(tl, GColorClear);
  text_layer_set_text_alignment(tl, alignment);
  text_layer_set_overflow_mode(tl, GTextOverflowModeTrailingEllipsis);

  if (parent) layer_add_child(parent, text_layer_get_layer(tl));
  return tl;
}

static GColor get_theme_color(void) {
#if !defined(PBL_COLOR)
  return is_dark_theme() ? GColorWhite : GColorBlack;
#else
  if (s_app.settings.theme_color_idx >= 4) {
    uint8_t color_val = (uint8_t)(s_app.settings.theme_color_idx - 4);
    return (GColor){ .argb = (uint8_t)(0b11000000 | color_val) };
  }
  if (s_app.settings.theme_color_idx == 1) return GColorCobaltBlue;
  if (s_app.settings.theme_color_idx == 2) return GColorRed;
  if (s_app.settings.theme_color_idx == 3) return GColorIslamicGreen;
  return GColorOrange;
#endif
}

static void play_vibe(int type) {
  if      (type == 1) vibes_short_pulse();
  else if (type == 2) vibes_long_pulse();
  else if (type == 3) vibes_double_pulse();
}

// ========================================================================= //
//                           6. STORAGE & DATA                               //
// ========================================================================= //
static void load_settings(void) {
  if (persist_exists(SETTINGS_KEY_BASE + SK_SET_REST))    s_app.settings.set_rest_sec     = persist_read_int(SETTINGS_KEY_BASE + SK_SET_REST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_EX_REST))     s_app.settings.ex_rest_sec      = persist_read_int(SETTINGS_KEY_BASE + SK_EX_REST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SET_VIBE))    s_app.settings.set_vibe         = persist_read_int(SETTINGS_KEY_BASE + SK_SET_VIBE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_EX_VIBE))     s_app.settings.ex_vibe          = persist_read_int(SETTINGS_KEY_BASE + SK_EX_VIBE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_REST_VIBE))   s_app.settings.rest_vibe        = persist_read_int(SETTINGS_KEY_BASE + SK_REST_VIBE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_THEME_COLOR)) s_app.settings.theme_color_idx  = persist_read_int(SETTINGS_KEY_BASE + SK_THEME_COLOR);
  if (persist_exists(SETTINGS_KEY_BASE + SK_WEIGHT_UNIT)) s_app.settings.weight_unit_idx  = persist_read_int(SETTINGS_KEY_BASE + SK_WEIGHT_UNIT);
  if (persist_exists(SETTINGS_KEY_BASE + SK_LONG_PRESS))  s_app.settings.long_press_ms    = persist_read_int(SETTINGS_KEY_BASE + SK_LONG_PRESS);
  if (persist_exists(SETTINGS_KEY_BASE + SK_DROP_PCT))    s_app.settings.drop_set_pct     = persist_read_int(SETTINGS_KEY_BASE + SK_DROP_PCT);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SUPER_REST))  s_app.settings.super_rest_sec   = persist_read_int(SETTINGS_KEY_BASE + SK_SUPER_REST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_PROG_MODE))   s_app.settings.progression_mode = persist_read_int(SETTINGS_KEY_BASE + SK_PROG_MODE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_WEIGHT_INC))  s_app.settings.weight_increment = persist_read_int(SETTINGS_KEY_BASE + SK_WEIGHT_INC);
  if (persist_exists(SETTINGS_KEY_BASE + SK_DROP_REST))   s_app.settings.drop_rest_sec    = persist_read_int(SETTINGS_KEY_BASE + SK_DROP_REST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_LAST_SLOT))   s_app.settings.last_routine_slot= persist_read_int(SETTINGS_KEY_BASE + SK_LAST_SLOT);
  if (persist_exists(SETTINGS_KEY_BASE + SK_DARK_MODE))   s_app.settings.dark_mode        = persist_read_int(SETTINGS_KEY_BASE + SK_DARK_MODE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SHORTCUT_UP)) s_app.settings.shortcut_up      = persist_read_int(SETTINGS_KEY_BASE + SK_SHORTCUT_UP);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SHORTCUT_DOWN))s_app.settings.shortcut_down   = persist_read_int(SETTINGS_KEY_BASE + SK_SHORTCUT_DOWN);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SHORTCUT_SEL))s_app.settings.shortcut_select  = persist_read_int(SETTINGS_KEY_BASE + SK_SHORTCUT_SEL);
  if (persist_exists(SETTINGS_KEY_BASE + SK_DYNAMIC_HR))  s_app.settings.dynamic_hr_target= persist_read_int(SETTINGS_KEY_BASE + SK_DYNAMIC_HR);
  if (persist_exists(SETTINGS_KEY_BASE + SK_ENABLE_GHOST))s_app.settings.enable_ghost     = persist_read_int(SETTINGS_KEY_BASE + SK_ENABLE_GHOST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_ENABLE_SENS)) s_app.settings.enable_sensation = persist_read_int(SETTINGS_KEY_BASE + SK_ENABLE_SENS);
  if (persist_exists(SETTINGS_KEY_BASE + SK_HR_RATE))     s_app.settings.hr_sample_rate   = persist_read_int(SETTINGS_KEY_BASE + SK_HR_RATE);
  if (persist_exists(SETTINGS_KEY_BASE + SK_SWAP_UI))     s_app.settings.swap_reps_weight = persist_read_int(SETTINGS_KEY_BASE + SK_SWAP_UI);
  if (persist_exists(SETTINGS_KEY_BASE + SK_NOTE_TOAST))  s_app.settings.note_toast_mode  = persist_read_int(SETTINGS_KEY_BASE + SK_NOTE_TOAST);
  if (persist_exists(SETTINGS_KEY_BASE + SK_PREFILL_MODE))  s_app.settings.prefill_mode   = persist_read_int(SETTINGS_KEY_BASE + SK_PREFILL_MODE);

  // v7.0.0 migration: "Add Ex. (Voice)" was removed from the shortcut action
  // list, so every action index from the old slot 7 onwards shifted down by one.
  // Old stored values >= 8 (Add Set / Jump) and 7 (the removed voice add) must
  // be remapped, otherwise a user's saved shortcut silently changes meaning.
  if (!persist_exists(V7_SHORTCUT_MIGRATION_KEY)) {
    s_app.settings.shortcut_up     = migrate_shortcut_index(s_app.settings.shortcut_up);
    s_app.settings.shortcut_down   = migrate_shortcut_index(s_app.settings.shortcut_down);
    s_app.settings.shortcut_select = migrate_shortcut_index(s_app.settings.shortcut_select);
    save_setting(SK_SHORTCUT_UP,   s_app.settings.shortcut_up);
    save_setting(SK_SHORTCUT_DOWN, s_app.settings.shortcut_down);
    save_setting(SK_SHORTCUT_SEL,  s_app.settings.shortcut_select);
    persist_write_bool(V7_SHORTCUT_MIGRATION_KEY, true);
  }

  // v7.1.4 migration: "Voice Note" was removed from the shortcut action list,
  // so every action after old slot 6 shifted down by one. A stored 6 (the
  // removed voice note) becomes Finish Set instead of a different action.
  if (!persist_exists(V714_SHORTCUT_MIGRATION_KEY)) {
    s_app.settings.shortcut_up     = migrate_shortcut_index_714(s_app.settings.shortcut_up);
    s_app.settings.shortcut_down   = migrate_shortcut_index_714(s_app.settings.shortcut_down);
    s_app.settings.shortcut_select = migrate_shortcut_index_714(s_app.settings.shortcut_select);
    save_setting(SK_SHORTCUT_UP,   s_app.settings.shortcut_up);
    save_setting(SK_SHORTCUT_DOWN, s_app.settings.shortcut_down);
    save_setting(SK_SHORTCUT_SEL,  s_app.settings.shortcut_select);
    persist_write_bool(V714_SHORTCUT_MIGRATION_KEY, true);
  }
}

static void save_setting(SettingsKey key, int value) {
  persist_write_int(SETTINGS_KEY_BASE + (int)key, value);
}

// ------------------------------------------------------------------------- //
// 7.0.3: hand-rolled decimal parser.                                         //
// ------------------------------------------------------------------------- //
// Do NOT use strtol()/strtoul() in this app: newlib's versions start with     //
// `ldr r0, [pc, #n]` -> `_impure_ptr` -> `ldr`, and `_impure_ptr` is a data   //
// word that only the libc startup code initialises. Pebble apps link newlib   //
// for a few functions but never run its init, so the word is 0 and the first  //
// instruction faults:                                                        //
//   App fault! PC: 0x8bb4  (strtol, first instr: ldr r0, [r2, #0])           //
// Any text message that reached the v8 protocol killed the app on launch,    //
// which is exactly what a routine library sync does right after install.     //
// atoi() is fine -- on this target it is a syscall into the firmware.        //
// ------------------------------------------------------------------------- //
// Parses [+-]<digits>. On success stores the value in *out, points *end at    //
// the first character that is not a digit and returns true. On failure *end   //
// is left untouched and false is returned.
static bool parse_dec(const char **p, long *out, char **end) {
  const char *s = *p;
  const char *start = s;
  bool neg = false;

  if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
  if (*s < '0' || *s > '9') return false;

  long value = 0;
  while (*s >= '0' && *s <= '9') {
    // Saturate instead of wrapping: every caller range-checks the result.
    if (value < 100000000L) value = value * 10 + (*s - '0');
    s++;
  }

  *out = neg ? -value : value;
  if (end) *end = (char *)s;
  *p = s;
  return s > start + (neg || *start == '+' ? 1 : 0);
}

static void parse_routine_string(const char *data) {
  s_app.state.total_exercises = 0;
  memset(&s_app.state.exercises, 0, sizeof(s_app.state.exercises));
  if (!data) return;

  int i = 0, token_count = 0, t_idx = 0;
  char temp[32];

  while (true) {
    if (data[i] == '|' || data[i] == '\0') {
      temp[t_idx] = '\0';
      if (token_count == 0) {
        snprintf(s_app.state.routine_name, sizeof(s_app.state.routine_name), "%s", temp);
      } else {
        int ex_idx = (token_count - 1) / 6;
        int field  = (token_count - 1) % 6;

        if (ex_idx < MAX_EXERCISES) {
          Exercise *ex = &s_app.state.exercises[ex_idx];
          // An empty field parses as 0. atoi() is not used directly because its
          // return value for "" is unspecified; routines may legitimately carry
          // a blank note (field 5), and a blank numeric field must not become
          // garbage.
          int num = (temp[0] == '\0') ? 0 : atoi(temp);
          if      (field == 0) snprintf(ex->name,    sizeof(ex->name),    "%s", temp);
          else if (field == 1) ex->target_sets   = num;
          else if (field == 2) ex->target_reps   = num;
          else if (field == 3) ex->target_weight = num;
          else if (field == 4) {
            ex->modifier = num;
            if (ex->modifier == 4) { ex->modifier = 0; ex->target_weight = 0; }
            // 6 = timed (count up), 8 = timed (count down, issue #61): both
            // time an unweighted hold, so weight is never part of the set.
            if (ex->modifier == 6 || ex->modifier == 8) { ex->target_weight = 0; }
            if (ex->modifier == 1) {
              ex->target_sets *= 2;
            }
            // actual_reps/actual_weight hold at most 10 sets — clamp every
            // modifier, not just drop sets, or set 11+ corrupts memory.
            if (ex->target_sets > 10) ex->target_sets = 10;
            if (ex->target_sets < 1)  ex->target_sets = 1;
            ex->current_set = 1;
          } else if (field == 5) {
            if (strcmp(temp, "-") == 0) {
              ex->comment[0] = '\0';
            } else {
              snprintf(ex->comment, sizeof(ex->comment), "%s", temp);
            }
            s_app.state.total_exercises = ex_idx + 1;
          }
        }
      }
      token_count++;
      t_idx = 0;
      if (data[i] == '\0') break;
    } else {
      if (t_idx < 31) temp[t_idx++] = data[i];
    }
    i++;
  }

  s_app.state.total_workout_sets = 0;
  for (int k = 0; k < s_app.state.total_exercises; k++)
    s_app.state.total_workout_sets += s_app.state.exercises[k].target_sets;
}

static void format_relative_time(char *buf, size_t size, int timestamp) {
  int diff = (int)time(NULL) - timestamp;
  if      (diff < 60)       snprintf(buf, size, "just now");
  else if (diff < 3600)     snprintf(buf, size, "%dm ago", diff / 60);
  else if (diff < 86400)    snprintf(buf, size, "%dh ago", diff / 3600);
  else if (diff < 604800)   snprintf(buf, size, "%dd ago", diff / 86400);
  else if (diff < 2592000)  snprintf(buf, size, "%dw ago", diff / 604800);
  else                      snprintf(buf, size, "%dmo ago", diff / 2592000);
}

// Move an optional per-slot persisted int (last-completed timestamp,
// ghost-pacer duration) from one slot to another, deleting the source.
static void move_slot_int(int key_base, int from_slot, int to_slot) {
  if (persist_exists(key_base + from_slot)) {
    persist_write_int(key_base + to_slot, persist_read_int(key_base + from_slot));
    persist_delete(key_base + from_slot);
  }
}

// Swap an optional per-slot persisted int between two slots. b_may_exist
// gates whether the target slot's value is treated as valid (false when the
// target slot holds no routine).
static void swap_slot_int(int key_base, int slot_a, int slot_b, bool b_may_exist) {
  if (slot_a == slot_b) return; // CRITICAL FIX: Prevent self-deletion
  
  bool has_a = persist_exists(key_base + slot_a);
  bool has_b = b_may_exist && persist_exists(key_base + slot_b);
  int  val_a = has_a ? persist_read_int(key_base + slot_a) : 0;
  int  val_b = has_b ? persist_read_int(key_base + slot_b) : 0;

  if (has_a) persist_write_int(key_base + slot_b, val_a);
  else       persist_delete(key_base + slot_b);

  if (has_b) persist_write_int(key_base + slot_a, val_b);
  else       persist_delete(key_base + slot_a);
}

static void refresh_directory(void) {
  s_app.storage.active_slots = 0;
  RoutineHeader header;

  for (int i = 0; i < MAX_SLOTS; i++) {
    if (persist_exists(STORAGE_KEY_BASE + i)) {
      persist_read_data(STORAGE_KEY_BASE + i, &header, sizeof(RoutineHeader));

      if (i != s_app.storage.active_slots) {
        persist_write_data(STORAGE_KEY_BASE + s_app.storage.active_slots, &header, sizeof(RoutineHeader));
        for (int j = 0; j < header.total_exercises; j++) {
          Exercise temp_ex;
          if (persist_read_data(ROUTINE_EX_BASE + (i * MAX_EXERCISES) + j, &temp_ex, sizeof(Exercise)) > 0)
            persist_write_data(ROUTINE_EX_BASE + (s_app.storage.active_slots * MAX_EXERCISES) + j, &temp_ex, sizeof(Exercise));
          persist_delete(ROUTINE_EX_BASE + (i * MAX_EXERCISES) + j);
        }
        persist_delete(STORAGE_KEY_BASE + i);
        move_slot_int(LAST_COMPLETED_KEY_BASE, i, s_app.storage.active_slots);
        move_slot_int(GHOST_KEY_BASE,          i, s_app.storage.active_slots);
        move_upsert_flag(i, s_app.storage.active_slots);
      }

      snprintf(s_app.storage.slot_names[s_app.storage.active_slots],
               sizeof(s_app.storage.slot_names[s_app.storage.active_slots]),
               "%s", header.name);
      s_app.storage.slot_counts[s_app.storage.active_slots] = header.total_exercises;
      s_app.storage.last_completed[s_app.storage.active_slots] =
        persist_exists(LAST_COMPLETED_KEY_BASE + s_app.storage.active_slots)
        ? persist_read_int(LAST_COMPLETED_KEY_BASE + s_app.storage.active_slots) : 0;
      s_app.storage.active_slots++;
    }
  }

  for (int i = s_app.storage.active_slots; i < MAX_SLOTS; i++) {
    snprintf(s_app.storage.slot_names[i], sizeof(s_app.storage.slot_names[i]), "Empty Slot");
    s_app.storage.slot_counts[i] = 0;
    s_app.storage.last_completed[i] = 0;
  }
}

static void save_routine_to_slot(int slot_idx) {
  RoutineHeader header;
  snprintf(header.name, sizeof(header.name), "%s", s_app.state.routine_name);
  header.total_exercises = s_app.state.total_exercises;
  persist_write_data(STORAGE_KEY_BASE + slot_idx, &header, sizeof(RoutineHeader));

  for (int j = 0; j < s_app.state.total_exercises; j++)
    persist_write_data(ROUTINE_EX_BASE + (slot_idx * MAX_EXERCISES) + j,
                       &s_app.state.exercises[j], sizeof(Exercise));
}

// ========================================================================= //
//                          7. WORKOUT ENGINE                                //
// ========================================================================= //
static int get_completed_sets(void) {
  int completed = 0;
  for (int i = 0; i < s_app.state.total_exercises; i++)
    completed += s_app.state.completed_sets[i];
  if (completed > s_app.state.total_workout_sets)
    completed = s_app.state.total_workout_sets;
  return completed;
}

// Returns the index of the first exercise that hasn't completed all of its
// target sets, or -1 if the whole routine is complete. Used to advance the
// cursor so forward jumps don't silently skip exercises: the earliest
// unfinished exercise is always picked up before the routine ends.
static int find_next_incomplete(void) {
  for (int i = 0; i < s_app.state.total_exercises; i++) {
    if (s_app.state.completed_sets[i] < s_app.state.exercises[i].target_sets)
      return i;
  }
  return -1;
}

// Like find_next_incomplete(), but skips one index. Used only for the "NEXT"
// preview, where the current exercise has not yet been marked complete.
static int find_next_incomplete_skip(int skip_idx) {
  for (int i = 0; i < s_app.state.total_exercises; i++) {
    if (i == skip_idx) continue;
    if (s_app.state.completed_sets[i] < s_app.state.exercises[i].target_sets)
      return i;
  }
  return -1;
}

static void init_temp_values(Exercise *ex) {
  s_app.state.is_timed_active = false;
  
  int base_reps = ex->target_reps;
  int base_weight = ex->target_weight;

  // Evaluate the user's Pre-fill Setting
  if (s_app.settings.prefill_mode == 2) {
    // Mode 2: Always start at Zero
    base_reps = 0;
    base_weight = 0;
  } else if (s_app.settings.prefill_mode == 1) {
    // Mode 1: start from what was actually logged last time ("History").
    //
    // The numbers live in the routine slot's persist record, which the summary
    // writes at the end of every workout. The exercise is matched by NAME (not
    // by position) so a routine edited since — or the live swap feature — cannot
    // pair an exercise with another one's history, and a set that was never
    // performed falls back to the target.
    RoutineHeader hdr;
    int n = 0;
    if (persist_read_data(STORAGE_KEY_BASE + s_app.state.current_slot, &hdr, sizeof(hdr)) > 0)
      n = hdr.total_exercises;

    int set_idx = ex->current_set - 1;
    Exercise hist_ex;
    for (int i = 0; i < n; i++) {
      if (persist_read_data(ROUTINE_EX_BASE + (s_app.state.current_slot * MAX_EXERCISES) + i,
                            &hist_ex, sizeof(Exercise)) <= 0) continue;
      if (strcmp(hist_ex.name, ex->name) != 0) continue;

      if (set_idx >= 0 && set_idx < 10) {
        if (hist_ex.actual_reps[set_idx]   > 0) base_reps   = hist_ex.actual_reps[set_idx];
        if (hist_ex.actual_weight[set_idx] > 0) base_weight = hist_ex.actual_weight[set_idx];
      }
      break; // match found, stop reading flash memory
    }
  }

  // Modifiers and Final Assignment
  if (ex->modifier == 6) {
    s_app.state.temp_reps = 0;
  } else if (ex->modifier == 8) {
    // Count down: temp_reps holds the REMAINING seconds, so a set starts at
    // the target and ticks towards zero (pre-fill does not apply to a timer).
    s_app.state.temp_reps = ex->target_reps;
  } else {
    s_app.state.temp_reps = base_reps;
    
    // Drop Set modifier overrides standard pre-fill
    if (ex->modifier == 1 && (ex->current_set % 2 == 0) && ex->target_weight == 0) {
      s_app.state.temp_reps = ex->actual_reps[ex->current_set - 2];
      s_app.state.temp_reps = (s_app.state.temp_reps * (100 - s_app.settings.drop_set_pct)) / 100;
    }
  }

  int active_weight = base_weight;
  
  // Drop Set modifier overrides standard pre-fill
  if (ex->modifier == 1 && (ex->current_set % 2 == 0) && ex->target_weight != 0) {
    active_weight = ex->actual_weight[ex->current_set - 2];
    active_weight = (active_weight * (100 - s_app.settings.drop_set_pct)) / 100;
  }
  
  s_app.state.temp_weight = active_weight;
}

static void skip_rest(void) {
  s_app.state.is_resting = false;
  set_rest_overlay_state(false, true);
  update_workout_ui(false);
}

static void swap_exercise(void) {
  if (s_app.state.is_resting) return;
  if (s_app.state.curr_ex_idx + 1 >= s_app.state.total_exercises) return;

  int curr_idx = s_app.state.curr_ex_idx;
  int next_idx = curr_idx + 1;

  // Check if the CURRENT exercise is ANY part of a linked set (Anchor, 2nd, or 3rd member)
  bool curr_is_linked = (
      s_app.state.exercises[curr_idx].modifier == 2 ||
      s_app.state.exercises[curr_idx].modifier == 7 ||
      (curr_idx > 0 && s_app.state.exercises[curr_idx - 1].modifier == 2) ||
      (curr_idx > 0 && s_app.state.exercises[curr_idx - 1].modifier == 7) ||
      (curr_idx > 1 && s_app.state.exercises[curr_idx - 2].modifier == 7)
  );

  // Check if the NEXT exercise is the start (anchor) of a linked set
  bool next_is_anchor = (
      s_app.state.exercises[next_idx].modifier == 2 ||
      s_app.state.exercises[next_idx].modifier == 7
  );

  // Disallow reordering if it breaks a Superset or Giant Set structure
  if (curr_is_linked || next_is_anchor) {
    vibes_double_pulse();
    return;
  }

  Exercise temp = s_app.state.exercises[curr_idx];
  s_app.state.exercises[curr_idx] = s_app.state.exercises[next_idx];
  s_app.state.exercises[next_idx] = temp;

  init_temp_values(&s_app.state.exercises[curr_idx]);
  update_workout_ui(true);
}

// Resolve a target exercise index to the anchor (first member) of any linked
// superset (modifier 2) or giant set (modifier 7). Jumping into the middle of
// a linked group would break the engine's is_first_half / is_second_half /
// giant_pos invariants, so we always land on the group's first exercise.
static int resolve_jump_anchor(int idx) {
  if (idx > 0 && s_app.state.exercises[idx - 1].modifier == 2) return idx - 1;
  if (idx > 0 && s_app.state.exercises[idx - 1].modifier == 7) return idx - 1;
  if (idx > 1 && s_app.state.exercises[idx - 2].modifier == 7) return idx - 2;
  return idx;
}

// Jump the workout cursor to any exercise (pure reposition). No exercise data
// is mutated: current_set is preserved so a half-done exercise resumes where it
// left off. Progress is driven by the per-exercise completed_sets[] tracker, so
// moving the cursor never distorts the progress bar.
static void jump_to_exercise(int target_idx) {
  if (s_app.state.is_resting) return;
  if (target_idx < 0 || target_idx >= s_app.state.total_exercises) return;

  target_idx = resolve_jump_anchor(target_idx);
  if (target_idx == s_app.state.curr_ex_idx) return;

  s_app.state.curr_ex_idx = target_idx;

  init_temp_values(&s_app.state.exercises[target_idx]);
  s_app.state.is_resting = false;
  layer_set_hidden(s_app.ui.rest_overlay_layer, true);
  s_app.state.edit_mode = (s_app.state.exercises[target_idx].target_weight == 0)
                            ? 0 : s_app.settings.swap_reps_weight;
  s_app.state.cached_completed_sets = get_completed_sets();
  if (s_app.ui.progress_layer) layer_mark_dirty(s_app.ui.progress_layer);
  update_workout_ui(true);
}

static void perform_true_skip(void) {
  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) return;

  Exercise *ex = &s_app.state.exercises[s_app.state.curr_ex_idx];
  bool is_first_half  = (ex->modifier == 2 && s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises);
  bool is_second_half = (s_app.state.curr_ex_idx > 0 &&
                         s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 2);

  // Detect giant-set membership. If the current exercise is part of a
  // giant-set trio, mark all 3 members as fully complete and skip past them.
  int giant_anchor = -1;
  if (ex->modifier == 7 && s_app.state.curr_ex_idx + 2 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx;
  } else if (s_app.state.curr_ex_idx > 0 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 7 &&
             s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx - 1;
  } else if (s_app.state.curr_ex_idx >= 2 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 2].modifier == 7) {
    giant_anchor = s_app.state.curr_ex_idx - 2;
  }

  if (giant_anchor >= 0) {
    for (int i = giant_anchor; i < giant_anchor + 3; i++) {
      Exercise *member = &s_app.state.exercises[i];
      for (int j = member->current_set - 1; j < member->target_sets; j++) {
        member->actual_reps[j] = 0; member->actual_weight[j] = 0;
        reset_set_hr(i, j);
      }
      member->current_set = member->target_sets;
      s_app.state.completed_sets[i] = member->target_sets;
    }
    int next = find_next_incomplete();
    if (next != -1) {
      s_app.state.curr_ex_idx = next;
      init_temp_values(&s_app.state.exercises[s_app.state.curr_ex_idx]);
      s_app.state.cached_completed_sets = get_completed_sets();
      s_app.state.is_resting = false;
      layer_set_hidden(s_app.ui.rest_overlay_layer, true);
      s_app.state.edit_mode = (s_app.state.exercises[s_app.state.curr_ex_idx].target_weight == 0) ? 0 : s_app.settings.swap_reps_weight;
      layer_mark_dirty(s_app.ui.progress_layer);
      update_workout_ui(true);
    } else {
      window_stack_remove(s_app.ui.workout_window, false);
      vibes_double_pulse();
      if (s_app.settings.enable_sensation) push_sensation_window();
      else push_summary_window();
    }
    return;
  }

  for (int i = ex->current_set - 1; i < ex->target_sets; i++) {
    ex->actual_reps[i] = 0; ex->actual_weight[i] = 0;
    reset_set_hr(s_app.state.curr_ex_idx, i);
  }
  ex->current_set = ex->target_sets;
  s_app.state.completed_sets[s_app.state.curr_ex_idx] = ex->target_sets;

  if (is_first_half) {
    Exercise *next_ex = &s_app.state.exercises[s_app.state.curr_ex_idx + 1];
    for (int i = next_ex->current_set - 1; i < next_ex->target_sets; i++) {
      next_ex->actual_reps[i] = 0; next_ex->actual_weight[i] = 0;
      reset_set_hr(s_app.state.curr_ex_idx + 1, i);
    }
    next_ex->current_set = next_ex->target_sets;
    s_app.state.completed_sets[s_app.state.curr_ex_idx + 1] = next_ex->target_sets;
    s_app.state.curr_ex_idx++;
  } else if (is_second_half) {
    Exercise *prev_ex = &s_app.state.exercises[s_app.state.curr_ex_idx - 1];
    for (int i = prev_ex->current_set - 1; i < prev_ex->target_sets; i++) {
      prev_ex->actual_reps[i] = 0; prev_ex->actual_weight[i] = 0;
      reset_set_hr(s_app.state.curr_ex_idx - 1, i);
    }
    prev_ex->current_set = prev_ex->target_sets;
    s_app.state.completed_sets[s_app.state.curr_ex_idx - 1] = prev_ex->target_sets;
  }

  int next = find_next_incomplete();
  if (next != -1) {
    s_app.state.curr_ex_idx = next;
    init_temp_values(&s_app.state.exercises[s_app.state.curr_ex_idx]);
    s_app.state.cached_completed_sets = get_completed_sets();
    s_app.state.is_resting = false;
    layer_set_hidden(s_app.ui.rest_overlay_layer, true);
    s_app.state.edit_mode = (s_app.state.exercises[s_app.state.curr_ex_idx].target_weight == 0) ? 0 : s_app.settings.swap_reps_weight;
    layer_mark_dirty(s_app.ui.progress_layer);
    update_workout_ui(true);
  } else {
    window_stack_remove(s_app.ui.workout_window, false);
    vibes_double_pulse();
    if (s_app.settings.enable_sensation) push_sensation_window();
    else push_summary_window();
  }
}

static void perform_finish_set(void) {
  if (s_app.state.is_resting) { skip_rest(); return; }

  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) return;

  Exercise *ex = &s_app.state.exercises[s_app.state.curr_ex_idx];
  ex->actual_reps[ex->current_set - 1]   = s_app.state.temp_reps;
  ex->actual_weight[ex->current_set - 1] = s_app.state.temp_weight;

  // Jump-safe progress: this set is now recorded for the current exercise.
  if (s_app.state.completed_sets[s_app.state.curr_ex_idx] < ex->target_sets)
    s_app.state.completed_sets[s_app.state.curr_ex_idx]++;

  bool is_first_half  = (ex->modifier == 2 && s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises);
  bool is_second_half = (s_app.state.curr_ex_idx > 0 &&
                         s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 2);

  // Giant-set detection: the current exercise is one of 3 linked exercises
  // (modifier 7 on the anchor). Determine the anchor and the position-in-trio.
  int giant_anchor = -1;
  int giant_pos    = 0;
  if (ex->modifier == 7 && s_app.state.curr_ex_idx + 2 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx;
    giant_pos    = 0;
  } else if (s_app.state.curr_ex_idx > 0 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 7 &&
             s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx - 1;
    giant_pos    = 1;
  } else if (s_app.state.curr_ex_idx >= 2 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 2].modifier == 7) {
    giant_anchor = s_app.state.curr_ex_idx - 2;
    giant_pos    = 2;
  }

  if (giant_anchor >= 0) {
    bool is_lap_end = (giant_pos == 2);

    if (is_lap_end) {
      // We just finished the 3rd member of a lap. Decide whether the lap
      // was the final one (anchor's current_set has already reached target)
      // or whether we should advance to the next lap.
      int anchor_current = s_app.state.exercises[giant_anchor].current_set;
      int anchor_target  = s_app.state.exercises[giant_anchor].target_sets;
      if (anchor_current >= anchor_target) {
        // Final lap complete: advance past the trio and use the inter-exercise rest vibe.
        int next = find_next_incomplete();
        if (next != -1) {
          s_app.state.curr_ex_idx = next;
          s_app.state.exercises[s_app.state.curr_ex_idx].current_set = 1;
          s_app.state.rest_seconds_remaining = s_app.settings.ex_rest_sec;
          play_vibe(s_app.settings.ex_vibe);
        } else {
          window_stack_remove(s_app.ui.workout_window, false);
          vibes_double_pulse();
          if (s_app.settings.enable_sensation) push_sensation_window();
          else push_summary_window();
          return;
        }
      } else {
        // More laps to go: bump current_set on every member and return to the anchor.
        for (int i = giant_anchor; i < giant_anchor + 3; i++) {
          s_app.state.exercises[i].current_set++;
        }
        s_app.state.curr_ex_idx = giant_anchor;
        s_app.state.rest_seconds_remaining = s_app.settings.super_rest_sec;
        play_vibe(s_app.settings.set_vibe);
      }
    } else {
      // Middle of a lap: cycle to the next member of the trio.
      int next_pos = (giant_pos + 1) % 3;
      s_app.state.curr_ex_idx = giant_anchor + next_pos;
      s_app.state.rest_seconds_remaining = s_app.settings.super_rest_sec;
      play_vibe(s_app.settings.set_vibe);
    }
  } else if (is_first_half) {
    s_app.state.curr_ex_idx++;
    s_app.state.exercises[s_app.state.curr_ex_idx].current_set = ex->current_set;
    s_app.state.rest_seconds_remaining = s_app.settings.super_rest_sec;
    play_vibe(s_app.settings.set_vibe);

  } else if (is_second_half) {
    if (ex->current_set < ex->target_sets) {
      ex->current_set++;
      s_app.state.exercises[s_app.state.curr_ex_idx - 1].current_set++;
      s_app.state.curr_ex_idx--;
      s_app.state.rest_seconds_remaining = s_app.settings.set_rest_sec;
      play_vibe(s_app.settings.set_vibe);
    } else {
      int next = find_next_incomplete();
      if (next != -1) {
        s_app.state.curr_ex_idx = next;
        s_app.state.exercises[s_app.state.curr_ex_idx].current_set = 1;
        s_app.state.rest_seconds_remaining = s_app.settings.ex_rest_sec;
        play_vibe(s_app.settings.ex_vibe);
      } else {
        window_stack_remove(s_app.ui.workout_window, false);
        vibes_double_pulse();
        if (s_app.settings.enable_sensation) push_sensation_window();
        else push_summary_window();
        return;
      }
    }
  } else {
    if (ex->current_set < ex->target_sets) {
      ex->current_set++;
      if      (ex->modifier == 1 && (ex->current_set % 2 == 0)) s_app.state.rest_seconds_remaining = s_app.settings.drop_rest_sec;
      else if (ex->modifier == 3)                                 s_app.state.rest_seconds_remaining = s_app.settings.set_rest_sec / 2;
      else                                                        s_app.state.rest_seconds_remaining = s_app.settings.set_rest_sec;
      play_vibe(s_app.settings.set_vibe);
    } else {
      int next = find_next_incomplete();
      if (next != -1) {
        s_app.state.curr_ex_idx = next;
        s_app.state.exercises[s_app.state.curr_ex_idx].current_set = 1;
        s_app.state.rest_seconds_remaining = s_app.settings.ex_rest_sec;
        play_vibe(s_app.settings.ex_vibe);
      } else {
        window_stack_remove(s_app.ui.workout_window, false);
        vibes_double_pulse();
        if (s_app.settings.enable_sensation) push_sensation_window();
        else push_summary_window();
        return;
      }
    }
  }

  init_temp_values(&s_app.state.exercises[s_app.state.curr_ex_idx]);
  s_app.state.edit_mode = (s_app.state.exercises[s_app.state.curr_ex_idx].target_weight == 0) ? 0 : s_app.settings.swap_reps_weight;
  s_app.state.cached_completed_sets = get_completed_sets();

  if (s_app.state.rest_seconds_remaining > 0) {
    s_app.state.is_resting = true;
    set_rest_overlay_state(true, true);
  }
  layer_mark_dirty(s_app.ui.progress_layer);
  update_workout_ui(false);
}

static void perform_skip_set(void) {
  if (s_app.state.is_resting) { skip_rest(); return; }
  s_app.state.temp_reps   = 0;
  s_app.state.temp_weight = 0;
  perform_finish_set();
  if (s_app.state.is_resting) skip_rest();
}

// "Add Set" (double-click action sheet): append one more set to the current
// exercise mid-workout. Linked exercises must keep matching target_sets, so a superset
// grows as a pair and a giant set as a trio. Drop sets alternate normal/drop
// sets, so they grow by a pair to keep the parity intact.
//
// v7.1.4: the added sets are SESSION ONLY. `target_sets` is raised for the rest
// of the workout (progress bar, set counter, report), and the same amount is
// recorded in `session_extra_sets` so the routine write-back at the end of the
// workout can subtract it again. The stored routine -- and therefore the next
// session's set count and the phone -- never sees the extra sets, while the
// reps/weights actually performed (and any auto-progression) still persist.
static void add_extra_set(void) {
  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) return;
  
  int curr = s_app.state.curr_ex_idx;
  int first = curr;
  int last = curr;
  Exercise *ex = &s_app.state.exercises[curr];

  // Safely map Supersets and Giant Sets by finding the true Anchor
  if (ex->modifier == 2 || ex->modifier == 7) {
    // Scan backwards to find the first exercise in the linked group
    while (first > 0 && (s_app.state.exercises[first - 1].modifier == 2 || s_app.state.exercises[first - 1].modifier == 7)) {
      first--;
    }
    // Scan forwards to find the last exercise in the linked group
    while (last < s_app.state.total_exercises - 1 && (s_app.state.exercises[last].modifier == 2 || s_app.state.exercises[last].modifier == 7)) {
      last++;
    }
  }

  int inc = (ex->modifier == 1) ? 2 : 1;
  
  // CRITICAL FIX: Use <= last to ensure EVERY exercise is bounds-checked!
  for (int i = first; i <= last; i++) {
    if (s_app.state.exercises[i].target_sets + inc > 10) {
      vibes_double_pulse(); // Reject if any linked exercise would exceed 10 sets
      return; 
    }
  }

  // Safely apply the sets
  for (int i = first; i <= last; i++) {
    s_app.state.exercises[i].target_sets += inc;
    s_app.state.exercises[i].session_extra_sets += inc;   // undone at save time
    s_app.state.total_workout_sets += inc;
  }

  s_app.state.cached_completed_sets = get_completed_sets();
  if (s_app.ui.progress_layer) layer_mark_dirty(s_app.ui.progress_layer);
  update_workout_ui(false);
  vibes_short_pulse();
}

static void execute_shortcut(int action_idx) {
  if (s_app.state.is_resting && action_idx != 4 && action_idx != 5) return;
  switch (action_idx) {
    case 0: push_variation_window(); break;
    case 1:
      if (s_app.state.curr_ex_idx < s_app.state.total_exercises &&
          s_app.state.exercises[s_app.state.curr_ex_idx].comment[0] != '\0')
        trigger_manual_note_toast();
      else
        vibes_short_pulse();
      break;
    case 2: swap_exercise();      break;
    case 3: perform_true_skip();  break;
    case 4: perform_finish_set(); break;
    case 5: perform_skip_set();   break;
    case 6: add_extra_set();      break;
    case 7:
      push_jump_window();
      break;
  }
}

// ========================================================================= //
//                           8. TICK HANDLER                                 //
// ========================================================================= //

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  if (!s_app.state.is_paused) {
    s_app.state.workout_sec++;

    if (s_app.state.is_timed_active) {
      if (s_app.state.curr_ex_idx < s_app.state.total_exercises) {
        Exercise *tex = &s_app.state.exercises[s_app.state.curr_ex_idx];
        if (tex->modifier == 8) {
          // Count down: temp_reps is the REMAINING time. Below zero it keeps
          // its sign and its magnitude is the overtime performed so far.
          s_app.state.temp_reps--;
          if (s_app.state.temp_reps == 0)
            vibes_double_pulse();   // target reached: louder/longer than count up
        } else {
          s_app.state.temp_reps++;
          if (s_app.state.temp_reps == tex->target_reps)
            vibes_long_pulse();
        }
        update_workout_ui(false);
      }
    }

    int m = s_app.state.workout_sec / 60;
    int s = s_app.state.workout_sec % 60;
    static char time_buf[16];
    snprintf(time_buf, sizeof(time_buf), "%02d:%02d", m, s);
    text_layer_set_text(s_app.ui.timer_layer, time_buf);
  }

  HealthValue current_hr = 0;
#if defined(PBL_HEALTH)
  if (s_app.state.hr_supported)
    current_hr = health_service_peek_current_value(HealthMetricHeartRateBPM);
#endif

  // Per-set HR: accumulate peak/avg only while actively performing a set
  // (not paused, not resting). current_set points at the set in progress.
  if (!s_app.state.is_paused && !s_app.state.is_resting && current_hr > 0 &&
      s_app.state.curr_ex_idx < s_app.state.total_exercises) {
    Exercise *ex = &s_app.state.exercises[s_app.state.curr_ex_idx];
    int set_idx = ex->current_set - 1;
    if (set_idx >= 0 && set_idx < 10) {
      uint16_t bpm = (uint16_t)current_hr;
      if (bpm > s_set_peak_hr[s_app.state.curr_ex_idx][set_idx])
        s_set_peak_hr[s_app.state.curr_ex_idx][set_idx] = bpm;
      s_set_hr_sum[s_app.state.curr_ex_idx][set_idx]   += (uint32_t)current_hr;
      s_set_hr_count[s_app.state.curr_ex_idx][set_idx]++;
    }
  }

  // user-configured interval (hr_sample_rate minutes).
  static int s_last_minute = -1;
  if (tick_time->tm_min != s_last_minute) {
    update_dark_theme_cache(tick_time);
    s_last_minute = tick_time->tm_min;

    static char clock_buf[16];
    if (s_app.state.is_24h) strftime(clock_buf, sizeof(clock_buf), "%H:%M", tick_time);
    else                     strftime(clock_buf, sizeof(clock_buf), "%I:%M", tick_time);
    text_layer_set_text(s_app.ui.clock_layer, clock_buf);

    bool hr_sample_tick = (tick_time->tm_min % s_app.settings.hr_sample_rate == 0);
    if (hr_sample_tick && current_hr > 0) {
      if (current_hr > (HealthValue)s_app.state.peak_hr) s_app.state.peak_hr = (int)current_hr;
      s_app.state.total_hr += (int)current_hr;
      s_app.state.hr_samples++;

      // Session time-series sample (dedupe by elapsed second so paused
      // minutes with a frozen workout clock don't create duplicate stamps).
      if (s_hr_series_count < MAX_HR_SERIES &&
          (s_hr_series_count == 0 ||
           s_hr_series[s_hr_series_count - 1].elapsed_sec != (uint16_t)s_app.state.workout_sec)) {
        s_hr_series[s_hr_series_count].elapsed_sec = (uint16_t)s_app.state.workout_sec;
        s_hr_series[s_hr_series_count].bpm = (uint8_t)current_hr;
        s_hr_series_count++;
      }
    }
  }

#if !defined(PBL_ROUND)
#if defined(PBL_HEALTH)
  // Live HR display updates every second when available (unchanged behaviour)
  if (s_app.state.hr_supported) {
    static char hr_buf[16];
    if (current_hr > 0) snprintf(hr_buf, sizeof(hr_buf), "%lu BPM", (uint32_t)current_hr);
    else                 snprintf(hr_buf, sizeof(hr_buf), "-- BPM");
    text_layer_set_text(s_app.ui.hr_layer, hr_buf);
  }
#endif
#endif

  if (s_app.state.is_resting) {
    if (s_app.settings.enable_ghost && s_app.state.last_workout_sec > 0 &&
        s_app.state.total_workout_sets > 0) {
      int expected_sec = (s_app.state.last_workout_sec * s_app.state.cached_completed_sets) /
                          s_app.state.total_workout_sets;
      int diff     = s_app.state.workout_sec - expected_sec;
      int abs_diff = diff < 0 ? -diff : diff;
      int dm = abs_diff / 60, ds = abs_diff % 60;

      static char ghost_buf[32];
      if (diff <= 0) {
        snprintf(ghost_buf, sizeof(ghost_buf), "Ahead -%02d:%02d", dm, ds);
        text_layer_set_text_color(s_app.ui.rest_title_layer, PBL_IF_COLOR_ELSE(GColorIslamicGreen, GColorBlack));
      } else {
        snprintf(ghost_buf, sizeof(ghost_buf), "Behind +%02d:%02d", dm, ds);
        text_layer_set_text_color(s_app.ui.rest_title_layer, PBL_IF_COLOR_ELSE(GColorRed, GColorBlack));
      }
      text_layer_set_text(s_app.ui.rest_title_layer, ghost_buf);
    } else {
      text_layer_set_text_color(s_app.ui.rest_title_layer, GColorBlack);
      text_layer_set_text(s_app.ui.rest_title_layer, "REST");
    }

    if (!s_app.state.is_paused) s_app.state.rest_seconds_remaining--;

    bool rest_finished = (s_app.state.rest_seconds_remaining <= 0);
#if defined(PBL_HEALTH)
    if (!rest_finished && s_app.settings.dynamic_hr_target > 0 &&
        current_hr > 0 && current_hr <= (HealthValue)s_app.settings.dynamic_hr_target)
      rest_finished = true;
#endif

    if (rest_finished) {
      skip_rest();
      play_vibe(s_app.settings.rest_vibe);
    } else {
      static char rest_buf[16], skip_buf[32];
      if (s_app.settings.dynamic_hr_target > 0) {
        if (current_hr > 0) snprintf(rest_buf, sizeof(rest_buf), "%lu", (uint32_t)current_hr);
        else                 snprintf(rest_buf, sizeof(rest_buf), "--");
        snprintf(skip_buf, sizeof(skip_buf), "Target: %d | Max: %ds",
                 s_app.settings.dynamic_hr_target, s_app.state.rest_seconds_remaining);
      } else {
        snprintf(rest_buf, sizeof(rest_buf), "%d", s_app.state.rest_seconds_remaining);
        snprintf(skip_buf, sizeof(skip_buf), "[Select] to Skip");
      }
      text_layer_set_text(s_app.ui.rest_time_layer, rest_buf);
      text_layer_set_text(s_app.ui.rest_skip_layer,  skip_buf);
    }
  }
}

// ========================================================================= //
//                            9. UI WINDOWS                                  //
// ========================================================================= //

// ----------- Settings Window -----------
static uint16_t settings_get_num_sections_callback(MenuLayer *ml, void *data) { return 6; }
static uint16_t settings_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) {
  if (section == 0) return 5;
  if (section == 1) return 3;
  if (section == 2) return 1;
  if (section == 3) return 10;
  if (section == 4) return 3;
  if (section == 5) return 1;   // v7.0.0: Phone Sync
  return 0;
}
static int16_t settings_get_header_height_callback(MenuLayer *ml, uint16_t section, void *data) {
  return MENU_CELL_BASIC_HEADER_HEIGHT;
}
static void settings_draw_header_callback(GContext *ctx, const Layer *cell_layer, uint16_t section, void *data) {
  switch (section) {
    case 0: menu_cell_basic_header_draw(ctx, cell_layer, "Timers");    break;
    case 1: menu_cell_basic_header_draw(ctx, cell_layer, "Haptics");   break;
    case 2: menu_cell_basic_header_draw(ctx, cell_layer, "Modifiers"); break;
    case 3: menu_cell_basic_header_draw(ctx, cell_layer, "System");    break;
    case 4: menu_cell_basic_header_draw(ctx, cell_layer, "Shortcuts"); break;
    case 5: menu_cell_basic_header_draw(ctx, cell_layer, "Phone Sync"); break;
  }
}

static void settings_draw_row_callback(GContext *ctx, const Layer *cell_layer,
                                        MenuIndex *cell_index, void *data) {
  char title[32], subtitle[32];
  static const char *vibes[]  = {"Off", "Short", "Long", "Double"};
  static const char *themes[] = {"Orange", "Blue", "Red", "Green"};
  static const char *units[]  = {"kg", "lbs"};

  if (cell_index->section == 0) {
    switch (cell_index->row) {
      case 0: snprintf(title, sizeof(title), "Set Rest");   snprintf(subtitle, sizeof(subtitle), "%ds", s_app.settings.set_rest_sec);   break;
      case 1: snprintf(title, sizeof(title), "Ex. Rest");   snprintf(subtitle, sizeof(subtitle), "%ds", s_app.settings.ex_rest_sec);    break;
      case 2: snprintf(title, sizeof(title), "Super Rest"); snprintf(subtitle, sizeof(subtitle), "%ds", s_app.settings.super_rest_sec); break;
      case 3: snprintf(title, sizeof(title), "Drop Rest");  snprintf(subtitle, sizeof(subtitle), "%ds", s_app.settings.drop_rest_sec);  break;
      case 4:
        snprintf(title, sizeof(title), "Dynamic Rest");
        if (s_app.settings.dynamic_hr_target == 0) snprintf(subtitle, sizeof(subtitle), "Off (Timer Only)");
        else                                         snprintf(subtitle, sizeof(subtitle), "Resume @ %d BPM", s_app.settings.dynamic_hr_target);
        break;
    }
  } else if (cell_index->section == 1) {
    switch (cell_index->row) {
      case 0: snprintf(title, sizeof(title), "Set Vibe");  snprintf(subtitle, sizeof(subtitle), "%s", vibes[s_app.settings.set_vibe]);  break;
      case 1: snprintf(title, sizeof(title), "Ex. Vibe");  snprintf(subtitle, sizeof(subtitle), "%s", vibes[s_app.settings.ex_vibe]);   break;
      case 2: snprintf(title, sizeof(title), "Rest Vibe"); snprintf(subtitle, sizeof(subtitle), "%s", vibes[s_app.settings.rest_vibe]); break;
    }
  } else if (cell_index->section == 2) {
    snprintf(title, sizeof(title), "Drop Set %%"); snprintf(subtitle, sizeof(subtitle), "-%d%%", s_app.settings.drop_set_pct);
  } else if (cell_index->section == 3) {
    switch (cell_index->row) {
      case 0:
        snprintf(title, sizeof(title), "Theme Color");
        if (s_app.settings.theme_color_idx >= 4) snprintf(subtitle, sizeof(subtitle), "Secret Mode: %d", s_app.settings.theme_color_idx - 4);
        else                                       snprintf(subtitle, sizeof(subtitle), "%s", themes[s_app.settings.theme_color_idx]);
        break;
      case 1: snprintf(title, sizeof(title), "Weight Unit"); snprintf(subtitle, sizeof(subtitle), "%s", units[s_app.settings.weight_unit_idx]); break;
      case 2: snprintf(title, sizeof(title), "Long Press");  snprintf(subtitle, sizeof(subtitle), "%d ms", s_app.settings.long_press_ms);        break;
      case 3:
        snprintf(title, sizeof(title), "Dark Mode");
        if      (s_app.settings.dark_mode == 0) snprintf(subtitle, sizeof(subtitle), "Off");
        else if (s_app.settings.dark_mode == 1) snprintf(subtitle, sizeof(subtitle), "On");
        else                                     snprintf(subtitle, sizeof(subtitle), "Auto (8PM-7AM)");
        break;
      case 4: snprintf(title, sizeof(title), "Ghost Pacer"); snprintf(subtitle, sizeof(subtitle), s_app.settings.enable_ghost     ? "On" : "Off"); break;
      case 5: snprintf(title, sizeof(title), "Sensation Q."); snprintf(subtitle, sizeof(subtitle), s_app.settings.enable_sensation ? "On" : "Off"); break;
      case 6: {
        static const char *hr_rates[] = {"Every min", "Every 2 min", "Every 5 min", "Every 10 min"};
        int rate_idx = 0;
        if      (s_app.settings.hr_sample_rate >= 10) rate_idx = 3;
        else if (s_app.settings.hr_sample_rate >=  5) rate_idx = 2;
        else if (s_app.settings.hr_sample_rate >=  2) rate_idx = 1;
        snprintf(title, sizeof(title), "HR Sampling");
        snprintf(subtitle, sizeof(subtitle), "%s", hr_rates[rate_idx]);
        break;
      }
      case 7:
        snprintf(title, sizeof(title), "UI Layout");
        snprintf(subtitle, sizeof(subtitle), s_app.settings.swap_reps_weight ? "Weight | Reps" : "Reps | Weight");
        break;
      case 8: {
        static const char *toast_modes[] = {
          "Auto 8s", "Auto 15s", "Auto 20s",
          "Perm. Workout", "Perm. Rest", "Perm. Both", "Manual"
        };
        int mode = s_app.settings.note_toast_mode;
        if (mode < 0 || mode > 6) mode = 0;
        snprintf(title, sizeof(title), "Note Toast");
        snprintf(subtitle, sizeof(subtitle), "%s", toast_modes[mode]);
        break;
      }
      case 9: {
        static const char *prefill_modes[] = {"Target", "History", "Zero"};
        int mode = s_app.settings.prefill_mode;
        if (mode < 0 || mode > 2) mode = 0;
        snprintf(title, sizeof(title), "Pre-fill Sets");
        snprintf(subtitle, sizeof(subtitle), "%s", prefill_modes[mode]);
        break;
      }
    }
  } else if (cell_index->section == 4) {
    // v7.1.4: "Voice Note" was removed, so the action list is one shorter.
    // Indices 0-5 are unchanged; old 7 (Add Set) -> 6 and old 8 (Jump) -> 7.
    static const char *actions[] = {"Variations","View Note","Swap (Later)","Skip Entirely","Finish Set","Skip Set","Add Set","Jump (Go To)"};
    switch (cell_index->row) {
      case 0: snprintf(title, sizeof(title), "Up Long Press");     snprintf(subtitle, sizeof(subtitle), "%s", actions[s_app.settings.shortcut_up]);     break;
      case 1: snprintf(title, sizeof(title), "Down Long Press");   snprintf(subtitle, sizeof(subtitle), "%s", actions[s_app.settings.shortcut_down]);   break;
      case 2: snprintf(title, sizeof(title), "Select Long Press"); snprintf(subtitle, sizeof(subtitle), "%s", actions[s_app.settings.shortcut_select]); break;
    }
  } else if (cell_index->section == 5) {
    // v8: routines are re-synced automatically whenever the phone notices this
    // watch is behind; this row is only for a workout report that could not
    // reach the phone yet.
    snprintf(title, sizeof(title), "Resend Last Workout");
    snprintf(subtitle, sizeof(subtitle), "%s",
             persist_exists(REPORT_STAGED_LEN_KEY) ? "Pending sync" : "Nothing pending");
  }
  menu_cell_basic_draw(ctx, cell_layer, title, subtitle, NULL);
}

static void settings_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  if (cell_index->section == 0) {
    switch (cell_index->row) {
      case 0: s_app.settings.set_rest_sec   += 15; if (s_app.settings.set_rest_sec   > 180) s_app.settings.set_rest_sec   = 0;  save_setting(SK_SET_REST,   s_app.settings.set_rest_sec);   break;
      case 1: s_app.settings.ex_rest_sec    += 30; if (s_app.settings.ex_rest_sec    > 240) s_app.settings.ex_rest_sec    = 0;  save_setting(SK_EX_REST,    s_app.settings.ex_rest_sec);    break;
      case 2: s_app.settings.super_rest_sec +=  5; if (s_app.settings.super_rest_sec >  30) s_app.settings.super_rest_sec = 0;  save_setting(SK_SUPER_REST, s_app.settings.super_rest_sec); break;
      case 3: s_app.settings.drop_rest_sec  +=  5; if (s_app.settings.drop_rest_sec  >  30) s_app.settings.drop_rest_sec  = 5;  save_setting(SK_DROP_REST,  s_app.settings.drop_rest_sec);  break;
      case 4:
        s_app.settings.dynamic_hr_target += 5;
        if (s_app.settings.dynamic_hr_target > 160)  s_app.settings.dynamic_hr_target = 0;
        if (s_app.settings.dynamic_hr_target > 0 && s_app.settings.dynamic_hr_target < 90) s_app.settings.dynamic_hr_target = 90;
        save_setting(SK_DYNAMIC_HR, s_app.settings.dynamic_hr_target);
        break;
    }
  } else if (cell_index->section == 1) {
    switch (cell_index->row) {
      case 0: s_app.settings.set_vibe++;  if (s_app.settings.set_vibe  > 3) s_app.settings.set_vibe  = 0; save_setting(SK_SET_VIBE,  s_app.settings.set_vibe);  play_vibe(s_app.settings.set_vibe);  break;
      case 1: s_app.settings.ex_vibe++;   if (s_app.settings.ex_vibe   > 3) s_app.settings.ex_vibe   = 0; save_setting(SK_EX_VIBE,   s_app.settings.ex_vibe);   play_vibe(s_app.settings.ex_vibe);   break;
      case 2: s_app.settings.rest_vibe++; if (s_app.settings.rest_vibe > 3) s_app.settings.rest_vibe = 0; save_setting(SK_REST_VIBE, s_app.settings.rest_vibe); play_vibe(s_app.settings.rest_vibe); break;
    }
  } else if (cell_index->section == 2) {
    s_app.settings.drop_set_pct += 5;
    if (s_app.settings.drop_set_pct > 50) s_app.settings.drop_set_pct = 10;
    save_setting(SK_DROP_PCT, s_app.settings.drop_set_pct);
  } else if (cell_index->section == 3) {
    switch (cell_index->row) {
      case 0:
        s_app.settings.theme_color_idx++;
        if (s_app.settings.theme_color_idx == 4) s_app.settings.theme_color_idx = 0;
        else if (s_app.settings.theme_color_idx > 67) s_app.settings.theme_color_idx = 4;
        save_setting(SK_THEME_COLOR, s_app.settings.theme_color_idx);
        menu_layer_set_highlight_colors(s_app.ui.settings_menu_layer, get_theme_color(), get_bg_color());
        break;
      case 1: s_app.settings.weight_unit_idx++; if (s_app.settings.weight_unit_idx > 1) s_app.settings.weight_unit_idx = 0; save_setting(SK_WEIGHT_UNIT, s_app.settings.weight_unit_idx); break;
      case 2: s_app.settings.long_press_ms += 250; if (s_app.settings.long_press_ms > 1500) s_app.settings.long_press_ms = 250; save_setting(SK_LONG_PRESS, s_app.settings.long_press_ms); break;
      case 3:
        s_app.settings.dark_mode++;
        if (s_app.settings.dark_mode > 2) s_app.settings.dark_mode = 0;
        save_setting(SK_DARK_MODE, s_app.settings.dark_mode);
        { time_t now = time(NULL); struct tm *t = localtime(&now); update_dark_theme_cache(t); }
        window_set_background_color(s_app.ui.settings_window, get_bg_color());
        menu_layer_set_normal_colors(s_app.ui.settings_menu_layer,    get_bg_color(), get_text_color());
        menu_layer_set_highlight_colors(s_app.ui.settings_menu_layer, get_theme_color(), get_bg_color());
        break;
      case 4: s_app.settings.enable_ghost     = !s_app.settings.enable_ghost;     save_setting(SK_ENABLE_GHOST, s_app.settings.enable_ghost);     break;
      case 5: s_app.settings.enable_sensation = !s_app.settings.enable_sensation; save_setting(SK_ENABLE_SENS,  s_app.settings.enable_sensation);  break;
      case 6: {
        // Cycle through 1 → 2 → 5 → 10 → 1
        static const int hr_steps[] = {1, 2, 5, 10};
        int cur = s_app.settings.hr_sample_rate;
        int next = 1;
        for (int k = 0; k < 3; k++) {
          if (cur == hr_steps[k]) { next = hr_steps[k + 1]; break; }
        }
        s_app.settings.hr_sample_rate = next;
        save_setting(SK_HR_RATE, s_app.settings.hr_sample_rate);
        break;
      }
      case 7:
        s_app.settings.swap_reps_weight = !s_app.settings.swap_reps_weight;
        save_setting(SK_SWAP_UI, s_app.settings.swap_reps_weight);
        break;
      case 8:
        s_app.settings.note_toast_mode++;
        if (s_app.settings.note_toast_mode > 6) s_app.settings.note_toast_mode = 0;
        save_setting(SK_NOTE_TOAST, s_app.settings.note_toast_mode);
        update_note_toast_visibility();
        break;
      case 9:
        s_app.settings.prefill_mode++;
        if (s_app.settings.prefill_mode > 2) s_app.settings.prefill_mode = 0;
        save_setting(SK_PREFILL_MODE, s_app.settings.prefill_mode);
        break;
    }
  } else if (cell_index->section == 4) {
    switch (cell_index->row) {
      case 0: s_app.settings.shortcut_up++;     if (s_app.settings.shortcut_up     > 7) s_app.settings.shortcut_up     = 0; save_setting(SK_SHORTCUT_UP,   s_app.settings.shortcut_up);     break;
      case 1: s_app.settings.shortcut_down++;   if (s_app.settings.shortcut_down   > 7) s_app.settings.shortcut_down   = 0; save_setting(SK_SHORTCUT_DOWN, s_app.settings.shortcut_down);   break;
      case 2: s_app.settings.shortcut_select++; if (s_app.settings.shortcut_select > 7) s_app.settings.shortcut_select = 0; save_setting(SK_SHORTCUT_SEL,  s_app.settings.shortcut_select); break;
    }
  } else if (cell_index->section == 5) {
    // v7.0.0: manual resend of a staged (never acknowledged) workout report.
    if (persist_exists(REPORT_STAGED_LEN_KEY)) {
      report_retry_staged();
      vibes_short_pulse();
    } else {
      vibes_double_pulse();
    }
  }
  menu_layer_reload_data(s_app.ui.settings_menu_layer);
}

static void header_bg_update_proc(Layer *layer, GContext *ctx) {
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack));
  graphics_fill_rect(ctx, layer_get_bounds(layer), 0, GCornerNone);
}

static void settings_select_long_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  // Keep the secret theme color easter egg!
  if (cell_index->section == 3 && cell_index->row == 0) {
    s_app.settings.theme_color_idx = (s_app.settings.theme_color_idx < 4) ? 4 : 0;
    save_setting(SK_THEME_COLOR, s_app.settings.theme_color_idx);
    vibes_double_pulse();
    menu_layer_reload_data(s_app.ui.settings_menu_layer);
    menu_layer_set_highlight_colors(s_app.ui.settings_menu_layer, get_theme_color(), get_bg_color());
    return;
  }
  
  if (cell_index->section == 0 && cell_index->row < 4) {
    s_timer_edit_row = cell_index->row;
    if (s_timer_edit_row == 0) s_timer_edit_val = s_app.settings.set_rest_sec;
    else if (s_timer_edit_row == 1) s_timer_edit_val = s_app.settings.ex_rest_sec;
    else if (s_timer_edit_row == 2) s_timer_edit_val = s_app.settings.super_rest_sec;
    else if (s_timer_edit_row == 3) s_timer_edit_val = s_app.settings.drop_rest_sec;
    
    push_timer_edit_window();
    return; 
  }

  // Tooltip Router
  const char* tooltip = "No description available.";
  
  if (cell_index->section == 0) {
    // We only reach here for row 4 (Dynamic Rest) now!
    if (cell_index->row == 4) tooltip = "Dynamic Rest:\nAutomatically ends your rest period early if your Heart Rate drops below this target BPM.";
  } else if (cell_index->section == 1) {
    tooltip = "Haptics:\nChoose the vibration pattern that plays when this specific timer finishes.";
  } else if (cell_index->section == 2) {
    tooltip = "Drop Set %:\nThe percentage of weight automatically removed for the next set when performing a Drop Set.";
  } else if (cell_index->section == 3) {
    switch (cell_index->row) {
      case 3: tooltip = "Dark Mode:\nAuto switches to a dark theme between 8PM and 7AM to save battery and reduce glare."; break;
      case 4: tooltip = "Ghost Pacer:\nCompares your current workout pace against your last session in the rest timer window."; break;
      case 5: tooltip = "Sensation Q:\nAsks how you felt at the end of the workout before syncing data."; break;
      case 6: tooltip = "HR Sampling:\nHow often the watch saves your heart rate to calculate the workout average."; break;
      case 7: tooltip = "UI Layout:\nSwaps the position of Reps and Weight on the screen."; break;
      case 8: tooltip = "Note Toast:\nAuto: Dismisses after delay.\nPerm: Always visible based on state.\nManual: Only shows via the View Note shortcut or menu."; break;
      case 9: tooltip = "Pre-fill Sets:\nTarget: Uses set goals.\nHistory: Uses actuals from last workout.\nZero: Starts at 0."; break;
    }
  } else if (cell_index->section == 4) {
    tooltip = "Shortcuts:\nBind a specific action to a long-press of the Up, Down, or Select button during a workout.";
  } else if (cell_index->section == 5) {
    tooltip = "Phone Sync:\nRoutines come from the phone: they are re-sent automatically whenever it notices the watch is out of date.\nWorkouts are saved on the watch if the phone is out of range and sent when it reconnects. Use this to resend manually.";
  }

  // Display the tooltip
  snprintf(s_shared_text_buffer, sizeof(s_shared_text_buffer), "%s", tooltip);
  push_help_window();
}

static void settings_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);

  s_app.ui.settings_header_bg = layer_create(GRect(0, 0, bounds.size.w, 40));
  layer_set_update_proc(s_app.ui.settings_header_bg, header_bg_update_proc);
  layer_add_child(w_layer, s_app.ui.settings_header_bg);

  s_app.ui.settings_header_text = build_text_layer(GRect(0, 6, bounds.size.w, 30),
    FONT_KEY_GOTHIC_24_BOLD, GColorWhite, GTextAlignmentCenter, s_app.ui.settings_header_bg);
  text_layer_set_text(s_app.ui.settings_header_text, "Settings");

  s_app.ui.settings_menu_layer = menu_layer_create(GRect(0, 40, bounds.size.w, bounds.size.h - 40));
  menu_layer_set_callbacks(s_app.ui.settings_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_sections = settings_get_num_sections_callback,
    .get_num_rows     = settings_get_num_rows_callback,
    .get_header_height= settings_get_header_height_callback,
    .draw_header      = settings_draw_header_callback,
    .draw_row         = settings_draw_row_callback,
    .select_click     = settings_select_callback,
    .select_long_click= settings_select_long_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.settings_menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.settings_menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.settings_menu_layer, window);
  layer_add_child(w_layer, menu_layer_get_layer(s_app.ui.settings_menu_layer));

  // App version, top-right of the header. Added after the menu layer so it is
  // drawn on top of it. The font is small enough that "7.0.3" clears the
  // centred "Settings" title on every screen width.
  GRect ver_rect = GRect(bounds.size.w - 44, 1, 40, 16);
  s_app.ui.settings_version_text = build_text_layer(ver_rect, FONT_KEY_GOTHIC_14,
    GColorWhite, GTextAlignmentRight, NULL);
  text_layer_set_text(s_app.ui.settings_version_text, APP_VERSION);
  layer_add_child(w_layer, text_layer_get_layer(s_app.ui.settings_version_text));
}

static void settings_window_unload(Window *window) {
  text_layer_destroy(s_app.ui.settings_version_text);
  s_app.ui.settings_version_text = NULL;
  text_layer_destroy(s_app.ui.settings_header_text);
  layer_destroy(s_app.ui.settings_header_bg);
  menu_layer_destroy(s_app.ui.settings_menu_layer);

  // Refresh main window theme in case dark mode changed
  window_set_background_color(s_app.ui.main_window, get_bg_color());
  menu_layer_set_normal_colors(s_app.ui.menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.menu_layer, get_theme_color(), get_bg_color());

  // FIX #8: removed the unsafe workout/summary window destroy from here.
  // Those windows are destroyed in deinit() only.
}

static void push_settings_window(void) {
  if (!s_app.ui.settings_window) {
    s_app.ui.settings_window = window_create();
    window_set_window_handlers(s_app.ui.settings_window,
      (WindowHandlers){ .load = settings_window_load, .unload = settings_window_unload });
  }
  window_set_background_color(s_app.ui.settings_window, get_bg_color());
  window_stack_push(s_app.ui.settings_window, true);
}

// ----------- Help Window -----------
static void help_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.help_text_layer = build_text_layer(
    GRect(10, 20, bounds.size.w - 20, bounds.size.h - 20), // Tweak Y to give it room
    FONT_KEY_GOTHIC_18_BOLD, GColorBlack, GTextAlignmentCenter, w_layer);
    
  text_layer_set_text(s_app.ui.help_text_layer, s_shared_text_buffer);
}
static void help_window_unload(Window *window) { text_layer_destroy(s_app.ui.help_text_layer); }

static void push_help_window(void) {
  if (!s_app.ui.help_window) {
    s_app.ui.help_window = window_create();
    window_set_window_handlers(s_app.ui.help_window,
      (WindowHandlers){ .load = help_window_load, .unload = help_window_unload });
  }
  window_set_background_color(s_app.ui.help_window, get_bg_color());
  window_stack_push(s_app.ui.help_window, true);
}

// ----------- Confirm / Edit Window -----------
static void update_edit_ui(void) {
  static char edit_buf[128];
  if (s_app.storage.slot_to_edit == s_app.storage.target_swap_slot) {
    snprintf(edit_buf, sizeof(edit_buf), "DELETE ROUTINE:\n'%s'\n\n[Up/Down] Move\n[Select] Delete",
             s_app.storage.slot_names[s_app.storage.slot_to_edit]);
  } else if (s_app.storage.slot_counts[s_app.storage.target_swap_slot] == 0) {
    snprintf(edit_buf, sizeof(edit_buf), "MOVE TO END\n\n[Up/Down] Move\n[Select] Swap");
  } else {
    snprintf(edit_buf, sizeof(edit_buf), "SWAP TO SLOT:\n'%s'\n\n[Up/Down] Move\n[Select] Swap",
             s_app.storage.slot_names[s_app.storage.target_swap_slot]);
  }
  text_layer_set_text(s_app.ui.confirm_text_layer, edit_buf);
}

static void edit_up_click(ClickRecognizerRef recognizer, void *context) {
  s_app.storage.target_swap_slot--;
  if (s_app.storage.target_swap_slot < 0)
    s_app.storage.target_swap_slot = (s_app.storage.active_slots < MAX_SLOTS)
                                     ? s_app.storage.active_slots : MAX_SLOTS - 1;
  update_edit_ui();
}
static void edit_down_click(ClickRecognizerRef recognizer, void *context) {
  s_app.storage.target_swap_slot++;
  int max = (s_app.storage.active_slots < MAX_SLOTS) ? s_app.storage.active_slots : MAX_SLOTS - 1;
  if (s_app.storage.target_swap_slot > max) s_app.storage.target_swap_slot = 0;
  update_edit_ui();
}
static void edit_select_click(ClickRecognizerRef recognizer, void *context) {
  if (s_app.storage.slot_to_edit == s_app.storage.target_swap_slot) {
    persist_delete(STORAGE_KEY_BASE + s_app.storage.slot_to_edit);
    for (int j = 0; j < MAX_EXERCISES; j++)
      persist_delete(ROUTINE_EX_BASE + (s_app.storage.slot_to_edit * MAX_EXERCISES) + j);
    persist_delete(LAST_COMPLETED_KEY_BASE + s_app.storage.slot_to_edit);
    persist_delete(GHOST_KEY_BASE + s_app.storage.slot_to_edit);
  } else {
    RoutineHeader edit_header, target_header;
    bool target_exists = persist_exists(STORAGE_KEY_BASE + s_app.storage.target_swap_slot);

    persist_read_data(STORAGE_KEY_BASE + s_app.storage.slot_to_edit, &edit_header, sizeof(RoutineHeader));
    if (target_exists)
      persist_read_data(STORAGE_KEY_BASE + s_app.storage.target_swap_slot, &target_header, sizeof(RoutineHeader));

    persist_write_data(STORAGE_KEY_BASE + s_app.storage.target_swap_slot, &edit_header, sizeof(RoutineHeader));
    if (target_exists)
      persist_write_data(STORAGE_KEY_BASE + s_app.storage.slot_to_edit, &target_header, sizeof(RoutineHeader));
    else
      persist_delete(STORAGE_KEY_BASE + s_app.storage.slot_to_edit);

    for (int j = 0; j < MAX_EXERCISES; j++) {
      Exercise edit_ex, target_ex;
      bool e_exists = (persist_read_data(ROUTINE_EX_BASE + (s_app.storage.slot_to_edit   * MAX_EXERCISES) + j, &edit_ex,   sizeof(Exercise)) > 0);
      bool t_exists = target_exists &&
                      (persist_read_data(ROUTINE_EX_BASE + (s_app.storage.target_swap_slot * MAX_EXERCISES) + j, &target_ex, sizeof(Exercise)) > 0);

      if (e_exists) persist_write_data(ROUTINE_EX_BASE + (s_app.storage.target_swap_slot * MAX_EXERCISES) + j, &edit_ex,   sizeof(Exercise));
      else          persist_delete(    ROUTINE_EX_BASE + (s_app.storage.target_swap_slot * MAX_EXERCISES) + j);

      if (t_exists) persist_write_data(ROUTINE_EX_BASE + (s_app.storage.slot_to_edit   * MAX_EXERCISES) + j, &target_ex, sizeof(Exercise));
      else          persist_delete(    ROUTINE_EX_BASE + (s_app.storage.slot_to_edit   * MAX_EXERCISES) + j);
    }

    // Swap last_completed timestamps and ghost-pacer durations along with the routine
    swap_slot_int(LAST_COMPLETED_KEY_BASE, s_app.storage.slot_to_edit, s_app.storage.target_swap_slot, target_exists);
    swap_slot_int(GHOST_KEY_BASE,          s_app.storage.slot_to_edit, s_app.storage.target_swap_slot, target_exists);
  }
  refresh_directory();
  menu_layer_reload_data(s_app.ui.menu_layer);
  // Pop confirm window and remove action window so we land back on the main menu
  window_stack_remove(s_app.ui.action_window, false);
  window_stack_pop(true);
}

static void confirm_click_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, edit_select_click);
  window_single_click_subscribe(BUTTON_ID_UP,     edit_up_click);
  window_single_click_subscribe(BUTTON_ID_DOWN,   edit_down_click);
}

static void confirm_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.confirm_text_layer = build_text_layer(
    GRect(5, 25, bounds.size.w - 10, bounds.size.h - 25),
    FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentCenter, w_layer);
  update_edit_ui();
}
static void confirm_window_unload(Window *window) { text_layer_destroy(s_app.ui.confirm_text_layer); }

static void push_confirm_window(void) {
  if (!s_app.ui.confirm_window) {
    s_app.ui.confirm_window = window_create();
    window_set_click_config_provider(s_app.ui.confirm_window, confirm_click_provider);
    window_set_window_handlers(s_app.ui.confirm_window,
      (WindowHandlers){ .load = confirm_window_load, .unload = confirm_window_unload });
  }
  window_set_background_color(s_app.ui.confirm_window, get_bg_color());
  window_stack_push(s_app.ui.confirm_window, true);
}

// ----------- Exit Window -----------
static void exit_up_click(ClickRecognizerRef recognizer, void *context) {
  s_app.state.is_paused = false;
  window_stack_pop(true);
}
static void exit_select_click(ClickRecognizerRef recognizer, void *context) {
  s_app.state.is_paused = false;
  s_app.state.active    = false;
  persist_delete(ACTIVE_STATE_KEY);
  vibes_double_pulse();
  window_stack_remove(s_app.ui.exit_window,    false);
  window_stack_remove(s_app.ui.workout_window, false);
  if (s_app.settings.enable_sensation) push_sensation_window();
  else push_summary_window();
}
static void exit_down_click(ClickRecognizerRef recognizer, void *context) {
  s_app.state.is_paused   = false;
  s_app.state.active      = false;
  s_app.state.has_resume  = false;
  persist_delete(ACTIVE_STATE_KEY);
  window_stack_remove(s_app.ui.workout_window, false);
  // OPT #7: free summary and sensation windows so the next workout starts clean
  if (s_app.ui.summary_window)   { window_destroy(s_app.ui.summary_window);   s_app.ui.summary_window   = NULL; }
  if (s_app.ui.sensation_window) { window_destroy(s_app.ui.sensation_window); s_app.ui.sensation_window = NULL; }
  window_stack_pop(true);
  menu_layer_reload_data(s_app.ui.menu_layer);
}
static void exit_click_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP,     exit_up_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, exit_select_click);
  window_single_click_subscribe(BUTTON_ID_DOWN,   exit_down_click);
  window_single_click_subscribe(BUTTON_ID_BACK,   exit_up_click);
}
static void exit_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.exit_text_layer = build_text_layer(
    GRect(5, 20, bounds.size.w - 10, bounds.size.h - 20),
    FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentCenter, w_layer);
  text_layer_set_text(s_app.ui.exit_text_layer, "END WORKOUT?\n\n[Up] Resume\n[Select] Save\n[Down] Discard");
}
static void exit_window_unload(Window *window) { text_layer_destroy(s_app.ui.exit_text_layer); }

static void push_exit_window(void) {
  if (!s_app.ui.exit_window) {
    s_app.ui.exit_window = window_create();
    window_set_click_config_provider(s_app.ui.exit_window, exit_click_provider);
    window_set_window_handlers(s_app.ui.exit_window,
      (WindowHandlers){ .load = exit_window_load, .unload = exit_window_unload });
  }
  window_set_background_color(s_app.ui.exit_window, get_bg_color());
  window_stack_push(s_app.ui.exit_window, true);
}

// ----------- Sensation Window -----------
static uint16_t sensation_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) { return 5; }
static void sensation_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data) {
  menu_cell_basic_draw(ctx, cell_layer, s_sensation_titles[cell_index->row], s_sensation_subs[cell_index->row], NULL);
}
static void sensation_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  s_app.state.sensation = 5 - cell_index->row;
  push_summary_window();
  window_stack_remove(s_app.ui.sensation_window, false);
}
static void sensation_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.sensation_menu_layer = menu_layer_create(bounds);
  menu_layer_set_callbacks(s_app.ui.sensation_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = sensation_get_num_rows_callback,
    .draw_row     = sensation_draw_row_callback,
    .select_click = sensation_select_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.sensation_menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.sensation_menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.sensation_menu_layer, window);
  layer_add_child(w_layer, menu_layer_get_layer(s_app.ui.sensation_menu_layer));
}
static void sensation_window_unload(Window *window) { menu_layer_destroy(s_app.ui.sensation_menu_layer); }
static void push_sensation_window(void) {
  if (!s_app.ui.sensation_window) {
    s_app.ui.sensation_window = window_create();
    window_set_window_handlers(s_app.ui.sensation_window,
      (WindowHandlers){ .load = sensation_window_load, .unload = sensation_window_unload });
  }
  window_set_background_color(s_app.ui.sensation_window, get_bg_color());
  window_stack_push(s_app.ui.sensation_window, true);
}

// ----------- Summary Window -----------
static void summary_exit_click(ClickRecognizerRef recognizer, void *context) {
  if (s_app.ui.sensation_window) { window_destroy(s_app.ui.sensation_window); s_app.ui.sensation_window = NULL; }

  if (s_app.ui.menu_layer) {
    menu_layer_reload_data(s_app.ui.menu_layer);
  }

  window_stack_pop(true);
  // summary_window itself will be destroyed by deinit or next workout start
}
static void summary_click_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP,     summary_exit_click);
  window_single_click_subscribe(BUTTON_ID_DOWN,   summary_exit_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, summary_exit_click);
}

static void summary_bg_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  int mid = bounds.size.w / 2;

#if defined(PBL_ROUND)
  int y_top = (bounds.size.h * 32) / 100;
  int box_h = (bounds.size.h * 20) / 100;
  int y_bot = y_top + box_h + 4;
#else
  bool is_tall = (bounds.size.h > 180);
  int y_top = is_tall ? 80 : 50;
  int box_h = is_tall ? 42 : 36;
  int y_bot = y_top + box_h + 4;
#endif
  int box_w = mid - 15;

  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorIslamicGreen, is_dark_theme() ? GColorWhite : GColorBlack));
  graphics_fill_rect(ctx, GRect(10,       y_top, box_w, box_h), 4, GCornersAll);
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorRed, is_dark_theme() ? GColorWhite : GColorBlack));
  graphics_fill_rect(ctx, GRect(mid + 5,  y_top, box_w, box_h), 4, GCornersAll);
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorCobaltBlue, is_dark_theme() ? GColorWhite : GColorBlack));
  graphics_fill_rect(ctx, GRect(10,       y_bot, box_w, box_h), 4, GCornersAll);
  graphics_context_set_fill_color(ctx, PBL_IF_COLOR_ELSE(GColorOrange, is_dark_theme() ? GColorWhite : GColorBlack));
  graphics_fill_rect(ctx, GRect(mid + 5,  y_bot, box_w, box_h), 4, GCornersAll);
}

static void summary_window_load(Window *window) {
  tick_timer_service_unsubscribe();

  s_app.state.active = false;
  persist_delete(ACTIVE_STATE_KEY);
  s_app.settings.last_routine_slot = s_app.state.current_slot;
  persist_write_int(SETTINGS_KEY_BASE + SK_LAST_SLOT, s_app.settings.last_routine_slot);

  if (s_app.state.workout_sec > 0) {
    persist_write_int(GHOST_KEY_BASE + s_app.state.current_slot, s_app.state.workout_sec);

    persist_write_int(LAST_COMPLETED_KEY_BASE + s_app.state.current_slot, (int)time(NULL));

    s_app.storage.last_completed[s_app.state.current_slot] = (int)time(NULL);
  }

  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);

#if defined(PBL_ROUND)
  int y_title = (bounds.size.h * 10) / 100;
  int y_top   = (bounds.size.h * 32) / 100;
  int box_h   = (bounds.size.h * 20) / 100;
  int y_bot   = y_top + box_h + 4;
  int y_info  = (bounds.size.h * 78) / 100;
#else
  bool is_tall = (bounds.size.h > 180);
  int y_title = is_tall ? 15 : 2;
  int y_top   = is_tall ? 80 : 46;
  int box_h   = is_tall ? 42 : 36;
  int y_bot   = y_top + box_h + 4;
  int y_info  = is_tall ? 190 : 126;
#endif
  int box_w = (bounds.size.w / 2) - 15;
  int mid   = bounds.size.w / 2;

  s_app.ui.sum_title_layer = build_text_layer(GRect(0, y_title, bounds.size.w, 40),
    FONT_KEY_GOTHIC_28_BOLD, get_text_color(), GTextAlignmentCenter, w_layer);

  s_app.ui.summary_bg_layer = layer_create(bounds);
  layer_set_update_proc(s_app.ui.summary_bg_layer, summary_bg_update_proc);
  layer_add_child(w_layer, s_app.ui.summary_bg_layer);

  GColor grid_text_color = PBL_IF_COLOR_ELSE(GColorWhite, is_dark_theme() ? GColorBlack : GColorWhite);
  s_app.ui.beat_layer     = build_text_layer(GRect(10,      y_top + 2, box_w, box_h), FONT_KEY_GOTHIC_14_BOLD, grid_text_color, GTextAlignmentCenter, w_layer);
  s_app.ui.missed_layer   = build_text_layer(GRect(mid + 5, y_top + 2, box_w, box_h), FONT_KEY_GOTHIC_14_BOLD, grid_text_color, GTextAlignmentCenter, w_layer);
  s_app.ui.accuracy_layer = build_text_layer(GRect(10,      y_bot + 2, box_w, box_h), FONT_KEY_GOTHIC_14_BOLD, grid_text_color, GTextAlignmentCenter, w_layer);
  s_app.ui.density_layer  = build_text_layer(GRect(mid + 5, y_bot + 2, box_w, box_h), FONT_KEY_GOTHIC_14_BOLD, grid_text_color, GTextAlignmentCenter, w_layer);
  text_layer_set_text_color(s_app.ui.beat_layer,     grid_text_color);
  text_layer_set_text_color(s_app.ui.missed_layer,   grid_text_color);
  text_layer_set_text_color(s_app.ui.accuracy_layer, grid_text_color);
  text_layer_set_text_color(s_app.ui.density_layer,  grid_text_color);

  s_app.ui.sum_info_layer = build_text_layer(GRect(0, y_info, bounds.size.w, bounds.size.h - y_info),
    FONT_KEY_GOTHIC_14, get_text_color(), GTextAlignmentCenter, w_layer);

  int m = s_app.state.workout_sec / 60;
  int s = s_app.state.workout_sec % 60;
  static char title_buf[32];
  snprintf(title_buf, sizeof(title_buf), "Done! %02d:%02d", m, s);
  text_layer_set_text(s_app.ui.sum_title_layer, title_buf);

  // FIX #4: use int32_t for volume to prevent overflow on heavy sessions
  int sets_above = 0, sets_below = 0;
  int total_target_reps = 0, total_actual_reps = 0;
  int32_t total_volume = 0;

  for (int i = 0; i < s_app.state.total_exercises; i++) {
    int ex_misses = 0;
    // Elapsed time of the last set of this exercise (a count-down stores the
    // remaining seconds while in progress, so the elapsed value is derived).
    int in_progress_reps = 0;
    int in_progress_slot = 0;
    for (int j = 0; j < s_app.state.exercises[i].target_sets; j++) {
      int a_r = s_app.state.exercises[i].actual_reps[j];
      int a_w = s_app.state.exercises[i].actual_weight[j];
      int t_r = s_app.state.exercises[i].target_reps;
      int t_w = s_app.state.exercises[i].target_weight;

      if (s_app.state.exercises[i].modifier == 1 && ((j + 1) % 2 == 0)) {
        if (t_w == 0) {
            t_r = s_app.state.exercises[i].actual_reps[j - 1];
            t_r = (t_r * (100 - s_app.settings.drop_set_pct)) / 100;
        } else {
            t_w = s_app.state.exercises[i].actual_weight[j - 1];
            t_w = (t_w * (100 - s_app.settings.drop_set_pct)) / 100;
        }
      }

      total_target_reps += t_r;
      total_actual_reps += a_r;
      total_volume      += (int32_t)a_r * (int32_t)a_w;   // FIX #4: 32-bit multiply
      in_progress_reps   = a_r;
      in_progress_slot   = j;

      if      (a_w > t_w || (a_w == t_w && a_r > t_r)) sets_above++;
      else if (a_w < t_w || (a_w == t_w && a_r < t_r)) { sets_below++; ex_misses++; }
    }

    if (s_app.settings.progression_mode != -1 && ex_misses == 0) {
      if (s_app.state.exercises[i].modifier == 6 || s_app.state.exercises[i].modifier == 8) {
        int increase = (s_app.state.exercises[i].target_reps * 5) / 100;
        if (increase < 1) increase = 1;
        s_app.state.exercises[i].target_reps += increase;
        // A count-down keeps its last result in actual_reps (the value the
        // phone may use for pre-fill), so make sure it never carries a 0 left
        // over from an untouched slot: it is at least the elapsed time.
        if (s_app.state.exercises[i].modifier == 8 &&
            s_app.state.exercises[i].actual_reps[in_progress_slot] < in_progress_reps)
          s_app.state.exercises[i].actual_reps[in_progress_slot] = in_progress_reps;
        s_app.state.exercises[i].dirty = true;   // OPT #5
      } else if (s_app.settings.progression_mode == 0) {
        if (s_app.state.exercises[i].target_weight > 0) {
          s_app.state.exercises[i].target_weight += s_app.settings.weight_increment;
          s_app.state.exercises[i].dirty = true; // OPT #5
        } else {
          s_app.state.exercises[i].target_reps += 1;
          s_app.state.exercises[i].dirty = true; // OPT #5
        }
      } else if (s_app.settings.progression_mode == 1) {
        s_app.state.exercises[i].target_reps += 1;
        s_app.state.exercises[i].dirty = true;   // OPT #5
      }
    }
  }

  int accuracy = (total_target_reps > 0) ? ((total_actual_reps * 100) / total_target_reps) : 0;
  // FIX #4: use int32_t arithmetic for density to avoid overflow
  int density  = (s_app.state.workout_sec > 0)
                 ? (int)((total_volume * (int32_t)60) / (int32_t)s_app.state.workout_sec) : 0;

  static char celebration_buf[80];
  if (total_volume > 0) {
    // FIX #4: safe cast – total_volume fits in int32_t; divide down for milestone check
    int32_t norm_v = (s_app.settings.weight_unit_idx == 1)
                     ? (total_volume * 45 / 100) : total_volume;
    const char *milestone = "Great session!";
    if      (norm_v >= 10000) milestone = "You lifted a Jet plane!";
    else if (norm_v >=  5000) milestone = "You lifted an Elephant!";
    else if (norm_v >=  2000) milestone = "You lifted a Rhino!";
    else if (norm_v >=  1000) milestone = "You lifted a Great White!";
    else if (norm_v >=   500) milestone = "You lifted a Grizzly Bear!";
    else if (norm_v >=   250) milestone = "You lifted a Motorcycle!";
    else if (norm_v >=   100) milestone = "You lifted a Giant Panda!";
    snprintf(celebration_buf, sizeof(celebration_buf), "Synced! %s\nTotal Tonnage: %ld %s",
             milestone, (long)total_volume, s_app.settings.weight_unit_idx == 0 ? "kg" : "lbs");
  } else if (total_actual_reps > 0) {
    snprintf(celebration_buf, sizeof(celebration_buf), "Synced! Gravity defeated.\nBody moved %d times!", total_actual_reps);
  } else {
    snprintf(celebration_buf, sizeof(celebration_buf), "Data synced!\nPress any button.");
  }

  static char beat_buf[16], missed_buf[16], acc_buf[16], den_buf[16];
  snprintf(beat_buf,   sizeof(beat_buf),   "Beat\n%d",  sets_above);
  snprintf(missed_buf, sizeof(missed_buf), "Miss\n%d",  sets_below);
  snprintf(acc_buf,    sizeof(acc_buf),    "Acc\n%d%%", accuracy);
  snprintf(den_buf,    sizeof(den_buf),    "Dens\n%d",  density);
  text_layer_set_text(s_app.ui.beat_layer,     beat_buf);
  text_layer_set_text(s_app.ui.missed_layer,   missed_buf);
  text_layer_set_text(s_app.ui.accuracy_layer, acc_buf);
  text_layer_set_text(s_app.ui.density_layer,  den_buf);

  // FIX #3: guard localtime() NULL before calling strftime
  time_t now = time(NULL);
  struct tm *tick_time = localtime(&now);
  char date_buf[32] = "Unknown Date";
  if (tick_time) strftime(date_buf, sizeof(date_buf), "%Y-%m-%d %H:%M", tick_time);

  // Use the shared sync arena for the report (see ARENA_SIZE). The routine
  // report starts at the front; the progression delta, if any, is appended
  // after it separated by '~', and the finished message is then assembled
  // back-to-front in place. No workout is running at this point, so nothing
  // else is using the arena.
  char *export_buf = s_sync_buf;
  // Delta room is reserved at the tail so the body can never overwrite it.
  int limit   = EXPORT_BUF_SIZE;
  int written = snprintf(export_buf, limit, "%s|%s|%d|%d|%d|%d",
    s_app.state.routine_name, date_buf, s_app.state.workout_sec,
    s_app.state.sensation, accuracy, density);
  int offset = (written > 0 && written < limit) ? written : limit - 1;

  for (int i = 0; i < s_app.state.total_exercises; i++) {
    if (offset >= limit - 1) break;
    const char *mod_label = "";
    if      (s_app.state.exercises[i].modifier == 1) mod_label = " [DROP]";
    else if (s_app.state.exercises[i].modifier == 2) mod_label = " [SUPER]";
    else if (s_app.state.exercises[i].modifier == 6) mod_label = " [TIMED]";
    else if (s_app.state.exercises[i].modifier == 8) mod_label = " [TIMED-DOWN]";
    else if (s_app.state.exercises[i].modifier == 7) mod_label = " [GIANT]";
    written = snprintf(export_buf + offset, limit - offset, "|%s%s",
                       s_app.state.exercises[i].name, mod_label);
    offset += (written > 0 && written < limit - offset) ? written : limit - offset - 1;

    for (int j = 0; j < s_app.state.exercises[i].target_sets; j++) {
      if (offset >= limit - 1) break;
      int set_avg = (s_set_hr_count[i][j] > 0)
                    ? (int)(s_set_hr_sum[i][j] / s_set_hr_count[i][j]) : 0;
      written = snprintf(export_buf + offset, limit - offset, "|%d|%d|%d|%d",
                         s_app.state.exercises[i].actual_reps[j],
                         s_app.state.exercises[i].actual_weight[j],
                         (int)s_set_peak_hr[i][j],
                         set_avg);
      offset += (written > 0 && written < limit - offset) ? written : limit - offset - 1;
    }
  }

  // Append the session HR time-series (timestamped samples at the configured
  // interval) as a reserved "@HR" section so downstream parsers can split it
  // from the per-set data.
  if (offset < limit - 1) {
    written = snprintf(export_buf + offset, limit - offset, "|@HR|");
    offset += (written > 0 && written < limit - offset) ? written : limit - offset - 1;
  }
  for (int k = 0; k < s_hr_series_count; k++) {
    if (offset >= limit - 1) break;
    if (k > 0 && offset < limit - 1) export_buf[offset++] = ';';
    written = snprintf(export_buf + offset, limit - offset, "%u,%u",
                       (unsigned)s_hr_series[k].elapsed_sec,
                       (unsigned)s_hr_series[k].bpm);
    offset += (written > 0 && written < limit - offset) ? written : limit - offset - 1;
  }

  // v7.0.0: the routine definition NO LONGER travels watch -> phone. Only the
  // targets/progression that actually changed (dirty flag, set by the
  // progression block earlier in this function) are reported — and they now
  // ride at the FRONT of the report message instead of in a separate 'P'
  // transfer, so a workout is exactly one message in each direction. The
  // config page and pkjs apply them to savedRoutines when the report arrives.
  //
  // The delta ends with a djb2 checksum of itself. The phone uses it to tell a
  // RE-SEND of a report it already applied (identical checksum, dropped) from a
  // genuinely new one — which is why no commit marker has to live on the watch.
  static char delta_buf[512];
  int d_off = 0;
  int delta_exercises = 0;

  for (int i = 0; i < s_app.state.total_exercises; i++) {
    // Only exercises the progression block actually bumped.
    if (!s_app.state.exercises[i].dirty) continue;

    if (d_off == 0) {
      d_off = snprintf(delta_buf, sizeof(delta_buf), "%s|%d|%d",
                       s_app.state.routine_name,
                       s_app.settings.progression_mode,
                       s_app.settings.weight_increment);
    }
    if (d_off > 0 && d_off < (int)sizeof(delta_buf) - 1) {
      int n = snprintf(delta_buf + d_off, sizeof(delta_buf) - d_off, "|%s|%d|%d",
                       s_app.state.exercises[i].name,
                       s_app.state.exercises[i].target_reps,
                       s_app.state.exercises[i].target_weight);
      if (n > 0 && n < (int)sizeof(delta_buf) - d_off) {
        d_off += n;
        delta_exercises++;
      } else {
        d_off = (int)sizeof(delta_buf) - 1;   // full: stop appending
      }
    }

    // The target this exercise progressed to is persisted below, with all the
    // others; only the flag is cleared here so the delta is never built twice.
    s_app.state.exercises[i].dirty = false;
  }

  // Persist every exercise back to its routine slot: the ACTUALS (which is what
  // the "History" pre-fill reads at the start of the next session) together with
  // any target auto-progression just raised.
  //
  // This used to happen only for exercises whose target had progressed, so the
  // routine slot held real reps/weights for those alone and History pre-fill
  // fell back to the target for every other exercise. Guarded on a real workout
  // so merely opening the summary cannot blank the stored history.
  //
  // v7.1.4: "Add Set" is session-only, so the sets it bolted on are taken back
  // off the copy that goes to the slot (the live exercise keeps them until the
  // session ends, and they stay in the report assembled above). The stored
  // target_sets is thus exactly the routine's own value, while actual reps /
  // weights and auto-progressed targets are persisted as before. Pre-existing
  // inflated routines are left alone: only this session's delta is removed.
  if (s_app.state.workout_sec > 0) {
    for (int i = 0; i < s_app.state.total_exercises; i++) {
      Exercise to_store = s_app.state.exercises[i];
      int extra = (int)s_app.state.exercises[i].session_extra_sets;
      to_store.session_extra_sets = 0;   // a routine slot never carries one
      to_store.target_sets -= extra;
      if (to_store.target_sets < 1) to_store.target_sets = 1;
      persist_write_data(ROUTINE_EX_BASE + (s_app.state.current_slot * MAX_EXERCISES) + i,
                         &to_store, sizeof(Exercise));
    }
  }

  // Append the checksum (skipped if the delta filled the buffer, in which case
  // the phone treats the delta as unverifiable and applies it).
  if (delta_exercises > 0) {
    uint32_t sum = 5381;
    for (int k = 0; k < d_off; k++) sum = ((sum << 5) + sum) + (uint8_t)delta_buf[k];
    int n = snprintf(delta_buf + d_off, sizeof(delta_buf) - d_off, "|%lx", (unsigned long)(sum & 0xffffffffu));
    if (n <= 0 || n >= (int)sizeof(delta_buf) - d_off) delta_exercises = 0;
  }

  // Assemble the outgoing message in place: "<delta>~<report>" when anything
  // progressed, else "~<report>". The delta is copied to the reserved tail of
  // the arena first and the report is then shifted forward by its length, so
  // no second buffer is needed (2 KB is not affordable on 64 KB hardware).
  //
  // Room check: the report was built in the first EXPORT_BUF_SIZE bytes and
  // the delta goes at offset EXPORT_BUF_SIZE, so shifting the report forward
  // by (delta_len + 1) needs delta_len + 1 bytes of headroom past its end.
  int body_len = (int)strlen(export_buf);
  if (delta_exercises > 0) {
    int delta_len = (int)strlen(delta_buf);            // fits: delta_buf is 512
    if (body_len + delta_len + 2 > ARENA_SIZE) delta_len = 0;   // cannot fit both
    if (delta_len > 0) {
      memmove(s_sync_buf + EXPORT_BUF_SIZE, delta_buf, (size_t)delta_len);
      memmove(export_buf + delta_len + 1, export_buf, (size_t)body_len + 1);
      memmove(export_buf, s_sync_buf + EXPORT_BUF_SIZE, (size_t)delta_len);
      export_buf[delta_len] = '~';
    } else {
      memmove(export_buf + 1, export_buf, (size_t)body_len + 1);
      export_buf[0] = '~';
    }
  } else {
    memmove(export_buf + 1, export_buf, (size_t)body_len + 1);
    export_buf[0] = '~';
  }

  // Stage the report before the first send so an unacknowledged workout is
  // resent on reconnect/boot instead of being lost with Bluetooth.
  report_stage_buf = export_buf;
  report_stage_and_send();
  text_layer_set_text(s_app.ui.sum_info_layer, celebration_buf);
}

static void summary_window_unload(Window *window) {
  text_layer_destroy(s_app.ui.sum_title_layer);
  layer_destroy(s_app.ui.summary_bg_layer);
  text_layer_destroy(s_app.ui.beat_layer);
  text_layer_destroy(s_app.ui.missed_layer);
  text_layer_destroy(s_app.ui.accuracy_layer);
  text_layer_destroy(s_app.ui.density_layer);
  text_layer_destroy(s_app.ui.sum_info_layer);
}

static void push_summary_window(void) {
  if (!s_app.ui.summary_window) {
    s_app.ui.summary_window = window_create();
    window_set_click_config_provider(s_app.ui.summary_window, summary_click_provider);
    window_set_window_handlers(s_app.ui.summary_window,
      (WindowHandlers){ .load = summary_window_load, .unload = summary_window_unload });
  }
  window_set_background_color(s_app.ui.summary_window, get_bg_color());
  window_stack_push(s_app.ui.summary_window, true);
}

// ----------- Variation Window -----------
static uint16_t variation_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) { return NUM_VARIATIONS; }
static void variation_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data) {
  menu_cell_basic_draw(ctx, cell_layer, s_variations[cell_index->row], NULL, NULL);
}
static void variation_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  // FIX #6: guard before array access
  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) { window_stack_pop(true); return; }
  Exercise *ex = &s_app.state.exercises[s_app.state.curr_ex_idx];

  char base_name[32];
  strncpy(base_name, ex->name, sizeof(base_name) - 1);
  base_name[sizeof(base_name) - 1] = '\0';

  for (int i = 1; i < NUM_VARIATIONS; i++) {
    char *match = strstr(base_name, s_variations[i]);
    if (match && match == base_name + strlen(base_name) - strlen(s_variations[i])) {
      if (match > base_name && *(match - 1) == ' ') *(match - 1) = '\0';
      else *match = '\0';
      break;
    }
  }

  if (cell_index->row == 0) {
    // FIX #2: strncpy with explicit null termination
    strncpy(ex->name, base_name, sizeof(ex->name) - 1);
    ex->name[sizeof(ex->name) - 1] = '\0';
  } else {
    char big_temp[64];
    snprintf(big_temp, sizeof(big_temp), "%s %s", base_name, s_variations[cell_index->row]);
    strncpy(s_app.state.exercises[s_app.state.curr_ex_idx].name, big_temp,
            sizeof(s_app.state.exercises[s_app.state.curr_ex_idx].name) - 1);
    s_app.state.exercises[s_app.state.curr_ex_idx].name[
      sizeof(s_app.state.exercises[s_app.state.curr_ex_idx].name) - 1] = '\0';
  }

  update_workout_ui(false);
  window_stack_pop(true);
}
static void variation_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.variation_menu_layer = menu_layer_create(bounds);
  menu_layer_set_callbacks(s_app.ui.variation_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = variation_get_num_rows_callback,
    .draw_row     = variation_draw_row_callback,
    .select_click = variation_select_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.variation_menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.variation_menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.variation_menu_layer, window);
  layer_add_child(w_layer, menu_layer_get_layer(s_app.ui.variation_menu_layer));
}
static void variation_window_unload(Window *window) { menu_layer_destroy(s_app.ui.variation_menu_layer); }
static void push_variation_window(void) {
  if (!s_app.ui.variation_window) {
    s_app.ui.variation_window = window_create();
    window_set_window_handlers(s_app.ui.variation_window,
      (WindowHandlers){ .load = variation_window_load, .unload = variation_window_unload });
  }
  window_set_background_color(s_app.ui.variation_window, get_bg_color());
  window_stack_push(s_app.ui.variation_window, true);
}

// ----------- Exercise Action Window -----------
static bool is_exercise_linked_in_storage(int slot, int ex_idx, int total_exercises) {
  Exercise temp_routine[MAX_EXERCISES];
  for(int i = 0; i < total_exercises; i++) {
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + i, &temp_routine[i], sizeof(Exercise));
  }
  return (
    temp_routine[ex_idx].modifier == 2 || temp_routine[ex_idx].modifier == 7 ||
    (ex_idx > 0 && temp_routine[ex_idx - 1].modifier == 2) ||
    (ex_idx > 0 && temp_routine[ex_idx - 1].modifier == 7) ||
    (ex_idx > 1 && temp_routine[ex_idx - 2].modifier == 7)
  );
}

static void ex_action_move_up_callback(int index, void *ctx) {
  if (s_app.storage.exercise_to_edit > 0) {
    int slot = s_app.storage.slot_to_edit;
    int ex_idx = s_app.storage.exercise_to_edit;

    // BUG 1 FIX: Block breaking linked sets from the Inspector
    if (is_exercise_linked_in_storage(slot, ex_idx, s_app.storage.slot_counts[slot]) ||
        is_exercise_linked_in_storage(slot, ex_idx - 1, s_app.storage.slot_counts[slot])) {
      vibes_double_pulse();
      window_stack_pop(true);
      return;
    }

    Exercise ex1, ex2;
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx, &ex1, sizeof(Exercise));
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx - 1, &ex2, sizeof(Exercise));

    persist_write_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx - 1, &ex1, sizeof(Exercise));
    persist_write_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx, &ex2, sizeof(Exercise));

    if (s_app.state.active && s_app.state.current_slot == slot) {
      s_app.state.exercises[ex_idx - 1] = ex1;
      s_app.state.exercises[ex_idx] = ex2;

      if (s_app.state.curr_ex_idx == ex_idx) {
        s_app.state.curr_ex_idx--;
      } else if (s_app.state.curr_ex_idx == ex_idx - 1) {
        s_app.state.curr_ex_idx++;
      }
      if (s_app.ui.workout_window) update_workout_ui(false);
    }

    s_app.storage.exercise_to_edit--;
    vibes_short_pulse();
    menu_layer_reload_data(s_app.ui.inspector_menu_layer);
  }
  window_stack_pop(true);
}

static void ex_action_move_down_callback(int index, void *ctx) {
  int slot = s_app.storage.slot_to_edit;
  if (s_app.storage.exercise_to_edit < s_app.storage.slot_counts[slot] - 1) {
    int ex_idx = s_app.storage.exercise_to_edit;

    // BUG 1 FIX: Block breaking linked sets from the Inspector
    if (is_exercise_linked_in_storage(slot, ex_idx, s_app.storage.slot_counts[slot]) ||
        is_exercise_linked_in_storage(slot, ex_idx + 1, s_app.storage.slot_counts[slot])) {
      vibes_double_pulse();
      window_stack_pop(true);
      return;
    }

    Exercise ex1, ex2;
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx, &ex1, sizeof(Exercise));
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx + 1, &ex2, sizeof(Exercise));

    persist_write_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx + 1, &ex1, sizeof(Exercise));
    persist_write_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx, &ex2, sizeof(Exercise));

    if (s_app.state.active && s_app.state.current_slot == slot) {
      s_app.state.exercises[ex_idx + 1] = ex1;
      s_app.state.exercises[ex_idx] = ex2;

      if (s_app.state.curr_ex_idx == ex_idx) {
        s_app.state.curr_ex_idx++;
      } else if (s_app.state.curr_ex_idx == ex_idx + 1) {
        s_app.state.curr_ex_idx--;
      }
      if (s_app.ui.workout_window) update_workout_ui(false);
    }

    s_app.storage.exercise_to_edit++;
    vibes_short_pulse();
    menu_layer_reload_data(s_app.ui.inspector_menu_layer);
  }
  window_stack_pop(true);
}

static void ex_action_delete_callback(int index, void *ctx) {
  int slot = s_app.storage.slot_to_edit;
  int ex_idx = s_app.storage.exercise_to_edit;
  RoutineHeader header;
  persist_read_data(STORAGE_KEY_BASE + slot, &header, sizeof(RoutineHeader));

  // BUG 2 FIX: Zombie Routine Crash Prevention
  if (header.total_exercises <= 1) {
    persist_delete(STORAGE_KEY_BASE + slot);
    persist_delete(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + 0);
    persist_delete(LAST_COMPLETED_KEY_BASE + slot);
    persist_delete(GHOST_KEY_BASE + slot);
    
    if (s_app.state.active && s_app.state.current_slot == slot) {
      s_app.state.active = false;
      window_stack_remove(s_app.ui.workout_window, false);
    }
    
    vibes_double_pulse();
    refresh_directory();
    menu_layer_reload_data(s_app.ui.menu_layer);
    
    // Nuke the UI stack back to the Main Menu
    window_stack_remove(s_app.ui.ex_action_window, false);
    window_stack_remove(s_app.ui.inspector_window, false);
    window_stack_pop(true); 
    return;
  }

  // BUG 1 FIX: Block deleting linked sets from the Inspector
  if (is_exercise_linked_in_storage(slot, ex_idx, header.total_exercises)) {
    vibes_double_pulse();
    window_stack_pop(true);
    return;
  }

  Exercise deleted_ex;
  persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + ex_idx, &deleted_ex, sizeof(Exercise));

  for (int i = ex_idx; i < header.total_exercises - 1; i++) {
    Exercise next_ex;
    persist_read_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + i + 1, &next_ex, sizeof(Exercise));
    persist_write_data(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + i, &next_ex, sizeof(Exercise));
  }

  persist_delete(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + header.total_exercises - 1);
  header.total_exercises--;
  persist_write_data(STORAGE_KEY_BASE + slot, &header, sizeof(RoutineHeader));
  s_app.storage.slot_counts[slot] = header.total_exercises;

  if (s_app.state.active && s_app.state.current_slot == slot) {
    for (int i = ex_idx; i < s_app.state.total_exercises - 1; i++) {
      s_app.state.exercises[i] = s_app.state.exercises[i + 1];
    }
    s_app.state.total_exercises--;
    s_app.state.total_workout_sets -= deleted_ex.target_sets;

    if (s_app.state.curr_ex_idx > ex_idx) {
      s_app.state.curr_ex_idx--;
    } else if (s_app.state.curr_ex_idx == ex_idx) {
      if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) {
        s_app.state.curr_ex_idx = s_app.state.total_exercises > 0 ? s_app.state.total_exercises - 1 : 0;
      }
      if (s_app.state.total_exercises > 0) {
        init_temp_values(&s_app.state.exercises[s_app.state.curr_ex_idx]);
      } else {
        window_stack_remove(s_app.ui.workout_window, false);
        s_app.state.active = false;
      }
    }

    if (s_app.state.active && s_app.ui.workout_window) {
      update_workout_ui(false);
      layer_mark_dirty(s_app.ui.progress_layer);
    }
  }

  vibes_double_pulse();
  menu_layer_reload_data(s_app.ui.inspector_menu_layer);
  menu_layer_reload_data(s_app.ui.menu_layer); 
  window_stack_pop(true);
}

static void ex_action_window_load(Window *window) {
  int num_items = 0;
  s_app.ui.ex_action_menu_items[num_items++] = (SimpleMenuItem){ .title = "Move Up",   .callback = ex_action_move_up_callback };
  s_app.ui.ex_action_menu_items[num_items++] = (SimpleMenuItem){ .title = "Move Down", .callback = ex_action_move_down_callback };
  s_app.ui.ex_action_menu_items[num_items++] = (SimpleMenuItem){ .title = "Delete",    .callback = ex_action_delete_callback };

  // Use a static buffer so the title doesn't disappear when the function returns!
  static char ex_title_buf[32];
  Exercise temp_ex;
  persist_read_data(ROUTINE_EX_BASE + (s_app.storage.slot_to_edit * MAX_EXERCISES) + s_app.storage.exercise_to_edit, &temp_ex, sizeof(Exercise));
  snprintf(ex_title_buf, sizeof(ex_title_buf), "%s", temp_ex.name);

  s_app.ui.ex_action_menu_sections[0] = (SimpleMenuSection){
    .title = ex_title_buf,
    .num_items = num_items, .items = s_app.ui.ex_action_menu_items,
  };

  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_frame(w_layer);

  s_app.ui.ex_action_menu_layer = simple_menu_layer_create(bounds, window, s_app.ui.ex_action_menu_sections, 1, NULL);
  MenuLayer *internal = simple_menu_layer_get_menu_layer(s_app.ui.ex_action_menu_layer);
  menu_layer_set_normal_colors(internal,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(internal, get_theme_color(), get_bg_color());

  layer_add_child(w_layer, simple_menu_layer_get_layer(s_app.ui.ex_action_menu_layer));
}

static void ex_action_window_unload(Window *window) {
  simple_menu_layer_destroy(s_app.ui.ex_action_menu_layer);
}

static void push_ex_action_window(void) {
  if (!s_app.ui.ex_action_window) {
    s_app.ui.ex_action_window = window_create();
    window_set_window_handlers(s_app.ui.ex_action_window,
                               (WindowHandlers){ .load = ex_action_window_load, .unload = ex_action_window_unload });
  }
  window_set_background_color(s_app.ui.ex_action_window, get_bg_color());
  window_stack_push(s_app.ui.ex_action_window, true);
}

// ----------- Inspector Window -----------
static uint16_t inspector_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) {
  return (uint16_t)s_app.storage.slot_counts[s_app.storage.slot_to_edit];
}
static void inspector_draw_row_callback(GContext *ctx, const Layer *cell_layer,
                                         MenuIndex *cell_index, void *data) {
  Exercise temp_ex;
  persist_read_data(ROUTINE_EX_BASE + (s_app.storage.slot_to_edit * MAX_EXERCISES) + cell_index->row,
                    &temp_ex, sizeof(Exercise));
  char subtitle[32];
  if (temp_ex.target_weight == 0)
    snprintf(subtitle, sizeof(subtitle), "%d Sets x %d Reps (BW)", temp_ex.target_sets, temp_ex.target_reps);
  else
    snprintf(subtitle, sizeof(subtitle), "%d Sets x %d Reps @ %d%s",
             temp_ex.target_sets, temp_ex.target_reps, temp_ex.target_weight,
             s_app.settings.weight_unit_idx == 0 ? "kg" : "lbs");
  menu_cell_basic_draw(ctx, cell_layer, temp_ex.name, subtitle, NULL);
}
static void inspector_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  s_app.storage.exercise_to_edit = cell_index->row;
  push_ex_action_window();
}
static void inspector_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.inspector_menu_layer = menu_layer_create(bounds);
  menu_layer_set_callbacks(s_app.ui.inspector_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = inspector_get_num_rows_callback,
    .draw_row     = inspector_draw_row_callback,
    .select_click = inspector_select_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.inspector_menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.inspector_menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.inspector_menu_layer, window);
  layer_add_child(w_layer, menu_layer_get_layer(s_app.ui.inspector_menu_layer));
}
static void inspector_window_unload(Window *window) {
  menu_layer_destroy(s_app.ui.inspector_menu_layer);
  s_app.ui.inspector_menu_layer = NULL; // FIX: Prevent dangling pointer
}
static void push_inspector_window(void) {
  if (!s_app.ui.inspector_window) {
    s_app.ui.inspector_window = window_create();
    window_set_window_handlers(s_app.ui.inspector_window,
      (WindowHandlers){ .load = inspector_window_load, .unload = inspector_window_unload });
  }
  window_set_background_color(s_app.ui.inspector_window, get_bg_color());
  window_stack_push(s_app.ui.inspector_window, true);
}

// ----------- Jump to Exercise Window -----------
static uint16_t jump_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) {
  return (uint16_t)s_app.state.total_exercises;
}

static void jump_draw_row_callback(GContext *ctx, const Layer *cell_layer,
                                   MenuIndex *cell_index, void *data) {
  int idx = cell_index->row;
  Exercise *ex = &s_app.state.exercises[idx];
  int done = s_app.state.completed_sets[idx];
  if (done > ex->target_sets) done = ex->target_sets;

  char subtitle[32];
  if (idx == s_app.state.curr_ex_idx)
    snprintf(subtitle, sizeof(subtitle), "Current - %d/%d done", done, ex->target_sets);
  else
    snprintf(subtitle, sizeof(subtitle), "%d/%d sets done", done, ex->target_sets);
  menu_cell_basic_draw(ctx, cell_layer, ex->name, subtitle, NULL);
}

static void jump_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  int target_idx = cell_index->row;
  window_stack_remove(s_app.ui.jump_window, false);
  jump_to_exercise(target_idx);
}

static void jump_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  s_app.ui.jump_menu_layer = menu_layer_create(bounds);
  menu_layer_set_callbacks(s_app.ui.jump_menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows = jump_get_num_rows_callback,
    .draw_row     = jump_draw_row_callback,
    .select_click = jump_select_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.jump_menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.jump_menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.jump_menu_layer, window);
  layer_add_child(w_layer, menu_layer_get_layer(s_app.ui.jump_menu_layer));
}

static void jump_window_unload(Window *window) {
  menu_layer_destroy(s_app.ui.jump_menu_layer);
  s_app.ui.jump_menu_layer = NULL; // FIX: Prevent dangling pointer
}

static void push_jump_window(void) {
  if (!s_app.ui.jump_window) {
    s_app.ui.jump_window = window_create();
    window_set_window_handlers(s_app.ui.jump_window,
      (WindowHandlers){ .load = jump_window_load, .unload = jump_window_unload });
  }
  window_set_background_color(s_app.ui.jump_window, get_bg_color());
  window_stack_push(s_app.ui.jump_window, true);
}

// ----------- Action Window -----------
static void action_start_callback(int index, void *ctx) {
  window_stack_remove(s_app.ui.action_window, false);
  start_workout_from_slot(s_app.storage.slot_to_edit);
}
static void action_inspect_callback(int index, void *ctx) { push_inspector_window(); }
static void action_edit_callback(int index, void *ctx) {
  s_app.storage.target_swap_slot = s_app.storage.slot_to_edit;
  push_confirm_window();
}
static void action_window_load(Window *window) {
  int num_items = 0;
  s_app.ui.action_menu_items[num_items++] = (SimpleMenuItem){ .title = "Start Workout",  .callback = action_start_callback };
  s_app.ui.action_menu_items[num_items++] = (SimpleMenuItem){ .title = "View Exercises", .callback = action_inspect_callback };
  s_app.ui.action_menu_items[num_items++] = (SimpleMenuItem){ .title = "Move / Delete",  .callback = action_edit_callback };
  s_app.ui.action_menu_sections[0] = (SimpleMenuSection){
    .title = s_app.storage.slot_names[s_app.storage.slot_to_edit],
    .num_items = num_items, .items = s_app.ui.action_menu_items,
  };
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_frame(w_layer);
  s_app.ui.action_menu_layer = simple_menu_layer_create(bounds, window, s_app.ui.action_menu_sections, 1, NULL);
  MenuLayer *internal = simple_menu_layer_get_menu_layer(s_app.ui.action_menu_layer);
  menu_layer_set_normal_colors(internal,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(internal, get_theme_color(), get_bg_color());
  layer_add_child(w_layer, simple_menu_layer_get_layer(s_app.ui.action_menu_layer));
}
static void action_window_unload(Window *window) { simple_menu_layer_destroy(s_app.ui.action_menu_layer); }
static void push_action_window(void) {
  if (!s_app.ui.action_window) {
    s_app.ui.action_window = window_create();
    window_set_window_handlers(s_app.ui.action_window,
      (WindowHandlers){ .load = action_window_load, .unload = action_window_unload });
  }
  window_set_background_color(s_app.ui.action_window, get_bg_color());
  window_stack_push(s_app.ui.action_window, true);
}

// ----------- Mega (Action Sheet) Window -----------
static void menu_var_callback(int index, void *ctx)       { push_variation_window(); }
static void menu_note_callback(int index, void *ctx) {
  if (s_app.state.curr_ex_idx < s_app.state.total_exercises &&
      s_app.state.exercises[s_app.state.curr_ex_idx].comment[0] != '\0') {
    trigger_manual_note_toast(); 
  } else {
    vibes_short_pulse();
  }
}
static void menu_add_set_callback(int index, void *ctx)   { window_stack_remove(s_app.ui.mega_window, false); add_extra_set(); }
static void menu_swap_callback(int index, void *ctx)      { window_stack_remove(s_app.ui.mega_window, false); swap_exercise(); }
static void menu_skip_callback(int index, void *ctx)      { window_stack_remove(s_app.ui.mega_window, false); perform_true_skip(); }
static void menu_finish_callback(int index, void *ctx)    { window_stack_remove(s_app.ui.mega_window, false); perform_finish_set(); }
static void menu_skip_set_callback(int index, void *ctx)  { window_stack_remove(s_app.ui.mega_window, false); perform_skip_set(); }
static void menu_jump_callback(int index, void *ctx)      { window_stack_remove(s_app.ui.mega_window, false); push_jump_window(); }
static void mega_window_load(Window *window) {
  int n = 0;
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Finish Set",             .subtitle = "Log & progress workout",    .callback = menu_finish_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Add Set",                .subtitle = "One more set of this exercise", .callback = menu_add_set_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "View Note",
    .subtitle = (s_app.state.curr_ex_idx < s_app.state.total_exercises &&
                 s_app.state.exercises[s_app.state.curr_ex_idx].comment[0] != '\0')
                ? s_app.state.exercises[s_app.state.curr_ex_idx].comment
                : "No note attached",
    .callback = menu_note_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Variations",              .subtitle = "Add a variation",               .callback = menu_var_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Do Later (Swap)",         .subtitle = "Swap with next exercise",        .callback = menu_swap_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Jump to Exercise",        .subtitle = "Go to any exercise in routine",  .callback = menu_jump_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Skip Set (Log 0)",        .subtitle = "Progress to next set",           .callback = menu_skip_set_callback };
  s_app.ui.mega_menu_items[n++] = (SimpleMenuItem){ .title = "Skip Exercise (Log 0)",   .subtitle = "Progress to next exercise",      .callback = menu_skip_callback };

  s_app.ui.mega_menu_sections[0] = (SimpleMenuSection){ .num_items = n, .items = s_app.ui.mega_menu_items };

  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_frame(w_layer);
  s_app.ui.mega_menu_layer = simple_menu_layer_create(bounds, window, s_app.ui.mega_menu_sections, 1, NULL);
  MenuLayer *internal = simple_menu_layer_get_menu_layer(s_app.ui.mega_menu_layer);
  menu_layer_set_normal_colors(internal,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(internal, get_theme_color(), get_bg_color());
  layer_add_child(w_layer, simple_menu_layer_get_layer(s_app.ui.mega_menu_layer));
}
static void mega_window_unload(Window *window) { simple_menu_layer_destroy(s_app.ui.mega_menu_layer); }
static void push_mega_window(void) {
  if (!s_app.ui.mega_window) {
    s_app.ui.mega_window = window_create();
    window_set_window_handlers(s_app.ui.mega_window,
      (WindowHandlers){ .load = mega_window_load, .unload = mega_window_unload });
  }
  window_set_background_color(s_app.ui.mega_window, get_bg_color());
  window_stack_push(s_app.ui.mega_window, true);
}

// ----------- Workout Window -----------
static void progress_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  if (s_app.state.total_workout_sets <= 0) return;

  int completed  = get_completed_sets();
  GColor track_color = is_dark_theme()
    ? PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack)
    : PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);

#if defined(PBL_ROUND)
  int angle_end  = TRIG_MAX_ANGLE * completed / s_app.state.total_workout_sets;
  int inset_margin = (bounds.size.h <= 180) ? 0 : 4;
  GRect inset_bounds = grect_inset(bounds, GEdgeInsets(inset_margin));
  graphics_context_set_fill_color(ctx, track_color);
  graphics_fill_radial(ctx, inset_bounds, GOvalScaleModeFitCircle, 6, 0, TRIG_MAX_ANGLE);
  graphics_context_set_fill_color(ctx, get_theme_color());
  graphics_fill_radial(ctx, inset_bounds, GOvalScaleModeFitCircle, 6, 0, angle_end);
#else
  graphics_context_set_fill_color(ctx, track_color);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  int width = (bounds.size.w * completed) / s_app.state.total_workout_sets;
  graphics_context_set_fill_color(ctx, get_theme_color());
  graphics_fill_rect(ctx, GRect(0, 0, width, bounds.size.h), 0, GCornerNone);
#endif
}

static void workout_bg_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_stroke_color(ctx, is_dark_theme()
    ? PBL_IF_COLOR_ELSE(GColorDarkGray, GColorWhite)
    : PBL_IF_COLOR_ELSE(GColorLightGray, GColorDarkGray));
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_line(ctx, GPoint(0, s_app.geom.line1_y), GPoint(bounds.size.w, s_app.geom.line1_y));
  graphics_draw_line(ctx, GPoint(0, s_app.geom.line2_y), GPoint(bounds.size.w, s_app.geom.line2_y));
}

static void rest_bg_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, get_bg_color());
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  graphics_context_set_stroke_color(ctx, is_dark_theme()
    ? PBL_IF_COLOR_ELSE(GColorDarkGray, GColorWhite)
    : PBL_IF_COLOR_ELSE(GColorLightGray, GColorDarkGray));
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_line(ctx, GPoint(0, 0), GPoint(bounds.size.w, 0));
}

static void highlight_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_stroke_color(ctx, get_theme_color());
  graphics_context_set_stroke_width(ctx, 4);
  graphics_draw_round_rect(ctx, grect_inset(bounds, GEdgeInsets(2)), 8);
}

static void box_anim_stopped_handler(Animation *animation, bool finished, void *context) {
  s_app.ui.box_anim = NULL;
}
static void rest_anim_stopped_handler(Animation *animation, bool finished, void *context) {
  s_app.ui.rest_anim = NULL;
  
  // Secretly update the background layers now that the overlay is fully covering them!
  if (s_app.state.is_resting) {
    update_workout_ui(false);
  }
}

// ----------- Note Toast Overlay -----------
#define NOTE_TOAST_TEXT_PADDING 0
#define NOTE_TOAST_ACCENT_H     4
#define NOTE_TOAST_H_TALL       32
#define NOTE_TOAST_H_SHORT      24
#define NOTE_TOAST_H_TALL_RND   36
#define NOTE_TOAST_H_SHORT_RND  28
#define NOTE_TOAST_ANIM_MS      200
#define NOTE_TOAST_DISMISS_MS_8   8000
#define NOTE_TOAST_DISMISS_MS_15 15000
#define NOTE_TOAST_DISMISS_MS_20 20000
#define NOTE_TOAST_SCROLL_MS    50
#define NOTE_TOAST_SCROLL_PAUSE 30  // ticks (~1.5s at 50ms)

static int note_toast_height(GRect bounds) {
#if defined(PBL_ROUND)
  return (bounds.size.h > 180) ? NOTE_TOAST_H_TALL_RND : NOTE_TOAST_H_SHORT_RND;
#else
  return (bounds.size.h > 180) ? NOTE_TOAST_H_TALL : NOTE_TOAST_H_SHORT;
#endif
}

static void note_toast_bg_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
}

static void note_toast_acc_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, get_theme_color());
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
}

static void note_toast_text_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_context_set_fill_color(ctx, GColorBlack);

  bool is_scrolling = (s_app.ui.note_toast_text_width > bounds.size.w);
  GTextAlignment align = is_scrolling ? GTextAlignmentLeft : GTextAlignmentCenter;

  // Use a fixed line-height estimate for 14pt BOLD (~17px) and center it,
  // biased 1px toward the top so the visible glyphs sit just above the geometric
  // center of the toast strip.
  int16_t line_h = 17;
  int16_t y_off = (bounds.size.h - line_h) / 2 - 1;
  if (y_off < 0) y_off = 0;
  if (y_off + line_h > bounds.size.h) y_off = bounds.size.h - line_h;

  GRect text_rect;
  if (is_scrolling) {
    // Scrolling: left-aligned in an extended rect so text can slide leftward
    text_rect = GRect(s_app.ui.note_toast_scroll_offset, y_off,
                      bounds.size.w + 200, bounds.size.h);
  } else {
    // Static: center-aligned within the text layer (which spans the full toast)
    text_rect = GRect(0, y_off, bounds.size.w, bounds.size.h);
  }

  graphics_draw_text(ctx, s_app.ui.note_toast_text, font, text_rect,
    GTextOverflowModeFill, align, NULL);
}

static void note_toast_anim_stopped_handler(Animation *animation, bool finished, void *context) {
  s_app.ui.note_toast_anim = NULL;
  if (!finished) return;
  // After slide-out completes, hide and mark not visible.
  if (!s_app.ui.note_toast_visible) {
    layer_set_hidden(s_app.ui.note_toast_layer, true);
  }
}

static void note_toast_dismiss_cb(void *ctx) {
  s_app.ui.note_toast_dismiss_timer = NULL;
  hide_note_toast(true);
}

static void update_note_toast_visibility(void) {
  // Centralised visibility/dismiss logic driven by SK_NOTE_TOAST.
  // Modes 0/1/2: auto-dismiss with 8/15/20s timer; suppressed during rest.
  // Mode 3:      permanent during active sets, hidden during rest.
  // Mode 4:      permanent during rest, hidden during active sets.
  // Mode 5:      permanent always.
  // Mode 6:      manual. replacing the note view window. note toast auto-dismisses after 8s.
  int mode = s_app.settings.note_toast_mode;
  if (mode < 0) mode = 0;
  if (mode > 6) mode = 6;

  if (s_app.ui.note_toast_dismiss_timer) {
    app_timer_cancel(s_app.ui.note_toast_dismiss_timer);
    s_app.ui.note_toast_dismiss_timer = NULL;
  }
  
  if (mode == 6) {
    hide_note_toast(false);
    return;
  }

  if (mode <= 2) {
    if (s_app.state.is_resting) {
      hide_note_toast(false);
      return;
    }
    show_note_toast();
    if (s_app.ui.note_toast_visible) {
      int dismiss_ms = (mode == 1) ? NOTE_TOAST_DISMISS_MS_15
                      : (mode == 2) ? NOTE_TOAST_DISMISS_MS_20
                      : NOTE_TOAST_DISMISS_MS_8;
      s_app.ui.note_toast_dismiss_timer = app_timer_register(dismiss_ms, note_toast_dismiss_cb, NULL);
    }
  } else if (mode == 3) {
    if (s_app.state.is_resting) hide_note_toast(false);
    else                        show_note_toast();
  } else if (mode == 4) {
    if (s_app.state.is_resting) show_note_toast();
    else                        hide_note_toast(false);
  } else {
    // mode == 5: always on (when the current exercise has a note)
    show_note_toast();
  }
}

static void trigger_manual_note_toast(void) {
  // 1. If the Mega Menu is open, safely remove it to reveal the workout window underneath
  if (s_app.ui.mega_window && window_is_loaded(s_app.ui.mega_window)) {
    window_stack_remove(s_app.ui.mega_window, true); 
  }

  // 2. Trigger the toast animation
  show_note_toast();
  
  // 3. Set the manual 8-second override timer
  if (s_app.ui.note_toast_visible) {
    if (s_app.ui.note_toast_dismiss_timer) {
      app_timer_cancel(s_app.ui.note_toast_dismiss_timer);
    }
    s_app.ui.note_toast_dismiss_timer = app_timer_register(NOTE_TOAST_DISMISS_MS_8, note_toast_dismiss_cb, NULL);
  }
}

static void note_toast_scroll_cb(void *ctx) {
  s_app.ui.note_toast_scroll_timer = NULL;
  if (!s_app.ui.note_toast_visible) return;

  if (s_app.ui.note_toast_scroll_pause_until > 0) {
    s_app.ui.note_toast_scroll_pause_until--;
    s_app.ui.note_toast_scroll_timer = app_timer_register(NOTE_TOAST_SCROLL_MS, note_toast_scroll_cb, NULL);
    return;
  }

  // We scroll the text leftward: x_offset becomes more negative each tick.
  // End condition: the right edge of the text has passed the left edge of the visible area.
  if (-s_app.ui.note_toast_scroll_offset >= s_app.ui.note_toast_text_width + NOTE_TOAST_TEXT_PADDING) {
    s_app.ui.note_toast_scroll_offset = NOTE_TOAST_TEXT_PADDING;
    s_app.ui.note_toast_scroll_pause_until = NOTE_TOAST_SCROLL_PAUSE;
  } else {
    s_app.ui.note_toast_scroll_offset -= 1;
  }

  layer_mark_dirty(s_app.ui.note_toast_text_layer);
  s_app.ui.note_toast_scroll_timer = app_timer_register(NOTE_TOAST_SCROLL_MS, note_toast_scroll_cb, NULL);
}

static void show_note_toast(void) {
  if (!s_app.ui.workout_window) return;
  if (!s_app.ui.note_toast_layer) return;  // created in workout_window_load
  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) return;
  // NOTE: Previously this function early-returned when is_resting was true.
  // That guard was correct under the old "toast only during active sets" design
  // but breaks SK_NOTE_TOAST modes 4 (Perm. Rest) and 5 (Perm. Both), which
  // intentionally want the toast visible during rest. Visibility-during-rest
  // is now decided per-mode by update_note_toast_visibility() before calling
  // this function, so this guard is no longer needed.

  Exercise *ex = &s_app.state.exercises[s_app.state.curr_ex_idx];
  if (ex->comment[0] == '\0') {
    hide_note_toast(false);
    return;
  }

  Layer *w_layer = window_get_root_layer(s_app.ui.workout_window);
  GRect bounds   = layer_get_bounds(w_layer);
  int toast_h   = note_toast_height(bounds);

  // Copy text + measure
  snprintf(s_app.ui.note_toast_text, sizeof(s_app.ui.note_toast_text), "%s", ex->comment);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  GSize text_size = graphics_text_layout_get_content_size(
    s_app.ui.note_toast_text, font, GRect(0, 0, 200, 40),
    GTextOverflowModeFill, GTextAlignmentLeft);
  s_app.ui.note_toast_text_width = text_size.w;

  // Animate the container from off-screen to on-screen.
  if (s_app.ui.note_toast_anim) {
    animation_unschedule(s_app.ui.note_toast_anim);
    s_app.ui.note_toast_anim = NULL;
  }
  // Cancel timers from any prior toast
  if (s_app.ui.note_toast_dismiss_timer) {
    app_timer_cancel(s_app.ui.note_toast_dismiss_timer);
    s_app.ui.note_toast_dismiss_timer = NULL;
  }
  if (s_app.ui.note_toast_scroll_timer) {
    app_timer_cancel(s_app.ui.note_toast_scroll_timer);
    s_app.ui.note_toast_scroll_timer = NULL;
  }

  s_app.ui.note_toast_scroll_offset = NOTE_TOAST_TEXT_PADDING;
  s_app.ui.note_toast_scroll_pause_until = 0;
  s_app.ui.note_toast_visible = true;
  layer_set_hidden(s_app.ui.note_toast_layer, false);
  layer_mark_dirty(s_app.ui.note_toast_text_layer);

  GRect on_screen  = GRect(0, bounds.size.h - toast_h, bounds.size.w, toast_h);
  GRect from_rect  = layer_get_frame(s_app.ui.note_toast_layer);
  layer_set_frame(s_app.ui.note_toast_layer, on_screen);

  PropertyAnimation *anim = property_animation_create_layer_frame(
    s_app.ui.note_toast_layer, &from_rect, &on_screen);
  s_app.ui.note_toast_anim = property_animation_get_animation(anim);
  animation_set_duration(s_app.ui.note_toast_anim, NOTE_TOAST_ANIM_MS);
  animation_set_curve(s_app.ui.note_toast_anim, AnimationCurveEaseInOut);
  animation_set_handlers(s_app.ui.note_toast_anim,
    (AnimationHandlers){ .stopped = note_toast_anim_stopped_handler }, NULL);
  animation_schedule(s_app.ui.note_toast_anim);

  // Auto-dismiss timer is scheduled by update_note_toast_visibility() so the
  // chosen SK_NOTE_TOAST mode can dictate the duration (8s/15s/20s) or omit
  // it entirely (persistent modes 3/4/5).

  // Schedule scroll if text is wider than visible area
  int16_t visible_w = layer_get_bounds(s_app.ui.note_toast_text_layer).size.w;
  if (s_app.ui.note_toast_text_width > visible_w) {
    s_app.ui.note_toast_scroll_pause_until = NOTE_TOAST_SCROLL_PAUSE;
    s_app.ui.note_toast_scroll_timer =
      app_timer_register(NOTE_TOAST_SCROLL_MS, note_toast_scroll_cb, NULL);
  }
}

static void hide_note_toast(bool animated) {
  if (!s_app.ui.note_toast_layer) return;
  if (!s_app.ui.note_toast_visible && !animated) return;
  if (!s_app.ui.note_toast_visible) {
    layer_set_hidden(s_app.ui.note_toast_layer, true);
    return;
  }

  if (s_app.ui.note_toast_dismiss_timer) {
    app_timer_cancel(s_app.ui.note_toast_dismiss_timer);
    s_app.ui.note_toast_dismiss_timer = NULL;
  }
  if (s_app.ui.note_toast_scroll_timer) {
    app_timer_cancel(s_app.ui.note_toast_scroll_timer);
    s_app.ui.note_toast_scroll_timer = NULL;
  }

  s_app.ui.note_toast_visible = false;
  s_app.ui.note_toast_text[0] = '\0';

  Layer *w_layer = window_get_root_layer(s_app.ui.workout_window);
  GRect bounds   = layer_get_bounds(w_layer);
  int toast_h   = note_toast_height(bounds);

  GRect off_screen = GRect(0, bounds.size.h, bounds.size.w, toast_h);
  GRect from_rect  = layer_get_frame(s_app.ui.note_toast_layer);

  if (!animated) {
    layer_set_frame(s_app.ui.note_toast_layer, off_screen);
    layer_set_hidden(s_app.ui.note_toast_layer, true);
    return;
  }

  if (s_app.ui.note_toast_anim) {
    animation_unschedule(s_app.ui.note_toast_anim);
    s_app.ui.note_toast_anim = NULL;
  }
  PropertyAnimation *anim = property_animation_create_layer_frame(
    s_app.ui.note_toast_layer, &from_rect, &off_screen);
  s_app.ui.note_toast_anim = property_animation_get_animation(anim);
  animation_set_duration(s_app.ui.note_toast_anim, NOTE_TOAST_ANIM_MS);
  animation_set_curve(s_app.ui.note_toast_anim, AnimationCurveEaseInOut);
  animation_set_handlers(s_app.ui.note_toast_anim,
    (AnimationHandlers){ .stopped = note_toast_anim_stopped_handler }, NULL);
  animation_schedule(s_app.ui.note_toast_anim);
}

static void animate_highlight_box(bool animated) {
  Layer *w_layer = window_get_root_layer(s_app.ui.workout_window);
  GRect bounds   = layer_get_bounds(w_layer);
  int half_w     = bounds.size.w / 2;
  bool is_tall   = (bounds.size.h > 180);

  int box_y_coord = s_app.geom.labels_y - (is_tall ? 4 : 2);
  int box_height  = (s_app.geom.target_y + 22) - box_y_coord + (is_tall ? 4 : 2);
  int offset_x    = 0;

#if defined(PBL_ROUND)
  if (bounds.size.h <= 180) {
    offset_x = 10; box_y_coord = s_app.geom.labels_y + 1;
    box_height = (s_app.geom.target_y + 25) - box_y_coord;
  } else { offset_x = 20; }
#endif

  bool is_bw = (s_app.state.curr_ex_idx < s_app.state.total_exercises)
               ? (s_app.state.exercises[s_app.state.curr_ex_idx].target_weight == 0) : false;
  int center_x;

  if (is_bw) {
    center_x = bounds.size.w / 2;
  } else {
    int left_center = (half_w / 2) + offset_x;
    int right_center = (half_w + (half_w / 2)) - offset_x;

    // Determine which side is Reps and which is Weight based on settings
    int reps_center = s_app.settings.swap_reps_weight ? right_center : left_center;
    int weight_center = s_app.settings.swap_reps_weight ? left_center : right_center;

    center_x = (s_app.state.edit_mode == 0) ? reps_center : weight_center;
  }

  int layer_w = s_app.geom.highlight_box_width + 8;
  GRect target_rect = GRect(center_x - (layer_w / 2), box_y_coord, layer_w, box_height);

  if (s_app.ui.box_anim) { animation_unschedule(s_app.ui.box_anim); s_app.ui.box_anim = NULL; }

  if (animated) {
    GRect current_rect = layer_get_frame(s_app.ui.highlight_layer);
    int current_x = current_rect.origin.x;
    int target_x  = target_rect.origin.x;

    if (current_x != target_x && current_rect.size.w > 0) {
      int direction = (target_x > current_x) ? 1 : -1;
      GRect overshoot_rect = target_rect;
      overshoot_rect.origin.x += (direction * 8);

      PropertyAnimation *anim1 = property_animation_create_layer_frame(s_app.ui.highlight_layer, &current_rect, &overshoot_rect);
      Animation *a1 = property_animation_get_animation(anim1);
      animation_set_duration(a1, 150);
      animation_set_curve(a1, AnimationCurveEaseOut);

      PropertyAnimation *anim2 = property_animation_create_layer_frame(s_app.ui.highlight_layer, &overshoot_rect, &target_rect);
      Animation *a2 = property_animation_get_animation(anim2);
      animation_set_duration(a2, 100);
      animation_set_curve(a2, AnimationCurveEaseInOut);

      s_app.ui.box_anim = animation_sequence_create(a1, a2, NULL);
    } else {
      PropertyAnimation *anim1 = property_animation_create_layer_frame(s_app.ui.highlight_layer, NULL, &target_rect);
      s_app.ui.box_anim = property_animation_get_animation(anim1);
      animation_set_duration(s_app.ui.box_anim, 200);
      animation_set_curve(s_app.ui.box_anim, AnimationCurveEaseOut);
    }
    animation_set_handlers(s_app.ui.box_anim, (AnimationHandlers){ .stopped = box_anim_stopped_handler }, NULL);
    animation_schedule(s_app.ui.box_anim);
  } else {
    layer_set_frame(s_app.ui.highlight_layer, target_rect);
  }
}

static void set_rest_overlay_state(bool is_resting, bool animated) {
  Layer *w_layer = window_get_root_layer(s_app.ui.workout_window);
  GRect bounds   = layer_get_bounds(w_layer);
  int rest_box_height = s_app.geom.line2_y - s_app.geom.line1_y;

  // Re-evaluate note-toast visibility whenever the rest state changes. Each
  // SK_NOTE_TOAST mode has different rules for resting vs. active sets.
  update_note_toast_visibility();

  GRect on_screen  = GRect(0, s_app.geom.line1_y, bounds.size.w, rest_box_height);
  GRect off_screen = GRect(0, bounds.size.h,       bounds.size.w, rest_box_height);
  GRect target_rect = is_resting ? on_screen : off_screen;

  if (animated) {
    if (is_resting) layer_set_hidden(s_app.ui.rest_overlay_layer, false);
    if (s_app.ui.rest_anim) { animation_unschedule(s_app.ui.rest_anim); s_app.ui.rest_anim = NULL; }

    PropertyAnimation *anim = property_animation_create_layer_frame(s_app.ui.rest_overlay_layer, NULL, &target_rect);
    s_app.ui.rest_anim = property_animation_get_animation(anim);
    animation_set_duration(s_app.ui.rest_anim, 300);
    animation_set_curve(s_app.ui.rest_anim, AnimationCurveEaseInOut);
    animation_set_handlers(s_app.ui.rest_anim, (AnimationHandlers){ .stopped = rest_anim_stopped_handler }, NULL);
    animation_schedule(s_app.ui.rest_anim);
  } else {
    layer_set_frame(s_app.ui.rest_overlay_layer, target_rect);
    if (!is_resting) layer_set_hidden(s_app.ui.rest_overlay_layer, true);
  }
}

static void update_workout_ui(bool animate_box) {
  if (s_app.state.curr_ex_idx >= s_app.state.total_exercises) return;

  Exercise *ex   = &s_app.state.exercises[s_app.state.curr_ex_idx];
  Layer *w_layer = window_get_root_layer(s_app.ui.workout_window);
  GRect bounds   = layer_get_bounds(w_layer);

  // 1. PRE-CALCULATE TARGETS (Needed for both background and Rest Overlay)
  int active_target_weight = ex->target_weight;
  int active_target_reps   = ex->target_reps;

  if (ex->modifier == 1 && (ex->current_set % 2 == 0)) {
    if (ex->target_weight == 0) {
        active_target_reps = ex->actual_reps[ex->current_set - 2];
        active_target_reps = (active_target_reps * (100 - s_app.settings.drop_set_pct)) / 100;
    } else {
        active_target_weight = ex->actual_weight[ex->current_set - 2];
        active_target_weight = (active_target_weight * (100 - s_app.settings.drop_set_pct)) / 100;
    }
  }

  // =====================================================================
  // 2. BACKGROUND UPDATES (Always runs first so the exercise
  // name/sets/reps/weight are fully rendered before the rest
  // overlay configures its prep screen on top.)
  // =====================================================================
  bool is_tall   = (bounds.size.h > 180);
  int name_len   = strlen(ex->name);

  if (is_tall) {
    if      (name_len > 14) text_layer_set_font(s_app.ui.exercise_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
    else if (name_len > 10) text_layer_set_font(s_app.ui.exercise_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
    else                    text_layer_set_font(s_app.ui.exercise_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD));
  } else {
    if (name_len > 10) text_layer_set_font(s_app.ui.exercise_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
    else               text_layer_set_font(s_app.ui.exercise_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  }
  text_layer_set_text(s_app.ui.exercise_layer, ex->name);

  static char next_buf[64];
  bool is_first_half  = (ex->modifier == 2 && s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises);
  bool is_second_half = (s_app.state.curr_ex_idx > 0 &&
                         s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 2);

  int giant_anchor = -1;
  int giant_pos    = 0;
  if (ex->modifier == 7 && s_app.state.curr_ex_idx + 2 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx;
    giant_pos    = 0;
  } else if (s_app.state.curr_ex_idx > 0 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 7 &&
             s_app.state.curr_ex_idx + 1 < s_app.state.total_exercises) {
    giant_anchor = s_app.state.curr_ex_idx - 1;
    giant_pos    = 1;
  } else if (s_app.state.curr_ex_idx >= 2 &&
             s_app.state.exercises[s_app.state.curr_ex_idx - 2].modifier == 7) {
    giant_anchor = s_app.state.curr_ex_idx - 2;
    giant_pos    = 2;
  }

  if (giant_anchor >= 0) {
    int anchor_current = s_app.state.exercises[giant_anchor].current_set;
    int anchor_target  = s_app.state.exercises[giant_anchor].target_sets;
    bool is_last_set = (giant_pos == 2) && (anchor_current >= anchor_target);
    int next_idx;
    if (is_last_set) {
      next_idx = find_next_incomplete_skip(s_app.state.curr_ex_idx);
    } else {
      next_idx = giant_anchor + ((giant_pos + 1) % 3);
    }
    if (next_idx >= 0) {
      snprintf(next_buf, sizeof(next_buf), "NEXT: %s", s_app.state.exercises[next_idx].name);
    } else {
      snprintf(next_buf, sizeof(next_buf), "NEXT: FINISH!");
    }
  } else if (is_first_half) {
    snprintf(next_buf, sizeof(next_buf), "NEXT: %s", s_app.state.exercises[s_app.state.curr_ex_idx + 1].name);
  } else if (is_second_half && ex->current_set < ex->target_sets) {
    snprintf(next_buf, sizeof(next_buf), "NEXT: %s", s_app.state.exercises[s_app.state.curr_ex_idx - 1].name);
  } else {
    // Normal exercise (mid or last set), or superset second half on its last
    // set: next is the earliest exercise still incomplete, ignoring the current
    // one (which is still being finished, or about to be completed).
    int next_idx = find_next_incomplete_skip(s_app.state.curr_ex_idx);
    if (next_idx >= 0) {
      snprintf(next_buf, sizeof(next_buf), "NEXT: %s", s_app.state.exercises[next_idx].name);
    } else {
      snprintf(next_buf, sizeof(next_buf), "NEXT: FINISH!");
    }
  }
  text_layer_set_text(s_app.ui.next_exercise_layer, next_buf);

  static char set_buf[32];
  if (ex->modifier == 1 && (ex->current_set % 2 == 0)) {
    snprintf(set_buf, sizeof(set_buf), "Set %d of %d (DROP)", ex->current_set, ex->target_sets);
  } else if (ex->modifier == 3) {
    snprintf(set_buf, sizeof(set_buf), "Set %d of %d (WARM)", ex->current_set, ex->target_sets);
  } else if (ex->modifier == 8) {
    // Count down: the arrow makes the direction obvious at a glance, next to
    // the Target value which stays where it is.
    snprintf(set_buf, sizeof(set_buf), "Set %d of %d (TIMED \xe2\x96\xbc)", ex->current_set, ex->target_sets);
  } else {
    snprintf(set_buf, sizeof(set_buf), "Set %d of %d", ex->current_set, ex->target_sets);
  }
  text_layer_set_text(s_app.ui.set_layer, set_buf);
  text_layer_set_text(s_app.ui.label_reps_layer, (ex->modifier == 6 || ex->modifier == 8) ? "Secs" : "Reps");

  static char t_reps_buf[32], t_weight_buf[32], reps_buf[16], weight_buf[16];
  snprintf(t_reps_buf,   sizeof(t_reps_buf),   "Target: %d", active_target_reps);
  // Count down shows the time left as mm:ss (at most a couple of minutes) and,
  // once the target is reached, the overtime as +mm:ss.
  if (ex->modifier == 8) {
    int secs  = (s_app.state.temp_reps < 0) ? -s_app.state.temp_reps : s_app.state.temp_reps;
    const char *sign = (s_app.state.temp_reps < 0) ? "+" : "";
    snprintf(reps_buf, sizeof(reps_buf), "%s%d:%02d", sign, secs / 60, secs % 60);
  } else {
    snprintf(reps_buf, sizeof(reps_buf), "%d", s_app.state.temp_reps);
  }
  snprintf(t_weight_buf, sizeof(t_weight_buf), "Target: %d", active_target_weight);
  snprintf(weight_buf,   sizeof(weight_buf),   "%d",          s_app.state.temp_weight);

  text_layer_set_text(s_app.ui.label_weight_layer,  s_app.settings.weight_unit_idx == 0 ? "Weight (kg)" : "Weight (lbs)");
  text_layer_set_text(s_app.ui.target_reps_layer,   t_reps_buf);
  text_layer_set_text(s_app.ui.target_weight_layer, t_weight_buf);
  text_layer_set_text(s_app.ui.actual_reps_layer,   reps_buf);
  text_layer_set_text(s_app.ui.actual_weight_layer, weight_buf);

  bool is_bw = (ex->target_weight == 0);
  layer_set_hidden(text_layer_get_layer(s_app.ui.label_weight_layer),  is_bw);
  layer_set_hidden(text_layer_get_layer(s_app.ui.actual_weight_layer), is_bw);
  layer_set_hidden(text_layer_get_layer(s_app.ui.target_weight_layer), is_bw);

  int offset_x = 0;
#if defined(PBL_ROUND)
  offset_x = (bounds.size.h <= 180) ? 10 : 20;
#endif
  int half_w = bounds.size.w / 2;

  // Determine physical X coordinates
  int left_x = offset_x;
  int right_x = half_w - offset_x;

  // Route Reps and Weight to Left/Right based on the user setting
  int reps_x = s_app.settings.swap_reps_weight ? right_x : left_x;
  int weight_x = s_app.settings.swap_reps_weight ? left_x : right_x;

  if (is_bw) {
    layer_set_frame(text_layer_get_layer(s_app.ui.label_reps_layer),  GRect(0, s_app.geom.labels_y, bounds.size.w, 20));
    layer_set_frame(text_layer_get_layer(s_app.ui.actual_reps_layer), GRect(0, s_app.geom.actual_y,  bounds.size.w, 40));
    layer_set_frame(text_layer_get_layer(s_app.ui.target_reps_layer), GRect(0, s_app.geom.target_y,  bounds.size.w, 22));
  } else {
    layer_set_frame(text_layer_get_layer(s_app.ui.label_reps_layer),  GRect(reps_x, s_app.geom.labels_y, half_w, 20));
    layer_set_frame(text_layer_get_layer(s_app.ui.actual_reps_layer), GRect(reps_x, s_app.geom.actual_y,  half_w, 40));
    layer_set_frame(text_layer_get_layer(s_app.ui.target_reps_layer), GRect(reps_x, s_app.geom.target_y,  half_w, 22));

    layer_set_frame(text_layer_get_layer(s_app.ui.label_weight_layer),  GRect(weight_x, s_app.geom.labels_y, half_w, 20));
    layer_set_frame(text_layer_get_layer(s_app.ui.actual_weight_layer), GRect(weight_x, s_app.geom.actual_y,  half_w, 40));
    layer_set_frame(text_layer_get_layer(s_app.ui.target_weight_layer), GRect(weight_x, s_app.geom.target_y,  half_w, 22));
  }

  GColor active_color   = get_theme_color();
  GColor inactive_color = is_dark_theme()
    ? PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite)
    : PBL_IF_COLOR_ELSE(GColorDarkGray,  GColorBlack);

  text_layer_set_text_color(s_app.ui.actual_reps_layer,   (s_app.state.edit_mode == 0) ? active_color   : inactive_color);
  text_layer_set_text_color(s_app.ui.actual_weight_layer, (s_app.state.edit_mode == 0) ? inactive_color : active_color);

  const char *label_str  = (s_app.state.edit_mode == 0) ? "Reps" : (s_app.settings.weight_unit_idx == 0 ? "Weight (kg)" : "Weight (lbs)");
  const char *actual_str = (s_app.state.edit_mode == 0) ? reps_buf   : weight_buf;
  const char *target_str = (s_app.state.edit_mode == 0) ? t_reps_buf : t_weight_buf;

  GRect measure_rect = GRect(0, 0, bounds.size.w, 40);
  GSize s1 = graphics_text_layout_get_content_size(label_str,  fonts_get_system_font(FONT_KEY_GOTHIC_14),      measure_rect, GTextOverflowModeFill, GTextAlignmentCenter);
  GSize s2 = graphics_text_layout_get_content_size(actual_str, fonts_get_system_font(FONT_KEY_BITHAM_30_BLACK), measure_rect, GTextOverflowModeFill, GTextAlignmentCenter);
  GSize s3 = graphics_text_layout_get_content_size(target_str, fonts_get_system_font(FONT_KEY_GOTHIC_18),       measure_rect, GTextOverflowModeFill, GTextAlignmentCenter);

  int max_w = s1.w;
  if (s2.w > max_w) max_w = s2.w;
  if (s3.w > max_w) max_w = s3.w;
  s_app.geom.highlight_box_width = max_w + 16;
  if (s_app.geom.highlight_box_width > half_w - 4) s_app.geom.highlight_box_width = half_w - 4;

  animate_highlight_box(animate_box);

  // Show/update note toast on exercise change. Visibility (auto-dismiss or
  // persistent) is governed by SK_NOTE_TOAST via update_note_toast_visibility.
  if (s_app.state.curr_ex_idx != s_app.state.note_toast_prev_ex_idx) {
    s_app.state.note_toast_prev_ex_idx = s_app.state.curr_ex_idx;
    update_note_toast_visibility();
  }
  // =====================================================================
  // 3. ALWAYS UPDATE REST OVERLAY (Configured after background so it
  // layers correctly over the fully rendered workout screen.)
  // =====================================================================
  text_layer_set_text_color(s_app.ui.rest_time_layer, get_theme_color());

  if (s_app.state.is_resting) {
    static char instant_rest_buf[16];
    if (s_app.settings.dynamic_hr_target > 0) {
      snprintf(instant_rest_buf, sizeof(instant_rest_buf), "--"); // Live HR will populate on the next tick
    } else {
      snprintf(instant_rest_buf, sizeof(instant_rest_buf), "%d", s_app.state.rest_seconds_remaining);
    }
    text_layer_set_text(s_app.ui.rest_time_layer, instant_rest_buf);

    // Dynamic layout adjustment for rest types
    // Ensure the timer is ALWAYS perfectly centered, full width
    GRect time_frame = layer_get_frame(text_layer_get_layer(s_app.ui.rest_time_layer));
    time_frame.origin.x = 0;
    time_frame.size.w = bounds.size.w;
    layer_set_frame(text_layer_get_layer(s_app.ui.rest_time_layer), time_frame);
    text_layer_set_text_alignment(s_app.ui.rest_time_layer, GTextAlignmentCenter);

    bool show_prep = false;

    // Evaluate if we should show the Prep weight based on the UPCOMING exercise
    if (s_app.state.curr_ex_idx < s_app.state.total_exercises) {
      // Detect if the upcoming exercise is part of a Superset (2) or Giant Set (7)
      bool is_linked = (ex->modifier == 2 || ex->modifier == 7) ||
                       (s_app.state.curr_ex_idx > 0 && (s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 2 || s_app.state.exercises[s_app.state.curr_ex_idx - 1].modifier == 7)) ||
                       (s_app.state.curr_ex_idx > 1 && s_app.state.exercises[s_app.state.curr_ex_idx - 2].modifier == 7);

      // Show Prep if it's the first set of ANY exercise, OR if we are constantly switching in a linked set
      if (ex->current_set == 1 || is_linked) {
        show_prep = true;
      }
    }

    if (show_prep) {
      // Define the "safe zone" dynamically for all screen sizes and shapes
      int timer_half_width = 28; 
      int dynamic_padding = bounds.size.w / 20; 
      int safe_start_x = (bounds.size.w / 2) + timer_half_width + dynamic_padding;
      int right_margin = PBL_IF_ROUND_ELSE(16, 2); 

      GRect prep_frame = layer_get_frame(text_layer_get_layer(s_app.ui.rest_prep_layer));
      prep_frame.origin.x = safe_start_x;
      prep_frame.size.w = bounds.size.w - safe_start_x - right_margin;
      
      layer_set_frame(text_layer_get_layer(s_app.ui.rest_prep_layer), prep_frame);
      text_layer_set_text_alignment(s_app.ui.rest_prep_layer, GTextAlignmentCenter);
      
      // Build and display prep text
      static char prep_buf[32];
      if (active_target_weight == 0) {
        snprintf(prep_buf, sizeof(prep_buf), "Prep:\nBW");
      } else {
        snprintf(prep_buf, sizeof(prep_buf), "Prep:\n%d%s", active_target_weight, s_app.settings.weight_unit_idx == 0 ? "kg" : "lb");
      }
      text_layer_set_text(s_app.ui.rest_prep_layer, prep_buf);
      layer_set_hidden(text_layer_get_layer(s_app.ui.rest_prep_layer), false);
      
    } else {
      // Regular set rest -> just hide the prep text
      layer_set_hidden(text_layer_get_layer(s_app.ui.rest_prep_layer), true);
    }
  }
}

static void wo_up_click(ClickRecognizerRef r, void *ctx) {
  if (s_app.state.is_resting) return;
  if (s_app.state.is_timed_active) return;
  if (s_app.state.edit_mode == 0) s_app.state.temp_reps++; else s_app.state.temp_weight++;
  update_workout_ui(false);
}
static void wo_down_click(ClickRecognizerRef r, void *ctx) {
  if (s_app.state.is_resting) return;
  if (s_app.state.edit_mode == 0 && s_app.state.curr_ex_idx < s_app.state.total_exercises &&
      s_app.state.exercises[s_app.state.curr_ex_idx].modifier == 8) {
    // Count down, timer running: shorten the set. Undoes overtime first and
    // never runs the remaining time below the point where the buzz would
    // fire again (that is, it stops at 1, not 0).
    if (s_app.state.is_timed_active && s_app.state.temp_reps > 1) {
      s_app.state.temp_reps--;
      update_workout_ui(false);
    }
    return;
  }
  if (s_app.state.is_timed_active) return;
  if (s_app.state.edit_mode == 0 && s_app.state.temp_reps   > 0) s_app.state.temp_reps--;
  else if (s_app.state.edit_mode == 1 && s_app.state.temp_weight > 0) s_app.state.temp_weight--;
  update_workout_ui(false);
}
static void wo_up_long_click(ClickRecognizerRef r, void *ctx)   { execute_shortcut(s_app.settings.shortcut_up); }
static void wo_down_long_click(ClickRecognizerRef r, void *ctx) { execute_shortcut(s_app.settings.shortcut_down); }

static void wo_select_short_click(ClickRecognizerRef r, void *ctx) {
  if (s_app.state.is_resting) { skip_rest(); return; }
  if (s_app.state.curr_ex_idx < s_app.state.total_exercises) {
    Exercise *xex = &s_app.state.exercises[s_app.state.curr_ex_idx];
    if (xex->modifier == 6) {
      s_app.state.is_timed_active = !s_app.state.is_timed_active;
    } else if (xex->modifier == 8) {
      // A running count-down is stopped first, and the set is recorded on the
      // elapsed time at that point (target - remaining, which is target +
      // overtime once past zero), so a set can never stay "running" into the
      // next one.
      if (s_app.state.is_timed_active) {
        s_app.state.is_timed_active = false;
        s_app.state.temp_reps = xex->target_reps - s_app.state.temp_reps;
        perform_finish_set();
        return;
      }
      s_app.state.is_timed_active = true;
      s_app.state.temp_reps = xex->target_reps;
    } else if (xex->target_weight == 0) {
      s_app.state.edit_mode = 0;
    } else {
      s_app.state.edit_mode = !s_app.state.edit_mode;
    }
  }
  update_workout_ui(true);
}
static void wo_select_long_click(ClickRecognizerRef r, void *ctx)   { execute_shortcut(s_app.settings.shortcut_select); }
static void wo_select_double_click(ClickRecognizerRef r, void *ctx) {
  if (s_app.state.is_resting) return;
  push_mega_window();
}
static void wo_back_click(ClickRecognizerRef r, void *ctx) {
  s_app.state.is_paused = true;
  push_exit_window();
}

static void wo_click_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP,   wo_up_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, wo_down_click);
  // FIX #12: long_press_ms is read at push time (window is recreated each session), so it is fresh
  window_long_click_subscribe(BUTTON_ID_UP,     s_app.settings.long_press_ms, wo_up_long_click,     NULL);
  window_long_click_subscribe(BUTTON_ID_DOWN,   s_app.settings.long_press_ms, wo_down_long_click,   NULL);
  window_single_click_subscribe(BUTTON_ID_SELECT, wo_select_short_click);
  window_multi_click_subscribe(BUTTON_ID_SELECT, 2, 2, 300, true, wo_select_double_click);
  window_long_click_subscribe(BUTTON_ID_SELECT, s_app.settings.long_press_ms, wo_select_long_click, NULL);
  window_single_click_subscribe(BUTTON_ID_BACK, wo_back_click);
}

static void workout_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds   = layer_get_bounds(w_layer);
  int half_w     = bounds.size.w / 2;
  bool is_tall   = (bounds.size.h > 180);

  int top_margin, set_y, offset_x = 0;

#if defined(PBL_ROUND)
  if (bounds.size.h <= 180) {
    s_app.geom.line1_y = 46; s_app.geom.line2_y = 140;
    top_margin = 16; offset_x = 10; set_y = s_app.geom.line1_y + 1;
    s_app.geom.labels_y = s_app.geom.line1_y + 23;
    s_app.geom.actual_y = s_app.geom.labels_y + 12;
    s_app.geom.target_y = s_app.geom.actual_y + 28;
  } else {
    s_app.geom.line1_y = 75; s_app.geom.line2_y = 205;
    top_margin = 25; offset_x = 20; set_y = s_app.geom.line1_y + 1;
    s_app.geom.labels_y = s_app.geom.line1_y + 36;
    s_app.geom.actual_y = s_app.geom.labels_y + 20;
    s_app.geom.target_y = s_app.geom.actual_y + 42;
  }
#else
  s_app.geom.line1_y = is_tall ? 60 : 48;
  s_app.geom.line2_y = is_tall ? 195 : 144;
  top_margin = is_tall ? 10 : 0;
  set_y = s_app.geom.line1_y + (is_tall ? 5 : 0);
  s_app.geom.labels_y = s_app.geom.line1_y + (is_tall ? 40 : 24);
  s_app.geom.actual_y = s_app.geom.labels_y + (is_tall ? 20 : 14);
  s_app.geom.target_y = s_app.geom.actual_y + (is_tall ? 36 : 30);
#endif

  s_app.ui.workout_bg_layer = layer_create(bounds);
  layer_set_update_proc(s_app.ui.workout_bg_layer, workout_bg_update_proc);
  layer_add_child(w_layer, s_app.ui.workout_bg_layer);

  s_app.ui.highlight_layer = layer_create(GRect(0, 0, 0, 0));
  layer_set_update_proc(s_app.ui.highlight_layer, highlight_update_proc);
  layer_add_child(w_layer, s_app.ui.highlight_layer);

#if defined(PBL_ROUND)
  if (bounds.size.h <= 180) {
    s_app.ui.exercise_layer      = build_text_layer(GRect(10, top_margin, bounds.size.w - 20, 32), FONT_KEY_GOTHIC_18_BOLD, PBL_IF_COLOR_ELSE(GColorCobaltBlue, GColorBlack), GTextAlignmentCenter, w_layer);
    s_app.ui.next_exercise_layer = build_text_layer(GRect(0, 0, 0, 0), FONT_KEY_GOTHIC_14, GColorClear, GTextAlignmentCenter, w_layer);
    s_app.ui.timer_layer         = build_text_layer(GRect(10, s_app.geom.line2_y + 2, 75, 24), FONT_KEY_GOTHIC_18_BOLD, GColorBlack, GTextAlignmentRight, w_layer);
    s_app.ui.clock_layer         = build_text_layer(GRect(95, s_app.geom.line2_y + 2, 75, 24), FONT_KEY_GOTHIC_18_BOLD, GColorBlack, GTextAlignmentLeft,  w_layer);
  } else {
    s_app.ui.next_exercise_layer = build_text_layer(GRect(10, top_margin,      bounds.size.w - 20, 20), FONT_KEY_GOTHIC_14,      GColorBlack, GTextAlignmentCenter, w_layer);
    s_app.ui.exercise_layer      = build_text_layer(GRect(10, top_margin + 17, bounds.size.w - 20, 32), FONT_KEY_GOTHIC_24_BOLD, PBL_IF_COLOR_ELSE(GColorCobaltBlue, GColorBlack), GTextAlignmentCenter, w_layer);
    s_app.ui.timer_layer         = build_text_layer(GRect(20,  s_app.geom.line2_y + 5, 105, 28), FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentRight, w_layer);
    s_app.ui.clock_layer         = build_text_layer(GRect(135, s_app.geom.line2_y + 5, 105, 28), FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentLeft,  w_layer);
  }
#else
  if (is_tall) {
    s_app.ui.exercise_layer      = build_text_layer(GRect(5, top_margin,      bounds.size.w - 10, 32), FONT_KEY_GOTHIC_28_BOLD, PBL_IF_COLOR_ELSE(GColorCobaltBlue, GColorBlack), GTextAlignmentLeft, w_layer);
    s_app.ui.next_exercise_layer = build_text_layer(GRect(5, top_margin + 28, bounds.size.w - 10, 20), FONT_KEY_GOTHIC_14,      GColorBlack, GTextAlignmentLeft, w_layer);
    s_app.ui.hr_layer            = build_text_layer(GRect(5,   s_app.geom.line2_y + 5, 70, 24), FONT_KEY_GOTHIC_18_BOLD, PBL_IF_COLOR_ELSE(GColorRed, GColorBlack), GTextAlignmentLeft, w_layer);
    s_app.ui.timer_layer         = build_text_layer(GRect(75,  s_app.geom.line2_y + 5, 50, 24), FONT_KEY_GOTHIC_18_BOLD, GColorBlack, GTextAlignmentCenter, w_layer);
    s_app.ui.clock_layer         = build_text_layer(GRect(125, s_app.geom.line2_y + 5, 70, 24), FONT_KEY_GOTHIC_18_BOLD, GColorBlack, GTextAlignmentRight,  w_layer);
  } else {
    s_app.ui.exercise_layer      = build_text_layer(GRect(2, 6,  bounds.size.w - 4, 28), FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentLeft, w_layer);
    s_app.ui.next_exercise_layer = build_text_layer(GRect(2, 28, bounds.size.w - 4, 20), FONT_KEY_GOTHIC_14,      GColorBlack, GTextAlignmentLeft, w_layer);
    s_app.ui.hr_layer            = build_text_layer(GRect(2,  s_app.geom.line2_y + 4, 52, 20), FONT_KEY_GOTHIC_14_BOLD, GColorBlack, GTextAlignmentLeft,   w_layer);
    s_app.ui.timer_layer         = build_text_layer(GRect(54, s_app.geom.line2_y + 4, 36, 20), FONT_KEY_GOTHIC_14_BOLD, GColorBlack, GTextAlignmentCenter, w_layer);
    s_app.ui.clock_layer         = build_text_layer(GRect(90, s_app.geom.line2_y + 4, 52, 20), FONT_KEY_GOTHIC_14_BOLD, GColorBlack, GTextAlignmentRight,  w_layer);
  }
#endif

  s_app.ui.set_layer           = build_text_layer(GRect(0, set_y,             bounds.size.w, 24), is_tall ? FONT_KEY_GOTHIC_24 : FONT_KEY_GOTHIC_18, GColorBlack, GTextAlignmentCenter, w_layer);
  s_app.ui.label_reps_layer    = build_text_layer(GRect(offset_x,             s_app.geom.labels_y, half_w, 20), FONT_KEY_GOTHIC_14, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack), GTextAlignmentCenter, w_layer);
  s_app.ui.label_weight_layer  = build_text_layer(GRect(half_w - offset_x,   s_app.geom.labels_y, half_w, 20), FONT_KEY_GOTHIC_14, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack), GTextAlignmentCenter, w_layer);
  s_app.ui.actual_reps_layer   = build_text_layer(GRect(offset_x,             s_app.geom.actual_y,  half_w, 40), FONT_KEY_BITHAM_30_BLACK, GColorBlack, GTextAlignmentCenter, w_layer);
  s_app.ui.actual_weight_layer = build_text_layer(GRect(half_w - offset_x,   s_app.geom.actual_y,  half_w, 40), FONT_KEY_BITHAM_30_BLACK, GColorBlack, GTextAlignmentCenter, w_layer);
  s_app.ui.target_reps_layer   = build_text_layer(GRect(offset_x,             s_app.geom.target_y,  half_w, 22), FONT_KEY_GOTHIC_18, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack), GTextAlignmentCenter, w_layer);
  s_app.ui.target_weight_layer = build_text_layer(GRect(half_w - offset_x,   s_app.geom.target_y,  half_w, 22), FONT_KEY_GOTHIC_18, PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack), GTextAlignmentCenter, w_layer);

  int rest_box_height = s_app.geom.line2_y - s_app.geom.line1_y;
  s_app.ui.rest_overlay_layer = layer_create(GRect(0, s_app.geom.line1_y, bounds.size.w, rest_box_height));
  layer_set_update_proc(s_app.ui.rest_overlay_layer, rest_bg_update_proc);

  int r_title_y, r_time_y, r_skip_y;
#if defined(PBL_ROUND)
  if (bounds.size.h <= 180) {
    r_title_y = (rest_box_height * 5)  / 100;
    r_time_y  = (rest_box_height * 30) / 100;
    r_skip_y  = (rest_box_height * 75) / 100;
  } else {
    r_title_y = 10; r_time_y = 45; r_skip_y = 105;
  }
#else
  r_title_y = is_tall ? 10 : 5;
  r_time_y  = is_tall ? 45 : 30;
  r_skip_y  = is_tall ? 100 : 75;
#endif

  s_app.ui.rest_title_layer = build_text_layer(GRect(0, r_title_y, bounds.size.w, 30),
    FONT_KEY_GOTHIC_24_BOLD, GColorBlack, GTextAlignmentCenter, s_app.ui.rest_overlay_layer);
  text_layer_set_text(s_app.ui.rest_title_layer, "REST");
  
  // The timer layer (starts full-width, centered)
  s_app.ui.rest_time_layer = build_text_layer(GRect(0, r_time_y, bounds.size.w, 45),
    FONT_KEY_BITHAM_42_BOLD, PBL_IF_COLOR_ELSE(GColorOrange, GColorBlack), GTextAlignmentCenter, s_app.ui.rest_overlay_layer);
    
  // The prep layer (dynamically scaled for large screens)
  bool is_large_screen = (bounds.size.w >= 200);
  const char *prep_font = is_large_screen ? FONT_KEY_GOTHIC_24_BOLD : FONT_KEY_GOTHIC_18_BOLD;
  int prep_h = is_large_screen ? 64 : 50;
  int prep_y_off = is_large_screen ? -2 : 2;

  s_app.ui.rest_prep_layer = build_text_layer(GRect(bounds.size.w / 2, r_time_y + prep_y_off, bounds.size.w / 2, prep_h),
    prep_font, GColorBlack, GTextAlignmentLeft, s_app.ui.rest_overlay_layer);
  layer_set_hidden(text_layer_get_layer(s_app.ui.rest_prep_layer), true);
  
  s_app.ui.rest_skip_layer = build_text_layer(GRect(0, r_skip_y, bounds.size.w, 20),
    FONT_KEY_GOTHIC_18, GColorBlack, GTextAlignmentCenter, s_app.ui.rest_overlay_layer);
  text_layer_set_text(s_app.ui.rest_skip_layer, "[Select] to Skip");

  layer_add_child(w_layer, s_app.ui.rest_overlay_layer);

  // ----------- Note Toast (bottom-anchored) -----------
  int toast_h = note_toast_height(bounds);
  int toast_w = bounds.size.w;
  int text_y  = NOTE_TOAST_ACCENT_H;
  int text_h  = toast_h - NOTE_TOAST_ACCENT_H;

  GRect toast_frame = GRect(0, bounds.size.h, toast_w, toast_h);  // start off-screen
  s_app.ui.note_toast_layer = layer_create(toast_frame);
  layer_set_clips(s_app.ui.note_toast_layer, true);
  layer_set_update_proc(s_app.ui.note_toast_layer, note_toast_bg_update_proc);
  layer_add_child(w_layer, s_app.ui.note_toast_layer);

  s_app.ui.note_toast_acc_layer = layer_create(
    GRect(0, 0, toast_w, NOTE_TOAST_ACCENT_H));
  layer_set_update_proc(s_app.ui.note_toast_acc_layer, note_toast_acc_update_proc);
  layer_add_child(s_app.ui.note_toast_layer, s_app.ui.note_toast_acc_layer);

  // Scrolling text container spans the full toast width
  s_app.ui.note_toast_text_layer = layer_create(GRect(0, text_y, toast_w, text_h));
  layer_set_clips(s_app.ui.note_toast_text_layer, true);
  layer_set_update_proc(s_app.ui.note_toast_text_layer, note_toast_text_update_proc);
  layer_add_child(s_app.ui.note_toast_layer, s_app.ui.note_toast_text_layer);

  s_app.ui.note_toast_text[0] = '\0';
  s_app.ui.note_toast_text_width = 0;
  s_app.ui.note_toast_scroll_offset = NOTE_TOAST_TEXT_PADDING;
  s_app.ui.note_toast_scroll_pause_until = 0;
  s_app.ui.note_toast_dismiss_timer = NULL;
  s_app.ui.note_toast_scroll_timer = NULL;
  s_app.ui.note_toast_anim = NULL;
  s_app.ui.note_toast_visible = false;
  s_app.state.note_toast_prev_ex_idx = -1;  // ensure first update_workout_ui shows toast if applicable

#if defined(PBL_ROUND)
  s_app.ui.progress_layer = layer_create(bounds);
#else
  s_app.ui.progress_layer = layer_create(GRect(0, 0, bounds.size.w, 6));
#endif
  layer_set_update_proc(s_app.ui.progress_layer, progress_update_proc);
  layer_add_child(w_layer, s_app.ui.progress_layer);

  s_app.state.edit_mode = (s_app.state.exercises[s_app.state.curr_ex_idx].target_weight == 0) ? 0 : s_app.settings.swap_reps_weight;
  s_app.state.cached_completed_sets = 0;

#if defined(PBL_HEALTH)
  {
    HealthServiceAccessibilityMask mask = health_service_metric_accessible(
      HealthMetricHeartRateBPM, time(NULL), time(NULL));
    s_app.state.hr_supported = !(mask & HealthServiceAccessibilityMaskNotSupported);
  }
#else
  s_app.state.hr_supported = false;
#endif

  s_app.state.is_24h = clock_is_24h_style();

  if (s_app.state.rest_seconds_remaining > 0) {
    s_app.state.is_resting = true;
    set_rest_overlay_state(true, false);
  } else {
    s_app.state.is_resting = false;
    layer_set_hidden(s_app.ui.rest_overlay_layer, true);
  }

  update_workout_ui(false);
  tick_timer_service_subscribe(SECOND_UNIT, tick_handler);
}

static void workout_window_unload(Window *window) {
  // FIX #10: unsubscribe here only handles abnormal exit (e.g. deinit while workout active).
  // Normal workout-end unsubscribes in summary_window_load.
  tick_timer_service_unsubscribe();

  if (s_app.ui.box_anim)  { animation_unschedule(s_app.ui.box_anim);  s_app.ui.box_anim  = NULL; }
  if (s_app.ui.rest_anim) { animation_unschedule(s_app.ui.rest_anim); s_app.ui.rest_anim = NULL; }
  if (s_app.ui.note_toast_anim) { animation_unschedule(s_app.ui.note_toast_anim); s_app.ui.note_toast_anim = NULL; }
  if (s_app.ui.note_toast_dismiss_timer) { app_timer_cancel(s_app.ui.note_toast_dismiss_timer); s_app.ui.note_toast_dismiss_timer = NULL; }
  if (s_app.ui.note_toast_scroll_timer)   { app_timer_cancel(s_app.ui.note_toast_scroll_timer);   s_app.ui.note_toast_scroll_timer   = NULL; }

  layer_destroy(s_app.ui.progress_layer);
  layer_destroy(s_app.ui.workout_bg_layer);
  text_layer_destroy(s_app.ui.timer_layer);
  text_layer_destroy(s_app.ui.clock_layer);
  text_layer_destroy(s_app.ui.exercise_layer);
  text_layer_destroy(s_app.ui.next_exercise_layer);
  text_layer_destroy(s_app.ui.set_layer);
  text_layer_destroy(s_app.ui.label_reps_layer);
  text_layer_destroy(s_app.ui.label_weight_layer);
  text_layer_destroy(s_app.ui.target_reps_layer);
  text_layer_destroy(s_app.ui.target_weight_layer);
  text_layer_destroy(s_app.ui.actual_reps_layer);
  text_layer_destroy(s_app.ui.actual_weight_layer);
#if !defined(PBL_ROUND)
  text_layer_destroy(s_app.ui.hr_layer);
#endif
  layer_destroy(s_app.ui.rest_overlay_layer);
  text_layer_destroy(s_app.ui.rest_title_layer);
  text_layer_destroy(s_app.ui.rest_time_layer);
  text_layer_destroy(s_app.ui.rest_prep_layer);
  text_layer_destroy(s_app.ui.rest_skip_layer);
  layer_destroy(s_app.ui.highlight_layer);
  layer_destroy(s_app.ui.note_toast_text_layer);
  layer_destroy(s_app.ui.note_toast_acc_layer);
  layer_destroy(s_app.ui.note_toast_layer);
}

static void push_workout_window(void) {
  if (!s_app.ui.workout_window) {
    s_app.ui.workout_window = window_create();
    window_set_click_config_provider(s_app.ui.workout_window, wo_click_provider);
    window_set_window_handlers(s_app.ui.workout_window,
      (WindowHandlers){ .load = workout_window_load, .unload = workout_window_unload });
  }
  window_set_background_color(s_app.ui.workout_window, get_bg_color());
  window_stack_push(s_app.ui.workout_window, true);
}

// ----------- Main Menu Window -----------
static uint16_t menu_get_num_rows_callback(MenuLayer *ml, uint16_t section, void *data) {
  int rows = s_app.storage.active_slots;
  if (s_app.state.has_resume)              rows++;
  if (s_app.storage.active_slots < MAX_SLOTS) rows++;
  rows++; // Settings row
  return (uint16_t)rows;
}

static void menu_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data) {
  int i = cell_index->row;
  if (s_app.state.has_resume) {
    if (i == 0) { menu_cell_basic_draw(ctx, cell_layer, "Resume Workout", "Continue where you left off", NULL); return; }
    i--;
  }
  if (i < s_app.storage.active_slots) {
    static char subtitle[32];
    if (s_app.storage.last_completed[i] > 0) {
      char relative[16];
      format_relative_time(relative, sizeof(relative), s_app.storage.last_completed[i]);
      snprintf(subtitle, sizeof(subtitle), "%d ex • %s", s_app.storage.slot_counts[i], relative);
    } else {
      snprintf(subtitle, sizeof(subtitle), "%d exercises", s_app.storage.slot_counts[i]);
    }
    menu_cell_basic_draw(ctx, cell_layer, s_app.storage.slot_names[i], subtitle, NULL);
  } else if (i == s_app.storage.active_slots && s_app.storage.active_slots < MAX_SLOTS) {
    menu_cell_basic_draw(ctx, cell_layer, "Add New Routine", "Send to save here", NULL);
  } else {
    menu_cell_basic_draw(ctx, cell_layer, "Settings", "Timers, Units, & Themes", NULL);
  }
}

static void start_workout_from_slot(int slot_idx) {
  s_app.state.current_slot = slot_idx;

  RoutineHeader header;
  persist_read_data(STORAGE_KEY_BASE + slot_idx, &header, sizeof(RoutineHeader));
  snprintf(s_app.state.routine_name, sizeof(s_app.state.routine_name), "%s", header.name);
  s_app.state.total_exercises = header.total_exercises;

  s_app.state.total_workout_sets = 0;
  for (int j = 0; j < s_app.state.total_exercises; j++) {
    persist_read_data(ROUTINE_EX_BASE + (slot_idx * MAX_EXERCISES) + j, &s_app.state.exercises[j], sizeof(Exercise));
    s_app.state.exercises[j].current_set = 1;
    s_app.state.exercises[j].session_extra_sets = 0;   // session-only, never inherited
    s_app.state.completed_sets[j] = 0;
    s_app.state.total_workout_sets += s_app.state.exercises[j].target_sets;
    
    for(int s = 0; s < 10; s++) {
      s_app.state.exercises[j].actual_reps[s] = 0;
      s_app.state.exercises[j].actual_weight[s] = 0;
    }
  }

  s_app.state.curr_ex_idx = 0;
  s_app.state.workout_sec = 0;
  s_app.state.peak_hr     = 0;
  s_app.state.total_hr    = 0;
  s_app.state.hr_samples  = 0;

  reset_all_set_hr();

  init_temp_values(&s_app.state.exercises[0]);

  s_app.state.is_resting              = false;
  s_app.state.rest_seconds_remaining  = 0;
  s_app.state.active                  = true;

  s_app.state.last_workout_sec = persist_exists(GHOST_KEY_BASE + slot_idx)
                                  ? persist_read_int(GHOST_KEY_BASE + slot_idx) : 0;

  // FIX #12: destroy old workout window so wo_click_provider re-reads long_press_ms on next push
  if (s_app.ui.workout_window) { window_destroy(s_app.ui.workout_window); s_app.ui.workout_window = NULL; }

  push_workout_window();
}

static void menu_select_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  int i = cell_index->row;
  if (s_app.state.has_resume) {
    if (i == 0) {
      ActiveState state;
      persist_read_data(ACTIVE_STATE_KEY, &state, sizeof(state));
      s_app.state.total_exercises     = state.total_exercises;
      s_app.state.total_workout_sets  = state.total_workout_sets;
      s_app.state.curr_ex_idx         = state.curr_ex_idx;
      s_app.state.workout_sec         = state.workout_sec;
      s_app.state.current_slot        = state.current_slot;
      s_app.state.peak_hr             = state.peak_hr;
      s_app.state.total_hr            = state.total_hr;
      s_app.state.hr_samples          = state.hr_samples;
      // FIX #2: safe strncpy with explicit null termination
      strncpy(s_app.state.routine_name, state.routine_name, sizeof(s_app.state.routine_name) - 1);
      s_app.state.routine_name[sizeof(s_app.state.routine_name) - 1] = '\0';

      for (int j = 0; j < s_app.state.total_exercises; j++)
        persist_read_data(ACTIVE_EX_BASE + j, &s_app.state.exercises[j], sizeof(Exercise));

      // Per-set HR and the session HR series are ephemeral (not persisted),
      // so a resumed workout restarts them fresh.
      reset_all_set_hr();

      // v1 resume: rebuild the jump-safe completion tracker using the same
      // watermark estimate the old get_completed_sets() relied on. Live play
      // then maintains it exactly.
      for (int j = 0; j < s_app.state.total_exercises; j++) {
        if (j < s_app.state.curr_ex_idx)
          s_app.state.completed_sets[j] = s_app.state.exercises[j].target_sets;
        else if (j == s_app.state.curr_ex_idx)
          s_app.state.completed_sets[j] = s_app.state.exercises[j].current_set - 1;
        else
          s_app.state.completed_sets[j] = 0;
      }

      s_app.state.active     = true;
      s_app.state.has_resume = false;
      persist_delete(ACTIVE_STATE_KEY);

      s_app.state.is_resting             = false;
      s_app.state.rest_seconds_remaining = 0;

      init_temp_values(&s_app.state.exercises[s_app.state.curr_ex_idx]);

      s_app.state.last_workout_sec = persist_exists(GHOST_KEY_BASE + s_app.state.current_slot)
                                      ? persist_read_int(GHOST_KEY_BASE + s_app.state.current_slot) : 0;

      menu_layer_reload_data(s_app.ui.menu_layer);
      push_workout_window();
      return;
    }
    i--;
  }

  if      (i < s_app.storage.active_slots) start_workout_from_slot(i);
  else if (i == s_app.storage.active_slots && s_app.storage.active_slots < MAX_SLOTS) {
    snprintf(s_shared_text_buffer, sizeof(s_shared_text_buffer), "Empty Slot\n\nOpen this app's settings on your phone to send a routine here.");
    push_help_window();
  }
  else push_settings_window();
}

static void menu_select_long_callback(MenuLayer *ml, MenuIndex *cell_index, void *data) {
  int i = cell_index->row;
  if (s_app.state.has_resume) {
    if (i == 0) return;
    i--;
  }
  if (i < s_app.storage.active_slots) {
    s_app.storage.slot_to_edit = i;
    push_action_window();
  }
}

static void main_window_load(Window *window) {
  Layer *window_layer = window_get_root_layer(window);
  GRect bounds        = layer_get_bounds(window_layer);

  s_app.ui.main_header_bg = layer_create(GRect(0, 0, bounds.size.w, 40));
  layer_set_update_proc(s_app.ui.main_header_bg, header_bg_update_proc);
  layer_add_child(window_layer, s_app.ui.main_header_bg);

  s_app.ui.main_header_text = build_text_layer(GRect(0, 6, bounds.size.w, 30),
    FONT_KEY_GOTHIC_24_BOLD, GColorWhite, GTextAlignmentCenter, s_app.ui.main_header_bg);
  text_layer_set_text(s_app.ui.main_header_text, "Select Routine");

  s_app.ui.menu_layer = menu_layer_create(GRect(0, 40, bounds.size.w, bounds.size.h - 40));
  // A routine save can land while another window is on top (the user is often
  // sitting in Settings when the phone finishes a sync), so the directory has to
  // be read here rather than only in init().
  refresh_directory();
  menu_layer_set_callbacks(s_app.ui.menu_layer, NULL, (MenuLayerCallbacks){
    .get_num_rows      = menu_get_num_rows_callback,
    .draw_row          = menu_draw_row_callback,
    .select_click      = menu_select_callback,
    .select_long_click = menu_select_long_callback,
  });
  menu_layer_set_normal_colors(s_app.ui.menu_layer,    get_bg_color(), get_text_color());
  menu_layer_set_highlight_colors(s_app.ui.menu_layer, get_theme_color(), get_bg_color());
  menu_layer_set_click_config_onto_window(s_app.ui.menu_layer, window);

  if (s_app.storage.active_slots > 0) {
    int next_slot = s_app.settings.last_routine_slot + 1;
    if (next_slot >= s_app.storage.active_slots) next_slot = 0;
    // Routine rows shift down by one when the Resume row is shown
    int row = next_slot + (s_app.state.has_resume ? 1 : 0);
    menu_layer_set_selected_index(s_app.ui.menu_layer, MenuIndex(0, row), MenuRowAlignCenter, false);
  }
  layer_add_child(window_layer, menu_layer_get_layer(s_app.ui.menu_layer));
}

static void main_window_unload(Window *window) {
  text_layer_destroy(s_app.ui.main_header_text);
  layer_destroy(s_app.ui.main_header_bg);
  menu_layer_destroy(s_app.ui.menu_layer);
}

// ----------- Number Picker Window -----------
static void update_timer_edit_ui(void) {
  static char val_buf[16];
  snprintf(val_buf, sizeof(val_buf), "%d:%02d", s_timer_edit_val / 60, s_timer_edit_val % 60);
  text_layer_set_text(s_timer_value_layer, val_buf);
}

static void timer_edit_up_click(ClickRecognizerRef r, void *ctx) {
  s_timer_edit_val += 5; // Increment by 5 seconds
  if (s_timer_edit_val > 600) s_timer_edit_val = 600; // Cap at 10 minutes
  update_timer_edit_ui();
}

static void timer_edit_down_click(ClickRecognizerRef r, void *ctx) {
  if (s_timer_edit_val >= 5) s_timer_edit_val -= 5;
  update_timer_edit_ui();
}

static void timer_edit_select_click(ClickRecognizerRef r, void *ctx) {
  // Save to the correct setting based on the row they clicked
  switch (s_timer_edit_row) {
    case 0: s_app.settings.set_rest_sec   = s_timer_edit_val; save_setting(SK_SET_REST, s_timer_edit_val); break;
    case 1: s_app.settings.ex_rest_sec    = s_timer_edit_val; save_setting(SK_EX_REST, s_timer_edit_val); break;
    case 2: s_app.settings.super_rest_sec = s_timer_edit_val; save_setting(SK_SUPER_REST, s_timer_edit_val); break;
    case 3: s_app.settings.drop_rest_sec  = s_timer_edit_val; save_setting(SK_DROP_REST, s_timer_edit_val); break;
  }
  vibes_short_pulse();
  menu_layer_reload_data(s_app.ui.settings_menu_layer);
  window_stack_pop(true);
}

static void timer_edit_click_provider(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_UP, timer_edit_up_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, timer_edit_down_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, timer_edit_select_click);
  // Add repeating clicks so they can hold the button down to scroll fast!
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 100, timer_edit_up_click);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 100, timer_edit_down_click);
}

static void timer_edit_window_load(Window *window) {
  Layer *w_layer = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(w_layer);

  static char title_buf[32];
  if (s_timer_edit_row == 0) snprintf(title_buf, sizeof(title_buf), "Set Rest");
  else if (s_timer_edit_row == 1) snprintf(title_buf, sizeof(title_buf), "Exercise Rest");
  else if (s_timer_edit_row == 2) snprintf(title_buf, sizeof(title_buf), "Super Rest");
  else snprintf(title_buf, sizeof(title_buf), "Drop Rest");

  s_timer_title_layer = build_text_layer(GRect(0, 20, bounds.size.w, 30), FONT_KEY_GOTHIC_24_BOLD, get_text_color(), GTextAlignmentCenter, w_layer);
  text_layer_set_text(s_timer_title_layer, title_buf);

  s_timer_value_layer = build_text_layer(GRect(0, bounds.size.h / 2 - 25, bounds.size.w, 50), FONT_KEY_BITHAM_42_BOLD, get_theme_color(), GTextAlignmentCenter, w_layer);
  
  s_timer_hints_layer = build_text_layer(GRect(0, bounds.size.h - 40, bounds.size.w, 40), FONT_KEY_GOTHIC_14, get_text_color(), GTextAlignmentCenter, w_layer);
  text_layer_set_text(s_timer_hints_layer, "[Up/Down] Adjust\n[Select] Save");

  update_timer_edit_ui();
}

static void timer_edit_window_unload(Window *window) {
  text_layer_destroy(s_timer_title_layer);
  text_layer_destroy(s_timer_value_layer);
  text_layer_destroy(s_timer_hints_layer);
}

static void push_timer_edit_window(void) {
  if (!s_timer_edit_window) {
    s_timer_edit_window = window_create();
    window_set_click_config_provider(s_timer_edit_window, timer_edit_click_provider);
    window_set_window_handlers(s_timer_edit_window, (WindowHandlers){ .load = timer_edit_window_load, .unload = timer_edit_window_unload });
  }
  window_set_background_color(s_timer_edit_window, get_bg_color());
  window_stack_push(s_timer_edit_window, true);
}

// ========================================================================= //
//                     9b. WIRE PROTOCOL (v7.0.0)                            //
// ------------------------------------------------------------------------- //
// '<VER>|<TYPE>|<id>|<seq>/<total>|<body>'                                  //
//                                                                           //
// Outbound: split into PROTO_CHUNK_PAYLOAD-sized chunks, each sent as its   //
// own PROTO_MESSAGE. The receiver reassembles and replies PROTO_ACK; a      //
// failure replies a NAK id, and the sender retries up to PROTO_MAX_RETRIES. //
// Inbound: chunk reassembly happens here, then the completed body is        //
// dispatched to the same handlers the legacy keys use.                      //
//                                                                           //
// Session-only data (added sets, swaps, variations, actuals) stays on the   //
// watch. Routine DEFINITIONS never travel watch -> phone in v7: the only    //
// routine-shaped message the watch emits is a 'P' progression delta.        //
// ========================================================================= //

// Outbound state. The body being sent lives in the shared sync arena (see
// ARENA_SIZE): a report is only ever sent while no library sync is running.
#define s_proto_out_buf  s_sync_buf
static char s_proto_out_id[8] = "0";
static uint16_t s_proto_out_seq = 0;
static uint16_t s_proto_out_total = 0;
static int  s_proto_retries = 0;
static char s_proto_out_type = 0;
static uint16_t s_proto_next_id = 1;

// 1 while the current outbound transfer is a workout report (so a DONE/ACK
// clears the staged copy instead of leaving it to be resent forever).
static bool s_proto_out_is_report = false;

// ---- message-sequence numbers ----------------------------------------- //
// The library is versioned by two counters the phone bumps and the watch
// remembers — `seq` on every send, `epoch` when the user presses Save. Together
// they let both sides tell a stale message from a fresh one without any
// timeout, retransmit timer or staging buffer.
//
// The durable record of what the watch holds is SYNC_SEQ_PHONE_KEY plus
// SYNC_EPOCH_ACK_KEY; the phone compares its own (librarySeq, libraryEpoch)
// against them to decide whether anything is missing.
static uint32_t s_seq_phone   = 0;

// 1 when the last library the phone offered could not be applied because it is
// larger than this watch can hold. Reported in HELLO so the phone can stop
// resending it and tell the user, instead of looping silently forever.
static bool s_sync_failed = false;

// Inbound reassembly state (the buffer itself is the head of the sync arena).
#define s_proto_in_buf   s_sync_buf
static int  s_proto_in_len = 0;
static uint16_t s_proto_in_expected = 0;
static uint16_t s_proto_in_got = 0;
static char s_proto_in_id[8] = "0";
static char s_proto_in_type = 0;

// v7.0.4: id of the library chunk currently being acknowledged. Kept separately
// from s_proto_in_id because that one is rewritten by the next envelope header
// even when the chunk is rejected, so ACKing with it would acknowledge a chunk
// we never accepted.
static char s_proto_ack_id[8] = "0";

// v7.0.4: ids we have already ACKed but did not apply (stale sequence, refused
// payload, out-of-order chunk). A retransmit of such a chunk is ACKed again
// instead of being dropped silently: the sender's success callback is what
// advances its queue, so a chunk that is never ACKed wedges the whole transfer
// on the phone for the rest of its life.
#define PROTO_HANDLED_MAX 8
static char s_proto_handled[PROTO_HANDLED_MAX][8];

static void proto_mark_handled(const char *id) {
  if (!id || !id[0]) return;
  for (int i = 0; i < PROTO_HANDLED_MAX; i++) {
    if (strcmp(s_proto_handled[i], id) == 0) return;
  }
  // Ring: the oldest slot is overwritten once full. An id only has to be
  // remembered until its transfer times out, which is a few seconds.
  static int next = 0;
  snprintf(s_proto_handled[next], sizeof(s_proto_handled[next]), "%s", id);
  next = (next + 1) % PROTO_HANDLED_MAX;
}

static bool proto_was_handled(const char *id) {
  if (!id || !id[0]) return false;
  for (int i = 0; i < PROTO_HANDLED_MAX; i++) {
    if (s_proto_handled[i][0] && strcmp(s_proto_handled[i], id) == 0) return true;
  }
  return false;
}

// Pointer to the live export buffer that staging copies from.
// (Declared near the top so summary_window_load can assign it.)

// ---- versioning -------------------------------------------------------- //
static void proto_note_version(int ver) {
  int known = persist_exists(PROTO_VERSION_KEY) ? persist_read_int(PROTO_VERSION_KEY) : 0;
  if (ver > known) persist_write_int(PROTO_VERSION_KEY, ver);
}

// A peer speaking a newer protocol than us is refused loudly instead of being
// fed a payload we would mis-parse.
static bool proto_version_ok(int ver) {
  return ver >= 1 && ver <= PROTO_VERSION;
}

static void proto_fail_visible(const char *msg) {
  if (s_app.ui.sum_info_layer) text_layer_set_text(s_app.ui.sum_info_layer, msg);
}

// ---- outbound ---------------------------------------------------------- //

// Send chunk `s_proto_out_seq` of the current transfer. Every chunk is a
// complete, self-contained message, so losing one only costs that chunk.
static void proto_send_chunk(void) {
  if (s_proto_out_seq >= s_proto_out_total) return;

  // 'VER|T|id|seq/total|' header is at most ~24 chars; 64 is generous headroom
  // for the body so the snprintf below can never truncate mid-envelope.
  static char msg[PROTO_CHUNK_PAYLOAD + 64];
  int body_len  = (int)strlen(s_proto_out_buf);
  int body_off  = (int)s_proto_out_seq * PROTO_CHUNK_PAYLOAD;
  if (body_off < 0 || body_off > body_len) { s_proto_out_total = 0; return; }
  int remaining = body_len - body_off;
  int take = (remaining > PROTO_CHUNK_PAYLOAD) ? PROTO_CHUNK_PAYLOAD : remaining;

  snprintf(msg, sizeof(msg), "%d|%c|%s|%u/%u|%.*s",
           PROTO_VERSION, s_proto_out_type, s_proto_out_id,
           (unsigned)(s_proto_out_seq + 1), (unsigned)s_proto_out_total,
           take, s_proto_out_buf + body_off);

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) {
    proto_fail_visible("Sync Failed.\nCheck Bluetooth.");
    return;
  }
  dict_write_cstring(iter, MESSAGE_KEY_PROTO_MESSAGE, msg);
  app_message_outbox_send();
}

// Start a new outbound transfer of `body` with the given type.
static void proto_send(const char *type, const char *body) {
  if (!body) body = "";

  size_t body_len = strlen(body);
  if (body_len > sizeof(s_proto_out_buf) - 1) body_len = sizeof(s_proto_out_buf) - 1;

  // Copy into our own buffer: callers often pass a window into state that can
  // change while the transfer is in flight.
  memcpy(s_proto_out_buf, body, body_len);
  s_proto_out_buf[body_len] = '\0';

  int chunks = (int)((body_len + PROTO_CHUNK_PAYLOAD - 1) / PROTO_CHUNK_PAYLOAD);
  if (chunks <= 0) chunks = 1;
  if (chunks > PROTO_MAX_CHUNKS) chunks = PROTO_MAX_CHUNKS;   // bounded by EXPORT_BUF_SIZE

  s_proto_out_type  = type[0];
  s_proto_out_total = (uint16_t)chunks;
  s_proto_out_seq   = 0;
  s_proto_retries   = 0;
  snprintf(s_proto_out_id, sizeof(s_proto_out_id), "%u", (unsigned)s_proto_next_id++);
  if (s_proto_next_id == 0) s_proto_next_id = 1;

  proto_send_chunk();
}

static void proto_send_ack(const char *id) {
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) return;
  dict_write_cstring(iter, MESSAGE_KEY_PROTO_ACK, id ? id : "0");
  app_message_outbox_send();
}

// HELLO: "here is the library state I hold". The only out-of-band message the
// watch sends besides reports; the phone compares it with its own state and
// decides whether to resend the library. Idempotent, so it is safe to send on
// every opportunity (boot, reconnect, after any transfer).
//
// SYNC_FLAGS is non-zero when the phone's last library could not be applied at
// all (it did not fit), which is the one case where resending is pointless.
static void proto_send_hello(void) {
  int32_t have_seq   = persist_exists(SYNC_SEQ_PHONE_KEY)
                       ? persist_read_int(SYNC_SEQ_PHONE_KEY) : 0;
  int32_t have_epoch = persist_exists(SYNC_EPOCH_ACK_KEY)
                       ? persist_read_int(SYNC_EPOCH_ACK_KEY) : 0;

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) return;
  dict_write_int32(iter, MESSAGE_KEY_SYNC_SEQUENCE, have_seq);
  dict_write_int32(iter, MESSAGE_KEY_SYNC_EPOCH,    have_epoch);
  if (s_sync_failed) dict_write_int32(iter, MESSAGE_KEY_SYNC_FLAGS, 1);
  app_message_outbox_send();
}

// Report "I could not take that library" immediately (no user action needed),
// quoting the phone's own sequence numbers so it can mark them as handled.
static void proto_send_health(void) {
  if (!s_sync_failed) return;

  // Adopt the offered numbers as "seen" without changing the library: the
  // phone then sees a match, stops resending, and shows the warning itself.
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) return;
  dict_write_int32(iter, MESSAGE_KEY_SYNC_SEQUENCE,
                   persist_exists(SYNC_SEQ_PHONE_KEY) ? persist_read_int(SYNC_SEQ_PHONE_KEY) : 0);
  dict_write_int32(iter, MESSAGE_KEY_SYNC_EPOCH,
                   persist_exists(SYNC_EPOCH_ACK_KEY) ? persist_read_int(SYNC_EPOCH_ACK_KEY) : 0);
  dict_write_int32(iter, MESSAGE_KEY_SYNC_FLAGS, 1);
  app_message_outbox_send();
}

// ---- report staging ---------------------------------------------------- //

// Persist the report so it survives a reboot or a phone that is out of range,
// then start the transfer. Fixed 256-byte records keep each persist entry
// small enough for the storage API.
static void report_stage_and_send(void) {
  if (!report_stage_buf) return;

  int len = (int)strlen(report_stage_buf);
  int max = REPORT_STAGED_CHUNKS * 256;
  if (len > max) len = max;         // the HR tail is appended last, so it is what gets cut

  persist_write_int(REPORT_STAGED_LEN_KEY, len);
  for (int c = 0; c < REPORT_STAGED_CHUNKS; c++) {
    int off = c * 256;
    int take = len - off;
    if (take <= 0) { persist_delete(REPORT_STAGED_BUF_KEY + c); continue; }
    if (take > 256) take = 256;
    persist_write_data(REPORT_STAGED_BUF_KEY + c, report_stage_buf + off, take);
  }

  s_proto_out_is_report = true;
  proto_send("W", report_stage_buf);
}

static void report_clear_staged(void) {
  persist_delete(REPORT_STAGED_LEN_KEY);
  for (int c = 0; c < REPORT_STAGED_CHUNKS; c++) persist_delete(REPORT_STAGED_BUF_KEY + c);
  s_proto_out_is_report = false;
}

// Resend a staged (unacknowledged) report. Called on Bluetooth reconnect, on
// boot with the phone nearby, and from the "Resend Last Workout" menu item.
static void report_retry_staged(void) {
  if (!persist_exists(REPORT_STAGED_LEN_KEY)) return;

  int len = persist_read_int(REPORT_STAGED_LEN_KEY);
  int max = (int)sizeof(s_proto_out_buf) - 1;
  if (len <= 0 || len > max) { report_clear_staged(); return; }

  // A staged report that was truncated on disk still tells the phone "there
  // was something you missed"; the sequence is what matters, not the length.
  // The arena is free here (the report it last held was already staged to
  // persist), so read the staged copy back into the tail of it.
  char *staged  = s_sync_buf + PROTO_IN_BUF_SIZE;
  int off = 0;
  for (int c = 0; c < REPORT_STAGED_CHUNKS && off < len; c++) {
    int got = persist_read_data(REPORT_STAGED_BUF_KEY + c, staged + off, 256);
    if (got <= 0) break;
    off += got;
  }
  if (off <= 0) { report_clear_staged(); return; }
  staged[off] = '\0';

  // Tell the phone up front when the tail (HR series) had to be cut, so it can
  // say so instead of silently importing a short report. The marker is built
  // at the very front of the arena, then the staged copy is shifted behind it.
  if (off < len) {
    char marker[32];
    int marker_len = snprintf(marker, sizeof(marker), "|@TRUNC|%d|%d|", len, off);
    if (marker_len > 0 && marker_len + off + 1 <= ARENA_SIZE) {
      memmove(staged + marker_len, staged, (size_t)off + 1);
      memcpy(s_sync_buf, marker, (size_t)marker_len);
      proto_send("W", s_sync_buf);
      s_proto_out_is_report = true;
      return;
    }
    // Not enough room for the marker: send what survived, unprefixed.
  }

  s_proto_out_is_report = true;
  proto_send("W", staged);
}

// Phone app connection came back: a staged (never ACKed) report is pushed
// again, and the library state is re-announced so a phone that changed while
// the watch was out of range is noticed immediately.
static void on_pebblekit_connection(bool connected) {
  if (!connected) return;
  if (persist_exists(REPORT_STAGED_LEN_KEY)) report_retry_staged();
  proto_send_hello();
}

// ---- outbox callbacks -------------------------------------------------- //

// Chunk N went out; queue chunk N+1. The chain ends when the last chunk has
// been handed to the phone app, at which point we wait for the ACK.
static void outbox_sent_callback(DictionaryIterator *iterator, void *context) {
  if (s_proto_out_total == 0) return;

  s_proto_out_seq++;
  if (s_proto_out_seq < s_proto_out_total) {
    proto_send_chunk();
  } else {
    // Whole sequence handed off. Reset the cursor so an ACK can still match by
    // id without re-sending; the phone is the one that confirms delivery.
    s_proto_out_seq = s_proto_out_total;
  }
}

// A chunk failed to leave the watch (no phone / out of range). Retry the
// current chunk a bounded number of times, then tell the user. The staged
// report stays on disk, so it is resent on reconnect regardless.
static void outbox_failed_callback(DictionaryIterator *iterator, AppMessageResult reason, void *context) {
  if (s_proto_out_total > 0 && s_proto_out_seq < s_proto_out_total) {
    if (s_proto_retries < PROTO_MAX_RETRIES) {
      s_proto_retries++;
      proto_send_chunk();
      return;
    }
  }
  s_proto_retries = 0;
  proto_fail_visible("Sync failed.\nWill retry.");
}



// ========================================================================= //
//                        10. APP MESSAGE (INBOX)                            //
// ========================================================================= //
// ------------------------------------------------------------------------- //
// Apply ONE routine string to a slot. Returns true when the string parsed to  //
// a named routine with at least one exercise. `merge_history` copies old      //
// actuals for exercises that already existed in that slot.                    //
// ------------------------------------------------------------------------- //
static bool apply_routine_to_slot(const char *routine_str, int slot_idx, bool merge_history) {
  if (!routine_str || slot_idx < 0 || slot_idx >= MAX_SLOTS) return false;

  parse_routine_string(routine_str);
  if (s_app.state.routine_name[0] == '\0') return false;
  if (s_app.state.total_exercises <= 0) return false;

  if (merge_history) {
    for (int i = 0; i < s_app.state.total_exercises; i++) {
      for (int old_idx = 0; old_idx < s_app.storage.slot_counts[slot_idx]; old_idx++) {
        Exercise old_ex;
        if (persist_read_data(ROUTINE_EX_BASE + (slot_idx * MAX_EXERCISES) + old_idx,
                              &old_ex, sizeof(Exercise)) > 0) {
          if (strcmp(s_app.state.exercises[i].name, old_ex.name) == 0) {
            for (int s = 0; s < 10; s++) {
              s_app.state.exercises[i].actual_reps[s]   = old_ex.actual_reps[s];
              s_app.state.exercises[i].actual_weight[s] = old_ex.actual_weight[s];
            }
            break;
          }
        }
      }
    }
  }

  save_routine_to_slot(slot_idx);
  return true;
}

// Find the slot a routine name currently occupies, or -1.
static int find_slot_by_name(const char *name) {
  if (!name || name[0] == '\0') return -1;
  for (int i = 0; i < s_app.storage.active_slots; i++)
    if (strcmp(s_app.storage.slot_names[i], name) == 0) return i;
  return -1;
}

// Erase one slot completely (routine, exercises, history, ghost pacer).
static void delete_slot(int slot) {
  if (slot < 0 || slot >= MAX_SLOTS) return;
  set_upsert_flag(slot, false);          // it is gone: nothing to protect
  persist_delete(STORAGE_KEY_BASE + slot);
  persist_delete(GHOST_KEY_BASE + slot);
  persist_delete(LAST_COMPLETED_KEY_BASE + slot);
  for (int j = 0; j < MAX_EXERCISES; j++)
    persist_delete(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + j);
  refresh_directory();
}

// ------------------------------------------------------------------------- //
// Routines that arrived by 'U'                                              //
//                                                                            //
// A library ('T') applies make-before-break: whatever it does not name is    //
// deleted. That is right for a library the user just saved, but a library    //
// body is a SNAPSHOT, and a 'U' can be newer news than the snapshot — the    //
// page saves one routine, the app upserts it, and an older library body      //
// arrives afterwards (a HELLO mismatch, a retried send, a second app         //
// instance). Without this the routine appears and is then deleted by the     //
// stale payload, which is exactly the "appears then disappears" report.      //
//                                                                            //
// The rule: a routine that arrived by 'U' is kept if the library does not name
// it. It stops being protected when the phone DELETES it ('D'), or as soon as a
// library arrives that names it — the snapshot has caught up by then.
//
// The flags live in persist, so a reboot mid-sequence neither resurrects nor
// drops a routine. One int holds all MAX_SLOTS (7) flags. Key 950: 942 is the
// staged-report length, 943..946 its four chunks, 948/949 the library numbers.
// ------------------------------------------------------------------------- //
#define UPSERT_FLAGS_KEY 950

// The staged report owns 942 (length) and 943..946 (four chunks). A future key
// that lands in that range would corrupt a workout report that is waiting to be
// re-sent, which is silent and hard to find; fail the build instead.
_Static_assert(UPSERT_FLAGS_KEY != REPORT_STAGED_LEN_KEY &&
               (UPSERT_FLAGS_KEY < REPORT_STAGED_BUF_KEY ||
                UPSERT_FLAGS_KEY >= REPORT_STAGED_BUF_KEY + REPORT_STAGED_CHUNKS),
               "UPSERT_FLAGS_KEY collides with the staged report keys");
_Static_assert(UPSERT_FLAGS_KEY != SYNC_SEQ_PHONE_KEY &&
               UPSERT_FLAGS_KEY != SYNC_EPOCH_ACK_KEY,
               "UPSERT_FLAGS_KEY collides with the library numbers");

static uint32_t upsert_flags(void) {
  return persist_exists(UPSERT_FLAGS_KEY) ? (uint32_t)persist_read_int(UPSERT_FLAGS_KEY) : 0;
}

static void set_upsert_flag(int slot, bool on) {
  if (slot < 0 || slot >= MAX_SLOTS) return;
  uint32_t f = upsert_flags();
  if (on) f |=  (1u << slot);
  else    f &= ~(1u << slot);
  persist_write_int(UPSERT_FLAGS_KEY, (int32_t)f);
}

// Was the routine called `name` set by a 'U' that no library has confirmed yet?
// The lookup is by name because refresh_directory() compacts slots after every
// change, so a slot number is not a stable identity.
static bool slot_was_upserted(const char *name) {
  if (!name || name[0] == '\0') return false;
  int slot = find_slot_by_name(name);
  if (slot < 0) return false;
  return (upsert_flags() & (1u << slot)) != 0;
}

// A slot changed position: carry its 'U' flag across the move.
static void move_upsert_flag(int from, int to) {
  if (from == to || from < 0 || to < 0 || from >= MAX_SLOTS || to >= MAX_SLOTS) return;
  uint32_t f = upsert_flags();
  if ((f & (1u << from)) != 0) set_upsert_flag(to, true);
  set_upsert_flag(from, false);
}

// ------------------------------------------------------------------------- //
// 'U' — upsert ONE routine, phone -> watch.                                   //
//                                                                            //
// The phone sends a single routine and nothing else; the watch decides what   //
// to do with it from the NAME:                                               //
//                                                                            //
//   * a routine with that name already exists  -> replace its exercises      //
//   * no routine with that name                -> add it to the first free   //
//                                                 slot                      //
//   * no free slot                             -> refuse, keep the old state //
//                                                                            //
// Routines not mentioned are never touched, so sending one routine can no     //
// longer wipe the others (which is what the whole-library 'T' message did).   //
//                                                                            //
// Body: "<routine name>|<exercise>|<exercise>|..." — the same serialisation    //
// the config page produces, so no reshaping happens anywhere in the chain.    //
// The exercise count is derived from the field balance rather than being sent.//
// ------------------------------------------------------------------------- //
static bool handle_routine_upsert(char *body) {
  if (!body || body[0] == '\0') { proto_fail_visible("Routine rejected.\nEmpty."); return false; }

  // ---- the routine name, up to the first '|' ----------------------------
  const char *name_at = body;
  int name_len = 0;
  while (name_at[name_len] && name_at[name_len] != '|') name_len++;

  if (name_len == 0)               { proto_fail_visible("Routine rejected.\nNo name."); return false; }
  if (name_len >= 32)              { proto_fail_visible("Routine rejected.\nName too long."); return false; }
  if (name_at[name_len] == '\0')   { proto_fail_visible("Routine rejected.\nNo exercises."); return false; }

  char upsert_name[32];
  memcpy(upsert_name, name_at, (size_t)name_len);
  upsert_name[name_len] = '\0';

  // ---- count the exercises from the field balance -----------------------
  // Every exercise contributes exactly six fields, so the count is the number
  // of fields after the name divided by six. Nothing is written until this is
  // consistent and every field has been seen.
  const char *fields = name_at + name_len;      // at the name's '|'
  int field_count = 0;
  const char *end = fields;

  while (*end) {
    if (*end != '|') { proto_fail_visible("Routine rejected.\nMalformed."); return false; }
    end++;                                      // over the delimiter
    while (*end && *end != '|') end++;          // then over the field
    field_count++;
  }

  if (field_count < 6 || (field_count % 6) != 0) {
    proto_fail_visible("Routine rejected.\nIncomplete.");
    return false;
  }
  int ex_count = field_count / 6;
  if (ex_count > MAX_EXERCISES) {
    proto_fail_visible("Routine rejected.\nToo many exercises.");
    return false;
  }

  // ---- choose the slot ---------------------------------------------------
  int slot = find_slot_by_name(upsert_name);
  bool replacing = (slot >= 0);

  if (!replacing) {
    slot = s_app.storage.active_slots;          // compacted, so this is the free one
    if (slot >= MAX_SLOTS) {
      proto_fail_visible("Routine rejected.\nNo free slot.");
      return false;
    }
  }

  // ---- apply -------------------------------------------------------------
  // merge_history keeps the reps/weights already logged against exercises with
  // the same name, so re-sending a routine does not wipe the numbers recorded
  // for it. A brand-new routine starts clean.
  int seg_len = (int)(end - name_at);
  if (!library_apply_segment(name_at, seg_len, slot)) {
    proto_fail_visible("Routine rejected.\nBad routine.");
    refresh_directory();
    if (s_app.ui.menu_layer) menu_layer_reload_data(s_app.ui.menu_layer);
    return false;
  }

  refresh_directory();
  if (s_app.ui.menu_layer) menu_layer_reload_data(s_app.ui.menu_layer);

  // This routine is now newer news than any library body built before it (see
  // UPSERT_FLAGS_KEY). The flag is cleared when the phone deletes it, or when a
  // library arrives that names it.
  set_upsert_flag(find_slot_by_name(upsert_name), true);

  vibes_double_pulse();
  proto_fail_visible(replacing ? "Routine updated." : "Routine added.");
  return true;
}

// ------------------------------------------------------------------------- //
// 'D' — delete ONE routine by name, phone -> watch.                          //
//                                                                            //
// Deleting a name that is not present is not an error: the phone and the     //
// watch agree that the routine is gone, which is exactly what we want.       //
// Body: "<routine name>"                                                     //
// ------------------------------------------------------------------------- //
static bool handle_routine_delete(char *body) {
  if (!body || body[0] == '\0') { proto_fail_visible("Delete rejected.\nNo name."); return false; }
  if (strlen(body) >= 32)       { proto_fail_visible("Delete rejected.\nName too long."); return false; }

  int slot = find_slot_by_name(body);
  if (slot < 0) {
    // Already absent: nothing to do, and no reason to bother the user.
    return true;
  }

  delete_slot(slot);
  if (s_app.ui.menu_layer) menu_layer_reload_data(s_app.ui.menu_layer);

  vibes_double_pulse();
  proto_fail_visible("Routine deleted.");
  return true;
}

// ------------------------------------------------------------------------- //
// 'T' — the routine library, phone -> watch. This is the ONLY way routine    //
// definitions reach the watch, and it always carries EVERY routine, so       //
// deletes, renames and reordering are implied by the payload itself and the  //
// watch keeps no outbox, tombstone list or staging area for them.            //
//                                                                            //
// Body: "<seq>|<epoch>|<len>|<routine>|<routine>|…"                           //
// ------------------------------------------------------------------------- //

// One routine is a free-text name followed by up to MAX_EXERCISES groups of six
// fixed fields (name|sets|reps|weight|modifier|comment). That makes the routine
// self-delimiting — the next routine starts exactly when the field balance is
// Apply one routine segment (`len` chars, not NUL terminated separately) to
// `slot_idx`. Returns false when the segment does not parse to a named routine
// with at least one exercise.
static bool library_apply_segment(const char *seg, int len, int slot_idx) {
  // The library is already in persist at this point, so the arena (and with it
  // the reassembled body) is free to be reused for the single routine copy.
  static char *one = s_sync_buf;
  if (len <= 0 || len >= ARENA_SIZE) return false;

  // `seg` can point INSIDE the arena: the 'U' handler passes a segment of the
  // reassembled body, which lives at the head of the same buffer. memcpy() with
  // overlapping regions is undefined behaviour, so move instead of copy.
  memmove(one, seg, (size_t)len);
  one[len] = '\0';

  // A routine that is still present keeps the actuals recorded against it; a
  // brand-new routine starts clean.
  bool merge = (slot_idx < s_app.storage.active_slots);
  return apply_routine_to_slot(one, slot_idx, merge);
}

// 'T' body as produced by pkjs:
//   "T|<seq>|<epoch>|<len>|<n>|<routine>|<n>|<routine>|..."
// `len` is the character count of everything after it (so a transfer that lost
// a chunk for good is refused), and every routine is preceded by its exercise
// count, which makes the boundaries exact. Applies the whole library or
// nothing at all.
//
// v7.0.4: returns true when the transfer was *handled* -- applied, or refused
// because it is stale -- and false when the body itself was malformed. A
// handled transfer must be ACKed; an un-ACKed one stalls the phone's queue and
// no later library can be sent (see inbox_received_callback).
static bool handle_library_sync(char *body) {
  // ---- header: marker, seq, epoch, declared length -----------------------
  if (body[0] != 'T' || body[1] != '|') { proto_fail_visible("Routine sync rejected.\nBad header."); return false; }

  const char *p = body + 2;
  long seq = 0, epoch = 0, declared = 0;
  char *q = NULL;

  if (!parse_dec(&p, &seq, &q) || *q != '|') { proto_fail_visible("Routine sync rejected.\nBad header."); return false; }
  p = q + 1;
  if (!parse_dec(&p, &epoch, &q) || *q != '|') { proto_fail_visible("Routine sync rejected.\nBad header."); return false; }
  p = q + 1;
  if (!parse_dec(&p, &declared, &q) || *q != '|') { proto_fail_visible("Routine sync rejected.\nBad header."); return false; }
  char *lib = q + 1;

  // ---- length check ------------------------------------------------------
  // The phone fills `declared` with JavaScript's String.length, which counts
  // UTF-16 code units; strlen() here counts UTF-8 bytes. Any non-ASCII character
  // in a routine (an accent, a non-breaking space pasted from a web page, a
  // typographic dash) makes the two disagree, so a strict equality test threw
  // away perfectly good libraries: the watch repainted "Truncated." and the
  // routines never appeared, while the chunk was still ACKed.
  //
  // The length is therefore only a sanity envelope, not an exact contract:
  //   * UTF-8 is never FEWER bytes than UTF-16 units, so bytes >= declared is
  //     the normal case and any shortfall is a genuinely lost chunk.
  //   * The routine walk below is self-delimiting (each exercise count is in
  //     the stream), so it detects real truncation on its own.
  //   * An older phone builds straight from the wire in bytes, so an exact
  //     match (bytes == declared) must also pass.
  unsigned long actual   = (unsigned long)strlen(lib);
  unsigned long declaredu = (unsigned long)(declared < 0 ? 0 : declared);

  if (actual < declaredu) {
    proto_fail_visible("Routine sync rejected.\nTruncated.");
    return false;
  }

  // ---- stale or duplicate transfer? ------------------------------------
  // Two different things are being decided here, and they must not be mixed:
  //
  //   * Applying: the library must be newer than the one already applied, or a
  //     retransmit of an old body would resurrect deleted routines.
  //
  //   * The record: (seq, epoch) must end up holding what the PHONE just said,
  //     whatever it was. The phone's counters live in its own storage (plus two
  //     values the phone app caches when the watch sends it a HELLO), and after
  //     an upgrade or a reinstall of either side they can be lower than the
  //     numbers this watch remembers. Keeping the higher ones is what created
  //     the "saving does nothing" state: the phone could never climb back up to
  //     them, so every save looked stale for good.
  //
  // A same-sequence library with a newer epoch is applied: that is what a
  // re-save of an unchanged library looks like when both sides agree on seq.
  bool same_seq_newer_epoch = (seq == (long)s_seq_phone &&
                               epoch > (int)persist_read_int(SYNC_EPOCH_ACK_KEY));

  if (seq != 0 && seq <= (long)s_seq_phone && !same_seq_newer_epoch) {
    s_seq_phone = (uint32_t)seq;
    persist_write_int(SYNC_SEQ_PHONE_KEY, (int32_t)seq);
    persist_write_int(SYNC_EPOCH_ACK_KEY, (int32_t)epoch);
    proto_fail_visible("Routine sync: already up to date.");
    return true;
  }

  // ---- split into routines ---------------------------------------------
  // Work on a copy at the tail of the arena: the front still holds the body we
  // are parsing. The copy is NUL terminated per routine, so apply can hand each
  // one to parse_routine_string() without touching its neighbours.
  char *buf = s_sync_buf + PROTO_IN_BUF_SIZE;
  size_t lib_len = strlen(lib);
  if (lib_len + 1 > ARENA_SIZE - PROTO_IN_BUF_SIZE) {
    proto_fail_visible("Routine sync rejected.\nToo large.");
    return false;
  }
  memcpy(buf, lib, lib_len + 1);

  char  name[MAX_SLOTS][32];
  char *seg[MAX_SLOTS];
  int   seg_len[MAX_SLOTS];
  int   count = 0;
  char *cursor = buf;

  // Pass 1: walk routine by routine. Each one is "<n>|<name>|<exercise>|…",
  // so the walk is exact: read n, read the name, skip n groups of six fields.
  // Nothing is written to storage yet, so a body that turns out to be malformed
  // half way through leaves the existing library untouched.
  while (*cursor != '\0') {
    if (count >= MAX_SLOTS) { proto_fail_visible("Routine sync rejected.\nToo many routines."); return false; }

    // Exercise count for this routine.
    long ex = 0;
    char *q = NULL;
    const char *num = cursor;
    if (!parse_dec(&num, &ex, &q) || *q != '|' || ex < 1 || ex > MAX_EXERCISES) {
      proto_fail_visible("Routine sync rejected.\nBad routine count.");
      return false;
    }
    char *name_at = q + 1;

    // The routine name, terminated by the first '|'.
    char *p = name_at;
    int n = 0;
    while (*p && *p != '|') {
      if (n < (int)sizeof(name[0]) - 1) name[count][n++] = *p;
      p++;
    }
    name[count][n] = '\0';
    if (*p != '|' || n == 0) { proto_fail_visible("Routine sync rejected.\nUnnamed routine."); return false; }

    // Skip n groups of six fields.
    char *end = p;                       // the name's '|'
    for (int f = 0; f < (int)ex * 6; f++) {
      if (*end != '|') { proto_fail_visible("Routine sync rejected.\nBad routine."); return false; }
      end++;                             // over the delimiter
      while (*end && *end != '|') end++; // then over the field
    }

    // The routine handed to the parser is "<name>|<exercises>" — the count is
    // not part of it.
    seg[count]     = name_at;
    seg_len[count] = (int)(end - name_at);
    count++;

    if (*end == '\0') break;             // last routine
    end++;                               // the '|' that starts the next count
    if (*end == '\0') { proto_fail_visible("Routine sync rejected.\nBad routine."); return false; }
    cursor = end;
  }

  // ---- apply: existing routines in place, new ones in the first free slot --
  for (int i = 0; i < count; i++) {
    int slot = find_slot_by_name(name[i]);
    if (slot < 0) {
      slot = s_app.storage.active_slots;    // compacted, so this is the free one
      if (slot >= MAX_SLOTS) { proto_fail_visible("Routine sync rejected.\nNo free slot."); return false; }
    }
    if (!library_apply_segment(seg[i], seg_len[i], slot)) {
      proto_fail_visible("Routine sync rejected.\nBad routine.");
      refresh_directory();
      if (s_app.ui.menu_layer) menu_layer_reload_data(s_app.ui.menu_layer);
      return false;
    }
    refresh_directory();   // keep slot_names/counts in step for the next one
    // The snapshot now names this routine, so a 'U' has nothing left to protect:
    // from here on the library is the newer news for it again.
    set_upsert_flag(find_slot_by_name(name[i]), false);
  }

  // ---- break: drop everything the phone no longer has --------------------
  // A routine sent by name ('U') since this library was built is NOT "no longer
  // on the phone", even if this payload predates it: the payload is a snapshot,
  // and a 'U' is newer news than the snapshot. Deleting on absence alone made a
  // routine appear and then vanish when an older library body arrived after its
  // own upsert, so a name that arrived by 'U' and is still present is kept.
  for (int slot = s_app.storage.active_slots - 1; slot >= 0; slot--) {
    bool keep = false;
    for (int i = 0; i < count; i++) {
      if (strcmp(s_app.storage.slot_names[slot], name[i]) == 0) { keep = true; break; }
    }
    if (!keep) keep = slot_was_upserted(s_app.storage.slot_names[slot]);
    if (!keep) {
      persist_delete(STORAGE_KEY_BASE + slot);
      persist_delete(GHOST_KEY_BASE + slot);
      persist_delete(LAST_COMPLETED_KEY_BASE + slot);
      for (int j = 0; j < MAX_EXERCISES; j++)
        persist_delete(ROUTINE_EX_BASE + (slot * MAX_EXERCISES) + j);
      refresh_directory();
    }
  }

  // ---- commit the sequence numbers --------------------------------------
  s_seq_phone = (uint32_t)seq;
  persist_write_int(SYNC_SEQ_PHONE_KEY, (int32_t)seq);
  persist_write_int(SYNC_EPOCH_ACK_KEY, (int32_t)epoch);

  refresh_directory();
  if (s_app.ui.menu_layer) menu_layer_reload_data(s_app.ui.menu_layer);

  vibes_double_pulse();
  proto_fail_visible("Routines synced.");
  return true;
}

// ------------------------------------------------------------------------- //
// Routing: hand a fully reassembled body to the handler for its type. Only    //
// two transfers exist: 'T' (library, phone -> watch) and 'W' (the phone's     //
// acknowledgement of the report we sent). Anything else is ignored.           //
// Returns true when the transfer was handled and should be ACKed.             //
// ------------------------------------------------------------------------- //
static bool proto_dispatch(char type, char *body) {
  switch (type) {
    case 'U': return handle_routine_upsert(body);  // one routine, add or replace
    case 'D': return handle_routine_delete(body);  // one routine, by name
    case 'T': return handle_library_sync(body);   // library, make before break
    case 'W': report_clear_staged(); return true; // phone confirmed the report
    default:  return false;
  }
}

// ------------------------------------------------------------------------- //
// Inbound envelope: '<VER>|<TYPE>|<id>|<seq>/<total>|<body>'                  //
// Chunks are appended to s_proto_in_buf until seq == total, then dispatched.  //
// ------------------------------------------------------------------------- //
// The id of the transfer being parsed right now. It is copied into
// s_proto_in_id only once a chunk is accepted, so a rejected chunk can never
// overwrite the id of the transfer in progress.
static char s_proto_in_id_current[8] = "0";

static bool proto_handle_envelope(const char *msg) {
  // Parse the four fixed fields, then take the rest verbatim as the body.
  const char *p = msg;
  long ver = 0, id = 0, seq = 0, total = 0;
  char *end = NULL;

  if (!parse_dec(&p, &ver, &end) || *end != '|') return false;
  p = end + 1;

  char type = *p;
  if (type == '\0' || *(p + 1) != '|') return false;
  p += 2;

  if (!parse_dec(&p, &id, &end) || *end != '|') return false;
  snprintf(s_proto_in_id, sizeof(s_proto_in_id), "%ld", id);
  snprintf(s_proto_ack_id, sizeof(s_proto_ack_id), "%ld", id);
  snprintf(s_proto_in_id_current, sizeof(s_proto_in_id_current), "%ld", id);
  p = end + 1;

  if (!parse_dec(&p, &seq, &end) || *end != '/') return false;
  p = end + 1;

  if (!parse_dec(&p, &total, &end) || *end != '|') return false;
  const char *body = end + 1;

  if (!proto_version_ok((int)ver)) {
    // Newer peer: say so instead of mis-parsing, and do not ACK.
    proto_fail_visible("Update the app.\nProtocol too new.");
    return false;
  }
  proto_note_version((int)ver);

  if (total < 1 || seq < 1 || seq > total) {
    // Not a usable chunk, but the id was understood: ACK it so the sender's
    // queue moves on instead of stalling on this transfer forever.
    proto_mark_handled(s_proto_ack_id);
    return false;
  }
  if (total > PROTO_MAX_CHUNKS) {
    // More chunks than we can reassemble: this is not a transport failure, the
    // library is genuinely too big for this watch. Say so and tell the phone
    // (via HELLO's SYNC_FLAGS) to stop resending and warn the user instead.
    char why[32];
    snprintf(why, sizeof(why), "Routines too big (%ld/%d)", total, PROTO_MAX_CHUNKS);
    proto_fail_visible(why);
    s_sync_failed = true;
    proto_send_health();
    proto_mark_handled(s_proto_ack_id);
    return false;
  }

  // New transfer? Reset the reassembly buffer.
  // v7.0.4: also reset when the id changes. The id identifies a transfer, so a
  // different one means the previous transfer is dead (a chunk was lost and the
  // phone gave up on it). Before this, the stale (expected, got) pair rejected
  // every chunk of every later transfer, so no library could ever arrive again
  // until the app restarted -- which looks exactly like "saving does nothing".
  bool new_transfer = (seq == 1) ||
                      s_proto_in_expected == 0 ||
                      (uint16_t)total != s_proto_in_expected ||
                      type != s_proto_in_type ||
                      strcmp(s_proto_in_id, s_proto_in_id_current) != 0;

  if (new_transfer) {
    s_proto_in_len      = 0;
    s_proto_in_expected = (uint16_t)total;
    s_proto_in_got      = 0;
    s_proto_in_type     = type;
    snprintf(s_proto_in_id, sizeof(s_proto_in_id), "%s", s_proto_in_id_current);
    s_proto_in_buf[0]   = '\0';
  }

  if (seq != 1 && s_proto_in_got != (uint16_t)(seq - 1)) {
    // Out of sequence, or a retried duplicate of a chunk we already have.
    // Rejecting keeps a retransmit from corrupting the reassembled body.
    // The sender ACKs per chunk, so it will resend; remember that this chunk
    // was seen so its retransmit is answered instead of silently dropped.
    proto_mark_handled(s_proto_ack_id);
    return false;
  }

  size_t chunk_len = strlen(body);
  if (s_proto_in_len + (int)chunk_len >= (int)sizeof(s_proto_in_buf)) {
    // Refuse rather than truncate, but answer: leaving it un-ACKed would stall
    // the phone's queue for every transfer that follows.
    proto_mark_handled(s_proto_ack_id);
    return false;
  }

  memcpy(s_proto_in_buf + s_proto_in_len, body, chunk_len);
  s_proto_in_len += (int)chunk_len;
  s_proto_in_buf[s_proto_in_len] = '\0';
  s_proto_in_got++;

  // The sender pushes the whole sequence, so we only act once every chunk of
  // this transfer has arrived and the body is complete.
  if (s_proto_in_got >= s_proto_in_expected) {
    char completed_type = s_proto_in_type;
    s_proto_in_expected = 0;
    s_proto_in_got      = 0;
    // v7.0.5: a body we could not apply must NOT be reported as received.
    // Acknowledging it is what made "Save & Send" look successful while the
    // watch silently kept the old routines; the phone now sees the failure, says
    // so, and resends the library on the next connect.
    if (!proto_dispatch(completed_type, s_proto_in_buf)) {
      APP_LOG(0, "lib sync: body rejected, not acknowledging");
      return false;
    }
  }
  return true;
}

// ------------------------------------------------------------------------- //
// Inbox entry point. Four things can arrive from the phone, nothing else:     //
//   PROTO_MESSAGE        a chunk of a 'T' library                             //
//   PROTO_ACK            the phone has the report we sent                     //
//   PROGRESSION_MODE /   two ints                                              //
//   WEIGHT_INCREMENT                                                          //
//   SYNC_SEQUENCE/EPOCH  the phone's view of what the watch holds (HELLO)      //
// ------------------------------------------------------------------------- //
static void inbox_received_callback(DictionaryIterator *iterator, void *context) {

  // ---------- v8 envelope ----------
  Tuple *proto_tuple = dict_find(iterator, MESSAGE_KEY_PROTO_MESSAGE);
  if (proto_tuple && proto_tuple->type == TUPLE_CSTRING) {
    const char *msg = proto_tuple->value->cstring;

    // A retransmit of a chunk we already took a decision on gets its ACK again
    // and nothing else. Without this the phone's success callback never fires,
    // so its queue stops there and no later library can be sent at all.
    s_proto_ack_id[0] = '\0';
    if (proto_handle_envelope(msg)) {
      // Every chunk we accept is ACKed immediately, including the ones that only
      // fill the reassembly buffer: receipt is all the ACK has ever meant, and
      // acknowledging per chunk is what lets the phone bound its outbox. Apply
      // decisions are made locally on the completed body (see proto_dispatch).
      // The id is the one from THIS envelope (s_proto_ack_id): s_proto_in_id can
      // already have been overwritten by a rejected chunk.
      proto_send_ack(s_proto_ack_id);
    } else if (proto_was_handled(s_proto_ack_id)) {
      proto_send_ack(s_proto_ack_id);
    }
    return;
  }

  // ---------- ACK for something we sent ----------
  Tuple *ack_tuple = dict_find(iterator, MESSAGE_KEY_PROTO_ACK);
  if (ack_tuple && ack_tuple->type == TUPLE_CSTRING) {
    // The phone has the whole report: drop the staged copy so it is not
    // resent on the next reconnect. The id is re-checked at the phone too,
    // so an ACK for anything else is ignored.
    if (s_proto_out_is_report && strcmp(ack_tuple->value->cstring, s_proto_out_id) == 0) {
      report_clear_staged();
      s_proto_out_seq = 0;
      s_proto_out_total = 0;
    }
    return;
  }

  // ---------- HELLO: the phone tells us what it thinks we have ----------
  // "sequence" is the library sequence the phone believes we applied and
  // "epoch" is the library generation it belongs to. If either disagrees with
  // our persisted state, the library is out of date (fresh install, factory
  // reset, first sync after an update), so the phone sends it again.
  //
  // This is the whole reconciliation mechanism: one message each way, no
  // timers, no staging, and it is idempotent by construction.
  Tuple *seq_tuple   = dict_find(iterator, MESSAGE_KEY_SYNC_SEQUENCE);
  Tuple *epoch_tuple = dict_find(iterator, MESSAGE_KEY_SYNC_EPOCH);
  if (seq_tuple || epoch_tuple) {
    int32_t phone_seq   = seq_tuple   ? seq_tuple->value->int32 : 0;
    int32_t phone_epoch = epoch_tuple ? epoch_tuple->value->int32 : 0;

    // What we actually hold is persisted, so a reboot mid-sync is caught too.
    int32_t have_seq   = persist_exists(SYNC_SEQ_PHONE_KEY)
                         ? persist_read_int(SYNC_SEQ_PHONE_KEY) : 0;
    int32_t have_epoch = persist_exists(SYNC_EPOCH_ACK_KEY)
                         ? persist_read_int(SYNC_EPOCH_ACK_KEY) : 0;

    if (epoch_tuple && (phone_epoch != have_epoch || phone_seq != have_seq)) {
      proto_fail_visible("Syncing routines...");
    }

    // Always reply with what we hold, so the phone can see the mismatch for
    // itself and send the library. The reply quotes persisted state, not the
    // message we just received, so it can never bounce back and forth.
    proto_send_hello();
    return;
  }

  // ---------- Progression settings ----------
  Tuple *prog_mode_tuple = dict_find(iterator, MESSAGE_KEY_PROGRESSION_MODE);
  if (prog_mode_tuple) {
    s_app.settings.progression_mode = prog_mode_tuple->value->int32;
    persist_write_int(SETTINGS_KEY_BASE + SK_PROG_MODE, s_app.settings.progression_mode);
  }

  Tuple *weight_inc_tuple = dict_find(iterator, MESSAGE_KEY_WEIGHT_INCREMENT);
  if (weight_inc_tuple) {
    s_app.settings.weight_increment = weight_inc_tuple->value->int32;
    persist_write_int(SETTINGS_KEY_BASE + SK_WEIGHT_INC, s_app.settings.weight_increment);
  }
}

// ========================================================================= //
//                          11. APP LIFECYCLE                                //
// ========================================================================= //
static void init(void) {
  load_settings();

  // Seed the dark-theme cache before any UI is created
  { time_t now = time(NULL); struct tm *t = localtime(&now); update_dark_theme_cache(t); }

  if (!persist_exists(V5_MIGRATION_KEY)) {
    for (int i = 0; i < MAX_SLOTS; i++) persist_delete(STORAGE_KEY_BASE + i);
    persist_write_bool(V5_MIGRATION_KEY, true);
  }

  // v8: load the sync bookkeeping. A watch that has never synced reports
  // (0, 0), which no phone library can claim, so the first contact always
  // pulls the library — with no separate "first run" code path.
  s_seq_phone = persist_exists(SYNC_SEQ_PHONE_KEY) ? (uint32_t)persist_read_int(SYNC_SEQ_PHONE_KEY) : 0;

  // v6/v7 leftovers: the batch staging area (keys 1200-1211) is gone in v8.
  for (int i = 0; i < 12; i++) persist_delete(1200 + i);

  if (persist_exists(ACTIVE_STATE_KEY)) s_app.state.has_resume = true;

  s_app.ui.main_window = window_create();
  window_set_background_color(s_app.ui.main_window, get_bg_color());
  window_set_window_handlers(s_app.ui.main_window,
    (WindowHandlers){ .load = main_window_load, .unload = main_window_unload });
  window_stack_push(s_app.ui.main_window, true);

  // FIX #7: mega_window and note_window are now lazy (created on demand), not at startup.
  // They will be created the first time they are pushed, just like all other windows.

  app_message_register_inbox_received(inbox_received_callback);
  app_message_register_outbox_sent(outbox_sent_callback);
  app_message_register_outbox_failed(outbox_failed_callback);
  // 2048 inbox: library chunks arrive one at a time, and the reassembly buffer
  // (s_proto_in_buf) is a separate static. 2048 outbox: the workout report
  // carries per-set HR + the HR time-series, one chunk at a time.
  app_message_open(2048, 2048);

  // v7.0.0: if a report was staged but never acknowledged (phone out of range
  // when the workout finished), send it as soon as the phone is reachable
  // again. This is what makes "leave the phone in the locker" safe.
  connection_service_subscribe((ConnectionHandlers){
    .pebble_app_connection_handler = NULL,
    .pebblekit_connection_handler  = on_pebblekit_connection,
  });

  if (persist_exists(REPORT_STAGED_LEN_KEY)) {
    report_retry_staged();
  }

  // Announce the library state on boot. If the phone has a newer library (the
  // user edited routines while the watch was off) it answers by sending it.
  proto_send_hello();
}

static void deinit(void) {
  if (s_app.state.active) {
    ActiveState state = {
      .total_exercises   = s_app.state.total_exercises,
      .total_workout_sets= s_app.state.total_workout_sets,
      .curr_ex_idx       = s_app.state.curr_ex_idx,
      .workout_sec       = s_app.state.workout_sec,
      .current_slot      = s_app.state.current_slot,
      .peak_hr           = s_app.state.peak_hr,
      .total_hr          = s_app.state.total_hr,
      .hr_samples        = s_app.state.hr_samples,
    };
    // FIX #2: safe strncpy with explicit null termination
    strncpy(state.routine_name, s_app.state.routine_name, sizeof(state.routine_name) - 1);
    state.routine_name[sizeof(state.routine_name) - 1] = '\0';
    persist_write_data(ACTIVE_STATE_KEY, &state, sizeof(state));

    for (int j = 0; j < s_app.state.total_exercises; j++)
      persist_write_data(ACTIVE_EX_BASE + j, &s_app.state.exercises[j], sizeof(Exercise));
  }

  if (s_app.ui.summary_window)   { window_destroy(s_app.ui.summary_window);   s_app.ui.summary_window   = NULL; }
  if (s_app.ui.workout_window)   { window_destroy(s_app.ui.workout_window);   s_app.ui.workout_window   = NULL; }
  if (s_app.ui.confirm_window)   { window_destroy(s_app.ui.confirm_window);   s_app.ui.confirm_window   = NULL; }
  if (s_app.ui.help_window)      { window_destroy(s_app.ui.help_window);      s_app.ui.help_window      = NULL; }
  if (s_app.ui.settings_window)  { window_destroy(s_app.ui.settings_window);  s_app.ui.settings_window  = NULL; }
  if (s_app.ui.variation_window) { window_destroy(s_app.ui.variation_window); s_app.ui.variation_window = NULL; }
  if (s_app.ui.exit_window)      { window_destroy(s_app.ui.exit_window);      s_app.ui.exit_window      = NULL; }
  if (s_app.ui.sensation_window) { window_destroy(s_app.ui.sensation_window); s_app.ui.sensation_window = NULL; }
  if (s_app.ui.mega_window)      { window_destroy(s_app.ui.mega_window);      s_app.ui.mega_window      = NULL; }
  if (s_app.ui.action_window)    { window_destroy(s_app.ui.action_window);    s_app.ui.action_window    = NULL; }
  if (s_app.ui.inspector_window) { window_destroy(s_app.ui.inspector_window); s_app.ui.inspector_window = NULL; }
  if (s_app.ui.ex_action_window) { window_destroy(s_app.ui.ex_action_window); s_app.ui.ex_action_window = NULL; }

  window_destroy(s_app.ui.main_window);
  s_app.ui.main_window = NULL;
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
