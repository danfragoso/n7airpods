/* aap_auto.h: the decisions behind "Automatic Ear Detection" and "Connect to This iPod".
 *
 * Pure C, no firmware access, so tools/test_aap_auto.c can run it on a desktop. aap_transport.c supplies the
 * inputs about ten times a second and carries out the actions. */
#ifndef NANO_AAP_AUTO_H
#define NANO_AAP_AUTO_H

#include <stdint.h>
#include <string.h>

/* ---- automatic ear detection ----
 * Taking an AirPod out pauses. Putting it back resumes, but only what this paused: not after the user
 * pressed play or another device took the AirPods, and not after five minutes, when music starting by
 * itself would be a surprise. */
#define EAR_RESUME_MS   300000u
#define EAR_SETTLE_MS   2000u      /* a pause may take a moment to show in the player's state */

typedef enum { EAR_NONE, EAR_PAUSE, EAR_RESUME } ear_action_t;
typedef struct {
    uint8_t known, in_ear;
    uint8_t paused;                /* 1 asked to pause, 2 the player did pause */
    uint8_t want;                  /* AirPods worn when it paused: as many must be back */
    uint32_t paused_ms;
} ear_state_t;

/* left, right: 0 in ear, 1 out, 2 in the case, negative = not known. `here`: this iPod's audio goes to the
 * AirPods and no other device has them. */
static inline ear_action_t ear_step(ear_state_t *s, int left, int right, int playing, int here, uint32_t now)
{
    if (left < 0 || right < 0) {
        memset(s, 0, sizeof *s);
        return EAR_NONE;
    }
    uint8_t before = s->in_ear, in = (uint8_t)((left == 0) + (right == 0));
    int first = !s->known;
    s->known = 1;
    s->in_ear = in;
    if (first) return EAR_NONE;
    if (s->paused) {
        uint32_t age = now - s->paused_ms;
        if (!playing) s->paused = 2;
        if (!here || age > EAR_RESUME_MS ||
            (playing && (s->paused == 2 || age > EAR_SETTLE_MS))) s->paused = 0;
    }
    if (in < before && playing && here && !s->paused) {
        s->paused = 1;
        s->want = before;
        s->paused_ms = now;
        return EAR_PAUSE;
    }
    if (in > before && s->paused == 2 && in >= s->want) {
        s->paused = 0;
        return EAR_RESUME;
    }
    return EAR_NONE;
}

/* ---- connect to this iPod ----
 * The AirPods keep two devices. A third, such as a Mac, pushes one out, and nothing brings the iPod back.
 * Pressing play does. It must be a press: reconnecting at any other time would push out a device in use. */
#define REJOIN_GAP_MS     1500u    /* a shorter stop is a track change */
#define REJOIN_WAIT_MS    300u
#define REJOIN_RETRY_MS   12000u
#define REJOIN_TRIES      2u

typedef struct {
    uint8_t started, playing, tries;   /* tries left for the current press */
    uint32_t next_ms, stop_ms;
} rejoin_state_t;

/* `linked`: some Bluetooth audio device is connected. `allowed`: the setting, and nothing is plugged in.
 * Returns 1 when a connection should be attempted. */
static inline int rejoin_step(rejoin_state_t *s, int playing, int linked, int allowed, uint32_t now)
{
    int first = !s->started;
    s->started = 1;
    if (!playing) {
        if (s->playing) { s->playing = 0; s->stop_ms = now; }
        if (now - s->stop_ms >= REJOIN_GAP_MS) s->tries = 0;
        return 0;
    }
    if (!s->playing) {
        s->playing = 1;
        if (first || now - s->stop_ms >= REJOIN_GAP_MS) {
            s->tries = REJOIN_TRIES;
            s->next_ms = now + REJOIN_WAIT_MS;
        }
    }
    if (linked || !allowed) s->tries = 0;
    if (!s->tries || (int32_t)(now - s->next_ms) < 0) return 0;
    s->tries--;
    s->next_ms = now + REJOIN_RETRY_MS;
    return 1;
}

/* When the link ends: was this iPod the last device to use the AirPods? `other`: they were playing
 * something else. `joining`: another device was connecting, which is what pushed the iPod out. */
static inline int rejoin_was_last(int other, int joining) { return !other && !joining; }

/* ---- the settings file ---- */
#define AUTO_MAGIC 0x31415041u     /* 'APA1' */
typedef struct {
    uint32_t magic;
    uint8_t prefs;                 /* PREF_* in hb_aap_shared.h */
    uint8_t last_here;
    uint8_t known;                 /* addr is valid */
    uint8_t addr[6];
    uint8_t zero[3];
} auto_file_t;

static inline int auto_file_ok(const auto_file_t *f, unsigned size)
{
    return size == sizeof *f && f->magic == AUTO_MAGIC && f->prefs < 4u && f->known < 2u && f->last_here < 2u;
}

#endif
