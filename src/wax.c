/* PotentialWax (PotentialBreaks): a melodic sampler for MPC OS standalone devices, in the spirit of Serato Sample.
 *
 *  - Finds songs on the MPC's drives: a "MELODIC LIBRARY" folder at the top of a drive, any top-level folder with
 *    "melodic", "wax", "flip" or "songs" in its name, and folders listed in /media/<drive>/PotentialWax/folders.txt.
 *    Every sub-folder is a library (plus "ALL"). MP3, WAV and FLAC; the first 6 minutes of a file are used.
 *  - RANDOM / PREV / NEXT / LIBRARY pick a song. It is analysed for tempo (or the "NNbpm" in its name) and key.
 *  - 16 cues are found by themselves on phrases, bars or hits; FIND CUES rolls a new set; NUDGE moves the last pad's cue.
 *  - PADS: empty slots are silent; one shot or note-on/off plays to next chronological cue. Legacy bar modes retained.
 *  - The independent edit cursor, SET CHOP / ERASE / CLEAR, and 16 zoom levels support manual slicing.
 *    KEYS mode: the last cue played, chromatically from the ROOT note.
 *  - TEMPO "Match MPC" follows the MPC tempo; KEY moves the song to the chosen key; PITCH +/-12. "Keep Tempo" does both
 *    without changing the other (a WSOLA time-stretch with resampled grains); "Vinyl" changes speed and pitch together.
 *  - SAVE PADS writes the 16 chops, as heard, as WAV files (PotentialWax/<song>/ on the song's drive).
 * 44.1 kHz, interleaved int16 stereo; render() may be asked for 1..128 frames (SAMPLE_ACCURATE).
 * set_param, midi and render are never called at the same time for one instance (the wrapper's lock), so the audio-side
 * state (voices, cues, pad order) is changed directly from set_param; only the worker thread needs the hand-over locks. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "engine.h"
#include "../shared/looks/potential_theme.h"   /* the LOOK switch (parameter "theme") */
#include "../shared/potential_manual.h"        /* the MANUAL tab's page */

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO_WIDE
#include "vendor/dr_wav.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_WCHAR
#include "vendor/dr_flac.h"
#define DR_MP3_IMPLEMENTATION
#include "vendor/dr_mp3.h"

#define FS 44100
#define BANK_PADS 16
#define NPADS (2 * BANK_PADS)
#define NVOICES 8
#define MIN_FILE_SEC 1.8       /* shorter files are one-shots: skipped (a 1-bar loop at 130 BPM is 1.85 s) */
#define MAX_FILE_SEC 360.0     /* never use more than the first 6 minutes of a file (memory: 63 MB) */
#define HOP 441                /* 10 ms analysis hop */
#define WPK 128                /* WAVE page: samples per stored peak (1.9.0: finer, for 128 columns) */
#define HD_COLS 512
#define HD_VALUES (HD_COLS*2)
#define HD_WORDS ((HD_VALUES+31)/32)
#define ZOOM_MAX 63 /* finer logarithmic zoom steps, same endpoints */
#define WCOLS 384              /* WAVE page: waveform columns (1.9.0: 128 thin ones, were 64) */
#define WH 10                  /* 10 waveform heights */
#define WFRAMES (8 * WH)       /* none, four RGB cue colors, selected, playhead, played */
#define DM 8                   /* decimation of the stretcher's search copy */

/* ---------------- parameters (same order as vst/params.json) ---------------- */
enum {
    P_RANDOM, P_PREV, P_NEXT, P_LIB_NEXT,
    P_LIB_NAME, P_TRACK_NAME, P_INFO, P_STATUS,
    P_MODE, P_FIND_CUES, P_CUE_MODE, P_PLAY_MODE,
    P_TEMPO, P_KEY, P_PITCH, P_PITCH_MODE, P_CHOKE, P_VOLUME, P_RELEASE,
    P_NUDGE_BACK, P_NUDGE_FWD, P_PLAY_SONG, P_STOP, P_SAVE_PADS, P_LEARN, P_BASE_NOTE, P_ROOT_NOTE, P_RESCAN,
    P_PICK1, P_PICK10 = P_PICK1 + 9, P_PAGE_UP, P_PAGE_DOWN, P_BROWSE_INFO, P_BROWSE_LIB,
    P_TEMPO_X2, P_TEMPO_HALF,
    P_W0, P_W63 = P_W0 + 63,                       /* WAVE page: waveform columns 1-64 (display only; 65-128 at the end) */
    P_WAVE_VIEW, P_WAVE_INFO, P_SEL_PREV, P_SEL_NEXT, P_CUE_PLAY,
    P_MV_BAR_B, P_MV_BEAT_B, P_MV_16_B, P_MV_FINE_B, P_MV_FINE_F, P_MV_16_F, P_MV_BEAT_F, P_MV_BAR_F,
    P_SNAP_CUE, P_RESET_CUE,
    P_RANDOM_TRACK,   /* 1.2.2: RANDOM TRACK moved here; P_RANDOM (parameter 0) is a dead slot, see set_param */
    P_DICE, P_WILD,   /* 1.4.0: ROLL and how wild it rolls (after the LOOK parameter in params.json) */
    P_SAVE_KIT,       /* 1.5.0: the 16 pads as an MPC drum program */
    P_KEY_LOCK, P_BEAT_CHOP, P_FLIP_REV, P_FLIP_HALF, P_FLIP_FILT,   /* 1.6.0 */
    P_W64, P_W127 = P_W64 + 63,   /* 1.9.0: WAVE columns 65-128 */
    P_ZOOM_OUT, P_ZOOM_IN, P_ZOOM_FIT,  /* append only: preserve all existing indices */
    P_CURSOR, P_SET_CHOP, P_ERASE_CHOP, P_CLEAR_CHOPS, P_ONE_SHOT, P_GATE, P_PAD_STATUS,
    P_LIVE_CHOP, P_TRIM, P_REV_BUTTON, P_HALF_BUTTON, P_FILTER_BUTTON, P_PAD01, P_PAD16 = P_PAD01 + 15, P_EDIT_STATUS, P_BANK, P_LEARN_B, P_HEAD,
    P_TAP01, P_TAP16 = P_TAP01 + 15, P_START_MINUS, P_START_PLUS, P_FINE_MINUS, P_FINE_PLUS,
    P_HD0, P_HD_LAST = P_HD0 + 767,
    P_W128, P_W383 = P_W128 + 255,
    P_HD_EXTRA, P_HD_EXTRA_LAST = P_HD_EXTRA + 255,
    P_WAVE_GAIN, P_CHOP_STRETCH,
    P_CHOP_PITCH, P_CHOP_VOLUME, P_CHOP_ATTACK, P_CHOP_RELEASE, P_CHOP_DUPLICATE, P_CHOP_RESET,
    P_CHOP_TITLE, P_CHOP_START_INFO, P_CHOP_DURATION, P_CHOP_MESSAGE, P_CHOP_SELECT01, P_CHOP_SELECT16=P_CHOP_SELECT01+15,
    P_CHOP_SELECT17, P_CHOP_SELECT32=P_CHOP_SELECT17+15,
    P_CHOP_PAD01, P_CHOP_PAD32=P_CHOP_PAD01+31,
    P_CRATE1, P_CRATE8=P_CRATE1+7, P_CRATE_LOAD, P_CRATE_SELECTED, P_CRATE_FORMAT,
    P_CRATE_PREVIEW_PLAY, P_CRATE_PREVIEW_STOP, P_CRATE_AUTO, P_CRATE_PREVIEW_VOLUME, P_CRATE_PREVIEW_STATUS,
    P_CRATE_FAVORITES, P_CRATE_RECENT, P_CRATE_SHORTCUTS, P_CRATE_FAV_TOGGLE, P_CRATE_PIN_TOGGLE, P_CRATE_FAV_STATE,
    P_CRATE_SEARCH_OPEN, P_CRATE_SORT, P_CRATE_SEARCH_TEXT, P_CRATE_FILE_DETAILS, P_CRATE_SEARCH_MODE, P_CRATE_KEY_1, P_CRATE_KEY_2, P_CRATE_KEY_3, P_CRATE_KEY_4, P_CRATE_KEY_5, P_CRATE_KEY_6, P_CRATE_KEY_7, P_CRATE_KEY_8, P_CRATE_KEY_9, P_CRATE_KEY_0, P_CRATE_KEY_Q, P_CRATE_KEY_W, P_CRATE_KEY_E, P_CRATE_KEY_R, P_CRATE_KEY_T, P_CRATE_KEY_Y, P_CRATE_KEY_U, P_CRATE_KEY_I, P_CRATE_KEY_O, P_CRATE_KEY_P, P_CRATE_KEY_A, P_CRATE_KEY_S, P_CRATE_KEY_D, P_CRATE_KEY_F, P_CRATE_KEY_G, P_CRATE_KEY_H, P_CRATE_KEY_J, P_CRATE_KEY_K, P_CRATE_KEY_L, P_CRATE_KEY_Z, P_CRATE_KEY_X, P_CRATE_KEY_C, P_CRATE_KEY_V, P_CRATE_KEY_B, P_CRATE_KEY_N, P_CRATE_KEY_M, P_CRATE_KEY_SPACE, P_CRATE_KEY_BACK, P_CRATE_KEY_CLEAR, P_CRATE_KEY_DONE,
    P_HISTORY_UNDO, P_HISTORY_REDO, P_SMART_SHUFFLE, P_SMART_LOCK_TOGGLE,
    NP
};
#define NROWS 8   /* BROWSE: track names per page */
static const char *const PKEY[NP] = {
    "random", "prev", "next", "lib_next",
    "lib_name", "track_name", "info", "status",
    "mode", "find_cues", "cue_mode", "play_mode",
    "tempo", "key", "pitch", "pitch_mode", "choke", "volume", "release",
    "nudge_back", "nudge_fwd", "play_song", "stop", "save_pads", "learn", "base_note", "root_note", "rescan",
    "pick_1", "pick_2", "pick_3", "pick_4", "pick_5", "pick_6", "pick_7", "pick_8", "pick_9", "pick_10",
    "page_up", "page_down", "browse_info", "browse_lib",
    "tempo_x2", "tempo_half",
    "w_00", "w_01", "w_02", "w_03", "w_04", "w_05", "w_06", "w_07", "w_08", "w_09", "w_10", "w_11", "w_12", "w_13", "w_14", "w_15", "w_16", "w_17", "w_18", "w_19", "w_20", "w_21", "w_22", "w_23", "w_24", "w_25", "w_26", "w_27", "w_28", "w_29", "w_30", "w_31", "w_32", "w_33", "w_34", "w_35", "w_36", "w_37", "w_38", "w_39", "w_40", "w_41", "w_42", "w_43", "w_44", "w_45", "w_46", "w_47", "w_48", "w_49", "w_50", "w_51", "w_52", "w_53", "w_54", "w_55", "w_56", "w_57", "w_58", "w_59", "w_60", "w_61", "w_62", "w_63",
    "wave_view", "wave_info", "sel_prev", "sel_next", "cue_play",
    "mv_bar_b", "mv_beat_b", "mv_16_b", "mv_fine_b", "mv_fine_f", "mv_16_f", "mv_beat_f", "mv_bar_f",
    "snap_cue", "reset_cue",
    "random_track", "dice", "wild", "save_kit",
    "key_lock", "beat_chop", "flip_rev", "flip_half", "flip_filt",
    "w_64", "w_65", "w_66", "w_67", "w_68", "w_69", "w_70", "w_71", "w_72", "w_73", "w_74", "w_75", "w_76", "w_77", "w_78", "w_79", "w_80", "w_81", "w_82", "w_83", "w_84", "w_85", "w_86", "w_87", "w_88", "w_89", "w_90", "w_91", "w_92", "w_93", "w_94", "w_95", "w_96", "w_97", "w_98", "w_99", "w_100", "w_101", "w_102", "w_103", "w_104", "w_105", "w_106", "w_107", "w_108", "w_109", "w_110", "w_111", "w_112", "w_113", "w_114", "w_115", "w_116", "w_117", "w_118", "w_119", "w_120", "w_121", "w_122", "w_123", "w_124", "w_125", "w_126", "w_127",
    "zoom_out", "zoom_in", "zoom_fit",
    "cursor", "set_chop", "erase_chop", "clear_chops", "one_shot", "gate", "pad_status",
    "live_chop", "trim", "rev_button", "half_button", "filter_button",
    "pad_01", "pad_02", "pad_03", "pad_04", "pad_05", "pad_06", "pad_07", "pad_08", "pad_09", "pad_10", "pad_11", "pad_12", "pad_13", "pad_14", "pad_15", "pad_16", "edit_status", "bank", "learn_b", "head_seek",
    "tap_01", "tap_02", "tap_03", "tap_04", "tap_05", "tap_06", "tap_07", "tap_08", "tap_09", "tap_10", "tap_11", "tap_12", "tap_13", "tap_14", "tap_15", "tap_16",
    "start_minus", "start_plus", "fine_minus", "fine_plus",
    "hd_000", "hd_001", "hd_002", "hd_003", "hd_004", "hd_005", "hd_006", "hd_007", "hd_008", "hd_009", "hd_010", "hd_011", "hd_012", "hd_013", "hd_014", "hd_015", "hd_016", "hd_017", "hd_018", "hd_019", "hd_020", "hd_021", "hd_022", "hd_023", "hd_024", "hd_025", "hd_026", "hd_027", "hd_028", "hd_029", "hd_030", "hd_031", "hd_032", "hd_033", "hd_034", "hd_035", "hd_036", "hd_037", "hd_038", "hd_039", "hd_040", "hd_041", "hd_042", "hd_043", "hd_044", "hd_045", "hd_046", "hd_047", "hd_048", "hd_049", "hd_050", "hd_051", "hd_052", "hd_053", "hd_054", "hd_055", "hd_056", "hd_057", "hd_058", "hd_059", "hd_060", "hd_061", "hd_062", "hd_063", "hd_064", "hd_065", "hd_066", "hd_067", "hd_068", "hd_069", "hd_070", "hd_071", "hd_072", "hd_073", "hd_074", "hd_075", "hd_076", "hd_077", "hd_078", "hd_079", "hd_080", "hd_081", "hd_082", "hd_083", "hd_084", "hd_085", "hd_086", "hd_087", "hd_088", "hd_089", "hd_090", "hd_091", "hd_092", "hd_093", "hd_094", "hd_095", "hd_096", "hd_097", "hd_098", "hd_099", "hd_100", "hd_101", "hd_102", "hd_103", "hd_104", "hd_105", "hd_106", "hd_107", "hd_108", "hd_109", "hd_110", "hd_111", "hd_112", "hd_113", "hd_114", "hd_115", "hd_116", "hd_117", "hd_118", "hd_119", "hd_120", "hd_121", "hd_122", "hd_123", "hd_124", "hd_125", "hd_126", "hd_127", "hd_128", "hd_129", "hd_130", "hd_131", "hd_132", "hd_133", "hd_134", "hd_135", "hd_136", "hd_137", "hd_138", "hd_139", "hd_140", "hd_141", "hd_142", "hd_143", "hd_144", "hd_145", "hd_146", "hd_147", "hd_148", "hd_149", "hd_150", "hd_151", "hd_152", "hd_153", "hd_154", "hd_155", "hd_156", "hd_157", "hd_158", "hd_159", "hd_160", "hd_161", "hd_162", "hd_163", "hd_164", "hd_165", "hd_166", "hd_167", "hd_168", "hd_169", "hd_170", "hd_171", "hd_172", "hd_173", "hd_174", "hd_175", "hd_176", "hd_177", "hd_178", "hd_179", "hd_180", "hd_181", "hd_182", "hd_183", "hd_184", "hd_185", "hd_186", "hd_187", "hd_188", "hd_189", "hd_190", "hd_191", "hd_192", "hd_193", "hd_194", "hd_195", "hd_196", "hd_197", "hd_198", "hd_199", "hd_200", "hd_201", "hd_202", "hd_203", "hd_204", "hd_205", "hd_206", "hd_207", "hd_208", "hd_209", "hd_210", "hd_211", "hd_212", "hd_213", "hd_214", "hd_215", "hd_216", "hd_217", "hd_218", "hd_219", "hd_220", "hd_221", "hd_222", "hd_223", "hd_224", "hd_225", "hd_226", "hd_227", "hd_228", "hd_229", "hd_230", "hd_231", "hd_232", "hd_233", "hd_234", "hd_235", "hd_236", "hd_237", "hd_238", "hd_239", "hd_240", "hd_241", "hd_242", "hd_243", "hd_244", "hd_245", "hd_246", "hd_247", "hd_248", "hd_249", "hd_250", "hd_251", "hd_252", "hd_253", "hd_254", "hd_255",
    "hd_256", "hd_257", "hd_258", "hd_259", "hd_260", "hd_261", "hd_262", "hd_263", "hd_264", "hd_265", "hd_266", "hd_267", "hd_268", "hd_269", "hd_270", "hd_271",
    "hd_272", "hd_273", "hd_274", "hd_275", "hd_276", "hd_277", "hd_278", "hd_279", "hd_280", "hd_281", "hd_282", "hd_283", "hd_284", "hd_285", "hd_286", "hd_287",
    "hd_288", "hd_289", "hd_290", "hd_291", "hd_292", "hd_293", "hd_294", "hd_295", "hd_296", "hd_297", "hd_298", "hd_299", "hd_300", "hd_301", "hd_302", "hd_303",
    "hd_304", "hd_305", "hd_306", "hd_307", "hd_308", "hd_309", "hd_310", "hd_311", "hd_312", "hd_313", "hd_314", "hd_315", "hd_316", "hd_317", "hd_318", "hd_319",
    "hd_320", "hd_321", "hd_322", "hd_323", "hd_324", "hd_325", "hd_326", "hd_327", "hd_328", "hd_329", "hd_330", "hd_331", "hd_332", "hd_333", "hd_334", "hd_335",
    "hd_336", "hd_337", "hd_338", "hd_339", "hd_340", "hd_341", "hd_342", "hd_343", "hd_344", "hd_345", "hd_346", "hd_347", "hd_348", "hd_349", "hd_350", "hd_351",
    "hd_352", "hd_353", "hd_354", "hd_355", "hd_356", "hd_357", "hd_358", "hd_359", "hd_360", "hd_361", "hd_362", "hd_363", "hd_364", "hd_365", "hd_366", "hd_367",
    "hd_368", "hd_369", "hd_370", "hd_371", "hd_372", "hd_373", "hd_374", "hd_375", "hd_376", "hd_377", "hd_378", "hd_379", "hd_380", "hd_381", "hd_382", "hd_383",
    "hd_384", "hd_385", "hd_386", "hd_387", "hd_388", "hd_389", "hd_390", "hd_391", "hd_392", "hd_393", "hd_394", "hd_395", "hd_396", "hd_397", "hd_398", "hd_399",
    "hd_400", "hd_401", "hd_402", "hd_403", "hd_404", "hd_405", "hd_406", "hd_407", "hd_408", "hd_409", "hd_410", "hd_411", "hd_412", "hd_413", "hd_414", "hd_415",
    "hd_416", "hd_417", "hd_418", "hd_419", "hd_420", "hd_421", "hd_422", "hd_423", "hd_424", "hd_425", "hd_426", "hd_427", "hd_428", "hd_429", "hd_430", "hd_431",
    "hd_432", "hd_433", "hd_434", "hd_435", "hd_436", "hd_437", "hd_438", "hd_439", "hd_440", "hd_441", "hd_442", "hd_443", "hd_444", "hd_445", "hd_446", "hd_447",
    "hd_448", "hd_449", "hd_450", "hd_451", "hd_452", "hd_453", "hd_454", "hd_455", "hd_456", "hd_457", "hd_458", "hd_459", "hd_460", "hd_461", "hd_462", "hd_463",
    "hd_464", "hd_465", "hd_466", "hd_467", "hd_468", "hd_469", "hd_470", "hd_471", "hd_472", "hd_473", "hd_474", "hd_475", "hd_476", "hd_477", "hd_478", "hd_479",
    "hd_480", "hd_481", "hd_482", "hd_483", "hd_484", "hd_485", "hd_486", "hd_487", "hd_488", "hd_489", "hd_490", "hd_491", "hd_492", "hd_493", "hd_494", "hd_495",
    "hd_496", "hd_497", "hd_498", "hd_499", "hd_500", "hd_501", "hd_502", "hd_503", "hd_504", "hd_505", "hd_506", "hd_507", "hd_508", "hd_509", "hd_510", "hd_511",
    "hd_512", "hd_513", "hd_514", "hd_515", "hd_516", "hd_517", "hd_518", "hd_519", "hd_520", "hd_521", "hd_522", "hd_523", "hd_524", "hd_525", "hd_526", "hd_527",
    "hd_528", "hd_529", "hd_530", "hd_531", "hd_532", "hd_533", "hd_534", "hd_535", "hd_536", "hd_537", "hd_538", "hd_539", "hd_540", "hd_541", "hd_542", "hd_543",
    "hd_544", "hd_545", "hd_546", "hd_547", "hd_548", "hd_549", "hd_550", "hd_551", "hd_552", "hd_553", "hd_554", "hd_555", "hd_556", "hd_557", "hd_558", "hd_559",
    "hd_560", "hd_561", "hd_562", "hd_563", "hd_564", "hd_565", "hd_566", "hd_567", "hd_568", "hd_569", "hd_570", "hd_571", "hd_572", "hd_573", "hd_574", "hd_575",
    "hd_576", "hd_577", "hd_578", "hd_579", "hd_580", "hd_581", "hd_582", "hd_583", "hd_584", "hd_585", "hd_586", "hd_587", "hd_588", "hd_589", "hd_590", "hd_591",
    "hd_592", "hd_593", "hd_594", "hd_595", "hd_596", "hd_597", "hd_598", "hd_599", "hd_600", "hd_601", "hd_602", "hd_603", "hd_604", "hd_605", "hd_606", "hd_607",
    "hd_608", "hd_609", "hd_610", "hd_611", "hd_612", "hd_613", "hd_614", "hd_615", "hd_616", "hd_617", "hd_618", "hd_619", "hd_620", "hd_621", "hd_622", "hd_623",
    "hd_624", "hd_625", "hd_626", "hd_627", "hd_628", "hd_629", "hd_630", "hd_631", "hd_632", "hd_633", "hd_634", "hd_635", "hd_636", "hd_637", "hd_638", "hd_639",
    "hd_640", "hd_641", "hd_642", "hd_643", "hd_644", "hd_645", "hd_646", "hd_647", "hd_648", "hd_649", "hd_650", "hd_651", "hd_652", "hd_653", "hd_654", "hd_655",
    "hd_656", "hd_657", "hd_658", "hd_659", "hd_660", "hd_661", "hd_662", "hd_663", "hd_664", "hd_665", "hd_666", "hd_667", "hd_668", "hd_669", "hd_670", "hd_671",
    "hd_672", "hd_673", "hd_674", "hd_675", "hd_676", "hd_677", "hd_678", "hd_679", "hd_680", "hd_681", "hd_682", "hd_683", "hd_684", "hd_685", "hd_686", "hd_687",
    "hd_688", "hd_689", "hd_690", "hd_691", "hd_692", "hd_693", "hd_694", "hd_695", "hd_696", "hd_697", "hd_698", "hd_699", "hd_700", "hd_701", "hd_702", "hd_703",
    "hd_704", "hd_705", "hd_706", "hd_707", "hd_708", "hd_709", "hd_710", "hd_711", "hd_712", "hd_713", "hd_714", "hd_715", "hd_716", "hd_717", "hd_718", "hd_719",
    "hd_720", "hd_721", "hd_722", "hd_723", "hd_724", "hd_725", "hd_726", "hd_727", "hd_728", "hd_729", "hd_730", "hd_731", "hd_732", "hd_733", "hd_734", "hd_735",
    "hd_736", "hd_737", "hd_738", "hd_739", "hd_740", "hd_741", "hd_742", "hd_743", "hd_744", "hd_745", "hd_746", "hd_747", "hd_748", "hd_749", "hd_750", "hd_751",
    "hd_752", "hd_753", "hd_754", "hd_755", "hd_756", "hd_757", "hd_758", "hd_759", "hd_760", "hd_761", "hd_762", "hd_763", "hd_764", "hd_765", "hd_766", "hd_767",
    "w_128", "w_129", "w_130", "w_131", "w_132", "w_133", "w_134", "w_135", "w_136", "w_137", "w_138", "w_139", "w_140", "w_141", "w_142", "w_143",
    "w_144", "w_145", "w_146", "w_147", "w_148", "w_149", "w_150", "w_151", "w_152", "w_153", "w_154", "w_155", "w_156", "w_157", "w_158", "w_159",
    "w_160", "w_161", "w_162", "w_163", "w_164", "w_165", "w_166", "w_167", "w_168", "w_169", "w_170", "w_171", "w_172", "w_173", "w_174", "w_175",
    "w_176", "w_177", "w_178", "w_179", "w_180", "w_181", "w_182", "w_183", "w_184", "w_185", "w_186", "w_187", "w_188", "w_189", "w_190", "w_191",
    "w_192", "w_193", "w_194", "w_195", "w_196", "w_197", "w_198", "w_199", "w_200", "w_201", "w_202", "w_203", "w_204", "w_205", "w_206", "w_207",
    "w_208", "w_209", "w_210", "w_211", "w_212", "w_213", "w_214", "w_215", "w_216", "w_217", "w_218", "w_219", "w_220", "w_221", "w_222", "w_223",
    "w_224", "w_225", "w_226", "w_227", "w_228", "w_229", "w_230", "w_231", "w_232", "w_233", "w_234", "w_235", "w_236", "w_237", "w_238", "w_239",
    "w_240", "w_241", "w_242", "w_243", "w_244", "w_245", "w_246", "w_247", "w_248", "w_249", "w_250", "w_251", "w_252", "w_253", "w_254", "w_255",
    "w_256", "w_257", "w_258", "w_259", "w_260", "w_261", "w_262", "w_263", "w_264", "w_265", "w_266", "w_267", "w_268", "w_269", "w_270", "w_271",
    "w_272", "w_273", "w_274", "w_275", "w_276", "w_277", "w_278", "w_279", "w_280", "w_281", "w_282", "w_283", "w_284", "w_285", "w_286", "w_287",
    "w_288", "w_289", "w_290", "w_291", "w_292", "w_293", "w_294", "w_295", "w_296", "w_297", "w_298", "w_299", "w_300", "w_301", "w_302", "w_303",
    "w_304", "w_305", "w_306", "w_307", "w_308", "w_309", "w_310", "w_311", "w_312", "w_313", "w_314", "w_315", "w_316", "w_317", "w_318", "w_319",
    "w_320", "w_321", "w_322", "w_323", "w_324", "w_325", "w_326", "w_327", "w_328", "w_329", "w_330", "w_331", "w_332", "w_333", "w_334", "w_335",
    "w_336", "w_337", "w_338", "w_339", "w_340", "w_341", "w_342", "w_343", "w_344", "w_345", "w_346", "w_347", "w_348", "w_349", "w_350", "w_351",
    "w_352", "w_353", "w_354", "w_355", "w_356", "w_357", "w_358", "w_359", "w_360", "w_361", "w_362", "w_363", "w_364", "w_365", "w_366", "w_367",
    "w_368", "w_369", "w_370", "w_371", "w_372", "w_373", "w_374", "w_375", "w_376", "w_377", "w_378", "w_379", "w_380", "w_381", "w_382", "w_383",
    "hd_768", "hd_769", "hd_770", "hd_771", "hd_772", "hd_773", "hd_774", "hd_775", "hd_776", "hd_777", "hd_778", "hd_779", "hd_780", "hd_781", "hd_782", "hd_783",
    "hd_784", "hd_785", "hd_786", "hd_787", "hd_788", "hd_789", "hd_790", "hd_791", "hd_792", "hd_793", "hd_794", "hd_795", "hd_796", "hd_797", "hd_798", "hd_799",
    "hd_800", "hd_801", "hd_802", "hd_803", "hd_804", "hd_805", "hd_806", "hd_807", "hd_808", "hd_809", "hd_810", "hd_811", "hd_812", "hd_813", "hd_814", "hd_815",
    "hd_816", "hd_817", "hd_818", "hd_819", "hd_820", "hd_821", "hd_822", "hd_823", "hd_824", "hd_825", "hd_826", "hd_827", "hd_828", "hd_829", "hd_830", "hd_831",
    "hd_832", "hd_833", "hd_834", "hd_835", "hd_836", "hd_837", "hd_838", "hd_839", "hd_840", "hd_841", "hd_842", "hd_843", "hd_844", "hd_845", "hd_846", "hd_847",
    "hd_848", "hd_849", "hd_850", "hd_851", "hd_852", "hd_853", "hd_854", "hd_855", "hd_856", "hd_857", "hd_858", "hd_859", "hd_860", "hd_861", "hd_862", "hd_863",
    "hd_864", "hd_865", "hd_866", "hd_867", "hd_868", "hd_869", "hd_870", "hd_871", "hd_872", "hd_873", "hd_874", "hd_875", "hd_876", "hd_877", "hd_878", "hd_879",
    "hd_880", "hd_881", "hd_882", "hd_883", "hd_884", "hd_885", "hd_886", "hd_887", "hd_888", "hd_889", "hd_890", "hd_891", "hd_892", "hd_893", "hd_894", "hd_895",
    "hd_896", "hd_897", "hd_898", "hd_899", "hd_900", "hd_901", "hd_902", "hd_903", "hd_904", "hd_905", "hd_906", "hd_907", "hd_908", "hd_909", "hd_910", "hd_911",
    "hd_912", "hd_913", "hd_914", "hd_915", "hd_916", "hd_917", "hd_918", "hd_919", "hd_920", "hd_921", "hd_922", "hd_923", "hd_924", "hd_925", "hd_926", "hd_927",
    "hd_928", "hd_929", "hd_930", "hd_931", "hd_932", "hd_933", "hd_934", "hd_935", "hd_936", "hd_937", "hd_938", "hd_939", "hd_940", "hd_941", "hd_942", "hd_943",
    "hd_944", "hd_945", "hd_946", "hd_947", "hd_948", "hd_949", "hd_950", "hd_951", "hd_952", "hd_953", "hd_954", "hd_955", "hd_956", "hd_957", "hd_958", "hd_959",
    "hd_960", "hd_961", "hd_962", "hd_963", "hd_964", "hd_965", "hd_966", "hd_967", "hd_968", "hd_969", "hd_970", "hd_971", "hd_972", "hd_973", "hd_974", "hd_975",
    "hd_976", "hd_977", "hd_978", "hd_979", "hd_980", "hd_981", "hd_982", "hd_983", "hd_984", "hd_985", "hd_986", "hd_987", "hd_988", "hd_989", "hd_990", "hd_991",
    "hd_992", "hd_993", "hd_994", "hd_995", "hd_996", "hd_997", "hd_998", "hd_999", "hd_1000", "hd_1001", "hd_1002", "hd_1003", "hd_1004", "hd_1005", "hd_1006", "hd_1007",
    "hd_1008", "hd_1009", "hd_1010", "hd_1011", "hd_1012", "hd_1013", "hd_1014", "hd_1015", "hd_1016", "hd_1017", "hd_1018", "hd_1019", "hd_1020", "hd_1021", "hd_1022", "hd_1023",
    "wave_gain", "chop_stretch",
    "chop_pitch", "chop_volume", "chop_attack", "chop_release", "chop_duplicate", "chop_reset", "chop_title", "chop_start_info", "chop_duration", "chop_message", "chop_select_01", "chop_select_02", "chop_select_03", "chop_select_04", "chop_select_05", "chop_select_06", "chop_select_07", "chop_select_08", "chop_select_09", "chop_select_10", "chop_select_11", "chop_select_12", "chop_select_13", "chop_select_14", "chop_select_15", "chop_select_16",
    "chop_select_17", "chop_select_18", "chop_select_19", "chop_select_20", "chop_select_21", "chop_select_22", "chop_select_23", "chop_select_24", "chop_select_25", "chop_select_26", "chop_select_27", "chop_select_28", "chop_select_29", "chop_select_30", "chop_select_31", "chop_select_32",
    "chop_pad_01", "chop_pad_02", "chop_pad_03", "chop_pad_04", "chop_pad_05", "chop_pad_06", "chop_pad_07", "chop_pad_08", "chop_pad_09", "chop_pad_10", "chop_pad_11", "chop_pad_12", "chop_pad_13", "chop_pad_14", "chop_pad_15", "chop_pad_16", "chop_pad_17", "chop_pad_18", "chop_pad_19", "chop_pad_20", "chop_pad_21", "chop_pad_22", "chop_pad_23", "chop_pad_24", "chop_pad_25", "chop_pad_26", "chop_pad_27", "chop_pad_28", "chop_pad_29", "chop_pad_30", "chop_pad_31", "chop_pad_32",
    "crate_1", "crate_2", "crate_3", "crate_4", "crate_5", "crate_6", "crate_7", "crate_8", "crate_load", "crate_selected", "crate_format",
    "crate_preview_play", "crate_preview_stop", "crate_auto_preview", "crate_preview_volume", "crate_preview_status",
    "crate_favorites", "crate_recent", "crate_shortcuts", "crate_fav_toggle", "crate_pin_toggle", "crate_fav_state",
    "crate_search_open", "crate_sort", "crate_search_text", "crate_file_details", "crate_search_mode", "crate_key_1", "crate_key_2", "crate_key_3", "crate_key_4", "crate_key_5", "crate_key_6", "crate_key_7", "crate_key_8", "crate_key_9", "crate_key_0", "crate_key_q", "crate_key_w", "crate_key_e", "crate_key_r", "crate_key_t", "crate_key_y", "crate_key_u", "crate_key_i", "crate_key_o", "crate_key_p", "crate_key_a", "crate_key_s", "crate_key_d", "crate_key_f", "crate_key_g", "crate_key_h", "crate_key_j", "crate_key_k", "crate_key_l", "crate_key_z", "crate_key_x", "crate_key_c", "crate_key_v", "crate_key_b", "crate_key_n", "crate_key_m", "crate_key_space", "crate_key_back", "crate_key_clear", "crate_key_done",
    "history_undo", "history_redo", "smart_shuffle", "smart_lock_toggle",
};
static int is_trigger(int i) {
    return i==P_SMART_SHUFFLE || i==P_SMART_LOCK_TOGGLE || i==P_HISTORY_UNDO || i==P_HISTORY_REDO || i==P_CRATE_SEARCH_OPEN || (i>=P_CRATE_KEY_1 && i<=P_CRATE_KEY_DONE) || (i>=P_CRATE_FAVORITES && i<=P_CRATE_PIN_TOGGLE) || i == P_CRATE_PREVIEW_PLAY || i == P_CRATE_PREVIEW_STOP || i == P_CRATE_LOAD || i == P_RANDOM || i == P_RANDOM_TRACK || i == P_PREV || i == P_NEXT || i == P_LIB_NEXT || i == P_FIND_CUES || i == P_NUDGE_BACK ||
           i == P_NUDGE_FWD || i == P_PLAY_SONG || i == P_STOP || i == P_SAVE_PADS || i == P_LEARN || i == P_RESCAN ||
           i == P_PAGE_UP || i == P_PAGE_DOWN || i == P_BROWSE_LIB || i == P_TEMPO_X2 || i == P_TEMPO_HALF ||
           (i >= P_SEL_PREV && i <= P_RESET_CUE) || i == P_DICE || i == P_SAVE_KIT || i == P_BEAT_CHOP ||
           i == P_ZOOM_OUT || i == P_ZOOM_IN || i == P_ZOOM_FIT ||
           (i >= P_SET_CHOP && i <= P_GATE) || i == P_LIVE_CHOP || i == P_CHOP_DUPLICATE || i == P_CHOP_RESET || (i >= P_CHOP_SELECT01 && i <= P_CHOP_SELECT32) || i == P_LEARN_B || (i >= P_REV_BUTTON && i <= P_FILTER_BUTTON) || (i >= P_TAP01 && i <= P_FINE_PLUS);
}
enum { MODE_PADS, MODE_KEYS };
enum { CUE_PHRASES, CUE_BARS, CUE_HITS };
enum { PLAY_HOLD, PLAY_TO_NEXT, PLAY_1BAR, PLAY_2BARS };
enum { PM_KEEP_TEMPO, PM_VINYL };

