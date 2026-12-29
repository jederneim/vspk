// SPDX-License-Identifier: BSL-1.0
//
// C API of the client of the daemon (docs/SPEC.md 12): shows and changes what the daemon holds. Usable from
// C, C++ and, through the module VspkControl, Swift. Does not need the router library.
//
// - Any thread may call any function except vspk_control_close, which must be the last one.
// - Calls wait for the daemon's answer: usually some milliseconds, but up to VSPK_CONTROL_TIMEOUT
//   seconds if the audio system does not answer it. So do not call them on the main thread of an app.
// - Callbacks come on a queue of the library's own, one after the other. They may call every function but
//   vspk_control_close. What they are given is only valid during the call.
// - Structs that may grow begin with their size.

#ifndef VSPK_CONTROL_H
#define VSPK_CONTROL_H

#include "vspk/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VSPK_CONTROL_TIMEOUT 30

typedef enum {
    VSPK_RENDERING_BINAURAL = 0,
    VSPK_RENDERING_DOWNMIX = 1
} vspk_rendering;

// The angles of the speakers, in degrees from the front, left and right alike (SPEC 5.9): limits and defaults.
#define VSPK_FRONT_ANGLE_MIN 5.0
#define VSPK_FRONT_ANGLE_MAX 60.0
#define VSPK_FRONT_ANGLE_DEFAULT 30.0
#define VSPK_SIDE_ANGLE_MIN 60.0
#define VSPK_SIDE_ANGLE_MAX 120.0
#define VSPK_SIDE_ANGLE_DEFAULT 100.0
#define VSPK_REAR_ANGLE_MIN 120.0
#define VSPK_REAR_ANGLE_MAX 175.0
#define VSPK_REAR_ANGLE_DEFAULT 145.0

// SPEC 11
typedef struct {
    size_t size;
    const char *output;            // UID; null = none chosen: nothing is played, and Virtual Speakers
                                   // is hidden
    const char *output_name;       // when it was chosen; for a device that is not there now. Not for
                                   // vspk_control_set
    vspk_mode mode;
    const char *const *apps;       // bundle identifiers for VSPK_MODE_APPS; kept in the other modes
    size_t app_count;
    double hold_seconds;           // 0 to 86400
    uint32_t buffer_frames;        // 14 to 16384, the same at every rate, if `buffer` is VSPK_BUFFER_FRAMES;
                                   // 0 = the default step
    uint32_t margin_frames;        // 0 to 16384
    vspk_rendering rendering;
    const char *hrtf;              // a name from vspk_control_state; "" = the one that is shipped, also if it
                                   // was set by its name
                                   // What follows belongs to the HRTF and changes with it (SPEC 5.9).
    double room;                   // amount, 0 to 1
    double front_angle;            // of L and R, VSPK_FRONT_ANGLE_MIN to _MAX, and so on
    double side_angle;             // of Ls and Rs
    double rear_angle;             // of Rls and Rrs

    // Not one of the HRTF's any more. Together with buffer_frames it is one setting, VSPK_SETTING_BUFFER. What
    // latency each step gives is in vspk_status.
    vspk_buffer buffer;
} vspk_settings;

typedef struct {
    const char *name;
    bool shipped;                  // cannot be deleted
    // What vspk_settings has when this one is chosen.
    double room;
    double front_angle;
    double side_angle;
    double rear_angle;
} vspk_hrtf;

// The speaker setup that macOS keeps for Virtual Speakers, as Audio MIDI Setup names it (SPEC 11). It decides which of the
// 8 channels apps use. The first is the driver's own, and only the first two leave all of the sound as it is meant.
typedef enum {
    VSPK_SPEAKERS_UNKNOWN = 0,     // Virtual Speakers is hidden, or the audio system does not say
    VSPK_SPEAKERS_7_1_REAR = 1,    // "7.1 Rear Surround"
    VSPK_SPEAKERS_5_1 = 2,
    VSPK_SPEAKERS_STEREO = 3,
    VSPK_SPEAKERS_QUADRAPHONIC = 4,
    VSPK_SPEAKERS_6_1 = 5,
    VSPK_SPEAKERS_7_1 = 6,         // "7.1 Surround", with five speakers in front
    VSPK_SPEAKERS_HEXAGONAL = 7,
    VSPK_SPEAKERS_OCTAGONAL = 8,
    VSPK_SPEAKERS_OTHER = 9        // assigned by hand, for instance
} vspk_speaker_setup;

// As in Audio MIDI Setup; "other" for VSPK_SPEAKERS_OTHER, null for VSPK_SPEAKERS_UNKNOWN.
const char *vspk_speaker_setup_name(vspk_speaker_setup setup);

