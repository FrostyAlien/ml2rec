/* ml2rec native core: the C ABI that the Unity package calls.
 *
 * Every function returns ML2REC_OK or a negative status, and never lets a C++ exception escape.
 * Structs are plain data, mirrored field by field in C# (unity/.../Native/NativeTypes.cs and
 * unity/.../RecorderTypes.cs); ml2rec_struct_size() and ml2rec_struct_offset() let both sides check
 * the layout at start-up.
 *
 * Times are int64 nanoseconds on CLOCK_MONOTONIC ("t_ns") unless a name says otherwise.
 */
#ifndef ML2REC_ML2REC_H_
#define ML2REC_ML2REC_H_

#include <stdint.h>

#if defined(ML2REC_BUILDING)
#define ML2REC_API __attribute__((visibility("default")))
#else
#define ML2REC_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define ML2REC_ABI_VERSION 16

typedef enum ml2rec_status {
  ML2REC_OK = 0,
  ML2REC_ERR_INVALID_ARG = -1,
  ML2REC_ERR_STATE = -2,
  ML2REC_ERR_IO = -3,
  ML2REC_ERR_UNSUPPORTED = -4,
  ML2REC_ERR_DEVICE = -5,
  ML2REC_ERR_INTERNAL = -6,
  ML2REC_ERR_FULL = -7, /* no room: what was offered is dropped and counted in its stream's stats */
  ML2REC_ERR_NO_SPACE = -8, /* free storage ran out: capture has stopped, and the session is to be
                             * stopped */
  ML2REC_ERR_CLOSING = -9, /* a stop's bound passed with the file still closing: the close goes on,
                            * and ml2rec_session_wait_closed gives its result */
} ml2rec_status;

typedef struct ml2rec_session ml2rec_session;

/* ---- Library ---------------------------------------------------------------------------- */

ML2REC_API uint32_t ml2rec_abi_version(void);
/* The library's version, as the file tag ml2rec_version has it. */
ML2REC_API const char* ml2rec_version_string(void);
/* Message for the last error on the calling thread; valid until the next call on that thread. */
ML2REC_API const char* ml2rec_last_error(void);

enum ml2rec_struct_id {
  ML2REC_STRUCT_IMAGE_FRAME = 2,
  ML2REC_STRUCT_ENCODED_FRAME = 3,
  ML2REC_STRUCT_FRAME_INPUT = 4,
  ML2REC_STRUCT_STREAM_STATS = 5,
  ML2REC_STRUCT_XR_HANDLES = 6,
  ML2REC_STRUCT_HEALTH = 7,
  ML2REC_STRUCT_GAZE_SAMPLE = 8,
  ML2REC_STRUCT_LIVE_FRAME = 9,
  ML2REC_STRUCT_LIVE_FRAME_STATS = 10,
  ML2REC_STRUCT_DEVICE_STATUS = 11,
};
/* The size of a struct of this ABI, for a mirror of it to check its own; 0 for an unknown id. */
ML2REC_API uint32_t ml2rec_struct_size(uint32_t struct_id);
/* The offset of a struct's field, counted from 0 in the order this header declares them, for a mirror
 * to check its own; UINT32_MAX past the last field or for an unknown id. */
ML2REC_API uint32_t ml2rec_struct_offset(uint32_t struct_id, uint32_t field);

/* Now, in nanoseconds: on CLOCK_MONOTONIC, the recording's clock, on CLOCK_BOOTTIME, and in UTC. */
ML2REC_API int64_t ml2rec_clock_monotonic_ns(void);
ML2REC_API int64_t ml2rec_clock_boottime_ns(void);
ML2REC_API int64_t ml2rec_clock_realtime_ns(void);

/* ---- OpenXR hand-over (Android) ---------------------------------------------------------
 * The C# OpenXRFeature hands its handles over so the native core can read the eye tracker and
 * head pose without managed copies. ml2rec_xr_hook_get_instance_proc_addr wraps the runtime's
 * xrGetInstanceProcAddr so the core sees each frame's predicted display time and, if rendered poses are
 * recorded, the views the app submits.
 */
typedef struct ml2rec_xr_handles {
  uint64_t instance;
  uint64_t session;
  uint64_t app_space;
  uint64_t reserved;
} ml2rec_xr_handles;

