#include "recorder_config.h"

#include <stdlib.h>
#include <string.h>

static char *trim(char *s) {
    s += strspn(s, " \t\r");
    size_t n = strlen(s);
    while (n && strchr(" \t\r", s[n - 1])) s[--n] = 0;
    return s;
}

static int number(const char *s) {
    if (!*s || strlen(s) > 9 || strspn(s, "0123456789") != strlen(s)) return -1;
    return atoi(s);
}

const char *recorder_config_parse(RecorderConfig *cfg, char *text) {
    *cfg = (RecorderConfig){ MKV_AUDIO_LPCM, VIDEO_SOFTWARE, 256000, -1 };
    enum { NONE, AUDIO, VIDEO } section = NONE;
    enum { CODEC, RATE, CHANNELS, AAC_RATE, DELAY, BACKEND, KEY_COUNT };
    static const char *keys[KEY_COUNT] = {
        "codec", "sample_rate", "channels", "aac_bitrate", "aac_delay_samples", "encoder"
    };
    bool seen[KEY_COUNT] = {0};
    if (strncmp(text, "\xef\xbb\xbf", 3) == 0) text += 3;
    while (text && *text) {
        char *line = text;
        text = strchr(line, '\n');
        if (text) *text++ = 0;
        line[strcspn(line, "#;")] = 0;
        line = trim(line);
        if (!*line) continue;
        if (!strcmp(line, "[audio]")) { section = AUDIO; continue; }
        if (!strcmp(line, "[video]")) { section = VIDEO; continue; }
        char *value = strchr(line, '=');
        if (!value || section == NONE) return "Expected [audio] or [video] and key=value";
        *value++ = 0;
        value = trim(value);
        char *key = trim(line);
        int k = 0;
        while (k < KEY_COUNT && strcmp(keys[k], key)) ++k;
        if (k == KEY_COUNT || (section == VIDEO) != (k == BACKEND)) return "Unknown configuration key";
        if (seen[k]) return "Duplicate configuration key";
        seen[k] = true;

        switch (k) {
        case CODEC:
            if (!strcmp(value, "LPCM")) cfg->audio = MKV_AUDIO_LPCM;
            else if (!strcmp(value, "AAC")) cfg->audio = MKV_AUDIO_AAC;
            else return "codec must be LPCM or AAC";
            break;
        case RATE:
            if (number(value) != 48000) return "Only 48000 Hz is supported";
            break;
        case CHANNELS:
            if (number(value) != 2) return "Only stereo is supported";
            break;
        case AAC_RATE:
            cfg->aac_bitrate = number(value);
            if (cfg->aac_bitrate < 28000 || cfg->aac_bitrate > 320000)
                return "AAC bitrate outside the stereo wrapper range 28000..320000";
            break;
        case DELAY:
            cfg->aac_delay_samples = number(value);
            if (cfg->aac_delay_samples < 0 || cfg->aac_delay_samples > 8192)
                return "AAC delay outside the recorder buffer limit of 0..8192 samples";
            break;
        case BACKEND:
            if (!strcmp(value, "SOFTWARE")) cfg->video = VIDEO_SOFTWARE;
            else if (!strcmp(value, "VCE")) cfg->video = VIDEO_VCE;
            else return "encoder must be SOFTWARE or VCE";
            break;
        }
    }
    return NULL;
}

const char *recorder_config_check(const RecorderConfig *cfg) {
    if (cfg->video != VIDEO_SOFTWARE)
        return "VCE unavailable: no verified native AVC submission and output ABI";
    if (cfg->audio == MKV_AUDIO_AAC && cfg->aac_delay_samples < 0)
        return "AAC requires measured aac_delay_samples for this firmware";
    return NULL;
}
