/*
 * Fade Out and Delay Plugin for Audacious
 * Copyright 2026 audacious-fadeout-delay contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * When the user forces a track change (Next button, playlist click, etc.),
 * the last part of the current track is faded out, followed by a configurable
 * silent delay, before the next track starts.  Optionally, stopping playback
 * fades the current track out as well.
 *
 * The plugin is an Effect plugin.  It keeps a small read-ahead buffer so that
 * enough audio of the current track is available at the moment of the switch;
 * on a forced track change the fade is generated after the core has started
 * the next track.  On an explicit Stop, the buffered tail is faded during the
 * final drain instead, without adding the next-track delay.
 */

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include <libaudcore/index.h>
#include <libaudcore/i18n.h>
#include <libaudcore/plugin.h>
#include <libaudcore/preferences.h>
#include <libaudcore/runtime.h>

#ifndef EXPORT
#define EXPORT __attribute__ ((visibility ("default")))
#endif

namespace {

constexpr const char * kConfig = "fadeout_delay";
constexpr const char * kFadeKey = "fadeout_length";
constexpr const char * kDelayKey = "next_delay";
constexpr const char * kStopKey = "fade_on_stop";

constexpr double kMaxSeconds = 30.0;
constexpr int kChunkFrames = 2048;

const char * const defaults[] = {
    kFadeKey, "3.0",
    kDelayKey, "2.0",
    kStopKey, "TRUE",
    nullptr
};

const char about[] =
    N_("Fade Out and Delay Plugin for Audacious\n\n"
       "Fades out the current track and inserts a silent pause before the next\n"
       "track when you press Next or click another playlist entry.\n\n"
       "Optionally, the current track is also faded out on Stop.\n\n"
       "Automatic transitions at the end of a track are not affected.");

const PreferencesWidget fadeout_widgets[] = {
    WidgetLabel (N_("<b>Fade-out</b>")),
    WidgetSpin (N_("Fade-out duration:"),
        WidgetFloat (kConfig, kFadeKey),
        {0.0, kMaxSeconds, 0.1, N_("seconds")}),
    WidgetSpin (N_("Delay before next track:"),
        WidgetFloat (kConfig, kDelayKey),
        {0.0, kMaxSeconds, 0.1, N_("seconds")}),
    WidgetCheck (N_("Fade out when playback is stopped"),
        WidgetBool (kConfig, kStopKey)),
    WidgetLabel (N_("The effect is applied when you press Next or click another\n"
                    "playlist entry while a track is playing.  On Stop, only the\n"
                    "fade-out is performed and the delay is not added.  A value\n"
                    "of 0 disables the corresponding part of the effect."))
};

const PluginPreferences fadeout_prefs = {{fadeout_widgets}};

enum class Phase
{
    Normal,
    Fade,
    Gap
};

/* Audio format of the buffers below. */
int current_channels = 0;
int current_rate = 0;

/* Number of frames kept back during normal playback. */
int hold_frames = 0;

/* Fade-out state. */
int fade_total = 0;
int fade_done = 0;

/* Remaining silence before new audio is released. */
int gap_remaining = 0;

/*
 * After a manual switch, finish() stores the old track's tail in "queue" and
 * sets transition_pending.  The following start() consumes it and switches to
 * Phase::Fade (or Phase::Gap).  While fading, newly decoded audio of the next
 * track is collected in "next_queue".
 */
bool transition_pending = false;
bool flush_seen = false;
Phase phase = Phase::Normal;

Index<float> queue;
Index<float> next_queue;
Index<float> output;

int seconds_to_frames (const char * key, int rate)
{
    double seconds = aud_get_double (kConfig, key);

    if (! std::isfinite (seconds) || seconds < 0.0)
        seconds = 0.0;
    if (seconds > kMaxSeconds)
        seconds = kMaxSeconds;
    if (rate <= 0)
        return 0;

    double frames = seconds * rate;
    if (frames >= (double) INT_MAX)
        return INT_MAX;

    return (int) (frames + 0.5);
}

void append_audio (Index<float> & dest, const Index<float> & src)
{
    if (src.len ())
        dest.insert (src.begin (), -1, src.len ());
}

void append_silence (Index<float> & dest, int samples)
{
    if (samples <= 0)
        return;

    int old_len = dest.len ();
    dest.resize (old_len + samples);
    std::memset (dest.begin () + old_len, 0, sizeof (float) * samples);
}

void reset_audio ()
{
    queue.clear ();
    next_queue.clear ();
    fade_total = fade_done = gap_remaining = 0;
    phase = Phase::Normal;
}

int queue_frames ()
{
    return current_channels > 0 ? queue.len () / current_channels : 0;
}

void finish_transition ()
{
    /* The old tail and the gap are finished; release the new track. */
    queue = std::move (next_queue);
    next_queue.clear ();
    fade_total = fade_done = gap_remaining = 0;
    phase = Phase::Normal;
}

void append_fade (Index<float> & dest, int limit_frames)
{
    if (phase != Phase::Fade || current_channels <= 0 || fade_total <= 0)
        return;

    int available = queue.len () / current_channels;
    int remaining = fade_total - fade_done;
    int frames = std::min (available, std::min (remaining, limit_frames));

    if (frames > 0)
    {
        int base = dest.len ();
        dest.resize (base + frames * current_channels);

        const float * src = queue.begin ();
        float * dst = dest.begin () + base;

        for (int f = 0; f < frames; f ++)
        {
            float gain = (float) (fade_total - (fade_done + f)) /
                         (float) fade_total;

            for (int c = 0; c < current_channels; c ++)
                dst[f * current_channels + c] =
                    src[f * current_channels + c] * gain;
        }

        queue.remove (0, frames * current_channels);
        fade_done += frames;
    }

    if (fade_done >= fade_total)
    {
        fade_total = fade_done = 0;

        if (gap_remaining > 0)
            phase = Phase::Gap;
        else
            finish_transition ();
    }
}

void append_gap (Index<float> & dest, int limit_frames)
{
    if (phase != Phase::Gap || current_channels <= 0)
        return;

    int frames = std::min (gap_remaining, limit_frames);
    append_silence (dest, frames * current_channels);
    gap_remaining -= frames;

    if (gap_remaining <= 0)
        finish_transition ();
}

void append_normal (Index<float> & dest, int keep_frames)
{
    if (current_channels <= 0)
        return;

    int frames = queue.len () / current_channels;
    int emit = frames - keep_frames;
    if (emit <= 0)
        return;

    int samples = emit * current_channels;
    int base = dest.len ();
    dest.resize (base + samples);
    std::memcpy (dest.begin () + base, queue.begin (), sizeof (float) * samples);
    queue.remove (0, samples);
}

void drain_into_output (Index<float> & dest)
{
    while (phase == Phase::Fade)
        append_fade (dest, std::numeric_limits<int>::max ());

    while (phase == Phase::Gap)
        append_gap (dest, std::numeric_limits<int>::max ());

    append_normal (dest, 0);
}

/*
 * Produce the fade for an explicit Stop.  There is no following track, so the
 * configured next-track delay is intentionally not added.
 */
void fade_stop_tail (Index<float> & dest)
{
    if (current_channels <= 0 || current_rate <= 0)
        return;

    int frames = queue.len () / current_channels;
    if (frames <= 0)
        return;

    int fade_frames = seconds_to_frames (kFadeKey, current_rate);
    if (fade_frames <= 0)
    {
        queue.clear ();
        return;
    }

    if (frames > fade_frames)
    {
        queue.remove (0, (frames - fade_frames) * current_channels);
        frames = fade_frames;
    }

    int base = dest.len ();
    dest.resize (base + frames * current_channels);

    const float * src = queue.begin ();
    float * dst = dest.begin () + base;

    for (int f = 0; f < frames; f ++)
    {
        float gain = (float) (frames - f) / (float) frames;

        for (int c = 0; c < current_channels; c ++)
            dst[f * current_channels + c] =
                src[f * current_channels + c] * gain;
    }

    queue.clear ();
}

/*
 * Convert a held tail from the old track's format to the new track's format.
 * This is the same simple linear resampling/rechanneling used by Audacious'
 * Crossfade plugin and is only used for the duration of the switch.
 */
void reformat_queue (int channels, int rate)
{
    if (channels == current_channels && rate == current_rate)
        return;

    if (! queue.len () || current_channels <= 0 || current_rate <= 0 ||
        channels <= 0 || rate <= 0)
    {
        queue.clear ();
        current_channels = channels;
        current_rate = rate;
        return;
    }

    int old_frames = queue.len () / current_channels;
    int new_frames = (int) ((int64_t) old_frames * rate / current_rate);

    int map[AUD_MAX_CHANNELS];
    for (int c = 0; c < channels; c ++)
        map[c] = c * current_channels / channels;

    Index<float> resampled;
    resampled.resize (new_frames * channels);

    for (int f = 0; f < new_frames; f ++)
    {
        int old_frame = (int) ((int64_t) f * current_rate / rate);
        int old_start = old_frame * current_channels;
        int new_start = f * channels;

        for (int c = 0; c < channels; c ++)
            resampled[new_start + c] = queue[old_start + map[c]];
    }

    queue = std::move (resampled);
    current_channels = channels;
    current_rate = rate;
}

} // namespace