/* Returns the runtime's own function if the hook cannot be made. */
ML2REC_API void* ml2rec_xr_hook_get_instance_proc_addr(void* runtime_get_instance_proc_addr);
/* The instance, session and app space, whenever one of them changes; 0 where there is none. */
ML2REC_API int32_t ml2rec_xr_set_handles(const ml2rec_xr_handles* handles);
/* Latest predicted display time seen by the hook, as XrTime and as t_ns (0 if unknown). */
ML2REC_API int32_t ml2rec_xr_predicted_display_time(int64_t* out_xr_time, int64_t* out_t_ns);
/* Where the app's space lies in `world`, the core's own OpenXR space that recordings store poses in:
 * T_world_app, a position in metres and a quaternion (x, y, z, w), in OpenXR's axes. Any thread but
 * the app's OpenXR calls; it calls the runtime only after a space changed. ERR_STATE while OpenXR has
 * no session or cannot locate the app's space, as when tracking is lost. */
ML2REC_API int32_t ml2rec_xr_world_from_app(float out_txyz_m[3], float out_qxyzw[4]);

/* The Java VM and an android.content.Context, for the device status. Once, on a thread that the VM knows. */
ML2REC_API int32_t ml2rec_android_set_context(void* java_vm, void* context);

/* ---- Session ------------------------------------------------------------------------------ */

/* A new session, which records one file. */
ML2REC_API int32_t ml2rec_session_create(ml2rec_session** out_session);
/* Stops the session first if it is running, and waits for a file still closing. No other call on the
 * session may be running, not even a stop, and none may follow: debug builds of the core abort if
 * one is running. */
ML2REC_API void ml2rec_session_destroy(ml2rec_session* session);
/* File tags. Set before start: ERR_STATE from then on. ERR_INVALID_ARG for config_json, which the core
 * writes itself (ml2rec_session_configure). */
ML2REC_API int32_t ml2rec_session_set_tag(ml2rec_session* s, const char* key, const char* value);

/* The streams to record, as JSON. Once, before start:
 *
 *   {"version": 1, "streams": {"eye_gaze": {}, "head_pose": {"rate_hz": 60}, ...}}
 *
 * A stream is recorded if it has an entry, which gives every option the stream has (docs/design.md,
 * section 4.6). Of the other keys at the top level, the core reads two: "app_streams", the app's
 * own streams (ml2rec_app_stream_write), and "main_camera_owner": "library" (the default) or "app",
 * with which the core never opens Main (id 0), refuses rgb_mr and takes live CV frames from CV's
 * camera. The whole document becomes the file tag config_json. A mistake is ERR_INVALID_ARG, with
 * the path of the key in ml2rec_last_error, and the call may be made again.
 *
 * A video stream also takes "source", which the registry does not list, for callers of this ABI
 * that bring their own frames: "camera2" (the default: the core opens the camera), "buffer" (raw
 * frames, ml2rec_video_submit_frame) or "encoded" (encoded frames, ml2rec_video_write_encoded). */
ML2REC_API int32_t ml2rec_session_configure(ml2rec_session* s, const char* json);

/* Leaves a configured stream out of the recording because the app lacks this permission. After
 * configure, before start; the Unity package calls it for each stream whose permission is not
 * granted; a C caller owns its permissions and calls it itself. The stream keeps its label
 * and its configuration record (a video's with zero size and no encoder), its stats stay zero, and
 * its source_state is `unavailable` from the start, reason permission_missing, detail the
 * permission (cut to 94 bytes): it is never opened, read, resumed or served live, and frames offered
 * to it are refused with ERR_STATE. ERR_INVALID_ARG for a stream that is not configured or that the
 * recorder writes itself; ERR_STATE before configure or after start. */
ML2REC_API int32_t ml2rec_session_skip_stream(ml2rec_session* s, const char* stream,
                                              const char* permission);

/* Opens the file and starts the streams. ERR_INVALID_ARG, with no file, without the tags
 * `consent` (obtained or not_required) and `protocol_id`. ERR_IO, with no file, when less than
 * 256 MiB of storage is free there. One recording at a time: ERR_STATE, with
 * no file, until ml2rec_session_stop of another session has returned; the call may then be made
 * again. ERR_UNSUPPORTED (the session keeps running) if the device lacks what a stream needs.
 * Cameras open in the background: one that cannot be opened, like a sensor that cannot be started
 * or breaks later, shows as ML2REC_STREAM_FAILED in its stats, not in the return value. */