static const char *const NOTE_NAME[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

/* ---------------- folder browser (GAWD Sample) ---------------- */
#define LIST_DIR "GAWDSample"
#define BROWSER_PATH 512   /* same path capacity as the existing project state */
#include "crate_library.h"
#define BROWSER_MAX 20000 /* bounded memory; one directory, never a recursive scan */
typedef struct { char *path; const char *name; int is_dir; } entry_t;
typedef struct { entry_t *e; int n, cap, limited; char root_drive[256]; } library_t;

static const char *media_root(void) {
    const char *r = getenv("PWAX_MEDIA_ROOT");
    return r && *r ? r : "/media";
}
static int has_ext(const char *n, const char *ext) {
    size_t a = strlen(n), b = strlen(ext);
    return a > b && !strcasecmp(n + a - b, ext);
}
static int audio_file(const char *n) {
    return n[0] != '.' && (has_ext(n, ".wav") || has_ext(n, ".flac") || has_ext(n, ".mp3"));
}
static int lib_add(library_t *L, const char *path, int is_dir) {
    if (L->n >= BROWSER_MAX) { L->limited = 1; return 0; }
    if (L->n == L->cap) {
        int nc = L->cap ? L->cap * 2 : 64;
        if (nc > BROWSER_MAX) nc = BROWSER_MAX;
        entry_t *ne = realloc(L->e, (size_t)nc * sizeof *ne);
        if (!ne) { L->limited = 1; return 0; }
        L->e = ne; L->cap = nc;
    }
    char *copy = strdup(path);
    if (!copy) { L->limited = 1; return 0; }
    entry_t *x = &L->e[L->n++];
    x->path = copy; x->is_dir = is_dir;
    const char *p = strrchr(copy, '/');
    x->name = p ? p + 1 : copy;
    return 1;
}
static int cmp_entry(const void *a, const void *b) {
    const entry_t *x = a, *y = b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir;
    int r = strcasecmp(x->name, y->name);
    return r ? r : strcmp(x->name, y->name);
}
static void drive_of(const char *path, char *out, size_t n) {
    const char *M = media_root(); size_t ml = strlen(M);
    out[0] = 0;
    if (strncmp(path, M, ml) || path[ml] != '/') return;
    const char *e = strchr(path + ml + 1, '/');
    size_t len = e ? (size_t)(e - path) : strlen(path);
    if (len < n) snprintf(out, n, "%.*s", (int)len, path);
}
static void library_free(library_t *L) {
    for (int i = 0; i < L->n; i++) free(L->e[i].path);
    free(L->e); memset(L, 0, sizeof *L);
}
/* A mount root can be an MPC-created symlink; don't follow symlinks below it. */
static int folder_list(library_t *L, const char *dir) {
    memset(L, 0, sizeof *L);
    DIR *d = opendir(dir);
    if (!d) return 0;
    int root = !strcmp(dir, media_root());
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[BROWSER_PATH]; struct stat st;
        int len = snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        if (len < 0 || len >= (int)sizeof p) { L->limited = 1; continue; }
        if ((root ? stat(p, &st) : lstat(p, &st))) continue;
        if (S_ISDIR(st.st_mode)) { if (!lib_add(L, p, 1)) break; }
        else if (!root && S_ISREG(st.st_mode) && audio_file(de->d_name)) {
            if (!lib_add(L, p, 0)) break;
        }
    }
    closedir(d);
    if (L->n > 1) qsort(L->e, L->n, sizeof *L->e, cmp_entry);
    drive_of(dir, L->root_drive, sizeof L->root_drive);
    return 1;
}
static void parent_folder(char *dir) {
    size_t ml = strlen(media_root());
    if (strlen(dir) <= ml) return;
    char *slash = strrchr(dir, '/');
    if (slash && (size_t)(slash - dir) >= ml) *slash = 0;
}
/* Preserve legacy project file= fields; escape only '%' and ';' in new ones. */
static void escape_path(const char *src, char *out, size_t n) {
    size_t k = 0;
    while (*src && k + 1 < n) {
        unsigned char ch = (unsigned char)*src++;
        if (ch == '%' || ch == ';') {
            if (k + 3 >= n) break;
            out[k++] = '%'; out[k++] = ch == '%' ? '2' : '3'; out[k++] = ch == '%' ? '5' : 'B';
        } else out[k++] = (char)ch;
    }
    out[k] = 0;
}
static void unescape_path(const char *src, char *out, size_t n) {
    size_t k = 0;
    while (*src && k + 1 < n) {
        if (!strncmp(src, "%25", 3)) { out[k++] = '%'; src += 3; }
        else if (!strncmp(src, "%3B", 3)) { out[k++] = ';'; src += 3; }
        else out[k++] = *src++;
    }
    out[k] = 0;
}

/* ---------------- decoding: streamed in chunks to 44.1 kHz int16 stereo, so a long MP3 never needs a float copy ---------------- */
typedef struct {
    int kind;   /* 0 wav, 1 flac, 2 mp3 */
    drwav wav; drflac *flac; drmp3 mp3;
    unsigned ch, rate;
} dec_t;

static void dec_close(dec_t *d);
static int dec_open(dec_t *d, const char *path) {
    memset(d, 0, sizeof *d);
    if (has_ext(path, ".flac")) {
        d->kind = 1;
        d->flac = drflac_open_file(path, NULL);
        if (!d->flac) return -1;
        d->ch = d->flac->channels; d->rate = d->flac->sampleRate;
    } else if (has_ext(path, ".mp3")) {
        d->kind = 2;
        if (!drmp3_init_file(&d->mp3, path, NULL)) return -1;
        d->ch = d->mp3.channels; d->rate = d->mp3.sampleRate;
    } else {
        d->kind = 0;
        if (!drwav_init_file(&d->wav, path, NULL)) return -1;
        d->ch = d->wav.channels; d->rate = d->wav.sampleRate;
    }
    if (!d->ch || d->ch > 32 || !d->rate || d->rate < 8000 || d->rate > 192000) { dec_close(d); return -1; }
    return 0;
}
static long dec_read(dec_t *d, int16_t *buf, long frames) {
    if (d->kind == 1) return (long)drflac_read_pcm_frames_s16(d->flac, (drflac_uint64)frames, buf);
    if (d->kind == 2) return (long)drmp3_read_pcm_frames_s16(&d->mp3, (drmp3_uint64)frames, buf);
    return (long)drwav_read_pcm_frames_s16(&d->wav, (drwav_uint64)frames, buf);
}
static void dec_close(dec_t *d) {
    if (d->kind == 1) { if (d->flac) drflac_close(d->flac); }
    else if (d->kind == 2) drmp3_uninit(&d->mp3);
    else drwav_uninit(&d->wav);
}

static int16_t *decode(const char *path, long *out_frames) {
    dec_t d;
    if (dec_open(&d, path)) return NULL;
    long cap = (long)(MAX_FILE_SEC * FS);
    int16_t *out = malloc((size_t)cap * 2 * sizeof *out);
    enum { CH = 4096 };
    int16_t *chunk = malloc((size_t)CH * d.ch * sizeof *chunk);
    if (!out || !chunk) { free(out); free(chunk); dec_close(&d); return NULL; }
    double ratio = (double)d.rate / FS;   /* input frames per output frame */
    long base = 0;                        /* input index of chunk[0] */
    float prev[2] = {0, 0};               /* input frame base-1 */
    double opos = 0;                      /* input position of the next output frame */
    long nout = 0;
    for (;;) {
        long n = dec_read(&d, chunk, CH);
        if (n <= 0) break;
        if (d.rate == FS) {
            for (long i = 0; i < n && nout < cap; i++, nout++) {
                int16_t l = chunk[i * d.ch], r = d.ch > 1 ? chunk[i * d.ch + 1] : l;
                out[2 * nout] = l; out[2 * nout + 1] = r;
            }
        } else {
            while (nout < cap) {
                long i0 = (long)floor(opos);
                if (i0 + 1 >= base + n) break;   /* needs the next chunk */
                double fr = opos - i0;
                for (int c = 0; c < 2; c++) {
                    int cc = d.ch > 1 ? c : 0;
                    float a = i0 < base ? prev[c] : chunk[(i0 - base) * d.ch + cc];
                    float b = chunk[(i0 + 1 - base) * d.ch + cc];
                    float y = (float)(a + (b - a) * fr);
                    out[2 * nout + c] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
                }
                nout++;
                opos = nout * ratio;
            }
            for (int c = 0; c < 2; c++) prev[c] = chunk[(n - 1) * d.ch + (d.ch > 1 ? c : 0)];
            base += n;
        }
        if (nout >= cap) break;
    }
    free(chunk);
    dec_close(&d);
    if (nout < (long)(MIN_FILE_SEC * FS)) { free(out); return NULL; }
    int16_t *shrunk = realloc(out, (size_t)nout * 2 * sizeof *out);
    *out_frames = nout;
    return shrunk ? shrunk : out;
}

/* ---------------- analysis ---------------- */
typedef struct { uint16_t hi, lo; } signed_peak_t;
typedef struct {
    int16_t *lr; long frames;   /* the song, 44.1 kHz stereo */
    float bpm;
    double beat0;               /* sample position of a downbeat */
    int key;                    /* 0-11 major (C..B), 12-23 minor */
    float *onset, *energy; int nh;
    float *beat_o;              /* onsets for tempo and grid: full band + highs (hats), each scaled to its average */
    float *wpk; long nwpk;      /* WAVE page: peak level per WPK samples */
    signed_peak_t *peak_tree; long peak_base; /* signed stereo extrema, loader thread */
    long zoom_span[ZOOM_MAX+1];
    float wmax;                 /* the loudest peak: the waveform is drawn relative to it */
    float *dm; long ndm;        /* mono, averaged over 8 samples (5.5 kHz): what the stretcher lines grains up on */
    int loop_beats;             /* > 0: the file is a cut loop of this many beats (starts on its downbeat) */
    long cue0[NPADS];           /* the cues it arrived with */
    uint32_t chop_fx0[NPADS];
    uint16_t stretch0[NPADS]; /* zero means 100 percent */
    unsigned char flip0[NPADS]; /* and the pads' FLIP switches (a saved project) */
    char name[160];
    char path[512];
    char drive[256];
} song_t;

static void song_free(song_t *s) { if (s) { free(s->lr); free(s->onset); free(s->energy); free(s->beat_o); free(s->wpk); free(s->peak_tree); free(s->dm); free(s); } }

/* Signed extrema: display only; stereo uses the envelope across both channels.
 * Magnitudes include -32768 safely. The tree is built off the audio thread. */
static void signed_merge(signed_peak_t *p, signed_peak_t q) {
    if(q.hi>p->hi) p->hi=q.hi;
    if(q.lo>p->lo) p->lo=q.lo;
}
static void signed_frame(const song_t *S,long i,signed_peak_t *p) {
    int l=S->lr[2*i], r=S->lr[2*i+1];
    int hi=l>r?l:r, lo=l<r?l:r;
    if(hi>(int)p->hi) p->hi=(uint16_t)hi;
    if(-lo>(int)p->lo) p->lo=(uint16_t)(-lo);
}
static void prepare_wave(song_t *S) {
    for(int z=0; z<=ZOOM_MAX; ++z) {
        long span=S->frames;
        if(z && span>128) {
            double q=(double)z/ZOOM_MAX;
            span=(long)llround(exp(log((double)S->frames)*(1-q)+log(128.0)*q));
            if(span<128) span=128;
        }
        S->zoom_span[z]=span;
    }
    if(!S->lr || S->frames<=0) return;
    long blocks=(S->frames+WPK-1)/WPK, base=1;
    while(base<blocks) base*=2;
    signed_peak_t *tree=calloc((size_t)base*2,sizeof *tree);
    if(!tree) {
        signed_peak_t p={0,0};
        for(long i=0;i<S->frames;++i) signed_frame(S,i,&p);
        S->wmax=(p.hi>p.lo?p.hi:p.lo)/32768.f;
        return; /* exact direct-read fallback */
    }
    for(long i=0;i<S->frames;++i) signed_frame(S,i,&tree[base+i/WPK]);
    for(long i=base-1;i>0;--i) {
        tree[i]=tree[2*i]; signed_merge(&tree[i],tree[2*i+1]);
    }
    S->peak_tree=tree; S->peak_base=base;
    S->wmax=(tree[1].hi>tree[1].lo?tree[1].hi:tree[1].lo)/32768.f;
}
static void signed_range(const song_t *S,long lo,long hi,signed_peak_t *p) {
    for(lo+=S->peak_base,hi+=S->peak_base;lo<hi;lo/=2,hi/=2) {
        if(lo&1) signed_merge(p,S->peak_tree[lo++]);
        if(hi&1) signed_merge(p,S->peak_tree[--hi]);
    }
}
static void analyse_env(song_t *S) {
    int H = (int)(S->frames / HOP);
    S->nh = H;
    S->onset = calloc((size_t)(H > 0 ? H : 1), sizeof(float));
    S->energy = calloc((size_t)(H > 0 ? H : 1), sizeof(float));
    if (!S->onset || !S->energy || H < 4) return;
    float *hi = calloc((size_t)H, sizeof(float));   /* the highs (second difference): hats and the tops of snares */
    float prev = 0, prevd = 0;
    for (int h = 0; h < H; h++) {
        double acc = 0, en = 0, hacc = 0;
        for (int i = 0; i < HOP; i++) {
            long k = (long)h * HOP + i;
            float m = (S->lr[2 * k] + S->lr[2 * k + 1]) * (0.5f / 32768.0f);
            float d = m - prev; prev = m;
            float dd = d - prevd; prevd = d;
            acc += (double)d * d + 0.1 * (double)m * m;
            hacc += (double)dd * dd;
            en += (double)m * m;
        }
        S->energy[h] = logf((float)(en / HOP) + 1e-9f);
        S->onset[h] = logf((float)(acc / HOP) + 1e-9f);
        if (hi) hi[h] = logf((float)(hacc / HOP) + 1e-10f);
    }
    for (int h = H - 1; h >= 1; h--) { float d = S->onset[h] - S->onset[h - 1]; S->onset[h] = d > 0 ? d : 0; }
    S->onset[0] = 0;
    S->nwpk = S->frames / WPK + 1;
    S->wpk = calloc((size_t)S->nwpk, sizeof(float));
    if (S->wpk) for (long i = 0; i < S->frames; i++) {
        int a = abs(S->lr[2 * i]), b = abs(S->lr[2 * i + 1]);
        float m = (a > b ? a : b) * (1.0f / 32768.0f);
        if (m > S->wpk[i / WPK]) S->wpk[i / WPK] = m;
        if (m > S->wmax) S->wmax = m;
    }
    S->beat_o = calloc((size_t)H, sizeof(float));
    if (hi && S->beat_o) {
        for (int h = H - 1; h >= 1; h--) { float d = hi[h] - hi[h - 1]; hi[h] = d > 0 ? d : 0; }
        hi[0] = 0;
        double mo = 1e-6, mh = 1e-6;
        for (int h = 0; h < H; h++) { mo += S->onset[h]; mh += hi[h]; }
        mo /= H; mh /= H;
        for (int h = 0; h < H; h++) S->beat_o[h] = (float)(S->onset[h] / mo + hi[h] / mh);
    } else if (S->beat_o) memcpy(S->beat_o, S->onset, (size_t)H * sizeof(float));
    free(hi);
    S->ndm = S->frames / DM;
    S->dm = malloc((size_t)(S->ndm + 2) * sizeof *S->dm);
    if (S->dm) {
        for (long i = 0; i < S->ndm; i++) {
            int a = 0;
            for (int k = 0; k < DM; k++) a += S->lr[2 * (i * DM + k)] + S->lr[2 * (i * DM + k) + 1];
            S->dm[i] = a * (1.0f / (2 * DM * 32768.0f));
        }
        S->dm[S->ndm] = S->dm[S->ndm + 1] = 0;
    }
}

static float bpm_from_name(const char *name) {
    for (const char *p = name; *p; p++) {
        if (!strncasecmp(p, "bpm", 3) && p > name) {
            const char *q = p;
            while (q > name && q[-1] == ' ') q--;
            const char *s = q;
            while (s > name && isdigit((unsigned char)s[-1])) s--;
            if (q - s >= 2 && q - s <= 3) {
                float b = (float)atof(s);
                if (b >= 50 && b <= 220) return b;
            }
        }
    }
    return 0;
}

/* tempo from the onset envelope's autocorrelation, 75-150 BPM, over the first 90 s */
static float detect_bpm(const float *o, int H) {
    if (!o || H < 150) return 0;
    if (H > 9000) H = 9000;
    double best = -1; float bb = 0;
    for (float bpm = 75.0f; bpm <= 150.0f; bpm += 0.25f) {
        double lag = 6000.0 / bpm;
        double s = 0;
        for (int m = 1; m <= 4; m++) {
            double L = lag * m;
            int l0 = (int)L; double fr = L - l0;
            double a = 0;
            for (int h = l0 + 1; h < H; h++) a += o[h] * ((1 - fr) * o[h - l0] + fr * o[h - l0 - 1]);
            s += a / (m == 1 ? 1.0 : 1.5);
        }
        if (s > best) { best = s; bb = bpm; }
    }
    return bb;
}

/* the beat grid's phase, then which of 4 beats is the downbeat (the strongest on average) */
static double find_downbeat(const float *o, int H, float bpm) {
    if (!o || H < 100 || bpm <= 0) return 0;
    double P = 6000.0 / bpm;   /* hops per beat */
    int span = H < 12000 ? H : 12000;
    double best = -1, ph = 0;
    for (double phi = 0; phi < P; phi += 0.5) {
        double s = 0;
        for (double t = phi; t < span - 1; t += P) { int i = (int)t; double fr = t - i; s += (1 - fr) * o[i] + fr * o[i + 1]; }
        if (s > best) { best = s; ph = phi; }
    }
    double bbest = -1; int bb = 0;
    for (int b = 0; b < 4; b++) {
        double s = 0;
        for (double t = ph + b * P; t < span - 1; t += 4 * P) {   /* a little window: hits wander */
            int i = (int)t;
            float m = 0;
            for (int k = i - 2; k <= i + 2; k++) if (k >= 0 && k < H && o[k] > m) m = o[k];
            s += m;
        }
        if (s > bbest) { bbest = s; bb = b; }
    }
    double pos = (ph + bb * P) * HOP;
    while (pos - 4 * P * HOP >= 0) pos -= 4 * P * HOP;   /* the first downbeat in the song */
    return pos;
}

/* ---- key: chroma from a 4096-point FFT at 11025 Hz, then the Krumhansl-Kessler profiles ---- */
static void fft(float *re, float *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double a = -2 * M_PI / len;
        float wr = (float)cos(a), wi = (float)sin(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int u = i + k, v = i + k + len / 2;
                float tr = re[v] * cr - im[v] * ci, ti = re[v] * ci + im[v] * cr;
                re[v] = re[u] - tr; im[v] = im[u] - ti;
                re[u] += tr; im[u] += ti;
                float ncr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = ncr;
            }
        }
    }
}

static int detect_key(const song_t *S) {
    enum { N = 4096, DEC = 4 };
    const double fs = (double)FS / DEC;
    float *re = malloc(N * sizeof *re), *im = malloc(N * sizeof *im), *win = malloc(N * sizeof *win);
    int *pc = malloc((N / 2) * sizeof *pc); float *pw = malloc((N / 2) * sizeof *pw);
    if (!re || !im || !win || !pc || !pw) { free(re); free(im); free(win); free(pc); free(pw); return 9 + 12; }
    for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / N);
    for (int k = 0; k < N / 2; k++) {
        double f = k * fs / N;
        pc[k] = -1; pw[k] = 0;
        if (f < 55 || f > 2000) continue;
        double midi = 69 + 12 * log2(f / 440.0);
        double r = floor(midi + 0.5);
        double dev = fabs(midi - r);   /* bins between two notes count less */
        if (dev > 0.4) continue;
        pc[k] = ((int)r % 12 + 12) % 12;
        pw[k] = (float)(1.0 - dev * 2.0);
    }
    double chroma[12] = {0};
    long total = S->frames / DEC;
    long from = (long)(4.0 * fs), to = total - N;   /* skip a 4 s intro; at most ~150 frames */
    long step = N / 2;
    if ((to - from) / step > 150) step = (to - from) / 150;
    for (long f0 = from; f0 < to; f0 += step) {
        for (int i = 0; i < N; i++) {
            long k = (f0 + i) * DEC;
            float m = 0;
            for (int d = 0; d < DEC; d++) m += S->lr[2 * (k + d)] + S->lr[2 * (k + d) + 1];
            re[i] = m / (2.0f * DEC * 32768.0f) * win[i];
            im[i] = 0;
        }
        fft(re, im, N);
        double c[12] = {0}, sum = 0;
        for (int k = 0; k < N / 2; k++) if (pc[k] >= 0) {
            double mag = sqrt((double)re[k] * re[k] + (double)im[k] * im[k]);
            c[pc[k]] += pw[k] * (float)sqrt(mag);   /* linear-ish: log compression lifted the overtones (the fifth) too much */
        }
        for (int i = 0; i < 12; i++) sum += c[i];
        if (sum > 1e-6) for (int i = 0; i < 12; i++) chroma[i] += c[i] / sum;
    }
    free(re); free(im); free(win); free(pc); free(pw);
    static const double MAJ[12] = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
    static const double MIN[12] = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};
    double cm = 0; for (int i = 0; i < 12; i++) cm += chroma[i] / 12;
    double best = -2; int bk = 21;
    for (int mode = 0; mode < 2; mode++) {
        const double *P = mode ? MIN : MAJ;
        double pm = 0; for (int i = 0; i < 12; i++) pm += P[i] / 12;
        for (int root = 0; root < 12; root++) {
            double num = 0, da = 0, db = 0;
            for (int i = 0; i < 12; i++) {
                double a = chroma[(root + i) % 12] - cm, b = P[i] - pm;
                num += a * b; da += a * a; db += b * b;
            }
            double r = (da > 0 && db > 0) ? num / sqrt(da * db) : -1;
            if (r > best) { best = r; bk = root + 12 * mode; }
        }
    }
    return bk;
}

static void key_text(int key, char *out, size_t n) {
    snprintf(out, n, "%s %s", NOTE_NAME[key % 12], key >= 12 ? "MINOR" : "MAJOR");
}

/* ---- cues ---- */
static float avg(const float *x, int a, int b, int H) {
    if (a < 0) a = 0;
    if (b > H) b = H;
    if (b <= a) return -20;
    double s = 0;
    for (int i = a; i < b; i++) s += x[i];
    return (float)(s / (b - a));
}

/* A cut loop: the file is a whole number of bars (1, 2, 4, 8, 16 or 32) at a tempo close to the detected one
 * (or the one in its name). Then the tempo is exact, the downbeat is the start of the file, and cues sit on its grid. */
static int detect_loop(song_t *S, int named) {
    double dur = (double)S->frames / FS;
    if (dur > 75 || S->bpm <= 0) return 0;
    static const int BARS[] = {1, 2, 4, 8, 16, 32};
    double best_err = 1; int best = 0; double best_bpm = 0;
    for (int i = 0; i < 6; i++) {
        double b = BARS[i] * 240.0 / dur;
        if (b < 55 || b > 200) continue;
        for (int m = 0; m < 3; m++) {   /* the detector can land on half or double time; a name can't */
            if (named && m) break;
            double ref = S->bpm * (m == 0 ? 1.0 : m == 1 ? 2.0 : 0.5);
            double err = fabs(log(b / ref)) + (m ? 0.004 : 0);
            if (err < best_err) { best_err = err; best = BARS[i]; best_bpm = b; }
        }
    }
    if (!best || best_err > (named ? 0.02 : 0.035)) return 0;
    S->bpm = (float)best_bpm;
    S->beat0 = 0;
    S->loop_beats = best * 4;
    return 1;
}