class FadeOutDelay : public EffectPlugin
{
public:
    static constexpr PluginInfo info = {
        N_("Fade Out and Delay"),
        PACKAGE,
        about,
        & fadeout_prefs
    };

    /* Run last so that the generated fade/gap is not altered by downstream
     * effects (for example, by a silence-removal filter). */
    constexpr FadeOutDelay () : EffectPlugin (info, 9, true) {}

    bool init ();
    void cleanup ();

    void start (int & channels, int & rate);
    Index<float> & process (Index<float> & data);
    bool flush (bool force);
    Index<float> & finish (Index<float> & data, bool end_of_playlist);
    int adjust_delay (int delay);
};

EXPORT FadeOutDelay aud_plugin_instance;

bool FadeOutDelay::init ()
{
    aud_config_set_defaults (kConfig, defaults);

    reset_audio ();
    current_channels = 0;
    current_rate = 0;
    hold_frames = 0;
    transition_pending = false;
    flush_seen = false;

    return true;
}

void FadeOutDelay::cleanup ()
{
    reset_audio ();
    current_channels = 0;
    current_rate = 0;
    hold_frames = 0;
    transition_pending = false;
    flush_seen = false;
}

void FadeOutDelay::start (int & channels, int & rate)
{
    int fade_frames = seconds_to_frames (kFadeKey, rate);
    int gap_frames = seconds_to_frames (kDelayKey, rate);

    hold_frames = fade_frames;

    if (! transition_pending)
    {
        reset_audio ();
        current_channels = channels;
        current_rate = rate;
        flush_seen = false;
        return;
    }

    transition_pending = false;
    flush_seen = false;
    next_queue.clear ();

    if (channels != current_channels || rate != current_rate)
        reformat_queue (channels, rate);
    else
    {
        current_channels = channels;
        current_rate = rate;
    }

    if (fade_frames <= 0)
    {
        queue.clear ();
        fade_total = fade_done = 0;
        gap_remaining = gap_frames;
        phase = (gap_remaining > 0) ? Phase::Gap : Phase::Normal;
        return;
    }

    int frames = queue.len () / current_channels;
    if (frames > fade_frames)
    {
        queue.remove (0, (frames - fade_frames) * current_channels);
        frames = fade_frames;
    }

    fade_total = frames;
    fade_done = 0;
    gap_remaining = gap_frames;

    if (fade_total > 0)
        phase = Phase::Fade;
    else if (gap_remaining > 0)
        phase = Phase::Gap;
    else
        phase = Phase::Normal;
}