ML2REC_API int32_t ml2rec_session_start(ml2rec_session* s, const char* vrs_path);
/* Stops the streams and closes the file. Takes most of a second with cameras, and waits at most 2 s
 * for them to close: a camera still closing then goes on closing in the background, the events
 * stream says so, and the next camera to open waits for it. May run on any thread: frames offered
 * from then on are refused with ML2REC_ERR_STATE, and get_stats stays valid until destroy. ERR_IO
 * if a write to the file or a sync of it to the disk failed. A video whose encoder did not end its
 * stream in time loses its last frames, counted: the stream is ML2REC_STREAM_FAILED and the events
 * stream says `video_not_drained`, but the stop is still clean and returns ML2REC_OK. Waits at most
 * 10 s for the file to close, as on a stalled disk: ERR_CLOSING then, and the close goes on in the
 * background, where ml2rec_session_wait_closed waits for its result. Until it ends, no other session
 * can start. */
ML2REC_API int32_t ml2rec_session_stop(ml2rec_session* s);
/* As ml2rec_session_stop, for a recording that a sleep of the device ended, as
 * ml2rec_session_resume tells: it does not wait for the cameras to close, and the file's last stats
 * record says that a sleep ended it. */
ML2REC_API int32_t ml2rec_session_stop_after_sleep(ml2rec_session* s);
/* After a stop, waits for the file to close, with no bound, and returns the close's result: OK, or
 * ERR_IO if a write to the file or a sync of it to the disk failed. Any thread. ERR_STATE before a
 * stop. */
ML2REC_API int32_t ml2rec_session_wait_closed(ml2rec_session* s);
/* Deletes the recording, every part of its file: stops the session first if it runs, and works
 * after a stop too (it waits for one on another thread). ERR_STATE if the session never started, if
 * its recording was deleted already, or if another session records to the same path now. ERR_IO if
 * a part cannot be deleted. */
ML2REC_API int32_t ml2rec_session_discard(ml2rec_session* s);

/* ---- Per-frame input (one call per Unity frame) ------------------------------------------ */

typedef struct ml2rec_frame_input {
  int64_t unity_frame_count;
  double unity_realtime_s;      /* Time.realtimeSinceStartupAsDouble */
  float unity_delta_time_s;
  float cpu_main_thread_ms;     /* from FrameTimingManager, NaN if unknown */
  float cpu_render_thread_ms;
  float gpu_frame_ms;
  float main_thread_capture_ms; /* time spent in the capture code on the main thread last frame */
  uint32_t reserved0;
  int64_t gc_allocated_bytes;   /* the managed heap, read once a second */
} ml2rec_frame_input;

/* Writes the Unity frame record. Main thread. ML2REC_ERR_IO once
 * a write to the file has failed (checked once a second): every stream is then FAILED, and nothing
 * more is recorded. ML2REC_ERR_NO_SPACE once free storage fell under 128 MiB (read every 5 s with
 * the device_status stream): capture has stopped, nothing more is recorded, and the caller stops
 * the session; the file's last stats record says that free storage ended it. */
ML2REC_API int32_t ml2rec_session_write_frame(ml2rec_session* s, const ml2rec_frame_input* input);

/* ---- Events -------------------------------------------------------------------------------
 * Any thread, while recording. `name` has at most 256 bytes. `payload_json` is JSON of at most
 * 65536 bytes, or null or empty for none. `t_ns` is the event's time, 0 for now; for something
 * drawn, its frame's predicted display time. It must be within a second of now and not before the
 * start. ERR_INVALID_ARG otherwise, ERR_STATE when not recording, ERR_UNSUPPORTED if the events
 * stream is not recorded. ERR_FULL if 63 MiB of events already wait to be written, as in a storage
 * stall (the last of the 64 MiB is kept for the recorder's own events): the event is dropped and
 * counted on the events stream, and an end leaves its span open. begin_span gives ERR_FULL also
 * while 4096 spans are open. */
ML2REC_API int32_t ml2rec_session_mark(ml2rec_session* s, const char* name, const char* payload_json,
                                       int64_t t_ns);