/* fill cue[n..15] with free grid points: bars, then half bars, beats, 8ths, 16ths, spread over the song */
static int fill_grid(const song_t *S, long *cue, int n, long last) {
    double beat = 60.0 / S->bpm * FS;
    static const double DIV[] = {4, 2, 1, 0.5, 0.25};
    for (int d = 0; d < 5 && n < NPADS; d++) {
        double step = DIV[d] * beat;
        double t0 = S->beat0;
        while (t0 - step >= 0) t0 -= step;
        long cnt = 0;
        for (double t = t0; t < last; t += step) cnt++;
        if (cnt <= 0) continue;
        long *free_pts = malloc((size_t)cnt * sizeof *free_pts);
        if (!free_pts) break;
        long nf = 0;
        for (double t = t0; t < last && nf < cnt; t += step) {
            long p = (long)t - 88; if (p < 0) p = 0;
            int ok = 1;
            for (int j = 0; j < n; j++) if (labs(cue[j] - p) < (long)(step / 2)) { ok = 0; break; }
            if (ok) free_pts[nf++] = p;
        }
        int need = NPADS - n;
        if (nf >= need || d == 4) {
            int take = nf < need ? (int)nf : need;
            for (int k = 0; k < take; k++) cue[n++] = free_pts[(long)((double)k * nf / take)];
        }
        free(free_pts);
    }
    return n;
}

/* move a grid cue onto the hit that's actually there: the strongest onset within +-40 ms, if it stands out */
static long snap_to_hit(const song_t *S, long pos) {
    const float *o = S->beat_o ? S->beat_o : S->onset;
    if (!o || pos <= 0) return pos;
    int h0 = (int)((pos + 88) / HOP), bi = -1; float bv = 0;
    for (int h = h0 - 4; h <= h0 + 4; h++) if (h >= 1 && h < S->nh && o[h] > bv) { bv = o[h]; bi = h; }
    if (bi < 0 || bv < 3.0f) return pos;   /* nothing clear: keep the grid */
    long p = (long)bi * HOP - 88;
    return p < 0 ? 0 : p;
}

/* 16 cues, sorted in time. mode: phrases (every 4 bars), bars, hits. jitter > 0 rolls a different set. */
static void find_cues_raw(const song_t *S, int mode, unsigned *seed, int jitter, long *cue) {
    int H = S->nh;
    double beat = 60.0 / S->bpm * FS;   /* samples */
    long frames = S->frames;
    long last = frames - (long)(2 * beat);   /* leave room to play */
    if (last < 1) last = 1;
    enum { MAXC = 4096 };
    long *cand = malloc(MAXC * sizeof *cand); float *score = malloc(MAXC * sizeof *score);   /* per call: instances run at once */
    if (!cand || !score) { free(cand); free(score); for (int i = 0; i < NPADS; i++) cue[i] = (long)((double)last * i / NPADS); return; }
    int nc = 0;
    if (S->loop_beats > 0) {   /* a cut loop: everything on its grid */
        free(cand); free(score);
        long len = frames;
        int n16 = S->loop_beats * 4;   /* 16th notes in the loop */
        if (mode != CUE_HITS && !jitter) {   /* 16 equal slices: a beat each for 4 bars, 2 beats for 8, an 8th for 2 */
            for (int i = 0; i < NPADS; i++) { long p = (long)((double)len * i / NPADS) - (i ? 88 : 0); cue[i] = snap_to_hit(S, p < 0 ? 0 : p); }
            return;
        }
        /* HITS, or FIND CUES on a loop: the 16th-note grid points with the strongest hits (FIND CUES adds chance) */
        float *sc = malloc((size_t)n16 * sizeof *sc);
        if (!sc) { for (int i = 0; i < NPADS; i++) cue[i] = (long)((double)len * i / NPADS); return; }
        for (int g = 0; g < n16; g++) {
            int h = (int)((double)len * g / n16 / HOP);
            float o = 0;
            for (int k = h - 2; k <= h + 2; k++) if (k >= 0 && k < H && S->onset[k] > o) o = S->onset[k];
            sc[g] = o + (g % 4 == 0 ? 0.15f : 0) + (g % 16 == 0 ? 0.25f : 0);   /* toward beats and bars */
            if (jitter) { *seed = *seed * 1664525u + 1013904223u; sc[g] *= 0.4f + 1.2f * ((*seed >> 8) & 0xffff) / 65535.0f; }
        }
        sc[0] = 1e6f;   /* pad 1 is always the start of the loop */
        int n = 0;
        if (n16 <= NPADS) { for (int g = 0; g < n16 && n < NPADS; g++) cue[n++] = (long)((double)len * g / n16); }
        else {
            for (; n < NPADS; n++) {
                int bi = -1;
                for (int g = 0; g < n16; g++) if (sc[g] > -1e8f && (bi < 0 || sc[g] > sc[bi])) bi = g;
                if (bi < 0) break;
                cue[n] = (long)((double)len * bi / n16); sc[bi] = -1e9f;
            }
        }
        free(sc);
        for (int i = 0; i < n; i++) { cue[i] -= cue[i] ? 88 : 0; if (cue[i] < 0) cue[i] = 0; cue[i] = snap_to_hit(S, cue[i]); }
        for (int i = n; i < NPADS; i++) cue[i] = (long)((double)len * i / NPADS);
        for (int a = 0; a < NPADS; a++) for (int b = a + 1; b < NPADS; b++) if (cue[b] < cue[a]) { long t = cue[a]; cue[a] = cue[b]; cue[b] = t; }
        return;
    }
    if (mode == CUE_HITS) {
        for (int h = 2; h + 2 < H && nc < MAXC; h++) {
            const float *o = S->onset;
            if (o[h] < o[h - 1] || o[h] < o[h + 1] || o[h] < 0.25f) continue;
            long pos = (long)h * HOP - 88;
            if (pos < 0 || pos >= last) continue;
            cand[nc] = pos;
            score[nc] = o[h] + 0.3f * avg(S->energy, h, h + 50, H) / 10.0f;
            nc++;
        }
    } else {
        double step = beat * 4;   /* every bar; in PHRASES mode the 4-bar starts win, other bars only fill in */
        int bar = 0;
        for (double t = S->beat0; t < last && nc < MAXC; t += step, bar++) {
            long pos = (long)t - 88;
            if (pos < 0) pos = 0;
            int h = (int)(t / HOP);
            int bh = (int)(step / HOP);
            float before = avg(S->energy, h - bh, h, H), after = avg(S->energy, h, h + bh, H);
            if (after < -9.0f) continue;   /* silence (about -40 dB) */
            float onset = 0;
            for (int k = h - 3; k <= h + 3; k++) if (k >= 0 && k < H && S->onset[k] > onset) onset = S->onset[k];
            cand[nc] = pos;
            score[nc] = fabsf(after - before) * 1.5f + after * 0.15f + onset;   /* a change, loud, starts on a hit */
            if (mode == CUE_PHRASES) score[nc] += bar % 4 == 0 ? 100.0f : 0.0f;
            nc++;
        }
    }
    if (jitter) for (int i = 0; i < nc; i++) { *seed = *seed * 1664525u + 1013904223u; score[i] *= 0.4f + 1.2f * ((*seed >> 8) & 0xffff) / 65535.0f; }
    long min_gap = (long)(frames / 40);
    long unit = (long)(beat * (mode == CUE_HITS ? 1 : mode == CUE_BARS ? 4 : 16));
    if (min_gap < unit) min_gap = unit;
    int n = 0;
    for (int round = 0; round < 3 && n < NPADS; round++) {   /* relax the gap if there aren't enough */
        for (;;) {
            int bi = -1;
            for (int i = 0; i < nc; i++) if (cand[i] >= 0 && (bi < 0 || score[i] > score[bi])) bi = i;
            if (bi < 0 || n >= NPADS) break;
            long p = cand[bi];
            cand[bi] = -1 - cand[bi];   /* used */
            int ok = 1;
            for (int j = 0; j < n; j++) if (labs(cue[j] - p) < min_gap) { ok = 0; break; }
            if (ok) cue[n++] = p;
        }
        for (int i = 0; i < nc; i++) if (cand[i] < 0) cand[i] = -1 - cand[i];
        min_gap /= 2;
        if (min_gap < unit / 2) min_gap = unit / 2 > 1 ? unit / 2 : 1;
    }
    free(cand); free(score);
    if (n < NPADS) n = fill_grid(S, cue, n, last);   /* not enough: free points on the beat grid */
    if (mode != CUE_HITS) for (int i = 0; i < n; i++) cue[i] = snap_to_hit(S, cue[i]);
    for (int i = n; i < NPADS; i++) cue[i] = (long)((double)last * i / NPADS);   /* a very short song: even spacing */
    for (int a = 0; a < NPADS; a++) for (int b = a + 1; b < NPADS; b++) if (cue[b] < cue[a]) { long t = cue[a]; cue[a] = cue[b]; cue[b] = t; }
}

/* GAWD v0.4: automatic chops are chronological, with Pad 1 at the sample start.
 * Do not apply this to saved/manual cues; those are the user's own edits. */
static void normalize_chops(const song_t *S, long *cue, int anchor_start) {
    long end = S->frames - 1;
    if (end < NPADS - 1) { for (int i = 0; i < NPADS; i++) cue[i] = 0; return; }
    for (int a = 0; a < NPADS; a++) for (int b = a + 1; b < NPADS; b++)
        if (cue[b] < cue[a]) { long t = cue[a]; cue[a] = cue[b]; cue[b] = t; }
    if (anchor_start) cue[0] = 0;
    for (int i = 0; i < NPADS; i++) {
        long lo = i ? cue[i - 1] + 1 : 0;
        long hi = end - (NPADS - 1 - i);
        if (cue[i] < lo) cue[i] = lo;
        if (cue[i] > hi) cue[i] = hi;
    }
}
static void find_cues(const song_t *S, int mode, unsigned *seed, int jitter, long *cue) {
    find_cues_raw(S, mode, seed, jitter, cue);
    normalize_chops(S, cue, 1);
}

/* ---------------- playing: a voice reads the song directly, or through the WSOLA stretcher ---------------- */
#define GN 2048                 /* grain length (output samples) */
#define GH (GN / 2)             /* hop */
#define TOL 512                 /* search +/- this many input samples */
static float HANN[GN];

typedef struct {
    int on, pad, note, held, stopping;
    long start, end;            /* input region */
    double pos;                 /* direct: read position */
    double rate;                /* direct: input samples per output sample */
    int stretch;
    double p, t;                /* stretch: pitch ratio (read rate inside grains), tempo ratio (input per output) */
    double nom, prev;           /* nominal grain position, actual start of the last grain */
    float acc[2][GN]; int opos; /* overlap-add buffer, read position in it */
    int first;
    int pad_stretched, pad_hop;
    long pad_duration;
    long played, max_out;
    float gain, env; float rel_step; int fade_in, fade_total;
    int flip; float fz[2][2];   /* FLIP: FLIP_REV / HALF / FILT, and the filter's state */
} voice_t;
enum { FLIP_REV = 1, FLIP_HALF = 2, FLIP_FILT = 4 };
#define CHOP_BITS (15u<<15)
#define FLIP_BITS (0xe0u | (1u<<14) | CHOP_BITS)   /* the FLIP switches' bits in ROLL_SENT[] (reported when the selected pad changes) */
static void filter_init(void);

static inline float smp(const song_t *S, double x, int c) {
    long i = (long)x;
    if (i < 0 || i + 1 >= S->frames) return 0;
    float fr = (float)(x - i);
    float a = S->lr[2 * i + c], b = S->lr[2 * (i + 1) + c];
    return (a + (b - a) * fr) * (1.0f / 32768.0f);
}
static inline float mono(const song_t *S, double x) { return 0.5f * (smp(S, x, 0) + smp(S, x, 1)); }

static inline float dms(const song_t *S, double x) {   /* the search copy at input position x */
    double d = x * (1.0 / DM);
    long i = (long)d;
    if (i < 0 || i >= S->ndm) return 0;
    float fr = (float)(d - i);
    return S->dm[i] + (S->dm[i + 1] - S->dm[i]) * fr;
}

/* best start near x for a grain that follows on from template position tp (both read at rate p):
 * a coarse search on the 5.5 kHz copy (steps of 8 input samples), then a fine one at full rate */
static double wsola_search(const song_t *S, double x, double tp, double p) {
    enum { PTS = GH / DM };
    float tpl[PTS], cand[PTS + 2 * (TOL / DM) + 2];
    double te = 0;
    for (int j = 0; j < PTS; j++) { tpl[j] = dms(S, tp + j * DM * p); te += tpl[j] * tpl[j]; }
    if (te < 1e-7 || !S->dm) return x;   /* silence: nothing to line up */
    /* the candidates' samples: for lag d (a multiple of DM), point j sits at x + d + j*DM*p. With p = 1 these are
     * shared between lags; otherwise read them per lag from the small copy (still cheap). */
    double best = -1e30; int bd = 0;
    int fast = fabs(p - 1.0) < 1e-9;
    if (fast) for (int k = 0; k < PTS + 2 * (TOL / DM) + 1; k++) cand[k] = dms(S, x - TOL + k * DM);
    for (int d = -TOL; d <= TOL; d += DM) {
        double num = 0, en = 1e-9;
        if (fast) {
            const float *c = cand + (d + TOL) / DM;
            for (int j = 0; j < PTS; j++) { num += c[j] * tpl[j]; en += c[j] * c[j]; }
        } else {
            for (int j = 0; j < PTS; j++) { float v = dms(S, x + d + j * DM * p); num += v * tpl[j]; en += v * v; }
        }
        double sc = num / sqrt(en);
        if (sc > best) { best = sc; bd = d; }
    }
    /* fine: +/- 4 samples around the best, 64 points of the full-rate signal */
    float ft[64];
    for (int j = 0; j < 64; j++) ft[j] = mono(S, tp + j * 16 * p);
    double fb = -1e30; int b2 = bd;
    for (int d = bd - 4; d <= bd + 4; d++) {
        if (d < -TOL || d > TOL) continue;
        double num = 0, en = 1e-9;
        for (int j = 0; j < 64; j++) { float v = mono(S, x + d + j * 16 * p); num += v * ft[j]; en += v * v; }
        double sc = num / sqrt(en);
        if (sc > fb) { fb = sc; b2 = d; }
    }
    return x + b2;
}

static void grain_add(voice_t *v, const song_t *S, double x, int first) {
    for (int j = 0; j < GN; j++) {
        float w = (first && j < GH) ? 1.0f : HANN[j];   /* the first grain starts at full level: no softened attack */
        double xi = x + j * v->p;
        v->acc[0][j] += smp(S, xi, 0) * w;
        v->acc[1][j] += smp(S, xi, 1) * w;
    }
}

static void wsola_next(voice_t *v, const song_t *S) {
    memmove(v->acc[0], v->acc[0] + GH, GH * sizeof(float)); memset(v->acc[0] + GH, 0, GH * sizeof(float));
    memmove(v->acc[1], v->acc[1] + GH, GH * sizeof(float)); memset(v->acc[1] + GH, 0, GH * sizeof(float));
    v->nom += GH * v->t;
    double x = wsola_search(S, v->nom, v->prev + GH * v->p, v->p);
    if (v->p > 0) { if (x < v->start) x = v->start; }
    else if (x > v->end - 1) x = v->end - 1;   /* REVERSE: grains read backwards from x */
    grain_add(v, S, x, 0);
    v->prev = x;
    v->opos = 0;
}

/* ---------------- engine instance ---------------- */
#define HISTORY_DEPTH 32
typedef struct {
    long cue[NPADS], auto_cue[NPADS];
    uint32_t fx[NPADS]; uint16_t stretch[NPADS]; unsigned char flip[NPADS];
    uint32_t shuffle_locks;
    int pad;
} history_state_t;

typedef struct {
    float p[NP];
    float host_bpm;
    char lib_name[128], track_name[160], info[128], status[128];
    unsigned display_rev;
    pthread_mutex_t text_mx;
    /* audio side */
    long cue[NPADS];
    history_state_t undo[HISTORY_DEPTH], redo[HISTORY_DEPTH];
    int undo_n, redo_n, history_group, history_pad;
    uint64_t history_ms, history_press_ms[2];
    uint32_t shuffle_locks, shuffle_seed; /* session-only lock mask; separate from worker RNG */
    long cursor;              /* selected chop edit position in source frames */
    long head_pos, head_view; /* independent playback/seek position and viewport anchor */
    int head_mode;            /* navigate/play without changing existing cues */
    int live_chop; /* source playback for real-time slicing */
    int cursor_edited; /* explicit seek keeps position when choosing a pad */
    unsigned pad_dirty;
    uint32_t chop_pad_dirty; /* absolute pad states for CHOP page */
    unsigned edit_gen, cue_job_gen; /* stale automatic results cannot overwrite manual edits */
    int last_pad;              /* last pad played: NUDGE moves it, KEYS plays it */
    uint64_t duplicate_press_ms; /* per-instance touch echo guard; not saved */
    int tshift;                /* x2 / /2 taps on the found tempo: -2..2 (half time, double time) */
    long auto_cue[NPADS];      /* the cues as found: RESET CUE goes back to these */
    int ph_voice;              /* WAVE page: the voice whose position is the playhead */
    int ph_col; long ph_tick;  /* playhead column shown (-1 none), and a counter so it's checked every ~23 ms */
    int ph_lo, ph_hi;          /* the columns already played by that voice (lit), -1 none */
    long hd_sent_a, hd_sent_b;
    int hd_sent_valid, hd_budget;
    unsigned hd_epoch, hd_dirty_next;
    float hd_values[HD_VALUES]; /* engine-side snapshot; wrapper serializes access */
    uint32_t hd_dirty[HD_WORDS];
    pthread_mutex_t hd_mx; /* engine only trylocks; worker never computes under it */
    unsigned hd_req_seq, hd_req_epoch, hd_worker_seq;
    long hd_req_a, hd_req_b;
    int hd_result_valid;
    unsigned hd_result_epoch, hd_result_seq;
    float hd_result[HD_VALUES];
    unsigned char marker_view[WCOLS], marker_sent[WCOLS];
    uint64_t marker_priority[6];
    int marker_budget;
    unsigned char pad_sent[BANK_PADS];
    unsigned char chop_pad_sent[NPADS];
    uint64_t ph_dirty[6];      /* WAVE columns whose picture the playhead changed: told to the host (mpc_engine_changed) */
    int learn_armed, last_note;
    int pad_map[NPADS], pad_map_work[NPADS], pad_map_valid, pad_map_count, learn_bank;
    char pad_map_path[1024];
    int rq_pad_map, pad_map_save[NPADS];
    voice_t v[NVOICES];
    song_t *cur;
    /* hand-over from the worker */
    pthread_mutex_t xfer_mx;
    song_t *next, *garbage;
    long pend_cue[NPADS]; int pend_cues;
    /* worker */
    pthread_t th; int th_ok;
    pthread_mutex_t mx; pthread_cond_t cv;
    int quit;
    int rq_random, rq_prev, rq_next, rq_lib, rq_cues, rq_save, rq_restore, rq_rescan, rq_pick, rq_kit;
    pthread_mutex_t lib_mx;    /* the library list: the worker rescans it, the screen reads names from it (BROWSE) */
    int bpage;                 /* BROWSE: the page shown */
    char browser_dir[BROWSER_PATH], pick_path[BROWSER_PATH];
    int pick_is_dir;
    crate_library_t crate_lib; /* protected by lib_mx */
    char crate_db_path[1024];
    int crate_view;
    int crate_order[BROWSER_MAX], crate_count, crate_sort; /* lib_mx */
    char crate_query[33], crate_details[128];
    unsigned crate_meta_gen;
    int crate_search_dirty;
    crate_job_t crate_queue[CRATE_QUEUE_MAX];
    int crate_qn; /* mx protects queue */
    int crate_prefs_dirty, crate_auto_save, crate_volume_save;
    char crate_selected[BROWSER_PATH]; /* guarded by lib_mx; never replaces the loaded song */
    /* Preview worker owns decoding; mutex protects buffer publication and short audio reads. */
    pthread_mutex_t preview_mx;
    pthread_cond_t preview_cv;
    pthread_t preview_th;
    int preview_ok, preview_quit, preview_job;
    unsigned preview_gen;
    char preview_path[BROWSER_PATH];
    int16_t *preview_lr;
    long preview_frames, preview_pos;
    int preview_state; /* 0 idle, 1 decoding, 2 playing, 3 ended, 4 error */
    float preview_gain;
    time_t quiet_until;        /* list taps are ignored until then: a project opening sets values, it doesn't tap */
    char restore_path[512];
    long restore_cue[NPADS]; int restore_ncue;
    library_t libs;
    int cur_lib, cur_entry;
    song_t *wsong;             /* the newest song (worker side; read-only once made) */
    unsigned seed;
    unsigned pending;          /* ROLL_SENT[] bits: parameters the plugin changed, for the host to read back */
    unsigned char flip[NPADS]; /* each pad's FLIP switches (FLIP_REV | FLIP_HALF | FLIP_FILT) */
    unsigned char restore_flip[NPADS];
    uint32_t chop_fx[NPADS], restore_fx[NPADS];
    uint16_t pad_stretch[NPADS], restore_stretch[NPADS]; /* zero = 100% */
    unsigned pad_hits;         /* pads played: BEAT CHOP moves on 4 bars if none was played since the last one */
    unsigned chop_hits; long chop_at; int chopped;
    int saved_lib; char saved_path[512];
    pt_theme_t theme;   /* which look MPC loads next time: not part of the saved state */
    pm_manual_t manual; /* the MANUAL tab's page: not part of the sound or the saved state */
} pw_t;

static int16_t *preview_decode(pw_t *s, unsigned gen, const char *path, long *out_frames) {
    dec_t d;
    if (dec_open(&d, path)) return NULL;
    if (d.ch > 32) { dec_close(&d); return NULL; }
    long cap = (long)(30L * FS);
    int16_t *out = malloc((size_t)cap * 2 * sizeof *out);
    enum { CH = 4096 };
    int16_t *chunk = malloc((size_t)CH * d.ch * sizeof *chunk);
    if (!out || !chunk) { free(out); free(chunk); dec_close(&d); return NULL; }
    double ratio = (double)d.rate / FS;   /* input frames per output frame */
    long base = 0;                        /* input index of chunk[0] */
    float prev[2] = {0, 0};               /* input frame base-1 */
    double opos = 0;                      /* input position of the next output frame */
    long nout = 0;
    for (;;) {
        if (__atomic_load_n(&s->preview_gen,__ATOMIC_ACQUIRE)!=gen) { nout=0; break; }
        long n = dec_read(&d, chunk, CH);
        if (n <= 0) break;
        if (d.rate == FS) {
            for (long i = 0; i < n && nout < cap; i++, nout++) {
                int16_t l = chunk[i * d.ch], r = d.ch > 1 ? chunk[i * d.ch + 1] : l;
                out[2 * nout] = l; out[2 * nout + 1] = r;
            }
        } else {
            while (nout < cap) {
                long i0 = (long)floor(opos);
                if (i0 + 1 >= base + n) break;   /* needs the next chunk */
                double fr = opos - i0;
                for (int c = 0; c < 2; c++) {
                    int cc = d.ch > 1 ? c : 0;
                    float a = i0 < base ? prev[c] : chunk[(i0 - base) * d.ch + cc];
                    float b = chunk[(i0 + 1 - base) * d.ch + cc];
                    float y = (float)(a + (b - a) * fr);
                    out[2 * nout + c] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
                }
                nout++;
                opos = nout * ratio;
            }
            for (int c = 0; c < 2; c++) prev[c] = chunk[(n - 1) * d.ch + (d.ch > 1 ? c : 0)];
            base += n;
        }
        if (nout >= cap) break;
    }
    free(chunk);
    dec_close(&d);
    if (nout <= 0) { free(out); return NULL; }
    int16_t *shrunk = realloc(out, (size_t)nout * 2 * sizeof *out);
    *out_frames = nout;
    return shrunk ? shrunk : out;
}


/* All disk I/O and allocation are on a separate preview worker. No changes to loaded-song processing. */
static void preview_stop(pw_t *s) {
    pthread_mutex_lock(&s->preview_mx);
    __atomic_add_fetch(&s->preview_gen,1,__ATOMIC_RELEASE);
    s->preview_job=0; s->preview_state=0; s->preview_pos=0;
    pthread_mutex_unlock(&s->preview_mx);
}
static void preview_request(pw_t *s, const char *path) {
    pthread_mutex_lock(&s->preview_mx);
    __atomic_add_fetch(&s->preview_gen,1,__ATOMIC_RELEASE);
    s->preview_job=0; s->preview_pos=0; s->preview_state=0;
    if(path && *path && s->preview_ok) {
        snprintf(s->preview_path,sizeof s->preview_path,"%s",path);
        s->preview_job=1; s->preview_state=1;
        pthread_cond_signal(&s->preview_cv);
    } else if(path && *path) s->preview_state=4;
    pthread_mutex_unlock(&s->preview_mx);
}
static void preview_selected(pw_t *s) {
    char path[BROWSER_PATH];
    pthread_mutex_lock(&s->lib_mx);
    snprintf(path,sizeof path,"%s",s->crate_selected);
    pthread_mutex_unlock(&s->lib_mx);
    preview_request(s,path);
}
static void *preview_worker(void *arg) {
    pw_t *s=arg;
    for (;;) {
        pthread_mutex_lock(&s->preview_mx);
        while(!s->preview_quit && !s->preview_job) pthread_cond_wait(&s->preview_cv,&s->preview_mx);
        if(s->preview_quit) { pthread_mutex_unlock(&s->preview_mx); break; }
        char path[BROWSER_PATH]; snprintf(path,sizeof path,"%s",s->preview_path);
        unsigned gen=__atomic_load_n(&s->preview_gen,__ATOMIC_ACQUIRE);
        s->preview_job=0;
        int16_t *old=s->preview_lr; s->preview_lr=NULL; s->preview_frames=0;
        pthread_mutex_unlock(&s->preview_mx);
        free(old);
        long frames=0; struct stat st;
        int16_t *lr=(!stat(path,&st) && S_ISREG(st.st_mode) && audio_file(path)) ? preview_decode(s,gen,path,&frames) : NULL;
        pthread_mutex_lock(&s->preview_mx);
        if(!s->preview_quit && gen==__atomic_load_n(&s->preview_gen,__ATOMIC_ACQUIRE)) {
            s->preview_lr=lr; lr=NULL; s->preview_frames=frames; s->preview_pos=0;
            s->preview_state=s->preview_lr?2:4;
        }
        pthread_mutex_unlock(&s->preview_mx);
        free(lr);
    }
    return NULL;
}
static void preview_mix(pw_t *s, float *l, float *r, int n) {
    /* Never wait for the decoder or allocator in render(). */
    if(pthread_mutex_trylock(&s->preview_mx)) return;
    if(s->preview_state==2 && s->preview_lr) {
        for(int i=0;i<n && s->preview_pos<s->preview_frames;i++,s->preview_pos++) {
            long k=s->preview_pos;
            l[i]+=s->preview_lr[2*k]*(s->preview_gain/32768.0f);
            r[i]+=s->preview_lr[2*k+1]*(s->preview_gain/32768.0f);
        }
        if(s->preview_pos>=s->preview_frames) s->preview_state=3;
    }
    pthread_mutex_unlock(&s->preview_mx);
}