Index<float> & FadeOutDelay::process (Index<float> & data)
{
    output.clear ();

    if (phase == Phase::Fade)
    {
        append_audio (next_queue, data);
        append_fade (output, kChunkFrames);
        return output;
    }

    if (phase == Phase::Gap)
    {
        append_audio (next_queue, data);
        append_gap (output, kChunkFrames);
        return output;
    }

    if (flush_seen)
    {
        /* A flush without a following finish() was a seek, not a track
         * change.  Discard the pre-seek tail and continue normally. */
        flush_seen = false;
        reset_audio ();
    }

    append_audio (queue, data);
    append_normal (output, hold_frames);
    return output;
}

bool FadeOutDelay::flush (bool force)
{
    /*
     * force is set when output is paused or when playback is shutting down.
     * Keep the tail even then: a forced track change while paused will play
     * its fade and delay after playback is resumed.  A stop/shutdown is
     * handled by the final finish(..., true), which optionally fades the tail.
     */
    (void) force;

    AUDDBG ("FadeOutDelay: flush, phase=%d, queue frames=%d, pending=%d\n",
            (int) phase, queue_frames (), transition_pending);

    if (phase == Phase::Fade || phase == Phase::Gap)
    {
        /* Another switch (or a seek) during an unfinished transition.  The
         * old fade/gap is no longer meaningful. */
        reset_audio ();
    }

    flush_seen = true;
    return true;
}

Index<float> & FadeOutDelay::finish (Index<float> & data,
                                     bool end_of_playlist)
{
    output.clear ();

    AUDDBG ("FadeOutDelay: finish(end=%d), phase=%d, queue frames=%d, "
            "flush_seen=%d, pending=%d, data samples=%d\n",
            end_of_playlist, (int) phase, queue_frames (), flush_seen,
            transition_pending, data.len ());

    if (end_of_playlist)
    {
        if (transition_pending || flush_seen)
        {
            /* Playback was stopped before another track consumed the tail.
             * If enabled, fade the tail here; there is no delay because no
             * next track follows. */
            if (aud_get_bool (kConfig, kStopKey))
            {
                append_audio (queue, data);
                fade_stop_tail (output);
            }

            AUDDBG ("FadeOutDelay: stop tail fade output samples=%d\n",
                    output.len ());

            reset_audio ();
            transition_pending = false;
            flush_seen = false;
        }
        else
        {
            if (phase == Phase::Fade || phase == Phase::Gap)
                append_audio (next_queue, data);
            else
                append_audio (queue, data);

            drain_into_output (output);
        }

        return output;
    }

    if (flush_seen)
    {
        /* The core flushed because the user forced a track change.  Keep the
         * tail; the next start() will fade it and add the delay. */
        append_audio (queue, data);
        transition_pending = true;
        flush_seen = false;
        return output;
    }

    /* Natural end of the song: release everything without fading. */
    if (phase == Phase::Fade || phase == Phase::Gap)
        append_audio (next_queue, data);
    else
        append_audio (queue, data);

    drain_into_output (output);
    return output;
}

int FadeOutDelay::adjust_delay (int delay)
{
    if (current_channels <= 0 || current_rate <= 0)
        return delay;

    int64_t frames = (queue.len () + next_queue.len ()) / current_channels;

    if (phase == Phase::Fade || phase == Phase::Gap)
        frames += gap_remaining;

    int ms = (int) aud::rescale<int64_t> (frames, current_rate, 1000);
    return delay + ms;
}