ML2REC_API int32_t ml2rec_session_begin_span(ml2rec_session* s, const char* name,
                                             const char* payload_json, int64_t t_ns, int64_t* out_id);
/* ERR_INVALID_ARG also if the span is not open. */
ML2REC_API int32_t ml2rec_session_end_span(ml2rec_session* s, int64_t id, const char* payload_json,
                                           int64_t t_ns);
/* What happens to the app, such as a loss of focus. For the Unity package. */
ML2REC_API int32_t ml2rec_session_note_state(ml2rec_session* s, const char* name,
                                             const char* payload_json);

/* ---- Pauses -------------------------------------------------------------------------------
 * The app paused, as Unity's OnApplicationPause(true) says: until the resume the recording has a
 * gap. The event `pause` and a time pair of every clock but Unity's are written. ERR_STATE when not
 * recording. */
ML2REC_API int32_t ml2rec_session_pause(ml2rec_session* s);
/* The app resumed. *out_asleep_ns is how long the device slept since the pause, from the jump of
 * CLOCK_BOOTTIME against CLOCK_MONOTONIC, or 0 if it did not (a jump under 0.1 s). The event
 * `resume` (with the payload {"asleep_s": ...} after a sleep) and a time pair of every clock but
 * Unity's are written. Without a sleep, every video asks its encoder for a keyframe, and a camera
 * lost during the pause is reopened in the background, with its stream waiting for frames again.
 * Nothing happens without a pause before. ERR_STATE when not recording. */
ML2REC_API int32_t ml2rec_session_resume(ml2rec_session* s, int64_t* out_asleep_ns);

/* ---- Video input ------------------------------------------------------------------------- */

typedef enum ml2rec_pixel_format {
  ML2REC_PIXEL_YUV_420_888 = 1, /* three planes with row and pixel strides (Android YUV_420_888) */
  ML2REC_PIXEL_NV12 = 2,
} ml2rec_pixel_format;

typedef enum ml2rec_time_source {
  ML2REC_TIME_MONOTONIC = 0,
  ML2REC_TIME_MLTIME = 1,     /* Magic Leap MLTime, as in Camera2's vendor tags; not XrTime */
  ML2REC_TIME_BOOTTIME = 2,
} ml2rec_time_source;

typedef struct ml2rec_image_frame {
  int64_t raw_capture_time_ns;  /* capture time in time_source's clock */
  uint64_t frame_number;
  double exposure_s;            /* NaN if unknown */
  double gain;                  /* NaN if unknown */
  const uint8_t* plane_data[3];
  uint32_t plane_row_stride[3];
  uint32_t plane_pixel_stride[3];
  uint32_t plane_data_length[3]; /* readable byte length of each plane buffer */
  uint32_t width;
  uint32_t height;
  uint32_t pixel_format;        /* ml2rec_pixel_format */
  uint32_t time_source;         /* ml2rec_time_source */
  uint32_t intrinsics_valid;
  float intrinsics[12];         /* width, height, fx, fy, cx, cy, fov_deg, k1, k2, p1, p2, k3 */
} ml2rec_image_frame;

/* Video input, for host tests and custom sources; the Unity package does not use it.
 *
 * For a video stream with "source": "buffer" (ml2rec_session_configure); `stream` is its index,
 * as in ml2rec_session_get_stats. Called on the camera's thread. Copies the frame into an encoder
 * input buffer and returns; if none is free the frame is dropped and counted. ERR_STATE for a video
 * stream with another source and when not recording, ERR_INVALID_ARG for a stream that is not a
 * video or for a malformed frame (null/wrong dimensions/invalid plane layout or lengths, which is
 * not counted in frames_in or frames_dropped). */
ML2REC_API int32_t ml2rec_video_submit_frame(ml2rec_session* s, int32_t stream,
                                             const ml2rec_image_frame* frame);

typedef struct ml2rec_encoded_frame {
  int64_t capture_t_ns;
  int64_t raw_capture_time_ns;
  uint64_t frame_number;
  const uint8_t* data;          /* Annex-B NAL units; keyframes start with the parameter sets */
  uint32_t size;
  uint32_t is_keyframe;
} ml2rec_encoded_frame;

/* Writes a frame the caller encoded, for a video stream with "source": "encoded". The frame's
 * presentation time is capture_t_ns / 1000. ERR_INVALID_ARG for any other stream, ERR_STATE when
 * not recording. */