static double song_bpm(const pw_t *s, const song_t *S) { return S->bpm * ldexp(1.0, s->tshift); }   /* the tempo as the user hears it */
static void set_text(pw_t *s, char *dst, size_t n, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void set_text(pw_t *s, char *dst, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    pthread_mutex_lock(&s->text_mx);
    vsnprintf(dst, n, fmt, ap);
    s->display_rev++;
    pthread_mutex_unlock(&s->text_mx);
    va_end(ap);
}

static int key_shift(const pw_t *s, const song_t *S) {   /* semitones to the chosen key, -6..+5 */
    int t = (int)lroundf(s->p[P_KEY]);
    if (t <= 0 || !S) return 0;
    int d = ((t - 1) - S->key % 12 + 12) % 12;
    return d > 5 ? d - 12 : d;
}

static void show_info(pw_t *s, const song_t *S) {
    if (!S) return;
    char k[32], k2[32];
    key_text(S->key, k, sizeof k);
    int sh = key_shift(s, S);
    if ((int)lroundf(s->p[P_KEY]) > 0) {
        key_text((S->key % 12 + sh + 12) % 12 + (S->key >= 12 ? 12 : 0), k2, sizeof k2);
        set_text(s, s->info, sizeof s->info, "%.1f BPM  |  %s", song_bpm(s, S), k2);
    } else set_text(s, s->info, sizeof s->info, "%.1f BPM  |  %s", song_bpm(s, S), k);
}

/* Store zero for the neutral setting so old projects and new songs default to 100%. */
static unsigned stretch_percent(const pw_t *s, int pad) {
    unsigned p=__atomic_load_n(&s->pad_stretch[pad], __ATOMIC_RELAXED);
    return p>=50 && p<=200 ? p : 100;
}
static void stretch_set(pw_t *s, int pad, unsigned p) {
    __atomic_store_n(&s->pad_stretch[pad], (uint16_t)(p>=50 && p<=200 && p!=100 ? p : 0), __ATOMIC_RELAXED);
}
/* Atomic packed per-pad settings. Zero preserves original playback. */
static const unsigned fx_shift[4]={0,5,11,20}, fx_mask[4]={31,63,511,2047};
static const int fx_min[4]={-12,-24,0,0}, fx_max[4]={12,6,500,2000};
static int fx_value(uint32_t word,int k) {
    int n=(word>>fx_shift[k])&fx_mask[k];
    if(k<2 && n>(int)(fx_mask[k]/2)) n-=(int)fx_mask[k]+1;
    return n<fx_min[k] || n>fx_max[k] ? 0 : n;
}
static uint32_t fx_with(uint32_t word,int k,int n) {
    if(n<fx_min[k]) n=fx_min[k]; if(n>fx_max[k]) n=fx_max[k];
    return (word & ~(fx_mask[k]<<fx_shift[k])) | (((uint32_t)n&fx_mask[k])<<fx_shift[k]);
}
static uint32_t fx_clean(uint32_t word) {
    uint32_t out=0; for(int k=0;k<4;k++) out=fx_with(out,k,fx_value(word,k)); return out;
}
static uint32_t fx_get(const pw_t *s,int pad) { return __atomic_load_n(&s->chop_fx[pad],__ATOMIC_RELAXED); }
static void fx_set(pw_t *s,int pad,uint32_t word) { __atomic_store_n(&s->chop_fx[pad],word,__ATOMIC_RELAXED); }
/* Search only the current view. Keep original entry order and identity intact. */
/* Wrapper serializes parameter, MIDI and render entry points. The worker
 * never writes these stacks; asynchronous cue results are recorded at handover. */
static uint64_t history_now(void) {
    struct timespec t; if(clock_gettime(CLOCK_MONOTONIC,&t)) return 0;
    return (uint64_t)t.tv_sec*1000u+(uint64_t)t.tv_nsec/1000000u;
}
static void history_capture(pw_t *s,history_state_t *h) {
    memcpy(h->cue,s->cue,sizeof h->cue); memcpy(h->auto_cue,s->auto_cue,sizeof h->auto_cue);
    memcpy(h->flip,s->flip,sizeof h->flip);
    for(int i=0;i<NPADS;i++){h->fx[i]=fx_get(s,i);h->stretch[i]=stretch_percent(s,i);}
    h->shuffle_locks=s->shuffle_locks;
    h->pad=s->last_pad;
}
static int history_equal(const history_state_t *a,const history_state_t *b) {
    return !memcmp(a->cue,b->cue,sizeof a->cue) && !memcmp(a->auto_cue,b->auto_cue,sizeof a->auto_cue) &&
           !memcmp(a->fx,b->fx,sizeof a->fx) && !memcmp(a->stretch,b->stretch,sizeof a->stretch) && !memcmp(a->flip,b->flip,sizeof a->flip) && a->shuffle_locks==b->shuffle_locks;
}
static void history_push(history_state_t *a,int *n,const history_state_t *h) {
    if(*n==HISTORY_DEPTH){memmove(a,a+1,(HISTORY_DEPTH-1)*sizeof *a);--*n;}
    a[(*n)++]=*h;
}
static void history_clear(pw_t *s){s->undo_n=s->redo_n=s->history_group=0;s->history_ms=s->history_press_ms[0]=s->history_press_ms[1]=0;}
static void history_record(pw_t *s,const history_state_t *before,int group) {
    history_state_t after;history_capture(s,&after);
    if(history_equal(before,&after)){if(before->pad!=after.pad)s->history_group=0;return;}
    uint64_t now=history_now();
    if(!group || !now || s->history_group!=group || s->history_pad!=before->pad || !s->history_ms || now-s->history_ms>450 || !s->undo_n || s->redo_n)
        history_push(s->undo,&s->undo_n,before);
    s->redo_n=0;s->history_group=group;s->history_pad=before->pad;s->history_ms=now;
}
static int crate_cmp(const void *a,const void *b,void *arg) {
    pw_t *s=arg; const entry_t *x=&s->libs.e[*(const int*)a], *y=&s->libs.e[*(const int*)b];
    if(x->is_dir!=y->is_dir)return y->is_dir-x->is_dir;
    int r=strcasecmp(x->name,y->name);if(!r)r=strcmp(x->name,y->name);if(!r)r=strcmp(x->path,y->path);
    return s->crate_sort==2?(r>0?-1:r<0?1:0):r;
}
static void crate_reindex(pw_t*s) { /* lib_mx held */
    s->crate_count=0;
    for(int k=0;k<s->libs.n;k++)if(!s->crate_query[0]||strcasestr(s->libs.e[k].name,s->crate_query))s->crate_order[s->crate_count++]=k;
    if(s->crate_sort && s->crate_count>1)qsort_r(s->crate_order,s->crate_count,sizeof(int),crate_cmp,s);
    s->bpage=0;
}
static int crate_index(pw_t*s,int row){int k=s->bpage*NROWS+row;return k>=0&&k<s->crate_count?s->crate_order[k]:-1;}
static void crate_clear_details(pw_t*s){s->crate_meta_gen++;snprintf(s->crate_details,sizeof s->crate_details,"--");}
static void crate_metadata(pw_t*s,const char*path,unsigned gen){
    char info[128]="UNAVAILABLE";struct stat st;dec_t d;
    if(!stat(path,&st)&&S_ISREG(st.st_mode)&&!dec_open(&d,path)){
        uint64_t frames=d.kind==0?d.wav.totalPCMFrameCount:d.kind==1?d.flac->totalPCMFrameCount:0;
        char dur[32]="--";if(frames){double sec=(double)frames/d.rate; if(sec<36000000)snprintf(dur,sizeof dur,"%u:%04.1f",(unsigned)(sec/60),fmod(sec,60));}
        snprintf(info,sizeof info,"%s | %s | %.2f MB",d.kind==0?"WAV":d.kind==1?"FLAC":"MP3",dur,(double)st.st_size/1000000);dec_close(&d);
    }
    pthread_mutex_lock(&s->lib_mx);if(gen==s->crate_meta_gen&&!strcmp(path,s->crate_selected))snprintf(s->crate_details,sizeof s->crate_details,"%s",info);pthread_mutex_unlock(&s->lib_mx);
}
/* Publish virtual views without changing the actual folder or loaded sample. */
static void crate_virtual(pw_t *s,int view) {
    preview_stop(s);
    library_t fresh={0};
    pthread_mutex_lock(&s->lib_mx);
    crate_library_t *d=&s->crate_lib;
    const char (*list)[BROWSER_PATH]=view==CRATE_FAVORITES?d->favorites:view==CRATE_RECENT?d->recent:d->shortcuts;
    uint32_t n=view==CRATE_FAVORITES?d->nf:view==CRATE_RECENT?d->nr:d->ns;
    for(uint32_t k=0;k<n;k++) if(!lib_add(&fresh,list[k],view==CRATE_SHORTCUTS)) break;
    library_free(&s->libs);s->libs=fresh;s->crate_view=view;s->bpage=0;s->cur_entry=-1;s->crate_selected[0]=0; s->crate_query[0]=0; crate_clear_details(s); crate_reindex(s);
    pthread_mutex_unlock(&s->lib_mx);
    set_text(s,s->status,sizeof s->status,n?"SELECT A SAVED ENTRY":"NO SAVED ENTRIES YET");
}
static void crate_job(pw_t *s,const crate_job_t *j) {
    if(j->op==CL_METADATA){crate_metadata(s,j->path,(unsigned)j->value);return;}
    /* Cross-instance serialization: read current disk copy before each edit. */
    crate_library_t *d=malloc(sizeof *d);if(!d)return;
    int fd=-1,locked=0,readable=0,changed=0,result=0;
    if(s->crate_db_path[0]) {
        char lock[1100];snprintf(lock,sizeof lock,"%s.lock",s->crate_db_path);
        fd=open(lock,O_CREAT|O_RDWR,0600);if(fd>=0 && flock(fd,LOCK_EX)==0)locked=1;
    }
    if(locked) readable=cl_read(s->crate_db_path,d);
    if(!readable) {pthread_mutex_lock(&s->lib_mx);*d=s->crate_lib;pthread_mutex_unlock(&s->lib_mx);}
    switch(j->op) {
    case CL_TOGGLE_FAV: result=cl_toggle(d->favorites,&d->nf,CRATE_FAV_MAX,j->path);changed=result>=0;break;
    case CL_TOGGLE_PIN: result=cl_toggle(d->shortcuts,&d->ns,CRATE_PIN_MAX,j->path);changed=result>=0;break;
    case CL_ADD_REC:cl_recent(d,j->path);changed=1;break;
    case CL_PREF_AUTO:d->auto_preview=j->value!=0;changed=1;break;
    case CL_PREF_VOL:d->volume_tenths=j->value;changed=1;break;
    default:break;
    }
    int saved=!changed || (locked && readable && cl_write(s->crate_db_path,d));
    if(fd>=0){if(locked)flock(fd,LOCK_UN);close(fd);}
    pthread_mutex_lock(&s->lib_mx);s->crate_lib=*d;int view=s->crate_view;pthread_mutex_unlock(&s->lib_mx);free(d);
    if(j->op>=CL_VIEW_FAV && j->op<=CL_VIEW_PIN) crate_virtual(s,j->op);
    else if((j->op==CL_TOGGLE_FAV && view==CRATE_FAVORITES) || (j->op==CL_TOGGLE_PIN && view==CRATE_SHORTCUTS)) crate_virtual(s,view);
    if(!saved) set_text(s,s->status,sizeof s->status,"CRATE MEMORY ONLY - STORAGE NOT WRITABLE OR INVALID");
    else if(j->op==CL_TOGGLE_FAV || j->op==CL_TOGGLE_PIN)
        set_text(s,s->status,sizeof s->status,result<0?"CRATE LIST FULL":result?"SAVED TO CRATE":"REMOVED FROM CRATE");
    else {pthread_mutex_lock(&s->text_mx);s->display_rev++;pthread_mutex_unlock(&s->text_mx);}
}
static void crate_enqueue(pw_t *s,int op,const char *path) {
    pthread_mutex_lock(&s->mx);
    int ok=s->crate_qn<CRATE_QUEUE_MAX;
    if(ok){crate_job_t *j=&s->crate_queue[s->crate_qn++];memset(j,0,sizeof *j);j->op=op;if(path)snprintf(j->path,sizeof j->path,"%s",path);pthread_cond_signal(&s->cv);}
    pthread_mutex_unlock(&s->mx);
    if(!ok)set_text(s,s->status,sizeof s->status,"CRATE BUSY - TRY AGAIN");
}
static void crate_meta_request(pw_t*s,const char*path,unsigned gen){
    pthread_mutex_lock(&s->mx);
    for(int i=0;i<s->crate_qn;)if(s->crate_queue[i].op==CL_METADATA){memmove(s->crate_queue+i,s->crate_queue+i+1,(--s->crate_qn-i)*sizeof(crate_job_t));}else i++;
    if(s->crate_qn<CRATE_QUEUE_MAX){crate_job_t*j=&s->crate_queue[s->crate_qn++];memset(j,0,sizeof *j);j->op=CL_METADATA;j->value=(int)gen;snprintf(j->path,sizeof j->path,"%s",path);pthread_cond_signal(&s->cv);}
    pthread_mutex_unlock(&s->mx);
}
static void crate_pref(pw_t *s,int bit,int value) {
    if(time(NULL)<s->quiet_until)return;
    pthread_mutex_lock(&s->mx);s->crate_prefs_dirty|=bit;
    if(bit==1)s->crate_auto_save=value;else s->crate_volume_save=value;
    pthread_cond_signal(&s->cv);pthread_mutex_unlock(&s->mx);
}
static int load_path(pw_t *s, const char *path, const long *cues, int ncues, const uint16_t *stretch, const uint32_t *fx, const unsigned char *flip) {
    preview_stop(s);
    struct stat st;
    if (!path[0] || strlen(path) >= BROWSER_PATH || !audio_file(path) || stat(path, &st) || !S_ISREG(st.st_mode)) {
        set_text(s, s->status, sizeof s->status, "SAMPLE NOT FOUND - OPEN LOAD"); return 0;
    }
    const char *name = strrchr(path, '/'); name = name ? name + 1 : path;
    set_text(s, s->status, sizeof s->status, "LOADING...");
    song_t *S = calloc(1, sizeof *S);
    if (!S) return 0;
    S->lr = decode(path, &S->frames);
    if (!S->lr) { free(S); set_text(s, s->status, sizeof s->status, "CAN'T READ THIS FILE - TRY ANOTHER"); return 0; }
    snprintf(S->name, sizeof S->name, "%s", name);
    char *dot = strrchr(S->name, '.');
    if (dot) *dot = 0;
    snprintf(S->path, sizeof S->path, "%s", path);
    drive_of(path, S->drive, sizeof S->drive);
    set_text(s, s->status, sizeof s->status, "LISTENING FOR TEMPO AND KEY...");
    analyse_env(S);
    prepare_wave(S);
    S->bpm = bpm_from_name(name);
    int named = S->bpm > 0;
    const float *bo = S->beat_o ? S->beat_o : S->onset;
    if (!S->bpm) S->bpm = detect_bpm(bo, S->nh);
    if (S->bpm <= 0) S->bpm = 90;
    if (!detect_loop(S, named)) S->beat0 = find_downbeat(bo, S->nh, S->bpm);
    S->key = detect_key(S);
    if (!cues) s->tshift = 0;   /* a new song starts at the tempo found */
    if (cues && flip) memcpy(S->flip0, flip, NPADS);
    if (cues && stretch) memcpy(S->stretch0, stretch, sizeof S->stretch0);
    if (cues && fx) memcpy(S->chop_fx0, fx, sizeof S->chop_fx0);
    if (cues && (ncues == NPADS || ncues == BANK_PADS)) {
        for (int k = 0; k < NPADS; k++) S->cue0[k] = k>=ncues || cues[k] < 0 ? -1 : cues[k] >= S->frames ? S->frames - 1 : cues[k];
    } else { for (int k=0;k<NPADS;k++) S->cue0[k]=-1; }
    s->wsong = S;
    pthread_mutex_lock(&s->lib_mx);
    s->cur_entry = -1;
    for (int j = 0; j < s->libs.n; j++) if (!strcmp(s->libs.e[j].path, path)) { s->cur_entry = j; break; }
    pthread_mutex_unlock(&s->lib_mx);
    set_text(s, s->track_name, sizeof s->track_name, "%s", S->name);
    show_info(s, S);
    set_text(s, s->status, sizeof s->status, "READY - HIT LIVE CHOP OR SEEK AND TAP PADS");
    pthread_mutex_lock(&s->mx);
    snprintf(s->saved_path, sizeof s->saved_path, "%s", path);
    pthread_mutex_unlock(&s->mx);
    pthread_mutex_lock(&s->xfer_mx);
    if (s->next) song_free(s->next);   /* never played: safe to drop */
    s->next = S;
    s->pend_cues = 0;
    pthread_mutex_unlock(&s->xfer_mx);
    return 1;
}

/* ---- SAVE PADS: render each pad offline, as heard, to a WAV file ---- */
static void voice_setup(pw_t *s, voice_t *v, const song_t *S, long start, long end, int semis, int play_mode, int held, int fx_pad);
static int voice_render(pw_t *s, voice_t *v, const song_t *S, float *l, float *r, int n);
static void voice_flip(voice_t *v, const song_t *S, int flags);
static void voice_pad_stretch(voice_t *v, const song_t *S, unsigned percent);

static int write_wav(const char *path, const float *lr, long frames) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    long data = frames * 4;
    unsigned char h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                           0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    long riff = 36 + data;
    for (int i = 0; i < 4; i++) { h[4 + i] = (riff >> (8 * i)) & 255; h[40 + i] = (data >> (8 * i)) & 255; }
    fwrite(h, 1, 44, f);
    for (long i = 0; i < frames * 2; i++) {
        float y = lr[i];
        if (y > 1) y = 1;
        if (y < -1) y = -1;
        int16_t q = (int16_t)lrintf(y * 32767.0f);
        fputc(q & 255, f); fputc((q >> 8) & 255, f);
    }
    return fclose(f);
}

/* pad `pad` as it plays, at most 16 s (malloc'd stereo frames in *frames; NULL if out of memory). HOLD saves as TO NEXT
   CUE: a saved sample can't know how long the pad is held. */
static float *render_pad(pw_t *s, const song_t *S, const long *cue, int pad, long *frames) {
    if (cue[pad] < 0) { *frames = 0; return NULL; }
    long maxf = 16L * FS;
    float *buf = malloc((size_t)maxf * 2 * sizeof *buf), l[256], r[256];
    voice_t *v = calloc(1, sizeof *v);
    if (!buf || !v) { free(buf); free(v); return NULL; }
    int pm = (int)lroundf(s->p[P_PLAY_MODE]);
    if (pm == PLAY_HOLD) pm = PLAY_TO_NEXT;
    long start = cue[pad], end = S->frames;
    for (int j = 0; j < NPADS; j++) if (cue[j] > start && cue[j] < end) end = cue[j];
    if (pm != PLAY_TO_NEXT) end = S->frames;
    voice_setup(s, v, S, start, end, 0, pm, 0, pad);
    voice_flip(v, S, s->flip[pad]);
    voice_pad_stretch(v, S, stretch_percent(s, pad));
    long n = 0;
    while (n < maxf) {
        int want = maxf - n < 256 ? (int)(maxf - n) : 256;
        int got = voice_render(s, v, S, l, r, want);
        for (int i = 0; i < got; i++) { buf[2 * (n + i)] = l[i]; buf[2 * (n + i) + 1] = r[i]; }
        n += got;
        if (got < want) break;
    }
    free(v);
    *frames = n;
    return buf;
}

static void clean_name(char *dst, size_t n, const char *src) {
    size_t k = 0;
    for (const char *c = src; *c && k < n - 1; c++)
        dst[k++] = (*c == '/' || *c == '\\' || *c == ':' || *c == '*' || *c == '?' || *c == '"' || *c == '<' || *c == '>' || *c == '|') ? '-' : *c;
    dst[k] = 0;
}

static void save_pads(pw_t *s, const song_t *S, const long *cue) {
    if (!S) { set_text(s, s->status, sizeof s->status, "LOAD A SONG FIRST"); return; }
    const char *drive = S->drive[0] ? S->drive : s->libs.root_drive;
    if (!drive[0]) { set_text(s, s->status, sizeof s->status, "NO DRIVE TO SAVE TO"); return; }
    char clean[100];
    clean_name(clean, sizeof clean, S->name);
    char dir[512], sub[700];
    snprintf(dir, sizeof dir, "%s/" LIST_DIR, drive);
    mkdir(dir, 0777);
    snprintf(sub, sizeof sub, "%s/%s", dir, clean);
    mkdir(sub, 0777);
    int saved = 0;
    for (int pad = 0; pad < NPADS; pad++) {
        if (cue[pad] < 0) continue;
        set_text(s, s->status, sizeof s->status, "SAVING PAD %d OF 32...", pad + 1);
        long n = 0;
        float *buf = render_pad(s, S, cue, pad, &n);
        if (!buf) { set_text(s, s->status, sizeof s->status, "OUT OF MEMORY"); return; }
        char path[900];
        snprintf(path, sizeof path, "%s/%s %02d.wav", sub, clean, pad + 1);
        if (n > 0 && !write_wav(path, buf, n)) saved++;
        free(buf);
    }
    if (saved) set_text(s, s->status, sizeof s->status, "SAVED %d PADS: GAWDSample/%.40s", saved, clean);
    else set_text(s, s->status, sizeof s->status, "COULDN'T WRITE THE WAV FILES");
}

/* ---------------- SAVE KIT ---------------- */
#include "kit_writer.h"

/* where kits go: the first line of PotentialWax/kit-folder.txt on the song's drive, else of PotentialBreaks/kit-folder.txt
   there (one programs folder for both plugins), else PotentialWax/Kits on that drive */
static void kit_folder(const char *drive, char *dir, size_t n) {
    static const char *const LISTS[] = {LIST_DIR "/kit-folder.txt", "GAWDSample/kit-folder.txt"};
    snprintf(dir, n, "%s/" LIST_DIR "/Kits", drive);
    for (size_t k = 0; k < sizeof LISTS / sizeof *LISTS; k++) {
        char p[600];
        snprintf(p, sizeof p, "%s/%s", drive, LISTS[k]);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        char line[512] = "";
        int got = fgets(line, sizeof line, f) != NULL;
        fclose(f);
        if (!got) continue;
        size_t m = strlen(line);
        while (m && (line[m - 1] == '\n' || line[m - 1] == '\r' || line[m - 1] == ' ')) line[--m] = 0;
        if (line[0] == '/') { snprintf(dir, n, "%s", line); return; }
        if (line[0] && line[0] != '#') { snprintf(dir, n, "%s/%s", drive, line); return; }
    }
}

typedef struct { pw_t *s; const song_t *S; const long *cue; } kit_ctx_t;
static float *kit_get(void *ctx, int pad, long *frames) {
    kit_ctx_t *k = ctx;
    set_text(k->s, k->s->status, sizeof k->s->status, "SAVING THE KIT: PAD %d OF 16...", pad + 1);
    return render_pad(k->s, k->S, k->cue, pad, frames);
}
static void kit_done(void *ctx, int pad, float *lr) { (void)ctx; (void)pad; free(lr); }

static void wr16(FILE *f, int v) { fputc((v >> 8) & 255, f); fputc(v & 255, f); }
static void wr32(FILE *f, long v) { wr16(f, (int)((v >> 16) & 0xFFFF)); wr16(f, (int)(v & 0xFFFF)); }
static void wrvar(FILE *f, unsigned long v) {
    unsigned char b[5]; int n = 0;
    b[n++] = v & 127;
    while (v >>= 7) b[n++] = 128 | (v & 127);
    while (n--) fputc(b[n], f);
}

/* the kit's MIDI: pads A01-A16 (notes 36-51) one after another, each for beats[pad] (on a 1/16 grid), so it plays the 16
   cues in order at the kit's tempo */
static int write_kit_midi(const char *path, const long *frames, const double *beats, double bpm) {
    const int PPQ = 96;
    char *buf = NULL; size_t blen = 0;
    FILE *t = open_memstream(&buf, &blen);
    if (!t) return -1;
    long us = (long)(60000000.0 / bpm);
    fputc(0, t); fputc(0xFF, t); fputc(0x51, t); fputc(3, t); fputc((us >> 16) & 255, t); fputc((us >> 8) & 255, t); fputc(us & 255, t);
    long at = 0, last = 0;
    for (int pad = 0; pad < BANK_PADS; pad++) {
        if (frames[pad] <= 1) continue;
        long len = lround(beats[pad] * 4.0) * (PPQ / 4);   /* whole 1/16 notes */
        if (len < PPQ / 4) len = PPQ / 4;
        wrvar(t, (unsigned long)(at - last)); fputc(0x90, t); fputc(36 + pad, t); fputc(100, t);
        wrvar(t, (unsigned long)(len > 1 ? len - 1 : 1)); fputc(0x80, t); fputc(36 + pad, t); fputc(0, t);
        last = at + (len > 1 ? len - 1 : 1);
        at += len;
    }
    long end = (at + 4 * PPQ - 1) / (4 * PPQ) * (4 * PPQ);   /* to the end of the bar */
    wrvar(t, (unsigned long)(end > last ? end - last : 0)); fputc(0xFF, t); fputc(0x2F, t); fputc(0, t);
    fclose(t);
    FILE *f = fopen(path, "wb");
    if (!f) { free(buf); return -1; }
    fwrite("MThd", 1, 4, f); wr32(f, 6); wr16(f, 0); wr16(f, 1); wr16(f, PPQ);
    fwrite("MTrk", 1, 4, f); wr32(f, (long)blen); fwrite(buf, 1, blen, f);
    free(buf);
    return fclose(f);
}

/* SAVE KIT: the 16 pads as heard, as an MPC drum program (kit_writer.h), and the MIDI that plays them in order */
static void save_kit(pw_t *s, const song_t *S, const long *cue) {
    if (!S) { set_text(s, s->status, sizeof s->status, "LOAD A SONG FIRST"); return; }
    const char *drive = S->drive[0] ? S->drive : s->libs.root_drive;
    if (!drive[0]) { set_text(s, s->status, sizeof s->status, "NO DRIVE TO SAVE TO"); return; }
    for (int k=BANK_PADS;k<NPADS;k++) if(cue[k]>=0) {
        set_text(s,s->status,sizeof s->status,"32 CHOP KIT NOT SUPPORTED - USE SAVE PADS"); return;
    }
    for (int k = 0; k < BANK_PADS; k++) if (cue[k] < 0) {
        set_text(s, s->status, sizeof s->status, "KIT NEEDS 16 CHOPS - USE SAVE PADS FOR EMPTY SLOTS"); return;
    }
    double bpm = song_bpm(s, S);
    if ((int)lroundf(s->p[P_TEMPO]) == 1 && s->host_bpm > 20) bpm = s->host_bpm;   /* MATCH MPC: the pads play at its tempo */
    if (!(bpm > 20)) bpm = 120;
    char dir[600], clean[100], want[140], name[112], err[96];
    kit_folder(drive, dir, sizeof dir);
    clean_name(clean, sizeof clean, S->name);
    snprintf(want, sizeof want, "%.100s %.0f", clean, bpm);
    kit_ctx_t k = {s, S, cue};
    long frames[NPADS];
    if (kit_write_cb(dir, want, bpm, BANK_PADS, kit_get, kit_done, &k, frames, name, sizeof name, err, sizeof err)) {
        set_text(s, s->status, sizeof s->status, "%s", err);
        return;
    }
    /* each pad's length in beats: 1 or 2 bars, or (HOLD, TO NEXT CUE) from its cue to the next, at the song's tempo */
    double beats[NPADS];
    int pm = (int)lroundf(s->p[P_PLAY_MODE]);
    double sb = song_bpm(s, S);
    for (int pad = 0; pad < BANK_PADS; pad++) {
        if (stretch_percent(s,pad)!=100) beats[pad]=(double)frames[pad]/FS*bpm/60.0;
        else if (pm == PLAY_1BAR) beats[pad] = 4;
        else if (pm == PLAY_2BARS) beats[pad] = 8;
        else {
            long start = cue[pad], end = S->frames;
            for (int j = 0; j < NPADS; j++) if (cue[j] > start && cue[j] < end) end = cue[j];
            beats[pad] = (double)(end - start) / FS * sb / 60.0;
            if (s->flip[pad] & FLIP_HALF) beats[pad] *= 2;   /* half speed: twice as long */
            double cap = 16.0 * bpm / 60.0;   /* a saved pad stops at 16 s */
            if (beats[pad] > cap) beats[pad] = cap;
        }
    }
    char mid[800];
    snprintf(mid, sizeof mid, "%s/%s.mid", dir, name);
    write_kit_midi(mid, frames, beats, bpm);
    const char *shown = strrchr(dir, '/'); shown = shown ? shown + 1 : dir;
    set_text(s, s->status, sizeof s->status, "SAVED KIT: %.40s  (IN %.30s)", name, shown);
}

/* Disk work is done by the worker. The UI only reads the completed list. */
static void scan_folder(pw_t *s, const char *dir) {
    preview_stop(s);
    library_t fresh;
    if (!folder_list(&fresh, dir)) {
        set_text(s, s->status, sizeof s->status, "CAN'T OPEN FOLDER - TRY DRIVES"); return;
    }
    pthread_mutex_lock(&s->lib_mx);
    library_free(&s->libs);
    s->libs = fresh;
    s->crate_view=CRATE_DIR;
    snprintf(s->browser_dir, sizeof s->browser_dir, "%s", dir);
    s->cur_lib = 0; s->bpage = 0; s->cur_entry = -1; s->crate_selected[0]=0; s->crate_query[0]=0; crate_clear_details(s); crate_reindex(s);
    if (s->wsong) for (int i = 0; i < s->libs.n; i++)
        if (!strcmp(s->libs.e[i].path, s->wsong->path)) { s->cur_entry = i; break; }
    pthread_mutex_unlock(&s->lib_mx);
    const char *base = strrchr(dir, '/'); base = base ? base + 1 : dir;
    set_text(s, s->lib_name, sizeof s->lib_name, "%s", !strcmp(dir, media_root()) ? "DRIVES" : base);
    set_text(s, s->status, sizeof s->status, fresh.limited ? "FOLDER LIST LIMITED - OPEN A SMALLER FOLDER" :
             fresh.n ? "SELECT FOLDER OR SAMPLE" : "EMPTY FOLDER - GO UP OR RESCAN");
}

/* BEAT CHOP: the 16 pads one beat apart on the song's beat grid, 4 bars from the bar of the last pad played (each cue
   nudged onto its hit). Tapped again with no pad played since, it moves on 4 bars; past the end it starts again. */
static void beat_chop(pw_t *s, const song_t *S, long *cue) {
    pthread_mutex_lock(&s->xfer_mx);
    long from = __atomic_load_n(&s->cursor, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&s->xfer_mx);
    unsigned hits = s->pad_hits;
    double beat = S->loop_beats > 0 ? (double)S->frames / S->loop_beats : 60.0 / song_bpm(s, S) * FS;
    double bar = 4 * beat, b0 = S->loop_beats > 0 ? 0 : S->beat0;
    while (b0 - bar >= 0) b0 -= bar;   /* the first downbeat */
    double start;
    if (s->chopped && hits == s->chop_hits) start = s->chop_at + (NPADS/4) * bar;
    else {
        long k = (long)floor((from + 88 - b0 + beat * 0.5) / bar);
        start = b0 + (k < 0 ? 0 : k) * bar;
    }
    if (start + NPADS * beat > S->frames) start = b0;
    if (start + NPADS * beat > S->frames) {
        /* A short loop cannot fit 16 whole beats: distribute 16 slices over it. */
        start = 0;
        for (int i = 0; i < NPADS; i++) cue[i] = (long)((double)S->frames * i / NPADS);
        normalize_chops(S, cue, 1);
    } else {
        for (int i = 0; i < NPADS; i++) {
            long p = (long)(start + i * beat) - (i ? 88 : 0);
            cue[i] = snap_to_hit(S, p < 0 ? 0 : p);
        }
        normalize_chops(S, cue, 0);
    }
    s->chop_at = (long)start; s->chop_hits = hits; s->chopped = 1;
    int pm = (int)lroundf(s->p[P_PLAY_MODE]);
    if (pm == PLAY_1BAR || pm == PLAY_2BARS) { s->p[P_PLAY_MODE] = PLAY_TO_NEXT; s->pending |= 2u; }   /* a pad = a beat */
    int barno = (int)lround((start - b0) / bar) + 1;
    set_text(s, s->status, sizeof s->status, "BEAT CHOP: BARS %d-%d, A BEAT A PAD", barno, barno + NPADS/4 - 1);
}