typedef struct {
    size_t size;
    const char *version;           // of the daemon
    const vspk_settings *settings;
    const vspk_status *status;     // of the router, at most about a second old; null while there is none,
                                   // because no output is chosen or it could not be started
    vspk_rendering rendering_used; // now; may differ from the setting
    const char *error;             // the last one, in English; null if there is none. It goes some time
                                   // after the router plays or is idle again, or with the next change of
                                   // a setting
    double error_time;             // seconds since 1970
    const vspk_hrtf *hrtfs;
    size_t hrtf_count;
    vspk_speaker_setup speaker_setup;
} vspk_control_state;

typedef struct {
    size_t size;
    void *context;  // for all of them
    // Each may be null. The connection comes first, then the state and the outputs as they are, and from
    // then on every change; while a router runs, the state comes at least once a second.
    // VSPK_OK: connected. Else why not; the library goes on trying by itself.
    void (*on_connection)(void *context, vspk_result result);
    void (*on_state)(void *context, const vspk_control_state *state);
    void (*on_outputs)(void *context, const vspk_output *outputs, size_t count);
    // About 25 times a second while asked for with vspk_control_want_levels, but not again and again
    // when nothing sounds.
    void (*on_levels)(void *context, const vspk_levels *levels);
} vspk_control_callbacks;

typedef struct vspk_control vspk_control;

// Without callbacks (null) it only answers calls. With callbacks it connects, and again whenever the
// daemon comes back. Succeeds whether or not the daemon is there.
vspk_result vspk_control_open(const vspk_control_callbacks *callbacks, vspk_control **out);

// When this returns there will be no more callbacks. Null is allowed.
void vspk_control_close(vspk_control *control);

// Off at first. Turn it off while nobody looks: it costs the daemon and this program some work.
void vspk_control_want_levels(vspk_control *control, bool wanted);

// The callback comes on the caller's thread, before the call returns, if that succeeds.
vspk_result vspk_control_get_state(vspk_control *control,
                                   void (*callback)(void *context, const vspk_control_state *state),
                                   void *context);
vspk_result vspk_control_get_outputs(vspk_control *control,
                                     void (*callback)(void *context, const vspk_output *outputs,
                                                      size_t count),
                                     void *context);

typedef enum {
    VSPK_SETTING_OUTPUT = 1 << 0,
    VSPK_SETTING_MODE = 1 << 1,
    VSPK_SETTING_APPS = 1 << 2,
    VSPK_SETTING_HOLD = 1 << 3,
    VSPK_SETTING_BUFFER = 1 << 4,
    VSPK_SETTING_MARGIN = 1 << 5,
    VSPK_SETTING_RENDERING = 1 << 6,
    VSPK_SETTING_HRTF = 1 << 7,
    VSPK_SETTING_ROOM = 1 << 8,
    VSPK_SETTING_FRONT_ANGLE = 1 << 9,
    VSPK_SETTING_SIDE_ANGLE = 1 << 10,
    VSPK_SETTING_REAR_ANGLE = 1 << 11,
    // No setting: `hrtf` says which HRTF the room and the angles are meant for, and is not chosen. For a client
    // that cannot know whether another one has been chosen meanwhile. Not together with VSPK_SETTING_HRTF.
    VSPK_SETTING_OF_HRTF = 1 << 12
} vspk_setting;

// The functions below write why they fail to `why`, as text for people. It may be null.

// Changes the settings that `which` names, all or none of them, and leaves the others alone. The room and the
// angles are for the HRTF that is chosen then; another HRTF alone brings its own. They take
// effect at once and are saved. Another buffer or margin interrupts the sound, and so does another
// output.
vspk_result vspk_control_set(vspk_control *control, const vspk_settings *settings, uint32_t which,
                             char *why, size_t why_size);

// Imports a SOFA file under a name, for vspk_settings.hrtf, and replaces an HRTF that has it already.
// Does not choose it. The room and the angles of the replaced one stay. The caller opens the file, for
// reading, and closes it. Takes about a second, at most 10.
vspk_result vspk_control_import_hrtf(vspk_control *control, const char *name, int file, char *why,
                                     size_t why_size);
// Its room and angles go with it. If it is the chosen one, the shipped one is used from now on.
vspk_result vspk_control_delete_hrtf(vspk_control *control, const char *name, char *why,
                                     size_t why_size);

// Sets the speaker setup of Virtual Speakers to VSPK_SPEAKERS_7_1_REAR, as Audio MIDI Setup would. The daemon never does
// it by itself. VSPK_ERROR_DEVICE_NOT_FOUND while Virtual Speakers is hidden.
vspk_result vspk_control_reset_speaker_setup(vspk_control *control, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif

#endif  // VSPK_CONTROL_H