ML2REC_API int32_t ml2rec_video_write_encoded(ml2rec_session* s, int32_t stream,
                                              const ml2rec_encoded_frame* frame);

/* ---- App streams --------------------------------------------------------------------------- */

/* Writes one record of an app stream, a stream the configuration declares under "app_streams"
 * (docs/format.md): `size` bytes, its fields one after the other as declared. `stream` is its index,
 * as for video. t_ns is the record's time on CLOCK_MONOTONIC, within 1 s of now and not before the
 * start; 0 means now. Any thread; the call copies the bytes and returns: it never waits, allocates or
 * takes a lock, and ml2rec-maint writes the record later. Not while _configure runs on another thread.
 * Checked in this order, and only ERR_FULL and OK are counted in the stream's stats:
 *   ERR_INVALID_ARG  not an app stream, a size other than declared, a time out of bounds;
 *   ERR_NO_SPACE     storage ended capture;  ERR_IO  a write failed: from then until the session is
 *                    destroyed, after the stop too;
 *   ERR_STATE        not admitted now: not started, paused, after a sleep, stopping or stopped;
 *   ERR_FULL         no free slot: the record is dropped, counted in and dropped;
 *   OK               admitted to this file, counted in; the caller may reuse its bytes. A later loss
 *                    is counted as dropped, so at the end frames_in = frames_written + frames_dropped. */
ML2REC_API int32_t ml2rec_app_stream_write(ml2rec_session* s, int32_t stream, int64_t t_ns,
                                           const void* data, uint32_t size);

/* ---- Health ------------------------------------------------------------------------------ */

typedef enum ml2rec_stream_state {
  ML2REC_STREAM_IDLE = 0,     /* not started, or stopped without a problem */
  ML2REC_STREAM_RUNNING = 1,
  ML2REC_STREAM_FAILED = 2,   /* its source failed, as `reason` says; stays so, but for a lost
                                 camera, which the next resume reopens, and an OpenXR source in a
                                 new OpenXR session. Also, with reason NONE, when the file failed
                                 or a stop could not write all it held (video_not_drained) */
  ML2REC_STREAM_LOST = 3,     /* gave samples, but none for the larger of 2 s and 3 periods; may come
                                 back. Never for event streams or device_status */
  ML2REC_STREAM_WAITING = 4,  /* its source is opening, or ready with no sample yet */
  ML2REC_STREAM_LATE = 5,     /* no sample yet, 10 s after its source began to open for a camera,
                                 5 s for a caller's video, the larger of 2 s and 3 periods for the
                                 rest: the events stream says first_sample_late; may still come.
                                 Never for event streams, app streams, device_status or those the
                                 recorder writes */
  ML2REC_STREAM_UNAVAILABLE = 6, /* skipped at the start, because a permission it needs is missing
                                    (`reason`); stays so. The recording goes on without it */
} ml2rec_stream_state;

/* Why a stream is UNAVAILABLE or FAILED. */
typedef enum ml2rec_source_reason {
  ML2REC_SOURCE_REASON_NONE = 0,
  ML2REC_SOURCE_REASON_PERMISSION_MISSING = 1, /* skipped: a permission it needs is missing */
  ML2REC_SOURCE_REASON_ERROR = 2,              /* the runtime or the device reported an error */
} ml2rec_source_reason;

typedef struct ml2rec_stream_stats {
  uint64_t frames_in;         /* samples offered by the source */
  uint64_t frames_written;    /* samples handed to the file's writer, which writes about 2 s later */
  uint64_t frames_dropped;    /* dropped anywhere (no input buffer, unmatched output, backlog) */
  uint64_t bytes_written;     /* the records' contents, before compression */
  int64_t last_t_ns;
  uint64_t gaps;              /* times that a sample came much later than the stream's rate says */
  float rate_hz;              /* samples written per second, over the last second */
  uint32_t state;             /* ml2rec_stream_state */
  uint64_t frames_without_poses; /* video frames written before their poses were looked up; 0 for
                                  * other streams */
  uint64_t frames_input_busy;    /* video frames dropped before encoding because no encoder input
                                  * buffer was free (included in frames_dropped); 0 for other streams */
  uint32_t reason;    /* ml2rec_source_reason: why the stream is UNAVAILABLE or FAILED; NONE when
                         the file failed, not the source */
  uint32_t reserved0;
} ml2rec_stream_stats;