/* A learned pad map overrides the old consecutive-note guesses. */
static int parse_pad_map(const char *text, int *out) {
    int m[NPADS]; for(int k=0;k<NPADS;k++) m[k]=-1;
    int n=0;
    while(n<NPADS) {
        char *end; long v=strtol(text,&end,10);
        if(end==text || v < -1 || v>127) return 0;
        m[n++]=(int)v;
        if(*end==',') { if(n==NPADS) return 0; text=end+1; continue; }
        while(*end=='\n'||*end=='\r') end++;
        if(*end) return 0;
        break;
    }
    if(n!=BANK_PADS && n!=NPADS) return 0;
    int valid=0;
    for(int bank=0;bank<2;bank++) {
        int base=bank*BANK_PADS, filled=0;
        for(int k=0;k<BANK_PADS;k++) {
            int v=m[base+k]; if(v<0) continue;
            filled++;
            for(int j=0;j<k;j++) if(m[base+j]==v) return 0;
        }
        if(filled && filled!=BANK_PADS) return 0;
        if(filled==BANK_PADS) valid|=1<<bank;
    }
    if(valid) memcpy(out,m,sizeof m);
    return valid;
}
static void load_pad_map(pw_t *s, const char *data_dir) {
    if (!data_dir || !*data_dir) return;
    int n=snprintf(s->pad_map_path,sizeof s->pad_map_path,"%s/gawd-pad-map.txt",data_dir);
    if (n<0 || n>=(int)sizeof s->pad_map_path) { s->pad_map_path[0]=0; return; }
    FILE *f=fopen(s->pad_map_path,"r"); if (!f) return;
    char line[256];
    if (fgets(line,sizeof line,f) && (strchr(line,'\n') || feof(f))) s->pad_map_valid=parse_pad_map(line,s->pad_map);
    fclose(f);
}
/* Called only by the worker, never on the MIDI/render path. Atomic replace. */
static int write_pad_map(const char *path, const int *map) {
    if (!path[0]) return 0;
    char tmp[sizeof(((pw_t *)0)->pad_map_path)+16];
    int n=snprintf(tmp,sizeof tmp,"%s.XXXXXX",path);
    if (n<0 || n>=(int)sizeof tmp) return 0;
    int fd=mkstemp(tmp); if (fd<0) return 0;
    FILE *f=fdopen(fd,"w"); if (!f) { close(fd); unlink(tmp); return 0; }
    int ok=1;
    for (int k=0;k<NPADS;k++) if (fprintf(f,"%d%s",map[k],k==NPADS-1?"\n":",")<0) ok=0;
    if (fclose(f)) ok=0;
    if (ok && rename(tmp,path)==0) return 1;
    unlink(tmp); return 0;
}
static void queue_pad_map(pw_t *s) {
    pthread_mutex_lock(&s->mx);
    memcpy(s->pad_map_save,s->pad_map,sizeof s->pad_map_save);
    s->rq_pad_map=1; pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->mx);
}

/* WaveLab H: independent positive and negative extrema, no RMS overlay.
 * Preserve full-song normalization, zoom geometry and worker publication. */
static void hd_pair(const song_t *S,long a,long b,float *positive,float *negative) {
    *positive=*negative=0;
    if(!S || !S->lr || a<0 || b>S->frames || b<=a || S->wmax<=0) return;
    signed_peak_t p={0,0};
    while(a<b && a%WPK) signed_frame(S,a++,&p);
    long blocks=(b-a)/WPK;
    if(blocks>0 && S->peak_tree) {
        signed_range(S,a/WPK,a/WPK+blocks,&p);
        a+=blocks*WPK;
    }
    while(a<b) signed_frame(S,a++,&p);
    *positive=fminf(1.f,p.hi/(32768.f*S->wmax));
    *negative=fminf(1.f,p.lo/(32768.f*S->wmax));
}
static void hd_compute(const song_t *S,long a,long b,float *v) {
    for(int i=0;i<HD_COLS;++i) {
        long l=a+(long)((int64_t)(b-a)*i/HD_COLS);
        long h=a+(long)((int64_t)(b-a)*(i+1)/HD_COLS);
        if(h<=l) h=l+1;
        if(h>S->frames) h=S->frames;
        hd_pair(S,l,h,&v[i],&v[HD_COLS+i]);
    }
}
/* Only this existing loader thread frees retired songs. A snapshot of cur is
 * therefore safe until this worker returns to its next garbage-collection pass. */
static void hd_worker_step(pw_t *s) {
    pthread_mutex_lock(&s->hd_mx);
    unsigned seq=s->hd_req_seq, epoch=s->hd_req_epoch;
    long a=s->hd_req_a,b=s->hd_req_b;
    pthread_mutex_unlock(&s->hd_mx);
    if(seq==s->hd_worker_seq) return;
    s->hd_worker_seq=seq;
    pthread_mutex_lock(&s->xfer_mx);
    const song_t *S=(epoch==s->hd_epoch)?s->cur:NULL;
    pthread_mutex_unlock(&s->xfer_mx);
    if(!S || a<0 || b>S->frames || a>=b) return;
    float v[HD_VALUES]; hd_compute(S,a,b,v);
    pthread_mutex_lock(&s->hd_mx);
    if(seq==s->hd_req_seq && epoch==s->hd_req_epoch) {
        memcpy(s->hd_result,v,sizeof v);
        s->hd_result_epoch=epoch; s->hd_result_seq=seq; s->hd_result_valid=1;
    }
    pthread_mutex_unlock(&s->hd_mx);
}

static void *worker(void *arg) {
    pw_t *s = arg;
    scan_folder(s, media_root());
    for (;;) {
        pthread_mutex_lock(&s->mx);
        while (!s->quit && !s->rq_random && !s->rq_prev && !s->rq_next && !s->rq_lib && !s->rq_cues && !s->rq_save &&
               !s->rq_restore && !s->rq_rescan && !s->rq_pick && !s->rq_kit && !s->rq_pad_map && !s->crate_qn && !s->crate_prefs_dirty && !s->garbage)
        {
            struct timespec until; clock_gettime(CLOCK_REALTIME,&until);
            until.tv_nsec+=33000000L;
            if(until.tv_nsec>=1000000000L) { ++until.tv_sec; until.tv_nsec-=1000000000L; }
            if(pthread_cond_timedwait(&s->cv,&s->mx,&until)) break;
        }
        int map_job=s->rq_pad_map, map_copy[NPADS];
        if (map_job) memcpy(map_copy,s->pad_map_save,sizeof map_copy);
        s->rq_pad_map=0;
        int cn=s->crate_qn, prefs=s->crate_prefs_dirty, auto_save=s->crate_auto_save, vol_save=s->crate_volume_save;
        crate_job_t jobs[CRATE_QUEUE_MAX];memcpy(jobs,s->crate_queue,cn*sizeof *jobs);s->crate_qn=0;s->crate_prefs_dirty=0;
        if (s->quit) {
            pthread_mutex_unlock(&s->mx);
            for(int k=0;k<cn;k++)crate_job(s,&jobs[k]);
            if(prefs&1)crate_job(s,&(crate_job_t){.op=CL_PREF_AUTO,.value=auto_save});
            if(prefs&2)crate_job(s,&(crate_job_t){.op=CL_PREF_VOL,.value=vol_save});
            if (map_job) write_pad_map(s->pad_map_path,map_copy);
            break;
        }
        int r = s->rq_random, pv = s->rq_prev, nx = s->rq_next, lb = s->rq_lib, cu = s->rq_cues, sv = s->rq_save,
            rs = s->rq_restore, rsc = s->rq_rescan, pick = s->rq_pick, kt = s->rq_kit;
        s->rq_random = s->rq_prev = s->rq_next = s->rq_lib = s->rq_cues = s->rq_save = s->rq_restore = s->rq_rescan = 0;
        s->rq_pick = 0; s->rq_kit = 0;
        char picked[BROWSER_PATH]; snprintf(picked, sizeof picked, "%s", s->pick_path);
        int picked_dir = s->pick_is_dir;
        char want[512]; snprintf(want, sizeof want, "%s", s->restore_path);
        unsigned job_gen = s->cue_job_gen;
        long rcue[NPADS]; int rn = s->restore_ncue;
        memcpy(rcue, s->restore_cue, sizeof rcue);
        uint16_t rstretch[NPADS]; memcpy(rstretch, s->restore_stretch, sizeof rstretch);
        uint32_t rfx[NPADS]; memcpy(rfx,s->restore_fx,sizeof rfx);
        unsigned char rflip[NPADS]; memcpy(rflip,s->restore_flip,NPADS);
        pthread_mutex_unlock(&s->mx);
        pthread_mutex_lock(&s->xfer_mx);
        song_t *g = s->garbage; s->garbage = NULL;
        pthread_mutex_unlock(&s->xfer_mx);
        song_free(g);
        hd_worker_step(s);
        for(int k=0;k<cn;k++)crate_job(s,&jobs[k]);
        if(prefs&1)crate_job(s,&(crate_job_t){.op=CL_PREF_AUTO,.value=auto_save});
        if(prefs&2)crate_job(s,&(crate_job_t){.op=CL_PREF_VOL,.value=vol_save});
        if (map_job && !write_pad_map(s->pad_map_path,map_copy))
            set_text(s,s->status,sizeof s->status,"MAP ACTIVE - SAVE PROJECT TO KEEP IT");
        if (rs) {   /* project recall is independent of the folder currently displayed */
            load_path(s, want, rcue, rn, rstretch, rfx, rflip);
            continue;
        }
        if (rsc || lb) {
            char dir[BROWSER_PATH];
            pthread_mutex_lock(&s->lib_mx);
            snprintf(dir, sizeof dir, "%s", s->browser_dir[0] ? s->browser_dir : media_root());
            int view=s->crate_view;
            pthread_mutex_unlock(&s->lib_mx);
            if(rsc==1 && view && !lb) {crate_job(s,&(crate_job_t){.op=view});continue;}
            if (rsc == 2) snprintf(dir, sizeof dir, "%s", media_root());
            else if (lb && !view) parent_folder(dir);
            scan_folder(s, dir);
        }
        if (pick && picked[0]) {
            if (picked_dir) scan_folder(s, picked);
            else if(load_path(s, picked, NULL, 0, NULL, NULL, NULL)) {crate_job_t j={.op=CL_ADD_REC};snprintf(j.path,sizeof j.path,"%s",picked);crate_job(s,&j);}
            continue;
        }
        if (r || pv || nx) {
            /* Legacy/random actions choose audio only in the open directory. */
            int first = 0; while (first < s->libs.n && s->libs.e[first].is_dir) first++;
            int cnt = s->libs.n - first, idx;
            if (cnt <= 0) { set_text(s, s->status, sizeof s->status, "OPEN A FOLDER WITH AUDIO FILES"); continue; }
            if (r) {
                s->seed = s->seed * 1664525u + 1013904223u;
                idx = first + (int)((s->seed >> 8) % (unsigned)cnt);
                if (cnt > 1 && idx == s->cur_entry) idx = first + (idx - first + 1) % cnt;
            } else if (s->cur_entry < first || s->cur_entry >= s->libs.n) idx = nx ? first : s->libs.n - 1;
            else idx = first + (s->cur_entry - first + (nx ? 1 : -1) + cnt) % cnt;
            if(load_path(s, s->libs.e[idx].path, NULL, 0, NULL, NULL, NULL)) {crate_job_t j={.op=CL_ADD_REC};snprintf(j.path,sizeof j.path,"%s",s->libs.e[idx].path);crate_job(s,&j);}
        } else if (cu == 3 && s->wsong) {
            long c[NPADS];
            beat_chop(s, s->wsong, c);
            pthread_mutex_lock(&s->xfer_mx);
            if (job_gen == __atomic_load_n(&s->edit_gen, __ATOMIC_ACQUIRE)) {
                memcpy(s->pend_cue, c, sizeof c);
                s->pend_cues = 1;
            }
            pthread_mutex_unlock(&s->xfer_mx);
        } else if (cu && s->wsong) {
            long c[NPADS];
            find_cues(s->wsong, (int)lroundf(s->p[P_CUE_MODE]), &s->seed, cu > 1, c);
            pthread_mutex_lock(&s->xfer_mx);
            if (job_gen == __atomic_load_n(&s->edit_gen, __ATOMIC_ACQUIRE)) {
                memcpy(s->pend_cue, c, sizeof c);
                s->pend_cues = 1;
            }
            pthread_mutex_unlock(&s->xfer_mx);
            if (job_gen == __atomic_load_n(&s->edit_gen, __ATOMIC_ACQUIRE))
                set_text(s, s->status, sizeof s->status, "NEW CUES - PLAY THE PADS");
        }
        if (sv) {
            long c[NPADS];
            pthread_mutex_lock(&s->xfer_mx);
            memcpy(c, s->pend_cues ? s->pend_cue : s->cue, sizeof c);
            const song_t *S = s->wsong;
            pthread_mutex_unlock(&s->xfer_mx);
            save_pads(s, S, c);
        }
        if (kt) {
            long c[NPADS];
            pthread_mutex_lock(&s->xfer_mx);
            memcpy(c, s->pend_cues ? s->pend_cue : s->cue, sizeof c);
            const song_t *S = s->wsong;
            pthread_mutex_unlock(&s->xfer_mx);
            save_kit(s, S, c);
        }
    }
    return NULL;
}

static void wake(pw_t *s, int *flag, int val) {
    pthread_mutex_lock(&s->mx);
    *flag = val;
    if (flag == &s->rq_cues) s->cue_job_gen = __atomic_load_n(&s->edit_gen, __ATOMIC_ACQUIRE);
    pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->mx);
}

static const float PDEF[NP] = {
    0, 0, 0, 0,  0, 0, 0, 0,
    MODE_PADS, 0, CUE_BARS, PLAY_HOLD,
    1, 0, 0, PM_KEEP_TEMPO, 1, 0, 80,
    0, 0, 0, 0, 0, 0, 36, 60, 0,
};

static void *create(const char *data_dir) {
    if (HANN[1] == 0) for (int j = 0; j < GN; j++) HANN[j] = 0.5f - 0.5f * cosf(2 * (float)M_PI * j / GN);   /* periodic: sums to 1 at 50% */
    filter_init();
    pw_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ph_col = s->ph_lo = s->ph_hi = -1;   /* no playhead yet */
    memset(s->pad_sent,255,sizeof s->pad_sent);
    memset(s->chop_pad_sent,255,sizeof s->chop_pad_sent);
    s->chop_pad_dirty=UINT32_MAX;
    pt_theme_init(&s->theme, data_dir);
    for (int i = 0; i < NP; i++) s->p[i] = PDEF[i];
    s->p[P_WILD] = 1;   /* MEDIUM */
    s->last_note = -1;
    for(int k=0;k<NPADS;k++) s->pad_map[k]=-1;
    load_pad_map(s,data_dir);
    for (int k = 0; k < NPADS; k++) s->cue[k] = s->auto_cue[k] = -1;
    s->saved_lib = -1;
    s->cur_entry = -1;
    s->seed = (unsigned)time(NULL) ^ (unsigned)(uintptr_t)s;
    s->shuffle_seed = s->seed ^ UINT32_C(0x9e3779b9);
    s->quiet_until = time(NULL) + 3;
    pthread_mutex_init(&s->hd_mx, NULL);
    pthread_mutex_init(&s->text_mx, NULL);
    pthread_mutex_init(&s->xfer_mx, NULL);
    pthread_mutex_init(&s->mx, NULL);
    pthread_mutex_init(&s->lib_mx, NULL);
    pthread_cond_init(&s->cv, NULL);
    pthread_mutex_init(&s->preview_mx,NULL);
    pthread_cond_init(&s->preview_cv,NULL);
    cl_defaults(&s->crate_lib);
    if(data_dir && *data_dir) {int n=snprintf(s->crate_db_path,sizeof s->crate_db_path,"%s/gawd-crate-library-v1.dat",data_dir);if(n<0||n>=(int)sizeof s->crate_db_path)s->crate_db_path[0]=0;}
    cl_read(s->crate_db_path,&s->crate_lib);
    s->p[P_CRATE_AUTO]=s->crate_lib.auto_preview; s->p[P_CRATE_PREVIEW_VOLUME]=s->crate_lib.volume_tenths/10.f; s->preview_gain=powf(10.f,s->p[P_CRATE_PREVIEW_VOLUME]/20.f);
    s->preview_ok=pthread_create(&s->preview_th,NULL,preview_worker,s)==0;
    snprintf(s->lib_name, sizeof s->lib_name, "SCANNING...");
    snprintf(s->track_name, sizeof s->track_name, "-");
    snprintf(s->info, sizeof s->info, "-");
    snprintf(s->status, sizeof s->status, "OPEN LOAD TO CHOOSE A SAMPLE");
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 512 * 1024);
    s->th_ok = pthread_create(&s->th, &at, worker, s) == 0;
    pthread_attr_destroy(&at);
    return s;
}

static void destroy(void *inst) {
    pw_t *s = inst;
    if (s->th_ok) {
        pthread_mutex_lock(&s->mx); s->quit = 1; pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->mx);
        pthread_join(s->th, NULL);
    }
    pthread_mutex_lock(&s->preview_mx);
    s->preview_quit=1; __atomic_add_fetch(&s->preview_gen,1,__ATOMIC_RELEASE);
    pthread_cond_signal(&s->preview_cv); pthread_mutex_unlock(&s->preview_mx);
    if(s->preview_ok) pthread_join(s->preview_th,NULL);
    free(s->preview_lr);
    pthread_cond_destroy(&s->preview_cv); pthread_mutex_destroy(&s->preview_mx);
    song_t *a = s->cur, *b = s->next, *c = s->garbage;
    song_free(a);
    if (b != a) song_free(b);
    if (c != a && c != b) song_free(c);
    library_free(&s->libs);
    pthread_mutex_destroy(&s->text_mx); pthread_mutex_destroy(&s->xfer_mx); pthread_mutex_destroy(&s->mx);
    pthread_mutex_destroy(&s->hd_mx);
    pthread_mutex_destroy(&s->lib_mx);
    pthread_cond_destroy(&s->cv);
    free(s);
}

/* ---------------- voices ---------------- */
static void voice_setup(pw_t *s, voice_t *v, const song_t *S, long start, long end, int semis, int play_mode, int held, int fx_pad) {
    memset(v, 0, sizeof *v);
    v->on = 1; v->held = held; v->pad = -1; v->note = -1;
    v->start = start; v->end = end;
    double tempo = 1.0;
    if ((int)lroundf(s->p[P_TEMPO]) == 1 && s->host_bpm > 20 && S->bpm > 0) tempo = s->host_bpm / song_bpm(s, S);
    uint32_t fx = fx_pad>=0 ? fx_get(s,fx_pad) : 0;
    double st = semis + key_shift(s, S) + s->p[P_PITCH] + fx_value(fx,0);
    double pitch = pow(2.0, st / 12.0);
    if ((int)lroundf(s->p[P_PITCH_MODE]) == PM_VINYL || (fabs(pitch - 1) < 1e-6 && fabs(tempo - 1) < 1e-6)) {
        v->stretch = 0;
        v->rate = tempo * pitch;
    } else {
        v->stretch = 1;
        v->p = pitch; v->t = tempo;
        v->nom = v->prev = start;
        grain_add(v, S, start, 1);
        v->opos = 0;
    }
    v->pos = start;
    double beat_out = 60.0 / song_bpm(s, S) * FS / (v->stretch ? v->t : v->rate);   /* a beat of the song, in output samples */
    v->max_out = -1;
    if (play_mode == PLAY_1BAR) v->max_out = (long)(4 * beat_out);
    else if (play_mode == PLAY_2BARS) v->max_out = (long)(8 * beat_out);
    v->gain = powf(10.0f, (s->p[P_VOLUME] + fx_value(fx,1)) / 20.0f);
    v->env = 1;
    float rel = s->p[P_RELEASE] < 5 ? 5 : s->p[P_RELEASE];
    int release=fx_value(fx,3), attack=fx_value(fx,2);
    if(release) rel=release;
    v->rel_step = 1.0f / (rel * 0.001f * FS);
    v->fade_total=v->fade_in=attack>1 ? (int)lround(attack*FS/1000.0) : 44;   /* 1 ms */
}

/* FLIP a voice just set up: REVERSE plays its region backwards (the stretcher reads its grains backwards too), HALF SPEED
   plays it at half speed, an octave down, like a record at the wrong speed, FILTER puts a low-pass on it. 1 BAR and
   2 BARS still stop after 1 or 2 bars of time. */
static void voice_flip(voice_t *v, const song_t *S, int flags) {
    v->flip = flags;
    if (!flags) return;
    if (flags & FLIP_HALF) { if (v->stretch) { v->p *= 0.5; v->t *= 0.5; } else v->rate *= 0.5; }
    if (flags & FLIP_REV) {
        if (v->stretch) { v->p = -v->p; v->t = -v->t; } else v->rate = -v->rate;
        v->pos = v->end - 1;
    }
    if (v->stretch) {
        memset(v->acc, 0, sizeof v->acc);
        v->nom = v->prev = (flags & FLIP_REV) ? v->end - 1 : v->start;
        grain_add(v, S, v->nom, 1);
        v->opos = 0;
    }
    memset(v->fz, 0, sizeof v->fz);
}

/* Per-pad WSOLA: independent duration, no read outside this chop.  The
 * neutral path never enters these helpers.  Smaller grains for short chops. */
static inline float pad_smp(const voice_t *v, const song_t *S, double x, int ch) {
    if(x < v->start || x > v->end-1) return 0.f;
    long i=(long)x, j=i+1<v->end?i+1:i;
    float a=S->lr[2*i+ch], b=S->lr[2*j+ch];
    return (a+(b-a)*(float)(x-i))*(1.f/32768.f);
}
static inline float pad_mono(const voice_t *v,const song_t *S,double x) {
    return .5f*(pad_smp(v,S,x,0)+pad_smp(v,S,x,1));
}
static double pad_grain_start(const voice_t *v,double x) {
    double span=(2*v->pad_hop-1)*fabs(v->p);
    double lo=v->start, hi=v->end-1;
    if(v->p>0) hi=fmax(lo,hi-span); else lo=fmin(hi,lo+span);
    return fmax(lo,fmin(hi,x));
}
static void pad_grain(voice_t *v,const song_t *S,double x,int first) {
    int h=v->pad_hop, stride=GN/(2*h);
    for(int j=0;j<2*h;j++) {
        float w=(first && j<h)?1.f:HANN[j*stride];
        double at=x+j*v->p;
        v->acc[0][j]+=pad_smp(v,S,at,0)*w;
        v->acc[1][j]+=pad_smp(v,S,at,1)*w;
    }
}
static double pad_search(voice_t *v,const song_t *S) {
    int h=v->pad_hop, step=h>=64?h/64:1, points=h/step;
    float tpl[64]; double e=0;
    for(int j=0;j<points;j++) {tpl[j]=pad_mono(v,S,v->prev+(h+j*step)*v->p);e+=tpl[j]*tpl[j];}
    double center=pad_grain_start(v,v->nom), best=center, bestscore=-1e30;
    if(e<1e-8) return center;
    int tol=h/2, coarse=tol>=16?16:1;
    for(int pass=0;pass<2;pass++) {
        double origin=pass?best:center; int rad=pass?coarse:tol, inc=pass?1:coarse;
        for(int d=-rad;d<=rad;d+=inc) {
            double x=pad_grain_start(v,origin+d), dot=0,en=1e-9;
            for(int j=0;j<points;j++) {float a=pad_mono(v,S,x+j*step*v->p);dot+=a*tpl[j];en+=a*a;}
            double score=dot/sqrt(en*e)-.00001*fabs(x-center);
            if(score>bestscore){bestscore=score;best=x;}
        }
    }
    return best;
}
static void pad_next(voice_t *v,const song_t *S) {
    int h=v->pad_hop;
    for(int c=0;c<2;c++) {memmove(v->acc[c],v->acc[c]+h,h*sizeof(float));memset(v->acc[c]+h,0,h*sizeof(float));}
    v->nom+=h*v->t;
    double x=pad_search(v,S); pad_grain(v,S,x,0); v->prev=x; v->opos=0;
}
static void voice_pad_stretch(voice_t *v,const song_t *S,unsigned percent) {
    if(percent==100 || v->end<=v->start) return;
    /* In vinyl mode keep the pitch already heard before applying pad stretch.
     * Preserve global tempo, key, pitch, reverse and half speed. */
    double p=v->stretch?v->p:v->rate, t=v->stretch?v->t:v->rate;
    if(fabs(p)<1e-8 || fabs(t)<1e-8) return;
    v->pad_stretched=1;v->stretch=1;v->p=p;v->t=t*100.0/percent;
    v->pad_duration=(long)fmax(1.0,round((v->end-v->start)/fabs(v->t)));
    if(v->max_out>=0 && v->pad_duration>v->max_out) v->pad_duration=v->max_out;
    v->pad_hop=GH;
    while(v->pad_hop>32 && (2*v->pad_hop-1)*fabs(p)>v->end-v->start-1) v->pad_hop/=2;
    v->nom=v->prev=p>0?v->start:v->end-1;
    memset(v->acc,0,sizeof v->acc);v->opos=0;
    pad_grain(v,S,v->prev,1);
}

/* FILTER: a 12 dB low-pass at 700 Hz with a little resonance (RBJ biquad, transposed direct form II) */
static float FB0, FB1, FB2, FA1, FA2;
static void filter_init(void) {
    double w = 2 * M_PI * 700.0 / FS, q = 1.1, al = sin(w) / (2 * q), cw = cos(w), a0 = 1 + al;
    FB0 = (float)((1 - cw) / 2 / a0); FB1 = (float)((1 - cw) / a0); FB2 = FB0;
    FA1 = (float)(-2 * cw / a0); FA2 = (float)((1 - al) / a0);
}
static inline float filt(float x, float *z) {
    float y = FB0 * x + z[0];
    z[0] = FB1 * x - FA1 * y + z[1];
    z[1] = FB2 * x - FA2 * y;
    return y;
}

/* render up to n samples; returns how many it made (fewer: the voice ended) */
static int voice_render(pw_t *s, voice_t *v, const song_t *S, float *l, float *r, int n) {
    (void)s;
    int i = 0;
    for (; i < n && v->on; i++) {
        float a, b;
        if (v->pad_stretched) {
            if(v->played>=v->pad_duration) {v->on=0; break;}
            if(v->opos>=v->pad_hop) pad_next(v,S);
            a=v->acc[0][v->opos]; b=v->acc[1][v->opos++];
            /* Exact duration with a short bounded tail fade, no adjacent chop bleed. */
            long remain=v->pad_duration-v->played;
            long fade=v->pad_duration/4; if(fade>441) fade=441;
            if(fade>0 && remain<=fade) {float g=(float)(remain-1)/fade; a*=g;b*=g;}
        } else if (v->stretch) {
            if (v->opos >= GH) wsola_next(v, S);
            a = v->acc[0][v->opos]; b = v->acc[1][v->opos]; v->opos++;
            double at = v->prev + v->opos * v->p;   /* about where in the song this output sample is */
            if (!v->stopping && (v->p > 0 ? at >= v->end : at <= v->start))
                v->stopping = 1;   /* the region's end (REVERSE: its start) */
        } else {
            if (v->rate > 0 ? v->pos + 1 >= v->end : v->pos - 1 <= v->start) { if (!v->stopping) v->stopping = 1; }
            a = smp(S, v->pos, 0); b = smp(S, v->pos, 1);
            v->pos += v->rate;
        }
        if (v->flip & FLIP_FILT) { a = filt(a, v->fz[0]); b = filt(b, v->fz[1]); }
        float g = v->gain;
        if (v->fade_in > 0) { g *= 1.0f - v->fade_in / (float)v->fade_total; v->fade_in--; }
        if (v->max_out >= 0 && v->played >= v->max_out && !v->stopping) v->stopping = 1;
        if (v->stopping) {
            float step = v->stopping == 2 ? v->rel_step : 1.0f / 441;   /* the region's end: 10 ms; a release: the RELEASE time */
            v->env -= step;
            if (v->env <= 0) { v->on = 0; l[i] = r[i] = 0; i++; break; }
        }
        g *= v->env;
        l[i] = a * g; r[i] = b * g;
        v->played++;
    }
    return i;
}

static void release_voice(voice_t *v) { if (v->on && v->stopping != 1) v->stopping = 2; }

static int alloc_voice_(pw_t *s) {
    for (int i = 0; i < NVOICES; i++) if (!s->v[i].on) return i;
    long most = -1; int k = 0;
    for (int i = 0; i < NVOICES; i++) if (s->v[i].played > most) { most = s->v[i].played; k = i; }
    return k;
}
static int alloc_voice(pw_t *s) { int k = alloc_voice_(s); s->ph_voice = k; return k; }   /* the newest voice is the playhead */

/* ---- WAVE page: the window shown, and each column's picture (height 0-8 x marker: none, cue, selected cue, playhead, played) ---- */
#define CURSOR_MAX 36000  /* 6 minutes, in 10 ms ticks */
#define START_FRAMES (FS / 100)
#define HEAD_MAX 1000
static long clamp_cursor(const song_t *S, long at) {
    return at < 0 ? 0 : at >= S->frames ? S->frames - 1 : at;
}
static long next_chop(const song_t *S, const long *cue, long start) {
    long end = S->frames;
    for (int j = 0; j < NPADS; j++) if (cue[j] > start && cue[j] < end) end = cue[j];
    return end;
}
static void wave_window(const pw_t *s, const song_t *S, long *v0, long *v1) {
    int view = (int)lroundf(s->p[P_WAVE_VIEW]);
    if (view < 0) view = 0; if (view > ZOOM_MAX) view = ZOOM_MAX;
    long span = S->zoom_span[view];
    if (span <= 0) span=S->frames; /* safe if analysis is unavailable */
    if (span >= S->frames) { *v0 = 0; *v1 = S->frames; return; }
    long a = clamp_cursor(S, s->head_mode ? s->head_view : s->cursor) - span / 2;
    if (a < 0) a = 0;
    if (a + span > S->frames) a = S->frames - span;
    *v0 = a; *v1 = a + span;
}
/* Explicit repaint for the image-backed waveform and cue tiles. */
static void refresh_wave(pw_t *s) {
    for(int w=0;w<6;++w) __atomic_store_n(&s->ph_dirty[w], UINT64_MAX, __ATOMIC_RELEASE);
}
/* Update the actual frame cursor, and sync the coarse position knob to the host. */
static void cursor_set_impl(pw_t *s, long at, int notify, int full_refresh) {
    if (!s->cur) return;
    __atomic_store_n(&s->cursor, clamp_cursor(s->cur, at), __ATOMIC_RELEASE);
    s->p[P_CURSOR] = (float)lround((double)s->cursor / START_FRAMES);
    if (notify) s->pending |= 1u << 11;
    s->ph_col = s->ph_lo = s->ph_hi = -1;
    refresh_wave(s);
    if (full_refresh) { pthread_mutex_lock(&s->text_mx); s->display_rev++; pthread_mutex_unlock(&s->text_mx); }
}
static void cursor_set(pw_t *s, long at, int notify) { cursor_set_impl(s,at,notify,1); }
/* The white head can be moved without touching any colored cue. Update the
 * host's coarse knob only when its value changes; repaint when the viewport moves. */
