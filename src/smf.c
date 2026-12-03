#include <string.h>

#include "smf.h"

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t be16(const uint8_t* p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

// Variable-length quantity. Returns false if it runs past the end.
static bool read_vlq(smf_track_t* t, uint32_t* value) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (t->pos >= t->end) return false;
        const uint8_t b = *t->pos++;
        v = (v << 7) | (b & 0x7f);
        if (!(b & 0x80)) {
            *value = v;
            return true;
        }
    }
    return false;
}

static void end_track(smf_t* smf, smf_track_t* t) {
    t->done = true;
    if (t->tick > smf->end_tick) smf->end_tick = t->tick;
}

// Reads the delta time of the next event
static void read_delta(smf_t* smf, smf_track_t* t) {
    uint32_t delta;
    if (read_vlq(t, &delta))
        t->tick += delta;
    else
        end_track(smf, t);
}

bool smf_open(smf_t* smf, const uint8_t* data, size_t size) {
    memset(smf, 0, sizeof(*smf));
    if (size < 14 || memcmp(data, "MThd", 4) != 0) return false;
    const uint32_t header_len = be32(data + 4);
    const uint16_t format = be16(data + 8);
    const uint16_t n_tracks = be16(data + 10);
    smf->division = be16(data + 12);
    if (header_len < 6 || format > 1 || (smf->division & 0x8000) || smf->division == 0) return false;
    if (n_tracks == 0 || n_tracks > SMF_MAX_TRACKS) return false;

    const uint8_t* p = data + 8 + header_len;
    const uint8_t* const end = data + size;
    while (smf->n_tracks < n_tracks && end - p >= 8) {
        const uint32_t len = be32(p + 4);
        const bool is_track = memcmp(p, "MTrk", 4) == 0;
        p += 8;
        const uint8_t* chunk_end = (len > (uint32_t)(end - p)) ? end : p + len;
        if (is_track) { // unknown chunk types are skipped
            smf_track_t* t = &smf->tracks[smf->n_tracks++];
            t->pos = p;
            t->end = chunk_end;
            read_delta(smf, t);
        }
        p = chunk_end;
    }
    return smf->n_tracks > 0;
}

// Parses the event at the track's position. Returns true if it produced an
// event for the caller; meta events other than tempo are consumed silently.
static bool parse_event(smf_t* smf, smf_track_t* t, smf_event_t* ev) {
    if (t->pos >= t->end) {
        end_track(smf, t);
        return false;
    }
    uint8_t status = *t->pos;
    if (status & 0x80) {
        t->pos++;
    } else if (t->running) {
        status = t->running; // running status: the byte is the first data byte
    } else {
        end_track(smf, t);
        return false;
    }

    ev->tick = t->tick;

    if (status == 0xff) { // meta event
        t->running = 0;
        uint32_t len;
        if (t->pos >= t->end) { end_track(smf, t); return false; }
        const uint8_t type = *t->pos++;
        if (!read_vlq(t, &len) || len > (uint32_t)(t->end - t->pos)) { end_track(smf, t); return false; }
        const uint8_t* payload = t->pos;
        t->pos += len;
        if (type == 0x2f) { end_track(smf, t); return false; }
        if (type == 0x51 && len == 3) {
            ev->kind = SMF_EV_TEMPO;
            ev->tempo = ((uint32_t)payload[0] << 16) | ((uint32_t)payload[1] << 8) | payload[2];
            return true;
        }
        return false;
    }

    if (status == 0xf0 || status == 0xf7) { // SysEx, or an escape (sent as is)
        t->running = 0;
        uint32_t len;
        if (!read_vlq(t, &len) || len > (uint32_t)(t->end - t->pos)) { end_track(smf, t); return false; }
        ev->kind = SMF_EV_SYSEX;
        ev->sysex_f0 = (status == 0xf0);
        ev->data = t->pos;
        ev->len = len;
        t->pos += len;
        return true;
    }

    if (status >= 0xf0) { // system common/real-time messages are not valid here
        end_track(smf, t);
        return false;
    }

    t->running = status;
    const uint8_t n_data = ((status & 0xe0) == 0xc0) ? 1 : 2; // Cn, Dn: one data byte
    if ((uint32_t)(t->end - t->pos) < n_data) { end_track(smf, t); return false; }
    ev->kind = SMF_EV_MIDI;
    ev->msg[0] = status;
    ev->msg[1] = t->pos[0] & 0x7f;
    ev->msg[2] = (n_data == 2) ? (t->pos[1] & 0x7f) : 0;
    ev->len = 1 + n_data;
    t->pos += n_data;
    return true;
}

void smf_next(smf_t* smf, smf_event_t* ev) {
    for (;;) {
        smf_track_t* next = NULL;
        for (int i = 0; i < smf->n_tracks; i++) {
            smf_track_t* t = &smf->tracks[i];
            if (!t->done && (!next || t->tick < next->tick)) next = t;
        }
        if (!next) {
            ev->kind = SMF_EV_END;
            ev->tick = smf->end_tick;
            ev->len = 0;
            return;
        }
        const bool got = parse_event(smf, next, ev);
        if (!next->done) read_delta(smf, next);
        if (got) return;
    }
}