typedef struct ml2rec_health {
  uint64_t writer_backlog_bytes; /* due to be written and not written yet, about once a second */
  uint64_t writer_limit_bytes; /* video is dropped from here on */
  uint32_t file_failed;        /* 1 once a write has failed */
  uint32_t sync_failed;        /* 1 once a sync to the disk has failed: a power cut may lose data */
  uint32_t storage_low;        /* 1 once free storage fell under 128 MiB and ended capture */
  uint32_t reserved;
} ml2rec_health;

/* Every stream of the session, indexed 0 to count - 1, once it is configured. 0 before. */
ML2REC_API int32_t ml2rec_session_stream_count(ml2rec_session* s);
/* Writes the stream's label and a terminating zero. ERR_INVALID_ARG if it does not fit, or for a
 * stream out of range. */
ML2REC_API int32_t ml2rec_session_stream_label(ml2rec_session* s, int32_t stream, char* out,
                                               uint32_t capacity);
/* Any thread, also after the stop, until destroy. ERR_INVALID_ARG for a stream out of range. */
ML2REC_API int32_t ml2rec_session_get_stats(ml2rec_session* s, int32_t stream,
                                            ml2rec_stream_stats* out_stats);

/* Any thread, also after the stop, until destroy. ERR_STATE before the start. */
ML2REC_API int32_t ml2rec_session_get_health(ml2rec_session* s, ml2rec_health* out_health);

/* What the device_status stream read last; it reads every 5 s. NaN or -1 where the device did not
 * say. */
typedef struct ml2rec_device_status {
  int64_t t_ns;               /* when it was read */
  int64_t free_storage_bytes; /* where the file is */
  float battery_percent;
  float battery_temperature_deg_c;
  int32_t plugged;        /* Android's: 0 no, 1 charger, 2 USB */
  int32_t thermal_status; /* Android's PowerManager: 0 none to 6 shutdown */
} ml2rec_device_status;

/* Any thread; copies and calls no other process. ERR_STATE when not recording and before the first
 * read, ERR_UNSUPPORTED if the device status is not recorded. */
ML2REC_API int32_t ml2rec_session_get_device_status(ml2rec_session* s,
                                                    ml2rec_device_status* out_status);

/* ---- Live samples --------------------------------------------------------------------------
 * Any thread; copies and never waits for a sensor. Positions and directions have OpenXR's axes and
 * are in `world`, as the recording has them; ml2rec_xr_world_from_app gives the app's space in it. */

enum ml2rec_gaze_flags {
  ML2REC_GAZE_VALID = 1u << 0,
  ML2REC_GAZE_IN_WORLD_VALID = 1u << 1,
};

typedef struct ml2rec_gaze_sample {
  int64_t t_ns;                  /* the tracker's sample time */
  float origin_in_head_m[3];
  float direction_in_head[3];
  float origin_in_world_m[3];    /* in `world`, as the recording has it */
  float direction_in_world[3];
  /* Left, right; NaN if not valid. From the tracker's eye data, which is about 80 ms older than the
   * gaze on ML2; the recording has its own time. */
  float openness[2];
  float pupil_diameter[2];
  uint32_t flags;                /* ml2rec_gaze_flags */
  uint32_t confidence;           /* 0 low, 1 medium, 2 high */
} ml2rec_gaze_sample;

/* The newest sample. ERR_STATE if there is none yet or when not recording, ERR_UNSUPPORTED if the
 * gaze is not recorded. */
ML2REC_API int32_t ml2rec_session_latest_gaze(ml2rec_session* s, ml2rec_gaze_sample* out);
/* The gaze at a time in the last two seconds, between the samples around it. ERR_STATE if one of
 * them is missing or not valid, and when not recording: nothing is guessed. An openness or pupil
 * diameter that is NaN in either sample is NaN. ERR_UNSUPPORTED if the gaze is not recorded. */
ML2REC_API int32_t ml2rec_session_gaze_at(ml2rec_session* s, int64_t t_ns, ml2rec_gaze_sample* out);