static int wave_col_of(long x,long v0,long v1);
static void dirty_marker(pw_t *s,int col) {
    if(col>=0 && col<WCOLS) __atomic_or_fetch(&s->ph_dirty[col>>6],1ull<<(col&63),__ATOMIC_RELEASE);
}
static void head_position(pw_t *s, long at, int center, int notify) {
    if (!s->cur) return;
    long old=s->head_pos,a=0,b=0;
    if(center) wave_window(s,s->cur,&a,&b);
    s->head_pos=clamp_cursor(s->cur,at);
    int tick=(int)lround((double)s->head_pos*HEAD_MAX/(s->cur->frames>1?s->cur->frames-1:1));
    if (notify && (int)s->p[P_HEAD]!=tick) {
        s->p[P_HEAD]=(float)tick;
        if(notify) s->pending|=1u<<13;
    }
    if(center) {
        s->head_view=s->head_pos;
        long na,nb; wave_window(s,s->cur,&na,&nb);
        int previous=s->ph_col;
        s->ph_col=s->ph_lo=s->ph_hi=-1;
        if(a!=na || b!=nb || !s->hd_sent_valid || s->hd_sent_a!=na || s->hd_sent_b!=nb) refresh_wave(s);
        else {
            dirty_marker(s,previous);
            dirty_marker(s,wave_col_of(old,a,b));
            dirty_marker(s,wave_col_of(s->head_pos,a,b));
        }
    }
}
static long playhead(const pw_t *s);
static void edit_chops(pw_t *s, int action) {
    if (!s->cur) return;
    int pad = s->last_pad;
    pthread_mutex_lock(&s->xfer_mx);
    s->pend_cues = 0;
    __atomic_add_fetch(&s->edit_gen, 1u, __ATOMIC_RELEASE);
    if (action == P_SET_CHOP) {
        long at = s->head_pos;
        long now=playhead(s); if(now>=0) at=now;
        s->cue[pad] = clamp_cursor(s->cur, at);
        /* Keep other pad assignments intact, even when setting out of time order. */
    } else if (action == P_ERASE_CHOP) {
        s->cue[pad] = -1; s->flip[pad] = 0; stretch_set(s,pad,100); fx_set(s,pad,0);
        s->shuffle_locks &= ~(UINT32_C(1)<<pad);
    } else {
        for (int k = 0; k < NPADS; k++) { s->cue[k] = -1; s->flip[k] = 0; stretch_set(s,k,100); fx_set(s,k,0); }
        s->last_pad = 0; s->p[P_BANK]=0; s->pending |= 1u<<12;
        s->shuffle_locks=0;
    }
    pthread_mutex_unlock(&s->xfer_mx);
    if (action != P_SET_CHOP) {
        for (int k = 0; k < NVOICES; k++) if (action == P_CLEAR_CHOPS || s->v[k].pad == pad) s->v[k].on = 0;
        s->pending |= FLIP_BITS;
    }
    s->chopped = 0;
    s->cursor_edited = 0;
    refresh_wave(s);
    __atomic_store_n(&s->pad_dirty, 0xffffu, __ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
    if (action == P_SET_CHOP) cursor_set_impl(s,s->cue[pad],1,0);
    if (action == P_CLEAR_CHOPS) {
        s->head_mode=1;
        head_position(s,0,1,1);
        cursor_set(s,0,1);
        s->cursor_edited=1;
    }
    if (action == P_ERASE_CHOP) {
        s->ph_col = s->ph_lo = s->ph_hi = -1;
        for(int w=0;w<6;++w) __atomic_store_n(&s->ph_dirty[w], UINT64_MAX, __ATOMIC_RELEASE);
    }
    set_text(s, s->status, sizeof s->status, action == P_SET_CHOP ? "PAD %02d CHOP SET" : action == P_ERASE_CHOP ? "PAD %02d ERASED" : "ALL CHOPS CLEARED", pad + 1);
}
static long playhead(const pw_t *s) {
    const voice_t *v = &s->v[s->ph_voice];
    if (!v->on) return -1;
    return (long)(v->stretch ? v->prev + v->opos * v->p : v->pos);
}
/* STOP kills voices immediately and parks the white head at the selected cue.
 * If no chop is selected, keep the previous free-navigation behavior. */
static void stop_playback(pw_t *s) {
    preview_stop(s);
    int active = s->live_chop;
    for (int k = 0; k < NVOICES; k++) active |= s->v[k].on;
    int selected = s->cur && s->last_pad >= 0 && s->last_pad < NPADS && s->cue[s->last_pad] >= 0;
    /* The wrapper can send idle audio-prepare pulses too. Preserve a deliberate
     * manual seek while idle, but rewind a completed pad audition on STOP. */
    if (!active && (!selected || s->cursor_edited || s->head_pos == s->cue[s->last_pad])) return;
    long at = playhead(s);
    s->live_chop = 0;
    for (int k = 0; k < NVOICES; k++) {
        s->v[k].on = 0;
        s->v[k].held = 0;
    }
    if (s->cur) {
        s->head_mode = 1;
        head_position(s, selected ? s->cue[s->last_pad] : (at >= 0 ? at : s->head_pos), 1, 1);
        s->cursor_edited = selected ? 0 : 1;
        refresh_wave(s); /* clear all stale playback overlays, even at same zoom */
    }
    set_text(s, s->status, sizeof s->status, "STOPPED - CHOPS KEPT");
}
static int wave_col_of(long x, long v0, long v1) {
    if (x < v0 || x >= v1) return -1;
    return (int)((double)(x - v0) * WCOLS / (double)(v1 - v0));
}
/* a column's marker: 0 none, 1 a cue, 2 the selected pad's cue, 3 the playhead, 4 already played (lit in the plugin's
 * colour, so you see the run from the cue to the playhead). The playhead and the played run are the ones render()
 * last worked out (ph_col, ph_lo..ph_hi). */
static int wave_mark(const pw_t *s, int col, long v0, long v1) {
    int mark = 0;
    /* White playback head takes priority while playing. At rest the white
     * navigation line is distinct from the selected colored cue where possible. */
    if (col == s->ph_col) return 6;
    if (wave_col_of(s->head_pos,v0,v1)==col) return 6;
    for (int k = 0; k < NPADS; k++) if (s->cue[k] >= 0 && wave_col_of(s->cue[k], v0, v1) == col) {
        if (k == s->last_pad) return 5;
        mark = 1 + k%4;
    }
    if (!s->head_mode && wave_col_of(s->cursor, v0, v1) == col && !mark) return 6;
    if (mark) return mark;
    if (s->ph_lo >= 0 && col >= s->ph_lo && col <= s->ph_hi) return 7;
    return 0;
}
/* Transfer a complete worker result without waiting on the audio thread.
 * Dirty bits coalesce old updates; the wrapper retains its eight-read budget. */
static void hd_service(pw_t *s) {
    if(!s->cur || pthread_mutex_trylock(&s->hd_mx)) return;
    long a,b; wave_window(s,s->cur,&a,&b);
    if(!s->hd_sent_valid || a!=s->hd_sent_a || b!=s->hd_sent_b) {
        s->hd_sent_valid=1; s->hd_sent_a=a; s->hd_sent_b=b;
        s->hd_req_a=a; s->hd_req_b=b; s->hd_req_epoch=s->hd_epoch; ++s->hd_req_seq;
    }
    if(s->hd_result_valid) {
        if(s->hd_result_epoch==s->hd_epoch && s->hd_result_seq==s->hd_req_seq) {
            for(unsigned i=0;i<HD_VALUES;++i) {
                float v=s->hd_result[i];
                if(fabsf(v-s->hd_values[i])>0.0001f) {
                    s->hd_values[i]=v;
                    /* Alternate positive and negative for each column in the queue. */
                    unsigned q=(i%HD_COLS)*2+(i/HD_COLS);
                    s->hd_dirty[q/32]|=1u<<(q%32);
                }
            }
        }
        s->hd_result_valid=0;
    }
    pthread_mutex_unlock(&s->hd_mx);
}
/* Build the sparse marker picture once per render, rather than enqueueing
 * 384 unchanged blank columns whenever the edit cursor moves. The getter
 * reads this same snapshot; old and new head/selected-cue columns go first. */
static void marker_snapshot(pw_t *s) {
    memset(s->marker_view,0,sizeof s->marker_view);
    if(s->cur) {
        long a,b; wave_window(s,s->cur,&a,&b);
        for(int k=0;k<NPADS;++k) if(s->cue[k]>=0) {
            int col=wave_col_of(s->cue[k],a,b);
            if(col>=0 && col<WCOLS && s->marker_view[col]!=5)
                s->marker_view[col]=(k==s->last_pad)?5:1+k%4;
        }
        int col=wave_col_of(s->cursor,a,b);
        if(!s->head_mode && col>=0 && col<WCOLS && !s->marker_view[col]) s->marker_view[col]=6;
        col=wave_col_of(s->head_pos,a,b);
        if(col>=0 && col<WCOLS) s->marker_view[col]=6;
        if(s->ph_col>=0 && s->ph_col<WCOLS) s->marker_view[s->ph_col]=6;
    }
    for(int w=0;w<6;++w) {
        uint64_t dirty=0,priority=0;
        for(int i=0;i<64;++i) {
            int col=w*64+i, now=s->marker_view[col], old=s->marker_sent[col];
            if(now!=old) {
                uint64_t bit=1ull<<i;
                dirty|=bit;
                if(now>=5 || old>=5) priority|=bit;
            }
        }
        __atomic_store_n(&s->ph_dirty[w],dirty,__ATOMIC_RELEASE);
        s->marker_priority[w]=priority;
    }
}
static int hd_marker(const pw_t *s,int col) {
    return col>=0 && col<WCOLS?s->marker_view[col]:0;
}
static int marker_next(pw_t *s,char *key,int len) {
    if(s->marker_budget<=0) return 0;
    for(int priority=1;priority>=0;--priority) for(int w=0;w<6;++w) {
        uint64_t bits=__atomic_load_n(&s->ph_dirty[w],__ATOMIC_ACQUIRE);
        if(priority) bits &= s->marker_priority[w];
        while(bits) {
            int bit=__builtin_ctzll(bits), col=w*64+bit;
            uint64_t mask=1ull<<bit; bits&=~mask;
            __atomic_and_fetch(&s->ph_dirty[w],~mask,__ATOMIC_ACQ_REL);
            s->marker_priority[w]&=~mask;
            if(s->marker_sent[col]==s->marker_view[col]) continue;
            s->marker_sent[col]=s->marker_view[col];
            --s->marker_budget;
            snprintf(key,len,"w_%02d",col); return 1;
        }
    }
    return 0;
}
static void wave_move(pw_t *s, long by) {
    if (s->cur) cursor_set(s, s->cursor + by, 1);
}

static void select_bank(pw_t *s,int bank) {
    bank=bank ? 1 : 0;
    if(s->last_pad/BANK_PADS == bank && (int)s->p[P_BANK] == bank) return;
    if(s->last_pad/BANK_PADS != bank) {
        s->last_pad=bank*BANK_PADS + s->last_pad%BANK_PADS;
        if(s->cur && !s->live_chop && s->cue[s->last_pad]>=0) { if(!s->head_mode) s->cursor_edited=0; cursor_set(s,s->cue[s->last_pad],1); }
        s->pending |= FLIP_BITS;
    }
    s->p[P_BANK]=(float)bank;
    refresh_wave(s);
    __atomic_store_n(&s->pad_dirty,0xffffu,__ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
    s->pending |= 1u<<12;
    pthread_mutex_lock(&s->text_mx); s->display_rev++; pthread_mutex_unlock(&s->text_mx);
}
static void start_pad(pw_t *s, int pad, int note, int vel) {
    preview_stop(s);
    song_t *S = s->cur;
    if (!S || pad < 0 || pad >= NPADS) return;
    int keys = (int)lroundf(s->p[P_MODE]) == MODE_KEYS;
    int semis = 0, cpad = pad;
    if (keys) { cpad = s->last_pad; semis = note - (int)s->p[P_ROOT_NOTE]; }
    else {
        int old_pad=s->last_pad;
        if (old_pad != pad) s->pending |= FLIP_BITS;
        if(old_pad/BANK_PADS != pad/BANK_PADS) select_bank(s,pad/BANK_PADS);
        s->last_pad = pad;
        if(old_pad!=pad) {
            refresh_wave(s);
            __atomic_or_fetch(&s->pad_dirty,(1u<<(old_pad%BANK_PADS))|(1u<<(pad%BANK_PADS)),__ATOMIC_RELEASE);
            __atomic_or_fetch(&s->chop_pad_dirty,(UINT32_C(1)<<old_pad)|(UINT32_C(1)<<pad),__ATOMIC_RELEASE);
        }
        if (s->cue[pad] >= 0) {
            s->cursor_edited=0;
            if(old_pad!=pad || !s->head_mode || s->cursor!=s->cue[pad])
                cursor_set_impl(s, s->cue[pad], 1, 0);
            s->head_mode=1;
            head_position(s,s->cue[pad],1,1);
        } else {
            /* Any empty pad captures immediately; the next hit auditions it. */
            long at=playhead(s);
            if (at>=0) head_position(s,at,1,1);
            for(int k=0;k<NVOICES;k++) s->v[k].on=0;
            s->head_mode=1;
            edit_chops(s,P_SET_CHOP);
            return;
        }
    }
    if (s->cue[cpad] < 0) return;
    s->pad_hits++;
    if (!keys && s->p[P_CHOKE] > 0.5f) for (int i = 0; i < NVOICES; i++) if (s->v[i].on) release_voice(&s->v[i]);
    int pm = (int)lroundf(s->p[P_PLAY_MODE]);
    long start = s->cue[cpad], end = S->frames;
    if (pm == PLAY_TO_NEXT || pm == PLAY_HOLD) end = next_chop(S, s->cue, start);
    voice_t *v = &s->v[alloc_voice(s)];
    voice_setup(s, v, S, start, end, semis, pm, pm == PLAY_HOLD, cpad);
    voice_flip(v, S, s->flip[cpad]);
    voice_pad_stretch(v, S, stretch_percent(s, cpad));
    float g = vel / 127.0f;
    v->gain *= 0.25f + 0.75f * g * g;
    v->pad = pad; v->note = note;
}

static void live_toggle(pw_t *s) {
    if (!s->cur) return;
    if (s->live_chop) {
        long at = playhead(s);
        for (int k=0;k<NVOICES;k++) if (s->v[k].pad == -1) s->v[k].on=0;
        s->live_chop=0;
        s->head_mode=1;
        if (at>=0) head_position(s,at,1,1);
        else head_position(s,s->head_pos,1,1);
        if (s->cue[s->last_pad]>=0) cursor_set(s,s->cue[s->last_pad],1);
        else cursor_set(s,s->head_pos,1);
        s->cursor_edited=1;
        set_text(s,s->status,sizeof s->status,"LIVE PAUSED - PLAY YOUR CHOPS");
    } else {
        for (int k=0;k<NVOICES;k++) s->v[k].on=0;
        voice_t *v=&s->v[alloc_voice(s)];
        long from=clamp_cursor(s->cur,s->head_mode?s->head_pos:s->cursor);
        s->head_mode=1;
        head_position(s,from,1,1);
        voice_setup(s,v,s->cur,from,s->cur->frames,0,PLAY_TO_NEXT,0,-1);
        v->pad=-1; v->note=-1;
        s->live_chop=1; s->cursor_edited=0;
        set_text(s,s->status,sizeof s->status,"LIVE CHOP - HIT PADS AT DESIRED POINTS");
    }
}
/* START directly edits the selected occupied cue. An empty slot keeps a free
 * cursor until SET CHOP or a pad assignment; never reorders the other slots. */
static void manual_seek(pw_t *s, long at, int notify_cursor) {
    if (!s->cur) return;
    if (s->live_chop) return; /* no stale host knob write can stop the source */
    at=clamp_cursor(s->cur,at);
    s->head_mode=0;
    if (s->cue[s->last_pad]<0) head_position(s,at,1,1);
    int pad=s->last_pad;
    if (s->cue[pad]>=0 && s->cue[pad]!=at) {
        pthread_mutex_lock(&s->xfer_mx);
        s->pend_cues=0;
        __atomic_add_fetch(&s->edit_gen,1u,__ATOMIC_RELEASE);
        s->cue[pad]=at;
        pthread_mutex_unlock(&s->xfer_mx);
        s->chopped=0;
        for (int k=0;k<NVOICES;k++) if(s->v[k].pad==pad) s->v[k].on=0;
    }
    /* Do not force a complete host skin rebuild or echo the same slider
     * value during a drag. Changed waveform meters are pushed separately. */
    cursor_set_impl(s,at,notify_cursor,0);
    s->cursor_edited=s->cue[pad]<0;
}
/* Seeking parks the white head. Never moves a previously assigned cue. */
static void seek_head(pw_t *s,long at) {
    if(!s->cur) return;
    if(s->live_chop) live_toggle(s);
    for(int k=0;k<NVOICES;k++) s->v[k].on=0;
    s->head_mode=1;
    head_position(s,at,1,1);
    if(s->cue[s->last_pad]<0) cursor_set_impl(s,s->head_pos,1,0);
    s->cursor_edited=1;
}
static void scroll_view(pw_t *s, int dir) {
    if (!s->cur) return;
    long a,b; wave_window(s,s->cur,&a,&b);
    long step=(b-a)/8; if(step<1) step=1;
    seek_head(s,s->head_pos+dir*step);
}
static void live_set_pad(pw_t *s,int pad) {
    long at=playhead(s);
    if (at<0) { s->live_chop=0; return; }
    if(s->last_pad/BANK_PADS != pad/BANK_PADS) select_bank(s,pad/BANK_PADS);
    s->last_pad=pad;
    /* Capture only the cue position. Never retrigger or stop the source voice. */
    pthread_mutex_lock(&s->xfer_mx);
    s->pend_cues=0;
    __atomic_add_fetch(&s->edit_gen,1u,__ATOMIC_RELEASE);
    s->cue[pad]=clamp_cursor(s->cur,at);
    pthread_mutex_unlock(&s->xfer_mx);
    s->chopped=0; s->cursor_edited=0;
    s->head_mode=1;
    head_position(s,at,1,0);
    cursor_set_impl(s,at,1,0);
    __atomic_store_n(&s->pad_dirty,0xffffu,__ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
    s->pending |= FLIP_BITS;
    set_text(s,s->status,sizeof s->status,"LIVE: PAD %02d CAPTURED",pad+1);
}
static int chop_pad_picture(const pw_t *s,int pad) {
    return (s->cur && s->cue[pad]>=0) + (s->last_pad==pad ? 2 : 0);
}
static int pad_picture(const pw_t *s,int slot) {
    int bank=s->last_pad/BANK_PADS, pad=bank*BANK_PADS+slot;
    int used=s->cur && s->cue[pad]>=0;
    return bank*4 + used + (s->last_pad==pad ? 2 : 0);
}
static int note_to_pad(pw_t *s, int note) {
    int active=s->last_pad/BANK_PADS;
    /* Explicit bank wins when both banks transmit identical MIDI notes. Otherwise follow known unique notes. */
    for(int pass=0;pass<2;pass++) {
        int bank=pass ? 1-active : active;
        if(s->pad_map_valid & (1<<bank)) {
            for(int k=0;k<BANK_PADS;k++) if(s->pad_map[bank*BANK_PADS+k]==note) return bank*BANK_PADS+k;
        }
    }
    if(s->pad_map_valid & (1<<active)) return -1;
    int base=(int)s->p[P_BASE_NOTE]+active*BANK_PADS;
    if(note>=base && note<base+BANK_PADS) return active*BANK_PADS+note-base;
    return -1;
}

static void midi_impl(void *inst, const uint8_t *msg, int len) {
    pw_t *s = inst;
    if (len > 0 && msg[0] == 0xFC) { stop_playback(s); return; }
    if (len < 3) return;
    int st = msg[0] & 0xF0, note = msg[1], vel = msg[2];
    if (st == 0xB0 && (note == 120 || note == 123)) { stop_playback(s); return; }
    if (st == 0x80 || (st == 0x90 && vel == 0)) {   /* note off: HOLD voices let go */
        for (int i = 0; i < NVOICES; i++) if (s->v[i].on && s->v[i].note == note && s->v[i].held) release_voice(&s->v[i]);
        return;
    }
    if (st != 0x90) return;
    preview_stop(s);
    s->last_note = note;
    int keys = (int)lroundf(s->p[P_MODE]) == MODE_KEYS;
    if (s->learn_armed) {
        if (note>127) return;
        if (s->learn_armed==2) {
            s->learn_armed=0;
            s->p[P_ROOT_NOTE]=(float)note;
            s->pending |= 1u << 10;
            set_text(s,s->status,sizeof s->status,"LEARNED: ROOT = NOTE %d",note);
            return;
        }
        for (int k=0;k<s->pad_map_count;k++) if (s->pad_map_work[k]==note) {
            set_text(s,s->status,sizeof s->status,"DUPLICATE NOTE %d - HIT PAD %02d",note,s->pad_map_count+1);
            return;
        }
        s->pad_map_work[s->pad_map_count++]=note;
        if (s->pad_map_count==BANK_PADS) {
            memcpy(s->pad_map+s->learn_bank*BANK_PADS,s->pad_map_work,BANK_PADS*sizeof(int));
            s->pad_map_valid|=1<<s->learn_bank; s->learn_armed=0;
            select_bank(s,s->learn_bank); queue_pad_map(s);
            set_text(s,s->status,sizeof s->status,"BANK %c MAPPED - SAVE PROJECT / RETURN TO PLAY",'A'+s->learn_bank);
        } else set_text(s,s->status,sizeof s->status,"BANK %c: PAD %02d = %d | HIT %02d",'A'+s->learn_bank,s->pad_map_count,note,s->pad_map_count+1);
        return;
    }
    if (keys && !s->live_chop) { start_pad(s, 0, note, vel); return; }
    int pad = note_to_pad(s, note);
    if (pad >= 0) {
        if (s->live_chop) live_set_pad(s,pad);
        else start_pad(s,pad,note,vel);
    }
}

static void midi(void *inst,const uint8_t *msg,int len) {
    pw_t *s=inst;
    if(!s->cur || len<3 || (msg[0]&0xf0)!=0x90 || !msg[2]){midi_impl(inst,msg,len);return;}
    history_state_t before;history_capture(s,&before);midi_impl(inst,msg,len);history_record(s,&before,0);
}
static void take_handover(pw_t *s) {
    if (pthread_mutex_trylock(&s->xfer_mx)) return;
    int wake_worker = 0;
    if (s->next && !s->garbage) {
        s->garbage = s->cur;
        s->cur = s->next;
        history_clear(s);
        s->shuffle_locks=0;
        ++s->hd_epoch; s->hd_sent_valid=0; s->hd_dirty_next=0;
        memset(s->hd_values,0,sizeof s->hd_values);
        memset(s->hd_dirty,0xff,sizeof s->hd_dirty);
        s->next = NULL;
        memcpy(s->cue, s->cur->cue0, sizeof s->cue);
        memcpy(s->auto_cue, s->cue, sizeof s->cue);
        for(int k=0;k<NPADS;k++) {stretch_set(s,k,s->cur->stretch0[k]); fx_set(s,k,s->cur->chop_fx0[k]);}
        memcpy(s->flip, s->cur->flip0, NPADS);   /* a new song starts unflipped (a saved project: as saved) */
        for (int i = 0; i < NVOICES; i++) s->v[i].on = 0;
        s->last_pad = 0; s->p[P_BANK]=0; s->pending |= 1u<<12;
        s->live_chop = 0; s->cursor_edited=0; __atomic_store_n(&s->pad_dirty, 0xffffu, __ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
        cursor_set(s, s->cue[0] >= 0 ? s->cue[0] : 0, 1);
        s->head_mode=1;
        head_position(s,0,1,1);
        s->chopped = 0;
        s->pending |= FLIP_BITS;
        wake_worker = s->garbage != NULL;
    }
    if (s->pend_cues && !s->next) {
        history_state_t before; history_capture(s,&before);
        memcpy(s->cue, s->pend_cue, sizeof s->cue);
        memcpy(s->auto_cue, s->cue, sizeof s->cue);
        s->pend_cues = 0;
        s->cursor_edited=0;
        __atomic_store_n(&s->pad_dirty, 0xffffu, __ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
        cursor_set(s, s->cue[s->last_pad] >= 0 ? s->cue[s->last_pad] : 0, 1);
        history_record(s,&before,0);
    }
    pthread_mutex_unlock(&s->xfer_mx);
    if (wake_worker) { pthread_mutex_lock(&s->mx); pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->mx); }
}

static void render(void *inst, int16_t *out_lr, int frames) {
    pw_t *s = inst;
    s->hd_budget=8; /* bound viewport discovery per render; wrapper also budgets host callbacks */
    s->marker_budget=8;
    take_handover(s);
    hd_service(s);
    song_t *S = s->cur;
    if (s->live_chop && !s->v[s->ph_voice].on) {
        s->live_chop=0;
        if (S) { s->head_mode=1; head_position(s,S->frames-1,1,1); s->cursor_edited=1; }
        set_text(s,s->status,sizeof s->status,"END OF SAMPLE");
    }
    /* The playhead (1.7.1): checked about 43 times a second. When it moves to another column, only the columns whose
     * picture changed are reported (mpc_engine_changed -> the host repaints those meters). It used to bump display_rev
     * 8 times a second, which made MPC rebuild the whole screen each time, and on the MPC the playhead did not move. */
    if ((s->ph_tick += frames) >= 1024) {
        s->ph_tick = 0;
        int col = -1, lo = -1, hi = -1;
        if (S) {
            long v0, v1; wave_window(s, S, &v0, &v1);
            long x = playhead(s);
            if (x >= 0 && s->head_mode) {
                int recenter=x<v0 || x>=v1 || (v1<S->frames && x>=v1-(v1-v0)/5) || (v0>0 && x<v0+(v1-v0)/5);
                head_position(s,x,recenter,0);
                wave_window(s,S,&v0,&v1);
            }
            col = wave_col_of(x, v0, v1);
            if (col >= 0) {                                  /* the played run: from where the voice started to here */
                const voice_t *v = &s->v[s->ph_voice];
                int back = v->stretch ? v->t < 0 : v->rate < 0;
                long from = back ? v->end - 1 : v->start;
                int fc = from < v0 ? 0 : from >= v1 ? WCOLS - 1 : wave_col_of(from, v0, v1);
                lo = fc < col ? fc : col; hi = fc < col ? col : fc;
            }
        }
        if (col != s->ph_col || lo != s->ph_lo || hi != s->ph_hi) {
            uint64_t d[6] = {0};
            for (int c = 0; c < WCOLS; c++) {
                int was = c == s->ph_col;
                int now = c == col;
                if (was != now) d[c >> 6] |= 1ull << (c & 63);
            }
            s->ph_col = col; s->ph_lo = lo; s->ph_hi = hi;
            for (int w = 0; w < 6; w++) if (d[w]) __atomic_or_fetch(&s->ph_dirty[w], d[w], __ATOMIC_RELEASE);
        }
    }
    marker_snapshot(s);
    float mixl[128], mixr[128], l[128], r[128];
    while (frames > 0) {
        int n = frames > 128 ? 128 : frames;
        memset(mixl, 0, sizeof mixl); memset(mixr, 0, sizeof mixr);
        if (S) for (int k = 0; k < NVOICES; k++) {
            voice_t *v = &s->v[k];
            if (!v->on) continue;
            int got = voice_render(s, v, S, l, r, n);
            for (int i = 0; i < got; i++) { mixl[i] += l[i]; mixr[i] += r[i]; }
        }
        preview_mix(s,mixl,mixr,n);
        for (int i = 0; i < n; i++) {
            float y[2] = {mixl[i], mixr[i]};
            for (int c = 0; c < 2; c++) {
                float x = y[c];
                if (x > 0.98f) x = 0.98f + 0.02f * tanhf((x - 0.98f) / 0.02f);
                else if (x < -0.98f) x = -0.98f - 0.02f * tanhf((-x - 0.98f) / 0.02f);
                out_lr[2 * i + c] = (int16_t)lrintf(x * 32767.0f);
            }
        }
        out_lr += 2 * n;
        frames -= n;
    }
}

/* ---------------- parameters ---------------- */
/* ROLL: a random song from this library, cued and played a random way. MILD: phrase or bar cues, pads hold or play
   to the next cue, original key. MEDIUM: any cues and pad length, a new key half the time, pitch +/-2. WILD: any key,
   vinyl or keep-tempo pitching, pitch +/-5. TEMPO is left alone (MATCH MPC keeps it in time). */
static const int ROLL_SENT[] = {P_CUE_MODE, P_PLAY_MODE, P_KEY, P_PITCH, P_PITCH_MODE, P_FLIP_REV, P_FLIP_HALF, P_FLIP_FILT, P_WAVE_VIEW, P_BASE_NOTE, P_ROOT_NOTE, P_CURSOR, P_BANK, P_HEAD, P_CHOP_STRETCH, P_CHOP_PITCH, P_CHOP_VOLUME, P_CHOP_ATTACK, P_CHOP_RELEASE};
enum { NSENT = sizeof ROLL_SENT / sizeof *ROLL_SENT };
static unsigned dice_r(pw_t *s) { s->seed = s->seed * 1664525u + 1013904223u; return s->seed >> 8; }
static int dice_pick(pw_t *s, const int *w, int n) {
    int t = 0; for (int i = 0; i < n; i++) t += w[i];
    int r = (int)(dice_r(s) % (unsigned)t);
    for (int i = 0; i < n; i++) { if (r < w[i]) return i; r -= w[i]; }
    return n - 1;
}
static void roll(pw_t *s) {
    int w = (int)lroundf(s->p[P_WILD]); if (w < 0) w = 0; if (w > 2) w = 2;
    static const int CUE_W[3][3] = {{2, 3, 0}, {1, 1, 1}, {1, 1, 1}};
    static const int PLAY_W[3][4] = {{2, 2, 0, 0}, {1, 1, 1, 1}, {1, 1, 1, 1}};
    static const int PITCH[3] = {0, 2, 5};
    s->p[P_CUE_MODE] = (float)dice_pick(s, CUE_W[w], 3);
    s->p[P_PLAY_MODE] = (float)dice_pick(s, PLAY_W[w], 4);
    if (s->p[P_KEY_LOCK] < 0.5f)   /* KEY LOCK: the key stays */
        s->p[P_KEY] = (w == 0 || (w == 1 && (dice_r(s) & 1))) ? 0.0f : (float)(1 + dice_r(s) % 12u);
    s->p[P_PITCH] = PITCH[w] ? (float)((int)(dice_r(s) % (unsigned)(2 * PITCH[w] + 1)) - PITCH[w]) : 0.0f;
    if (w == 2) s->p[P_PITCH_MODE] = (float)(dice_r(s) & 1);
    else s->p[P_PITCH_MODE] = PM_KEEP_TEMPO;
    s->pending |= 0x1fu;   /* the first five of ROLL_SENT */
    if (s->cur) show_info(s, s->cur);
    wake(s, &s->rq_random, 1);
}

int mpc_engine_changed(void *inst, char *key, int len) {
    pw_t *s = inst;
    if(s->crate_search_dirty){s->crate_search_dirty=0;snprintf(key,len,"crate_search_mode");return 1;}
    for (int k = 0; k < NSENT; k++)
        if (s->pending & (1u << k)) { s->pending &= ~(1u << k); snprintf(key, len, "%s", PKEY[ROLL_SENT[k]]); return 1; }
    /* Sparse head/chop changes first, then changed pad pictures; reserve
     * amplitude discovery independently. The wrapper caps host reads. */
    if(marker_next(s,key,len)) return 1;
    unsigned dirty=__atomic_load_n(&s->pad_dirty,__ATOMIC_ACQUIRE);
    while(dirty) {
        int pad=__builtin_ctz(dirty);
        unsigned bit=1u<<pad; dirty&=~bit;
        __atomic_and_fetch(&s->pad_dirty,~bit,__ATOMIC_ACQ_REL);
        int picture=pad_picture(s,pad);
        if(s->pad_sent[pad]==picture) continue;
        s->pad_sent[pad]=(unsigned char)picture;
        snprintf(key,len,"pad_%02d",pad+1); return 1;
    }
    uint32_t chop_dirty=__atomic_load_n(&s->chop_pad_dirty,__ATOMIC_ACQUIRE);
    while(chop_dirty) {
        int pad=__builtin_ctz(chop_dirty);
        uint32_t bit=UINT32_C(1)<<pad; chop_dirty&=~bit;
        __atomic_and_fetch(&s->chop_pad_dirty,~bit,__ATOMIC_ACQ_REL);
        int picture=chop_pad_picture(s,pad);
        if(s->chop_pad_sent[pad]==picture) continue;
        s->chop_pad_sent[pad]=(unsigned char)picture;
        snprintf(key,len,"chop_pad_%02d",pad+1); return 1;
    }
    if(s->cur && s->hd_budget>0) {
        for(unsigned k=0;k<HD_WORDS;++k) {
            unsigned w=s->hd_dirty_next;
            uint32_t bits=s->hd_dirty[w];
            if(bits) {
                unsigned bit=__builtin_ctz(bits), q=w*32+bit;
                s->hd_dirty[w]&=~(1u<<bit);
                --s->hd_budget;
                unsigned i=q/2+(q%2)*HD_COLS;
                snprintf(key,len,"hd_%03u",i); return 1;
            }
            s->hd_dirty_next=(w+1)%HD_WORDS;
        }
    }
    return 0;
}

static int find(const char *key) {
    for (int i = 0; i < NP; i++) if (!strcmp(key, PKEY[i])) return i;
    return -1;
}

static void nudge(pw_t *s, int dir) {
    if (s->cur) wave_move(s, dir * (long)(60.0 / song_bpm(s, s->cur) * FS / 4));
}

/* The +/- and FIT buttons and the Q-Link share one zoom value. */
static int zoom_level(int level, int action) {
    if (level < 0 || level > ZOOM_MAX) level = 0;
    if (!action) return 0;
    level += action;
    return level < 0 ? 0 : level > ZOOM_MAX ? ZOOM_MAX : level;
}
static void set_zoom(pw_t *s, int level, int notify_host) {
    if (level < 0) level = 0;
    if (level > ZOOM_MAX) level = ZOOM_MAX;
    if ((int)lroundf(s->p[P_WAVE_VIEW]) == level) return;
    s->p[P_WAVE_VIEW] = (float)level;
    refresh_wave(s);
    if (notify_host) s->pending |= 1u << 8; /* appended to ROLL_SENT */
    pthread_mutex_lock(&s->text_mx);
    s->display_rev++;
    pthread_mutex_unlock(&s->text_mx);
}
static long head_jog_frames(int zoom) {
    if(zoom<=13) return FS/100; /* 10 ms */
    if(zoom<=34) return (long)lround(FS/500.0); /* 2 ms */
    if(zoom<ZOOM_MAX) return (long)lround(FS/2000.0); /* ~0.5 ms */
    return 1; /* single source frame */
}
/* Display gain is independent of playback and stored source peaks. */
static float display_peak(float raw, float level) {
    float gain = level >= 1.5f ? 4.f : level >= .5f ? 2.f : 1.f;
    return fminf(1.f, fmaxf(0.f, raw * gain));
}
static void chop_select(pw_t *s,int pad) {
    if(pad<0 || pad>=NPADS || s->live_chop) return;
    if(s->last_pad/BANK_PADS!=pad/BANK_PADS) select_bank(s,pad/BANK_PADS);
    s->last_pad=pad; s->cursor_edited=0;
    s->p[P_BANK]=pad/BANK_PADS; s->pending|=(1u<<12)|FLIP_BITS;
    if(s->cur && s->cue[pad]>=0) {
        cursor_set_impl(s,s->cue[pad],1,0);
        s->head_mode=1; head_position(s,s->cue[pad],1,1);
    }
    refresh_wave(s);
    __atomic_store_n(&s->pad_dirty,0xffffu,__ATOMIC_RELEASE);
    __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE);
    set_text(s,s->status,sizeof s->status,"PAD %02d SELECTED",pad+1);
}
static void chop_duplicate(pw_t *s) {
    if(!s->cur || s->live_chop || s->cue[s->last_pad]<0) return;
    int src=s->last_pad,dst=-1;
    for(int i=1;i<NPADS;i++) {int p=(src+i)%NPADS;if(s->cue[p]<0){dst=p;break;}}
    if(dst<0){set_text(s,s->status,sizeof s->status,"NO EMPTY PAD - DUPLICATE CANCELLED");return;}
    pthread_mutex_lock(&s->xfer_mx);
    s->pend_cues=0; __atomic_add_fetch(&s->edit_gen,1u,__ATOMIC_RELEASE);
    s->cue[dst]=s->cue[src]; s->flip[dst]=s->flip[src];
    stretch_set(s,dst,stretch_percent(s,src)); fx_set(s,dst,fx_get(s,src));
    pthread_mutex_unlock(&s->xfer_mx);
    s->chopped=0; chop_select(s,dst);
    set_text(s,s->status,sizeof s->status,"PAD %02d COPIED TO %02d",src+1,dst+1);
}
static void history_apply(pw_t *s,int redo) {
    if(!s->cur || time(NULL)<s->quiet_until || s->live_chop)return;
    int *n=redo?&s->redo_n:&s->undo_n, *other_n=redo?&s->undo_n:&s->redo_n;
    history_state_t *from=redo?s->redo:s->undo,*other=redo?s->undo:s->redo;
    uint64_t now=history_now();
    if(now && s->history_press_ms[redo] && now-s->history_press_ms[redo]<300)return;
    s->history_press_ms[redo]=now;
    if(!*n){set_text(s,s->status,sizeof s->status,redo?"NOTHING TO REDO":"NOTHING TO UNDO");return;}
    history_state_t current;history_capture(s,&current);history_push(other,other_n,&current);
    history_state_t *h=&from[--*n];
    pthread_mutex_lock(&s->xfer_mx);
    s->pend_cues=0;__atomic_add_fetch(&s->edit_gen,1u,__ATOMIC_RELEASE);
    memcpy(s->cue,h->cue,sizeof s->cue);memcpy(s->auto_cue,h->auto_cue,sizeof s->auto_cue);memcpy(s->flip,h->flip,sizeof s->flip);
    for(int i=0;i<NPADS;i++){stretch_set(s,i,h->stretch[i]);fx_set(s,i,h->fx[i]);}
    s->shuffle_locks=h->shuffle_locks;
    pthread_mutex_unlock(&s->xfer_mx);
    s->history_group=0;s->history_ms=0;s->chopped=0;
    stop_playback(s);chop_select(s,h->pad);
    s->pending|=FLIP_BITS|(1u<<11)|(1u<<12)|(1u<<13);
    set_text(s,s->status,sizeof s->status,"%s | %d UNDO / %d REDO",redo?"REDONE":"UNDONE",s->undo_n,s->redo_n);
}
/* v1.1 engine experiment: shuffle only occupied, unlocked pad slots.
 * Each tuple includes the original reset cue and all per-chop sound settings.
 * The multiset of chronological start markers is unchanged, so ends are unchanged. */
static int smart_shuffle(pw_t *s) {
    if(!s->cur || s->live_chop || time(NULL)<s->quiet_until) return 0;
    int slots[NPADS], order[NPADS], n=0;
    for(int i=0;i<NPADS;i++) if(s->cue[i]>=0 && !(s->shuffle_locks & (UINT32_C(1)<<i))) {
        slots[n]=i; order[n]=i; ++n;
    }
    if(n<2){set_text(s,s->status,sizeof s->status,"SHUFFLE NEEDS 2 UNLOCKED CHOPS");return 0;}
    for(int i=n-1;i>0;i--){
        s->shuffle_seed=s->shuffle_seed*UINT32_C(1664525)+UINT32_C(1013904223);
        int j=(int)((s->shuffle_seed>>8)%(unsigned)(i+1));
        int t=order[i];order[i]=order[j];order[j]=t;
    }
    int changed=0;for(int i=0;i<n;i++) changed|=order[i]!=slots[i];
    if(!changed){int t=order[0];order[0]=order[1];order[1]=t;}
    history_state_t before,after;history_capture(s,&before);
    pthread_mutex_lock(&s->xfer_mx);
    s->pend_cues=0;__atomic_add_fetch(&s->edit_gen,1u,__ATOMIC_RELEASE);
    for(int i=0;i<n;i++){
        int d=slots[i],a=order[i];
        s->cue[d]=before.cue[a];s->auto_cue[d]=before.auto_cue[a];s->flip[d]=before.flip[a];
        stretch_set(s,d,before.stretch[a]);fx_set(s,d,before.fx[a]);
    }
    pthread_mutex_unlock(&s->xfer_mx);
    history_capture(s,&after);if(history_equal(&before,&after))return 0;
    history_record(s,&before,0);s->chopped=0;
    stop_playback(s);chop_select(s,s->last_pad);
    s->pending|=FLIP_BITS|(1u<<11)|(1u<<12)|(1u<<13);
    set_text(s,s->status,sizeof s->status,"SHUFFLED %d UNLOCKED CHOPS",n);
    return 1;
}
static void smart_lock_toggle(pw_t *s) {
    if(!s->cur || s->live_chop || time(NULL)<s->quiet_until || s->cue[s->last_pad]<0)return;
    history_state_t before;history_capture(s,&before);
    uint32_t bit=UINT32_C(1)<<s->last_pad;s->shuffle_locks^=bit;
    history_record(s,&before,0);
    set_text(s,s->status,sizeof s->status,"PAD %02d %s",s->last_pad+1,(s->shuffle_locks&bit)?"LOCKED":"UNLOCKED");
}
static void set_param_impl(void *inst, const char *key, const char *val) {
    pw_t *s = inst;
    if (!strcmp(key,"gawd_jog")) {
        if(!s->cur) return;
        const char *sep=strchr(val,':');
        if(!sep) return;
        int dir=atoi(sep+1); if(dir==0 || dir < -4 || dir > 4) return;
        size_t k=(size_t)(sep-val);
        if(k==6 && !strncmp(val,"volume",6)) {
            s->p[P_VOLUME]=fmaxf(-24.0f,fminf(6.0f,roundf(s->p[P_VOLUME]*2)*0.5f+(dir>0?1:-1)*0.5f));
            return;
        }
        if(s->live_chop) return;
        if(k==9 && !strncmp(val,"head_seek",9)) {
            int zoom=(int)s->p[P_WAVE_VIEW];
            long base=(head_jog_frames(zoom)+4)/5;
            if(base<1) base=1;
            long step=zoom>=ZOOM_MAX?(dir>0?1:-1):dir*base;
            seek_head(s,s->head_pos+step);
            /* A normalized host knob must retain room to move at sub-tick positions. */
            if(s->head_pos>0 && s->p[P_HEAD]<1) s->p[P_HEAD]=1;
            if(s->head_pos<s->cur->frames-1 && s->p[P_HEAD]>HEAD_MAX-1) s->p[P_HEAD]=HEAD_MAX-1;
            s->pending|=1u<<13;
        } else if((k==6 && !strncmp(val,"cursor",6)) || (k==4 && !strncmp(val,"trim",4))) {
            int fine=k==4;
            long delta=fine?(long)lround(FS/16000.0):(long)lround(FS/500.0);
            long at=s->cue[s->last_pad]>=0?s->cue[s->last_pad]:s->cursor;
            manual_seek(s,at+dir*delta,1);
            if(s->cursor>0 && s->p[P_CURSOR]<1) s->p[P_CURSOR]=1;
            if(s->cursor<s->cur->frames-1 && s->p[P_CURSOR]>CURSOR_MAX-1) s->p[P_CURSOR]=CURSOR_MAX-1;
            if(fine) {
                int t=(int)s->p[P_TRIM]+(dir>0?1:-1);
                s->p[P_TRIM]=(t<=0||t>=2000)?1000:t;
            }
        }
        return;
    }
    if (!strcmp(key, "theme")) return; /* flagship only; keep the legacy parameter index */
    if (pm_set(&s->manual, key, val)) return;
    if (!strcmp(key, "transport")) {
        if (atoi(val) == 0) stop_playback(s);
        return;
    }
    if (!strcmp(key, "lfo_bpm")) { s->host_bpm = (float)atof(val); return; }
    if (!strcmp(key, "state")) {   /* "mode=0;...;lib=3;file=/media/...;cues=1,2,...;pad=4" */
        s->quiet_until = time(NULL) + 3;
        char *tmp = strdup(val);
        if (!tmp) return;
        s->p[P_WAVE_GAIN] = 0; /* old projects use 1x */
        char *save = NULL;
        long c[NPADS]; int nc = 0;
        uint16_t rstretch[NPADS] = {0};
        uint32_t rfx[NPADS] = {0};
        unsigned char rflip[NPADS]={0};
        char file[512] = "";
        for (char *tok = strtok_r(tmp, ";", &save); tok; tok = strtok_r(NULL, ";", &save)) {
            char *eq = strchr(tok, '=');
            if (!eq) continue;
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(tok, "file")) snprintf(file, sizeof file, "%s", v);
            else if (!strcmp(tok, "file_escaped")) unescape_path(v, file, sizeof file);
            else if (!strcmp(tok, "lib")) s->saved_lib = atoi(v);
            else if (!strcmp(tok, "tsh")) { int t = atoi(v); s->tshift = t < -2 ? -2 : t > 2 ? 2 : t; }
            else if (!strcmp(tok, "pad")) { int p = atoi(v); s->last_pad = p >= 0 && p < NPADS ? p : 0; __atomic_store_n(&s->chop_pad_dirty,UINT32_MAX,__ATOMIC_RELEASE); }
            else if (!strcmp(tok,"padmap")) {
                int map[NPADS];
                int valid=parse_pad_map(v,map);
                if (valid) { memcpy(s->pad_map,map,sizeof map); s->pad_map_valid=valid; }
            }
            else if (!strcmp(tok, "flip")) {
                char *sv2 = NULL; int k = 0;
                memset(rflip, 0, NPADS);
                for (char *t = strtok_r((char *)v, ",", &sv2); t && k < NPADS; t = strtok_r(NULL, ",", &sv2)) rflip[k++] = (unsigned char)(atoi(t) & 7);
            } else if (!strcmp(tok, "chopfx")) {
                char *sv2=NULL; int k=0;
                for(char *t=strtok_r((char *)v,",",&sv2);t && k<NPADS;t=strtok_r(NULL,",",&sv2)) rfx[k++]=fx_clean((uint32_t)strtoul(t,NULL,10));
            } else if (!strcmp(tok, "stretch")) {
                char *sv2 = NULL; int k=0;
                for(char *t=strtok_r((char *)v,",",&sv2);t && k<NPADS;t=strtok_r(NULL,",",&sv2)) {
                    long z=strtol(t,NULL,10); rstretch[k++]=(z>=50 && z<=200 && z!=100)?(uint16_t)z:0;
                }
            } else if (!strcmp(tok, "cues")) {
                char *sv2 = NULL;
                for (char *t = strtok_r((char *)v, ",", &sv2); t && nc < NPADS; t = strtok_r(NULL, ",", &sv2)) c[nc++] = atol(t);
            } else {
                int i = find(tok);
                if (i >= 0 && !is_trigger(i)) s->p[i] = (float)atof(v);
            }
        }
        free(tmp);
        s->p[P_WAVE_GAIN] = s->p[P_WAVE_GAIN]>=1.5f?2.f:s->p[P_WAVE_GAIN]>=.5f?1.f:0.f;
        memset(s->hd_dirty,0xff,sizeof s->hd_dirty);
        if (file[0]) {
            pthread_mutex_lock(&s->mx);
            snprintf(s->restore_path, sizeof s->restore_path, "%s", file);
            if (nc == NPADS || nc == BANK_PADS) {
                for (int k=nc;k<NPADS;k++) c[k]=-1;
                memcpy(s->restore_cue,c,sizeof c);
            }
            memcpy(s->restore_stretch,rstretch,sizeof rstretch);
            memcpy(s->restore_fx,rfx,sizeof rfx);
            memcpy(s->restore_flip,rflip,NPADS);
            s->restore_ncue = nc;
            s->rq_restore = 1;
            pthread_cond_signal(&s->cv);
            pthread_mutex_unlock(&s->mx);
        }
        return;
    }
    if (!strncmp(key,"crate_",6) && key[6]>='1' && key[6]<='8' && !key[7]) {
        int row=key[6]-'1'; if(time(NULL)<s->quiet_until) return;
        char path[BROWSER_PATH]=""; int dir=0;
        pthread_mutex_lock(&s->lib_mx);
        int idx=crate_index(s,row);
        if(idx>=0) {snprintf(path,sizeof path,"%s",s->libs.e[idx].path); dir=s->libs.e[idx].is_dir;}
        if(path[0]) {if(dir) s->crate_selected[0]=0; else snprintf(s->crate_selected,sizeof s->crate_selected,"%s",path);crate_clear_details(s);}
        unsigned gen=s->crate_meta_gen; if(path[0]&&!dir)snprintf(s->crate_details,sizeof s->crate_details,"READING FILE...");
        pthread_mutex_unlock(&s->lib_mx);
        if(dir && path[0]) {preview_stop(s);pthread_mutex_lock(&s->mx);snprintf(s->pick_path,sizeof s->pick_path,"%s",path);s->pick_is_dir=1;s->rq_pick=1;pthread_cond_signal(&s->cv);pthread_mutex_unlock(&s->mx);}
        else if(path[0]) {
            crate_meta_request(s,path,gen);
            if(s->p[P_CRATE_AUTO]>.5f) preview_request(s,path); else preview_stop(s);
            set_text(s,s->status,sizeof s->status,"SELECTED - TAP LOAD TO REPLACE SAMPLE");
        }
        return;
    }
    if (!strcmp(key,"crate_load")) {
        if(atof(val)<=.5 || time(NULL)<s->quiet_until) return;
        preview_stop(s);
        char path[BROWSER_PATH];pthread_mutex_lock(&s->lib_mx);snprintf(path,sizeof path,"%s",s->crate_selected);s->crate_selected[0]=0;crate_clear_details(s);pthread_mutex_unlock(&s->lib_mx);
        if(path[0]) {pthread_mutex_lock(&s->mx);snprintf(s->pick_path,sizeof s->pick_path,"%s",path);s->pick_is_dir=0;s->rq_pick=1;pthread_cond_signal(&s->cv);pthread_mutex_unlock(&s->mx);}
        else set_text(s,s->status,sizeof s->status,"SELECT AN AUDIO FILE FIRST");
        return;
    }
    if (!strncmp(key, "pick_", 5)) {   /* a list row: any tap (the row toggles either way) loads that song */
        int row = atoi(key + 5) - 1;
        if (row < 0 || row >= NROWS || time(NULL) < s->quiet_until) return;
        pthread_mutex_lock(&s->lib_mx);
        int idx = s->bpage * NROWS + row;
        char path[BROWSER_PATH] = ""; int dir = 0;
        if (idx < s->libs.n) { snprintf(path, sizeof path, "%s", s->libs.e[idx].path); dir = s->libs.e[idx].is_dir; }
        pthread_mutex_unlock(&s->lib_mx);
        if (path[0]) {
            pthread_mutex_lock(&s->mx);
            snprintf(s->pick_path, sizeof s->pick_path, "%s", path); s->pick_is_dir = dir; s->rq_pick = 1;
            pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->mx);
        }
        return;
    }
    int i = find(key);
    if (i < 0) return;
    float v = (float)atof(val);
    int press = v > 0.5f;
    switch (i) {
    /* Parameter 0 is a dead slot. MPC's host flicks parameter 0 to the far end and back whenever it re-prepares audio
     * (on STOP, and when Overdub is pressed while playing). The kit's wrapper drops the pair only if no audio block runs
     * between them; while playing one does, so the flick reached RANDOM TRACK and loaded another song (1.2.1 and before).
     * Kept in the table so saved projects keep their parameter indices. */
    case P_CRATE_SEARCH_OPEN: if(press && time(NULL)>=s->quiet_until){s->p[P_CRATE_SEARCH_MODE]=1;s->crate_search_dirty=1;}return;
    case P_CRATE_SEARCH_MODE: case P_CRATE_SEARCH_TEXT: case P_CRATE_FILE_DETAILS:return;
    case P_CRATE_SORT:
        if(!isfinite(v)||time(NULL)<s->quiet_until)return;
        pthread_mutex_lock(&s->lib_mx);s->crate_sort=(int)lroundf(fmaxf(0,fminf(2,v)));s->p[i]=s->crate_sort;crate_reindex(s);pthread_mutex_unlock(&s->lib_mx);return;
    case P_CRATE_KEY_1 ... P_CRATE_KEY_DONE:
        if(!press||time(NULL)<s->quiet_until||s->p[P_CRATE_SEARCH_MODE]<.5f)return;
        if(i==P_CRATE_KEY_DONE){s->p[P_CRATE_SEARCH_MODE]=0;s->crate_search_dirty=1;return;}
        pthread_mutex_lock(&s->lib_mx);size_t q=strlen(s->crate_query);
        if(i==P_CRATE_KEY_CLEAR)s->crate_query[0]=0;
        else if(i==P_CRATE_KEY_BACK){if(q)s->crate_query[q-1]=0;}
        else if(q<sizeof(s->crate_query)-1){s->crate_query[q]=i==P_CRATE_KEY_SPACE?' ':"1234567890QWERTYUIOPASDFGHJKLZXCVBNM"[i-P_CRATE_KEY_1];s->crate_query[q+1]=0;}
        crate_reindex(s);pthread_mutex_unlock(&s->lib_mx);return;
    case P_CRATE_PREVIEW_PLAY: if(press && time(NULL)>=s->quiet_until) preview_selected(s); return;
    case P_CRATE_PREVIEW_STOP: if(press) preview_stop(s); return;
    case P_CRATE_FAVORITES: case P_CRATE_RECENT: case P_CRATE_SHORTCUTS:
        if(press && time(NULL)>=s->quiet_until){preview_stop(s);crate_enqueue(s,CL_VIEW_FAV+i-P_CRATE_FAVORITES,NULL);}return;
    case P_CRATE_FAV_TOGGLE: case P_CRATE_PIN_TOGGLE:
        if(press && time(NULL)>=s->quiet_until){
            char path[BROWSER_PATH];pthread_mutex_lock(&s->lib_mx);
            snprintf(path,sizeof path,"%s",i==P_CRATE_FAV_TOGGLE?s->crate_selected:s->crate_view?"":s->browser_dir);
            pthread_mutex_unlock(&s->lib_mx);
            if(path[0] && strcmp(path,media_root()))crate_enqueue(s,i==P_CRATE_FAV_TOGGLE?CL_TOGGLE_FAV:CL_TOGGLE_PIN,path);
            else set_text(s,s->status,sizeof s->status,i==P_CRATE_FAV_TOGGLE?"SELECT A SAMPLE FIRST":"OPEN A FOLDER TO PIN IT");
        }return;
    case P_CRATE_FAV_STATE:return;
    case P_CRATE_AUTO: if(s->p[i]!=press)crate_pref(s,1,press);s->p[i]=press; if(!press) preview_stop(s); return;
    case P_CRATE_PREVIEW_VOLUME:
        if(!isfinite(v)) return;
        v=fmaxf(-60.0f,fminf(0.0f,v)); if(s->p[i]!=v)crate_pref(s,2,(int)lroundf(v*10));s->p[i]=v;
        pthread_mutex_lock(&s->preview_mx); s->preview_gain=powf(10.0f,v/20.0f); pthread_mutex_unlock(&s->preview_mx); return;
    case P_CRATE_PREVIEW_STATUS: return;
    case P_RANDOM: return;
    case P_RANDOM_TRACK: if (press) wake(s, &s->rq_random, 1); return;
    case P_DICE: if (press) roll(s); return;
    case P_WILD: s->p[i] = v < 0 ? 0 : v > 2 ? 2 : (float)lroundf(v); return;
    case P_PREV: if (press) wake(s, &s->rq_prev, 1); return;
    case P_NEXT: if (press) wake(s, &s->rq_next, 1); return;
    case P_LIB_NEXT: if (press) { preview_stop(s); wake(s, &s->rq_rescan, 2); } return; /* DRIVES */
    case P_FIND_CUES: if (press) { if(s->live_chop) live_toggle(s); wake(s, &s->rq_cues, 2); } return;
    case P_NUDGE_BACK: if (press) nudge(s, -1); return;
    case P_NUDGE_FWD: if (press) nudge(s, 1); return;
    case P_PLAY_SONG:
        if (press && s->cur) {
            preview_stop(s);
            for (int k = 0; k < NVOICES; k++) if (s->v[k].on) release_voice(&s->v[k]);
            voice_t *vv = &s->v[alloc_voice(s)];
            voice_setup(s, vv, s->cur, 0, s->cur->frames, 0, PLAY_TO_NEXT, 0, -1);
            vv->pad = -1;
            set_text(s, s->status, sizeof s->status, "PLAYING THE WHOLE SONG - TAP STOP");
        }
        return;
    case P_STOP:
        if (press) stop_playback(s);
        return;
    case P_SAVE_PADS: if (press) wake(s, &s->rq_save, 1); return;
    case P_SAVE_KIT: if (press) wake(s, &s->rq_kit, 1); return;
    case P_BEAT_CHOP: if (press) { if(s->live_chop) live_toggle(s); wake(s, &s->rq_cues, 3); } return;
    case P_KEY_LOCK:
        s->p[i] = press;
        if (press && s->p[P_KEY] < 0.5f && s->cur && time(NULL) >= s->quiet_until) {   /* lock to the song you're on */
            s->p[P_KEY] = (float)(1 + s->cur->key % 12);
            s->pending |= 4u;
            show_info(s, s->cur);
        }
        if (time(NULL) >= s->quiet_until)
            set_text(s, s->status, sizeof s->status, press ? "KEY LOCK ON: EVERY SONG PLAYS IN THIS KEY" : "KEY LOCK OFF");
        return;
    case P_FLIP_REV: case P_FLIP_HALF: case P_FLIP_FILT: {
        if (time(NULL) < s->quiet_until) return;   /* a project opening: the saved flips come with its state */
        int bit = i == P_FLIP_REV ? FLIP_REV : i == P_FLIP_HALF ? FLIP_HALF : FLIP_FILT, pad = s->last_pad;
        if(!s->cur || s->cue[pad]<0) { s->pending |= FLIP_BITS; return; }
        if (press) s->flip[pad] |= bit; else s->flip[pad] &= ~bit;
        static const char *const NAME[] = {"", "REVERSE", "HALF SPEED", "", "FILTER"};
        set_text(s, s->status, sizeof s->status, "PAD %d: %s %s", pad + 1, NAME[bit], press ? "ON" : "OFF");
        return;
    }
    case P_CHOP_PITCH ... P_CHOP_RELEASE: {
        if (!s->cur || s->cue[s->last_pad]<0 || s->live_chop || time(NULL)<s->quiet_until) {s->pending|=CHOP_BITS;return;}
        int k=i-P_CHOP_PITCH;
        int n=(int)lroundf(fminf(fx_max[k],fmaxf(fx_min[k],v)));
        fx_set(s,s->last_pad,fx_with(fx_get(s,s->last_pad),k,n)); return;
    }
    case P_CHOP_SELECT01 ... P_CHOP_SELECT32:
        if(press && time(NULL)>=s->quiet_until) chop_select(s,i-P_CHOP_SELECT01); return;
    case P_CHOP_PAD01 ... P_CHOP_PAD32: return; /* display only */
    case P_CHOP_DUPLICATE:
        if(press && time(NULL)>=s->quiet_until) {
            /* Some MPC touch paths echo presses after the usual debounce.
             * Use a monotonic per-instance guard in addition to the wrapper. */
            struct timespec ts;
            if(clock_gettime(CLOCK_MONOTONIC, &ts)==0) {
                uint64_t now=(uint64_t)ts.tv_sec*1000u+(uint64_t)ts.tv_nsec/1000000u;
                if(s->duplicate_press_ms && now-s->duplicate_press_ms<600u) return;
                s->duplicate_press_ms=now ? now : 1;
            }
            chop_duplicate(s);
        } return;
    case P_CHOP_RESET:
        if(press && s->cur && !s->live_chop && s->cue[s->last_pad]>=0 && time(NULL)>=s->quiet_until) {
            fx_set(s,s->last_pad,0); stretch_set(s,s->last_pad,100); s->flip[s->last_pad]=0;
            s->pending|=FLIP_BITS; set_text(s,s->status,sizeof s->status,"PAD %02d PROCESSING RESET",s->last_pad+1);
        } return;
    case P_CHOP_TITLE: case P_CHOP_START_INFO: case P_CHOP_DURATION: case P_CHOP_MESSAGE: return;
    case P_CHOP_STRETCH: {
        if (!s->cur || s->cue[s->last_pad]<0 || time(NULL)<s->quiet_until) { s->pending |= 1u<<14; return; }
        int pct=(int)lroundf(fminf(200.f,fmaxf(50.f,v)));
        stretch_set(s,s->last_pad,(unsigned)pct);
        return;
    }
    case P_BANK: select_bank(s, v>=0.5f); return;
    case P_LEARN: case P_LEARN_B:
        if (press) {
            if (s->learn_armed) {
                s->learn_armed=0;
                set_text(s,s->status,sizeof s->status,"CALIBRATION CANCELLED - OLD MAP KEPT");
            } else {
                s->learn_armed=(int)lroundf(s->p[P_MODE])==MODE_KEYS?2:1;
                s->pad_map_count=0; s->learn_bank=(i==P_LEARN_B);
                set_text(s,s->status,sizeof s->status,s->learn_armed==2?"LEARN: PLAY ROOT NOTE":"MAP BANK %c: SELECT HARDWARE BANK AND HIT PAD 01",'A'+s->learn_bank);
            }
        }
        return;
    case P_RESCAN: if (press) { preview_stop(s); wake(s, &s->rq_rescan, 1); } return;
    case P_SEL_PREV: case P_SEL_NEXT:
        if (press && time(NULL)>=s->quiet_until) chop_select(s,(s->last_pad+(i==P_SEL_NEXT?1:NPADS-1))%NPADS);
        return;
    case P_CUE_PLAY:
        if (press && s->cur && s->cue[s->last_pad] >= 0) {
            preview_stop(s);
            song_t *S = s->cur;
            long start = s->cue[s->last_pad], end = S->frames;
            for (int j = 0; j < NPADS; j++) if (s->cue[j] > start && s->cue[j] < end) end = s->cue[j];
            for (int k = 0; k < NVOICES; k++) if (s->v[k].on) release_voice(&s->v[k]);
            voice_t *vv = &s->v[alloc_voice(s)];
            voice_setup(s, vv, S, start, end, 0, PLAY_TO_NEXT, 0, s->last_pad);
            voice_flip(vv, S, s->flip[s->last_pad]);
            voice_pad_stretch(vv, S, stretch_percent(s, s->last_pad));
            vv->pad = s->last_pad;
        }
        return;
    case P_MV_BAR_B: case P_MV_BEAT_B: case P_MV_16_B: case P_MV_FINE_B:
    case P_MV_FINE_F: case P_MV_16_F: case P_MV_BEAT_F: case P_MV_BAR_F:
        if (press && s->cur) {
            if (i==P_MV_BAR_B || i==P_MV_BAR_F) { scroll_view(s,i==P_MV_BAR_B?-1:1); return; }
            double beat = 60.0 / song_bpm(s, s->cur) * FS;
            static const double STEP[8] = {-4, -1, -0.25, 0, 0, 0.25, 1, 4};
            int k = i - P_MV_BAR_B;
            long a,b; wave_window(s, s->cur, &a, &b);
            long fine = (b-a) / 128; if (fine < 1) fine = 1; if (fine > 220) fine = 220;
            long by = k == 3 ? -fine : k == 4 ? fine : (long)lround(STEP[k] * beat);
            wave_move(s, by);
        }
        return;
    case P_SNAP_CUE:
        if (press && s->cur) { long c = s->cursor, n = snap_to_hit(s->cur, c);
            if (n == c) set_text(s, s->status, sizeof s->status, "NO CLEAR HIT NEAR PAD %d'S CUE", s->last_pad + 1);
            else wave_move(s, n - c); }
        return;
    case P_RESET_CUE:
        if (press && s->cur && s->auto_cue[s->last_pad] >= 0) cursor_set(s, s->auto_cue[s->last_pad], 1);
        return;
    case P_WAVE_GAIN: {
        float level = v >= 1.5f ? 2.f : v >= .5f ? 1.f : 0.f;
        if (level != s->p[i]) {
            s->p[i] = level;
            memset(s->hd_dirty, 0xff, sizeof s->hd_dirty);
        }
        return;
    }
    case P_WAVE_VIEW: set_zoom(s, (int)lroundf(v), 0); return;
    case P_ZOOM_OUT: case P_ZOOM_IN: case P_ZOOM_FIT:
        if (press) set_zoom(s, zoom_level((int)lroundf(s->p[P_WAVE_VIEW]),
                      i == P_ZOOM_IN ? 1 : i == P_ZOOM_OUT ? -1 : 0), 1);
        return;
    case P_CURSOR:
        if (s->live_chop) return;
        if (!s->cur) {
            int tick=(int)lroundf(v);
            if(tick<0) tick=0;
            if(tick>CURSOR_MAX) tick=CURSOR_MAX;
            s->p[P_CURSOR]=(float)tick;
            return;
        }
        if (s->cur) {
            int tick=(int)lroundf(v);
            if(tick<0) tick=0; if(tick>CURSOR_MAX) tick=CURSOR_MAX;
            int old=(int)lroundf(s->p[P_CURSOR]);
            if(tick!=old) {
                /* Each integer step moves exactly 441 source frames (10 ms).
                 * Keep any sub-tick offset from fine adjustment. */
                long at=s->cursor+(long)(tick-old)*START_FRAMES;
                manual_seek(s,at,0);
                if ((int)lroundf(s->p[P_CURSOR])!=tick) s->pending |= 1u<<11;
            }
        }
        return;
    case P_HEAD: {
        if (s->live_chop) return;
        int tick=(int)lroundf(v);
        if(tick<0)tick=0; if(tick>HEAD_MAX)tick=HEAD_MAX;
        if(!s->cur) {s->p[P_HEAD]=(float)tick; return;}
        if(tick!=(int)s->p[P_HEAD]) {
            int old=(int)s->p[P_HEAD];
            long a,b; wave_window(s,s->cur,&a,&b);
            long at=(long)llround((double)tick*(s->cur->frames-1)/HEAD_MAX);
            if ((int)s->p[P_WAVE_VIEW]>0 && labs(tick-old)<=20) {
                long delta=lround((double)(tick-old)*(b-a)/HEAD_MAX);
                if (!delta) delta=tick>old?1:-1;
                at=s->head_pos+delta;
            }
            seek_head(s,at);
            /* Relative seek must not feed a different position back to the wheel. */
            s->p[P_HEAD]=(float)tick;
            s->pending|=1u<<13;
        }
        return;
    }
    case P_LIVE_CHOP: if (press) live_toggle(s); return;
    case P_TRIM: {
        if (s->live_chop) return;
        /* Fine position: one tick is approximately 1 ms at 44.1 kHz. */
        int pos=(int)lroundf(v), old=(int)lroundf(s->p[i]);
        if(pos<0)pos=0; if(pos>2000)pos=2000;
        s->p[i]=(float)pos;
        if(s->cur && pos!=old) {
            long delta=lround((double)(pos-old)*FS/1000.0);
            manual_seek(s,s->cursor+delta,1);
        }
        return;
    }
    case P_REV_BUTTON: case P_HALF_BUTTON: case P_FILTER_BUTTON:
        if(press && s->cur && s->cue[s->last_pad]>=0) {
            int bit=i==P_REV_BUTTON?FLIP_REV:i==P_HALF_BUTTON?FLIP_HALF:FLIP_FILT;
            s->flip[s->last_pad]^=bit; s->pending|=FLIP_BITS;
            set_text(s,s->status,sizeof s->status,"PAD %02d: %s %s",s->last_pad+1,i==P_REV_BUTTON?"REVERSE":i==P_HALF_BUTTON?"HALF SPEED":"FILTER",s->flip[s->last_pad]&bit?"ON":"OFF");
        }
        return;
    case P_TAP01 ... P_TAP16:
        if (press && s->cur) {
            int pad=(s->last_pad/BANK_PADS)*BANK_PADS+i-P_TAP01;
            if(s->live_chop) live_set_pad(s,pad);
            else {
                start_pad(s,pad,-2,127);
                /* Touch buttons are momentary, not MIDI note gates. */
                for(int k=0;k<NVOICES;k++) if(s->v[k].note==-2) s->v[k].held=0;
            }
        }
        return;
    case P_START_MINUS: case P_START_PLUS: case P_FINE_MINUS: case P_FINE_PLUS:
        if (press && s->cur && !s->live_chop) {
            long delta=(i==P_START_MINUS || i==P_START_PLUS)?START_FRAMES:lround(FS/1000.0);
            if(i==P_START_MINUS || i==P_FINE_MINUS) delta=-delta;
            if(s->cue[s->last_pad]>=0) manual_seek(s,s->cue[s->last_pad]+delta,1);
            else seek_head(s,s->head_pos+delta);
        }
        return;
    case P_PAD01 ... P_PAD16: case P_EDIT_STATUS: return;
    case P_SET_CHOP: case P_ERASE_CHOP: case P_CLEAR_CHOPS:
        if (press) {
            if(s->live_chop && i==P_SET_CHOP) {live_set_pad(s,s->last_pad); return;}
            if (s->live_chop) live_toggle(s);
            edit_chops(s, i);
        }
        return;
    case P_ONE_SHOT: case P_GATE:
        if (press) {
            s->p[P_PLAY_MODE] = i == P_ONE_SHOT ? PLAY_TO_NEXT : PLAY_HOLD;
            s->pending |= 2u;
            set_text(s, s->status, sizeof s->status, i == P_ONE_SHOT ? "ONE SHOT" : "NOTE ON/OFF");
        }
        return;
    case P_PAD_STATUS: case P_WAVE_INFO: return;
    case P_TEMPO_X2: case P_TEMPO_HALF:
        if (press) {
            int t = s->tshift + (i == P_TEMPO_X2 ? 1 : -1);
            if (t < -2 || t > 2) { set_text(s, s->status, sizeof s->status, "TEMPO CAN'T GO FURTHER"); return; }
            s->tshift = t;
            song_t *S = s->cur;
            if (S) {
                show_info(s, S);
                set_text(s, s->status, sizeof s->status, "TEMPO NOW %.1f BPM%s", song_bpm(s, S), t ? "  (TAP THE OTHER ONE TO GO BACK)" : "");
            }
        }
        return;
    case P_BROWSE_LIB:
        if (press) { preview_stop(s); wake(s, &s->rq_lib, 1); } /* UP */
        return;
    case P_PAGE_UP: case P_PAGE_DOWN:
        if (press) {
            pthread_mutex_lock(&s->lib_mx);
            int cnt = s->crate_count;
            int pages = cnt > 0 ? (cnt + NROWS - 1) / NROWS : 1;
            int page = s->bpage + (i == P_PAGE_DOWN ? 1 : -1);
            s->bpage = page < 0 ? 0 : page >= pages ? pages - 1 : page;
            pthread_mutex_unlock(&s->lib_mx);
            pthread_mutex_lock(&s->text_mx); s->display_rev++; pthread_mutex_unlock(&s->text_mx);
        }
        return;
    case P_LIB_NAME: case P_TRACK_NAME: case P_INFO: case P_STATUS: case P_BROWSE_INFO: return;
    case P_CUE_MODE: {
        int changed = (int)lroundf(s->p[i]) != (int)lroundf(v);
        s->p[i] = v;
        if (changed) wake(s, &s->rq_cues, 1);
        return;
    }
    case P_KEY:
        s->p[i] = v;
        if (s->cur) show_info(s, s->cur);
        return;
    case P_MODE:
        s->p[i] = v;
        if ((int)lroundf(v) == MODE_KEYS) set_text(s, s->status, sizeof s->status, "KEYS: PAD %d ACROSS THE KEYBOARD", s->last_pad + 1);
        else set_text(s, s->status, sizeof s->status, "PADS: 32 CUES");
        return;
    case P_W128 ... P_W383: case P_HD0 ... P_HD_LAST: case P_HD_EXTRA ... P_HD_EXTRA_LAST: case P_W0 ... P_W63: case P_W64 ... P_W127: return;   /* display only */
    default: s->p[i] = v; return;
    }
}

static void set_param(void *inst,const char *key,const char *val) {
    pw_t *s=inst;
    if(!strcmp(key,"smart_shuffle")){if(atof(val)>.5)smart_shuffle(s);return;}
    if(!strcmp(key,"smart_lock_toggle")){if(atof(val)>.5)smart_lock_toggle(s);return;}
    if(!strcmp(key,"history_undo") || !strcmp(key,"history_redo")) {
        if(atof(val)>.5)history_apply(s,!strcmp(key,"history_redo"));return;
    }
    if(!strcmp(key,"state")){history_clear(s);set_param_impl(inst,key,val);return;}
    int i=find(key),group=0;
    if(i==P_CURSOR || i==P_TRIM || i==P_CHOP_STRETCH || (i>=P_CHOP_PITCH && i<=P_CHOP_RELEASE))group=i+1;
    if(!strcmp(key,"gawd_jog")){if(!strncmp(val,"cursor:",7))group=P_CURSOR+1;else if(!strncmp(val,"trim:",5))group=P_TRIM+1;}
    int edit=group || i==P_SET_CHOP || i==P_ERASE_CHOP || i==P_CLEAR_CHOPS || i==P_CHOP_DUPLICATE || i==P_CHOP_RESET ||
       (i>=P_TAP01 && i<=P_FINE_PLUS) || (i>=P_REV_BUTTON && i<=P_FILTER_BUTTON) || (i>=P_FLIP_REV && i<=P_FLIP_FILT) ||
       (i>=P_MV_BAR_B && i<=P_RESET_CUE) || i==P_NUDGE_BACK || i==P_NUDGE_FWD;
    if(!s->cur || !edit || time(NULL)<s->quiet_until){int pad=s->last_pad;set_param_impl(inst,key,val);if(pad!=s->last_pad)s->history_group=0;return;}
    history_state_t before;history_capture(s,&before);set_param_impl(inst,key,val);history_record(s,&before,group);
}
static int get_param(void *inst, const char *key, char *buf, int buf_len) {
    pw_t *s = inst;
    if (!strcmp(key,"crate_search_text")||!strcmp(key,"crate_file_details")){
        if(pthread_mutex_trylock(&s->lib_mx))return snprintf(buf,buf_len," ");
        int n=!strcmp(key,"crate_file_details")?snprintf(buf,buf_len,"%s",s->crate_details[0]?s->crate_details:"--"):snprintf(buf,buf_len,"%s | %d MATCHES",s->crate_query[0]?s->crate_query:"ALL FILES",s->crate_count);
        pthread_mutex_unlock(&s->lib_mx);return n;
    }
    if (!strcmp(key,"crate_fav_state")) {
        if(pthread_mutex_trylock(&s->lib_mx))return snprintf(buf,buf_len," ");
        int i=cl_index(s->crate_lib.favorites,s->crate_lib.nf,s->crate_selected);pthread_mutex_unlock(&s->lib_mx);
        return snprintf(buf,buf_len,"%s",i>=0?"FAVORITED":"NOT FAVORITED");
    }
    if (!strcmp(key,"crate_preview_status")) {
        static const char *const state[]={"PREVIEW STOPPED","READING AUDIO...","PREVIEWING SAMPLE","PREVIEW ENDED","PREVIEW UNAVAILABLE"};
        if(pthread_mutex_trylock(&s->preview_mx)) return snprintf(buf,buf_len,"PREVIEW BUSY");
        int n=snprintf(buf,buf_len,"%s",state[s->preview_state]); pthread_mutex_unlock(&s->preview_mx); return n;
    }
    if (!strcmp(key,"gawd_jog_ready")) return snprintf(buf,buf_len,"%d",s->cur!=NULL);
    if (!strcmp(key, "theme")) return snprintf(buf, buf_len, "0");
    { int pm_n = pm_get(&s->manual, key, buf, buf_len); if (pm_n) return pm_n; }
    if (!strcmp(key, "head_seek_display")) {
        long ms=lround((double)s->head_pos*1000.0/FS);
        return snprintf(buf,buf_len,"%ld:%02ld.%03ld",ms/60000,(ms/1000)%60,ms%1000);
    }
    if (!strcmp(key, "trim_display")) {
        long ticks=lround((double)s->cursor*10000.0/FS);
        return snprintf(buf,buf_len,"%ld:%02ld.%04ld",ticks/600000,(ticks/10000)%60,ticks%10000);
    }
    if (!strcmp(key, "cursor_display")) {
        double sec=(double)s->cursor/FS;
        return snprintf(buf,buf_len,"%d:%05.2f",(int)(sec/60),fmod(sec,60));
    }
    if (!strcmp(key, "display_rev")) {
        pthread_mutex_lock(&s->text_mx);
        int n = snprintf(buf, buf_len, "%u", s->display_rev);
        pthread_mutex_unlock(&s->text_mx);
        return n;
    }
    if (!strncmp(key,"crate_",6) && key[6]>='1' && key[6]<='8' && (!key[7] || !strcmp(key+7,"_on"))) {
        int on=key[7]!=0, row=key[6]-'1';
        if(pthread_mutex_trylock(&s->lib_mx)) return snprintf(buf,buf_len,"%s",on?"0":" ");
        int idx=crate_index(s,row),n;
        if(on)n=snprintf(buf,buf_len,"%d",idx>=0 && !s->libs.e[idx].is_dir && !strcmp(s->libs.e[idx].path,s->crate_selected));
        else if(idx<0)n=snprintf(buf,buf_len," ");
        else n=snprintf(buf,buf_len,"%s%s",s->libs.e[idx].is_dir?">  ":"    ",s->libs.e[idx].name);
        pthread_mutex_unlock(&s->lib_mx);return n;
    }
    if (!strcmp(key,"crate_selected") || !strcmp(key,"crate_format")) {
        if(pthread_mutex_trylock(&s->lib_mx)) return snprintf(buf,buf_len," ");
        const char *path=s->crate_selected, *name=strrchr(path,'/'); name=name?name+1:path;
        const char *fmt=has_ext(name,".wav")?"WAV":has_ext(name,".flac")?"FLAC":has_ext(name,".mp3")?"MP3":"--";
        int n=snprintf(buf,buf_len,"%s",!strcmp(key,"crate_format")?fmt:(*name?name:"NO FILE SELECTED"));
        pthread_mutex_unlock(&s->lib_mx);return n;
    }
    if (!strncmp(key, "pick_", 5)) {   /* "pick_3": the 3rd name on the page; "pick_3_on": is it the song loaded */
        int row = atoi(key + 5) - 1, on = strstr(key, "_on") != NULL;
        if (row < 0 || row >= NROWS) return 0;
        if (pthread_mutex_trylock(&s->lib_mx)) return snprintf(buf, buf_len, "%s", on ? "0" : " ");   /* rescanning */
        int idx = s->bpage * NROWS + row;
        int n;
        if (on) n = snprintf(buf, buf_len, "%d", idx < s->libs.n && !s->libs.e[idx].is_dir && idx == s->cur_entry);
        else if (idx >= s->libs.n) n = snprintf(buf, buf_len, " ");
        else n = snprintf(buf, buf_len, "%s%s", s->libs.e[idx].is_dir ? ">  " : "    ", s->libs.e[idx].name);
        pthread_mutex_unlock(&s->lib_mx);
        return n;
    }
    if (!strcmp(key, "browse_info")) {
        if (pthread_mutex_trylock(&s->lib_mx)) return snprintf(buf, buf_len, "READING FOLDER...");
        int pages = s->crate_count ? (s->crate_count + NROWS - 1) / NROWS : 1;
        const char *dir = s->browser_dir[0] ? s->browser_dir : media_root();
        size_t len = strlen(dir), ml = strlen(media_root());
        const char *shortdir = s->crate_view==CRATE_FAVORITES?"FAVORITES":s->crate_view==CRATE_RECENT?"RECENT":s->crate_view==CRATE_SHORTCUTS?"SHORTCUTS":len==ml?"DRIVES":(len>ml && !strncmp(dir,media_root(),ml))?dir+ml+1:dir;
        size_t sl = strlen(shortdir);
        int n = s->crate_query[0] ? snprintf(buf,buf_len,"%d/%d  SEARCH: %.32s (%d)",s->bpage+1,pages,s->crate_query,s->crate_count) : snprintf(buf, buf_len, "%d/%d  %s%s%s", s->bpage + 1, pages, sl > 43 ? "..." : "", sl > 43 ? shortdir + sl - 43 : shortdir, s->libs.limited ? " *" : "");
        pthread_mutex_unlock(&s->lib_mx);
        return n;
    }
    if (!strcmp(key, "state")) {
        int n = 0;
        static const int keep[] = {P_WAVE_VIEW, P_WAVE_GAIN, P_MODE, P_CUE_MODE, P_PLAY_MODE, P_TEMPO, P_KEY, P_PITCH, P_PITCH_MODE, P_CHOKE, P_VOLUME,
                                   P_RELEASE, P_BASE_NOTE, P_ROOT_NOTE, P_WILD, P_KEY_LOCK};
        for (size_t k = 0; k < sizeof keep / sizeof *keep && n < buf_len; k++)
            n += snprintf(buf + n, buf_len - n, "%s=%g;", PKEY[keep[k]], (double)s->p[keep[k]]);
        if (n < buf_len) n += snprintf(buf+n,buf_len-n,"stretch=");
        for(int k=0;k<NPADS && n<buf_len;k++) n+=snprintf(buf+n,buf_len-n,"%u%s",stretch_percent(s,k),k==NPADS-1?";":",");
        if (n < buf_len) n += snprintf(buf+n,buf_len-n,"chopfx=");
        for(int k=0;k<NPADS && n<buf_len;k++) n+=snprintf(buf+n,buf_len-n,"%u%s",fx_get(s,k),k==NPADS-1?";":",");
        if (s->pad_map_valid && n < buf_len) {
            n += snprintf(buf+n,buf_len-n,"padmap=");
            for (int k=0;k<NPADS && n<buf_len;k++) n+=snprintf(buf+n,buf_len-n,"%d%s",s->pad_map[k],k==NPADS-1?";":",");
        }
        pthread_mutex_lock(&s->mx);
        if (n < buf_len) {
            char enc[BROWSER_PATH * 3];
            int special = strpbrk(s->saved_path, ";%") != NULL;
            if (special) escape_path(s->saved_path, enc, sizeof enc);
            n += snprintf(buf + n, buf_len - n, "tsh=%d;lib=0;%s=%s;pad=%d;cues=", s->tshift, special ? "file_escaped" : "file", special ? enc : s->saved_path, s->last_pad);
        }
        pthread_mutex_unlock(&s->mx);
        for (int k = 0; k < NPADS && n < buf_len; k++) n += snprintf(buf + n, buf_len - n, "%ld%s", s->cue[k], k < NPADS - 1 ? "," : "");
        if (n < buf_len) n += snprintf(buf + n, buf_len - n, ";flip=");
        for (int k = 0; k < NPADS && n < buf_len; k++) n += snprintf(buf + n, buf_len - n, "%d%s", s->flip[k], k < NPADS - 1 ? "," : "");
        return n < buf_len ? n : buf_len - 1;
    }
    if (!strncmp(key,"hd_",3) && (strlen(key)==6 || strlen(key)==7)) {
        int col=atoi(key+3);
        return snprintf(buf,buf_len,"%.6f",col>=0 && col<HD_VALUES?display_peak(s->hd_values[col],s->p[P_WAVE_GAIN]):0.f);
    }
    if (key[0] == 'w' && key[1] == '_' && isdigit((unsigned char)key[2]) && isdigit((unsigned char)key[3])
        && (!key[4] || (isdigit((unsigned char)key[4]) && !key[5]))) {
        int col = atoi(key + 2);                         /* a WAVE column: its picture, as a value 0..1 */
        if (col >= WCOLS) return 0;
        int f = hd_marker(s,col);
        double v = f==6?1.0:(f+0.25)/6.0; /* 7 marker-only frames */
        return snprintf(buf, buf_len, "%.5f", v);
    }
    if (!strcmp(key, "wave_info")) {
        const song_t *S = s->cur;
        if (!S) return snprintf(buf, buf_len, "OPEN LOAD TO CHOOSE A SAMPLE");
        long a,b; wave_window(s,S,&a,&b);
        double span=(double)(b-a)/FS;
        const char *mode=s->live_chop?"LIVE":s->v[s->ph_voice].on?"PLAYING":"VIEW";
        if(span>=1) return snprintf(buf,buf_len,"%s  |  %.2f s",mode,span);
        return snprintf(buf,buf_len,"%s  |  %.1f ms",mode,span*1000.0);
    }
    if (!strncmp(key,"chop_pad_",9) && isdigit((unsigned char)key[9])) {
        int pad=atoi(key+9)-1;
        if(pad>=0 && pad<NPADS) {int f=chop_pad_picture(s,pad);return snprintf(buf,buf_len,"%.6f",f==3?1.0:(f+0.25)/3.0);}
    }
    if (!strncmp(key,"pad_",4) && isdigit((unsigned char)key[4])) {
        int pad=atoi(key+4)-1;
        if(pad>=0 && pad<BANK_PADS) { int f=pad_picture(s,pad); return snprintf(buf,buf_len,"%.6f",f==7?1.0:(f+0.25)/7.0); }
    }
    if (!strcmp(key,"edit_status")) {
        unsigned f=s->flip[s->last_pad];
        return snprintf(buf,buf_len,"LIVE %s | R %s H %s F %s",s->live_chop?"ON":"OFF",f&FLIP_REV?"ON":"OFF",f&FLIP_HALF?"ON":"OFF",f&FLIP_FILT?"ON":"OFF");
    }
    if (!strcmp(key,"chop_release_display")) {
        int rel=fx_value(fx_get(s,s->last_pad),3);
        return rel?snprintf(buf,buf_len,"%d ms",rel):snprintf(buf,buf_len,"GLOBAL");
    }
    if (!strcmp(key,"chop_title")) return snprintf(buf,buf_len,"CHOP %02d / 32",s->last_pad+1);
    if (!strcmp(key,"chop_start_info") || !strcmp(key,"chop_duration")) {
        if(!s->cur || s->cue[s->last_pad]<0) return snprintf(buf,buf_len,"--");
        long a=s->cue[s->last_pad],b=next_chop(s->cur,s->cue,a);
        return snprintf(buf,buf_len,"%.3f s",(double)(!strcmp(key,"chop_duration")?b-a:a)/FS);
    }
    if (!strcmp(key,"chop_message")) {
        pthread_mutex_lock(&s->text_mx); int n=snprintf(buf,buf_len,"%s",s->status); pthread_mutex_unlock(&s->text_mx);return n;
    }
    if (!strcmp(key, "pad_status")) {
        int used=0; for(int k=0;k<NPADS;k++) if(s->cue[k]>=0) used++;
        if(s->shuffle_locks & (UINT32_C(1)<<s->last_pad)) return snprintf(buf,buf_len,"PAD %02d LOCK %02d/32",s->last_pad+1,used);
        return snprintf(buf,buf_len,"PAD %02d  %02d/32",s->last_pad+1,used);
    }
    int i = find(key);
    if (i < 0) return 0;
    const char *txt = NULL;
    pthread_mutex_lock(&s->text_mx);
    char t[200];
    switch (i) {
    case P_LIB_NAME: txt = s->lib_name; break;
    case P_TRACK_NAME: txt = s->track_name; break;
    case P_INFO: txt = s->info; break;
    case P_STATUS:
        if (s->last_note >= 0 && !strncmp(s->status, "READY", 5)) {
            snprintf(t, sizeof t, "READY  |  PAD %d  |  LAST NOTE %d", s->last_pad + 1, s->last_note);
            txt = t;
        } else txt = s->status;
        break;
    default: break;
    }
    int n;
    if (txt) n = snprintf(buf, buf_len, "%s", txt);
    else if (is_trigger(i)) n = snprintf(buf, buf_len, "0");
    else if (i >= P_CHOP_PITCH && i <= P_CHOP_RELEASE) n=snprintf(buf,buf_len,"%d",fx_value(fx_get(s,s->last_pad),i-P_CHOP_PITCH));
    else if (i == P_CHOP_STRETCH) n = snprintf(buf,buf_len,"%u",stretch_percent(s,s->last_pad));
    else if (i == P_FLIP_REV || i == P_FLIP_HALF || i == P_FLIP_FILT)
        n = snprintf(buf, buf_len, "%d", (s->flip[s->last_pad] & (i == P_FLIP_REV ? FLIP_REV : i == P_FLIP_HALF ? FLIP_HALF : FLIP_FILT)) != 0);
    else n = snprintf(buf, buf_len, "%g", (double)s->p[i]);
    pthread_mutex_unlock(&s->text_mx);
    return n;
}

static const mpc_engine_t ENGINE = { create, destroy, midi, set_param, get_param, render, NULL, NULL };
const mpc_engine_t *mpc_engine(void) { return &ENGINE; }