/* ---- Live camera frames ----------------------------------------------------------------------
 * A positive rgb_cv.live_frame_interval_frames enables a four-frame ring for the app.
 * With main_camera_owner = app or Camera2 MR capture, camera2_fanout feeds the encoder and
 * live ring from CV alone, leaving Main (id 0) untouched. Otherwise a Main reader supplies
 * live pixels while CV stays on a zero-copy encoder surface. Only the library can record rgb_mr.
 * A busy ring skips and counts live frames without blocking recording. Zero disables the ring
 * and keeps CV on its encoder surface.
 * width and height describe the live NV12 image. They default to the recording size.
 * With live_width or live_height set for downscaling, valid intrinsics use live pixels.
 * Focal lengths scale by s = live width / recording width. Each principal coordinate
 * becomes (c + 0.5) * s - 0.5 at pixel centers. FOV and distortion stay unchanged. */

typedef struct ml2rec_live_frame {
  int64_t t_ns;                  /* capture time, as the recording's capture_timestamp_ns */
  int64_t raw_capture_time_ns;   /* Camera2's sensor timestamp, as raw_capture_timestamp_ns */
  int64_t capture_ml_time_ns;    /* the MLTime t_ns was converted from; 0 if it was not */
  int64_t arrival_t_ns;          /* when the pixels arrived */
  uint64_t frame_number;
  uint64_t lease;                /* for ml2rec_session_release_live_frame */
  const uint8_t* data;           /* NV12: height rows of width Y bytes, then height / 2 rows of U,V pairs */
  uint32_t width;
  uint32_t height;
  uint32_t capture_time_source;  /* as capture_time_source: 1 centre of exposure, 2 sensor timestamp */
  uint32_t intrinsics_valid;
  float intrinsics[12];          /* width, height, fx, fy, cx, cy, fov_deg, k1, k2, p1, p2, k3 */
  double exposure_s;             /* NaN if unknown */
  double gain;                   /* NaN if unknown */
  uint32_t pose_valid;           /* T_mlworld_camera */
  uint32_t reserved0;
  /* As the recorded frame's poses, NaN where unknown. T_world_camera is derived from them: the
   * camera in `world`, the recording's own OpenXR space, like the live gaze. */
  float t_mlworld_camera_txyz_m[3];
  float t_mlworld_camera_qxyzw[4];
  float t_world_head_txyz_m[3];
  float t_world_head_qxyzw[4];
  float t_mlworld_head_txyz_m[3];
  float t_mlworld_head_qxyzw[4];
  float t_world_camera_txyz_m[3];
  float t_world_camera_qxyzw[4];
} ml2rec_live_frame;

typedef struct ml2rec_live_frame_stats {
  uint64_t frames_in;         /* frames the reader gave */
  uint64_t frames_published;  /* copied, with their capture time, for the app */
  uint64_t frames_skipped;    /* skipped because slots were held or the ring was busy */
  uint64_t frames_unmatched;  /* copied, but no capture result came for them */
  uint64_t frames_invalid;    /* rejected: bad dimensions, strides or plane lengths */
  uint32_t reader_failed;     /* 1 while the reader is broken or did not open: no new frame comes */
  uint32_t reserved;
} ml2rec_live_frame_stats;

/* Any thread. Leases the newest frame: its pixels stay put until it is released, which any thread may
 * do, also after the stop, until ml2rec_session_destroy, which must come after every release. Each lease
 * keeps its frame's slot: with three older frames held, or all four, newer frames are skipped and
 * counted. Each call gives a lease of its own. ERR_UNSUPPORTED without live frames, ERR_STATE when not
 * recording, before the first frame, while the reader is broken (reader_failed) and while the newest
 * frame is held 16 times. */
ML2REC_API int32_t ml2rec_session_acquire_live_frame(ml2rec_session* s, ml2rec_live_frame* out);
/* ERR_INVALID_ARG for a lease that is not held, ERR_UNSUPPORTED without live frames. */
ML2REC_API int32_t ml2rec_session_release_live_frame(ml2rec_session* s, uint64_t lease);
/* Since the start. ERR_UNSUPPORTED without live frames. */
ML2REC_API int32_t ml2rec_session_live_frame_stats(ml2rec_session* s, ml2rec_live_frame_stats* out);

#ifdef __cplusplus
}
#endif

#endif /* ML2REC_ML2REC_H_ */
