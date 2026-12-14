/*****************************************************************************
 * spatialdesk_vlc.c: SpatialDesk "Play on Apple Vision Pro" for VLC
 *****************************************************************************
 * Two modules in one plugin:
 *
 * 1. "spatialdesk" control interface (Preferences > Interface > Control
 *    interfaces > SpatialDesk). When VLC plays a local VR movie (360/180
 *    degree, mono or stereo), it offers the file to the SpatialDesk host on
 *    this PC, which hands the original file to the Apple Vision Pro's
 *    immersive player. Play, pause, seek and rate stay in sync both ways, and
 *    VLC mutes itself while the headset plays. Flat videos are ignored.
 *    Talks to the host over loopback HTTP (127.0.0.1, port option
 *    spatialdesk-port, default 19842).
 *
 * 2. "spatialdesk" video filter (Phase 0 spike): exports one decoded frame
 *    and the projection metadata, for the later live-frame path.
 *      vlc --video-filter=spatialdesk movie.mp4
 *    Output: %TEMP%\spatialdesk-vlc\metadata.json and frame-plane0.raw
 *
 * Copyright (C) 2026 Max Power IT, LLC
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or
 * (at your option) any later version. (VLC modules link libvlccore, which is
 * LGPL-2.1-or-later; the SpatialDesk host only talks to this module over IPC.)
 *****************************************************************************/

#include "msvc_compat.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_filter.h>
#include <vlc_picture.h>
#include <vlc_interface.h>
#include <vlc_playlist.h>
#include <vlc_input.h>
#include <vlc_input_item.h>
#include <vlc_url.h>

static int Open(vlc_object_t *);
static void Close(vlc_object_t *);
static int OpenIntf(vlc_object_t *);
static void CloseIntf(vlc_object_t *);

vlc_module_begin()
    set_shortname("SpatialDesk")
    set_description("SpatialDesk: play VR movies on Apple Vision Pro")
    set_category(CAT_INTERFACE)
    set_subcategory(SUBCAT_INTERFACE_CONTROL)
    set_capability("interface", 0)
    add_integer("spatialdesk-port", 19842, "SpatialDesk host port",
                "Loopback port of the SpatialDesk host on this PC.", true)
    add_shortcut("spatialdesk")
    set_callbacks(OpenIntf, CloseIntf)

    add_submodule()
    set_shortname("SpatialDesk frame export")
    set_description("SpatialDesk: frame export (development)")
    set_category(CAT_VIDEO)
    set_subcategory(SUBCAT_VIDEO_VFILTER)
    set_capability("video filter", 0)
    add_shortcut("spatialdesk")
    set_callbacks(Open, Close)
vlc_module_end()

/* vlc_common.h already declares "typedef struct filter_sys_t filter_sys_t". */
struct filter_sys_t
{
    unsigned frames;
    int exported;
    char directory[MAX_PATH];
};

static const char *ProjectionName(video_projection_mode_t mode)
{
    switch (mode)
    {
        case PROJECTION_MODE_RECTANGULAR: return "flat";
        case PROJECTION_MODE_EQUIRECTANGULAR: return "equirect-360";
        case PROJECTION_MODE_CUBEMAP_LAYOUT_STANDARD: return "cubemap";
        default: return "unknown";
    }
}

static const char *StereoName(video_multiview_mode_t mode)
{
    switch (mode)
    {
        case MULTIVIEW_2D: return "mono";
        case MULTIVIEW_STEREO_SBS: return "sbs";
        case MULTIVIEW_STEREO_TB: return "tb";
        case MULTIVIEW_STEREO_ROW: return "row";
        case MULTIVIEW_STEREO_COL: return "col";
        case MULTIVIEW_STEREO_FRAME: return "frame";
        case MULTIVIEW_STEREO_CHECKERBOARD: return "checkerboard";
        default: return "unknown";
    }
}

static void ExportFrame(filter_t *filter, filter_sys_t *sys, const picture_t *pic)
{
    const video_format_t *fmt = &filter->fmt_in.video;
    char path[MAX_PATH];

    CreateDirectoryA(sys->directory, NULL);

    /* Plane 0 (luma for YUV formats), tightly packed rows. */
    snprintf(path, sizeof(path), "%s\\frame-plane0.raw", sys->directory);
    FILE *raw = fopen(path, "wb");
    if (raw != NULL)
    {
        const plane_t *plane = &pic->p[0];
        for (int y = 0; y < plane->i_visible_lines; y++)
            fwrite(plane->p_pixels + (size_t)y * plane->i_pitch, 1, (size_t)plane->i_visible_pitch, raw);
        fclose(raw);
    }

    char fourcc[5] = {0};
    vlc_fourcc_to_char(fmt->i_chroma, fourcc);

    snprintf(path, sizeof(path), "%s\\metadata.json", sys->directory);
    FILE *meta = fopen(path, "wb");
    if (meta != NULL)
    {
        fprintf(meta,
                "{\n"
                "  \"frameIndex\": %u,\n"
                "  \"chroma\": \"%s\",\n"
                "  \"width\": %u,\n"
                "  \"height\": %u,\n"
                "  \"visibleWidth\": %u,\n"
                "  \"visibleHeight\": %u,\n"
                "  \"planes\": %d,\n"
                "  \"plane0Pitch\": %d,\n"
                "  \"plane0VisiblePitch\": %d,\n"
                "  \"plane0VisibleLines\": %d,\n"
                "  \"frameRate\": %.3f,\n"
                "  \"projection\": \"%s\",\n"
                "  \"stereo\": \"%s\",\n"
                "  \"pose\": { \"yaw\": %.3f, \"pitch\": %.3f, \"roll\": %.3f, \"fov\": %.3f },\n"
                "  \"timestampUs\": %lld\n"
                "}\n",
                sys->frames, fourcc, fmt->i_width, fmt->i_height, fmt->i_visible_width, fmt->i_visible_height,
                pic->i_planes, pic->p[0].i_pitch, pic->p[0].i_visible_pitch, pic->p[0].i_visible_lines,
                fmt->i_frame_rate_base ? (double)fmt->i_frame_rate / fmt->i_frame_rate_base : 0.0,
                ProjectionName(fmt->projection_mode), StereoName(fmt->multiview_mode),
                fmt->pose.yaw, fmt->pose.pitch, fmt->pose.roll, fmt->pose.fov,
                (long long)pic->date);
        fclose(meta);
    }

    msg_Info(filter, "exported frame %u (%ux%u %s, projection=%s, stereo=%s) to %s",
             sys->frames, fmt->i_visible_width, fmt->i_visible_height, fourcc,
             ProjectionName(fmt->projection_mode), StereoName(fmt->multiview_mode), sys->directory);
}

static picture_t *Filter(filter_t *filter, picture_t *pic)
{
    filter_sys_t *sys = (filter_sys_t *)filter->p_sys;
    if (pic == NULL)
        return NULL;

    sys->frames++;
    /* Skip the first frames so the export is not a black keyframe lead-in. */
    if (!sys->exported && sys->frames == 30)
    {
        ExportFrame(filter, sys, pic);
        sys->exported = 1;
    }
    return pic; /* pass-through: VLC keeps playing normally */
}

static int Open(vlc_object_t *obj)
{
    filter_t *filter = (filter_t *)obj;

    /* Phase 0 reads planes on the CPU; GPU-opaque chromas (D3D11/DXVA) are
     * handled with shared textures in the real plugin. */
    if (!vlc_fourcc_IsYUV(filter->fmt_in.video.i_chroma) && filter->fmt_in.video.i_chroma != VLC_CODEC_RGB32)
    {
        msg_Warn(filter, "unsupported chroma for frame export; use --avcodec-hw=none in Phase 0");
        return VLC_EGENERIC;
    }

    filter_sys_t *sys = calloc(1, sizeof(*sys));
    if (sys == NULL)
        return VLC_ENOMEM;

    char temp[MAX_PATH];
    DWORD length = GetTempPathA(sizeof(temp), temp);
    if (length == 0 || length >= sizeof(temp))
        strcpy(temp, ".\\");
    snprintf(sys->directory, sizeof(sys->directory), "%sspatialdesk-vlc", temp);

    filter->p_sys = sys;
    filter->fmt_out.video = filter->fmt_in.video;
    filter->fmt_out.i_codec = filter->fmt_in.i_codec;
    filter->pf_video_filter = Filter;

    msg_Info(filter, "SpatialDesk frame export ready (projection=%s, stereo=%s)",
             ProjectionName(filter->fmt_in.video.projection_mode), StereoName(filter->fmt_in.video.multiview_mode));
    return VLC_SUCCESS;
}

static void Close(vlc_object_t *obj)
{
    filter_t *filter = (filter_t *)obj;
    free(filter->p_sys);
}


/*****************************************************************************
 * Control interface: offer VR movies to the SpatialDesk host and sync state
 *****************************************************************************/

struct intf_sys_t
{
    vlc_thread_t tick_thread;
    vlc_thread_t poll_thread;
    vlc_mutex_t lock;
    volatile bool stop;
    SOCKET poll_socket;          /* closed by CloseIntf to end a long poll */
    int port;

    /* Current item (tick thread). */
    char *uri;
    char item_id[64];            /* host item id once handed off */
    bool handed_off;
    bool muted_by_us;
    bool last_playing;
    double last_position;        /* seconds, at last_ticks */
    double last_rate;
    mtime_t last_ticks;

    /* Latest remote state (poll thread -> tick thread). */
    bool remote_pending;
    char remote_item[64];
    bool remote_playing;
    double remote_position;
    double remote_rate;
    double remote_age;           /* seconds since the remote sample */
};

/* Strings from libvlccore (URIs, titles, paths) come from VLC's C runtime
 * (msvcrt.dll for the official MinGW builds); freeing them with this module's
 * CRT corrupts the heap. */
static void VlcFree(void *pointer)
{
    static void (*vlc_free)(void *);
    if (!pointer)
        return;
    if (!vlc_free)
    {
        HMODULE crt = GetModuleHandleW(L"msvcrt.dll");
        vlc_free = crt ? (void (*)(void *))GetProcAddress(crt, "free") : NULL;
    }
    if (vlc_free)
        vlc_free(pointer);  /* without msvcrt.dll, leak rather than crash */
}

/* ---- tiny HTTP over loopback ---------------------------------------------- */

static SOCKET Connect(int port, DWORD timeout_ms)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return s;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

/* Sends a request and returns the status; the body (if wanted) is malloc'd. */
static int Exchange(SOCKET s, const char *method, const char *path, const char *body, char **response_body)
{
    char head[512];
    size_t body_len = body ? strlen(body) : 0;
    int n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
                     method, path, body_len);
    if (n <= 0 || send(s, head, n, 0) != n)
        return -1;
    if (body_len && send(s, body, (int)body_len, 0) != (int)body_len)
        return -1;
    size_t cap = 16384, len = 0;
    char *buf = malloc(cap);
    if (!buf)
        return -1;
    for (;;)
    {
        if (len + 4096 + 1 > cap)
        {
            if (cap > 4 * 1024 * 1024)
                break;
            char *grown = realloc(buf, cap * 2);
            if (!grown)
                break;
            buf = grown;
            cap *= 2;
        }
        int got = recv(s, buf + len, 4096, 0);
        if (got <= 0)
            break;
        len += (size_t)got;
    }
    buf[len] = '\0';
    int status = (len > 12 && strncmp(buf, "HTTP/1.", 7) == 0) ? atoi(buf + 9) : -1;
    if (response_body)
    {
        const char *start = strstr(buf, "\r\n\r\n");
        *response_body = start ? _strdup(start + 4) : NULL;
    }
    free(buf);
    return status;
}

static int Request(int port, const char *method, const char *path, const char *body, char **response_body)
{
    SOCKET s = Connect(port, 5000);
    if (s == INVALID_SOCKET)
        return -1;
    int status = Exchange(s, method, path, body, response_body);
    closesocket(s);
    return status;
}

/* JSON string escaping into a growing buffer. */
static void AppendEscaped(char *out, size_t cap, const char *text)
{
    size_t len = strlen(out);
    for (const unsigned char *p = (const unsigned char *)text; *p && len + 8 < cap; p++)
    {
        if (*p == '"' || *p == '\\') { out[len++] = '\\'; out[len++] = (char)*p; }
        else if (*p < 0x20) len += (size_t)snprintf(out + len, cap - len, "\\u%04x", *p);
        else out[len++] = (char)*p;
    }
    out[len] = '\0';
}

/* Looks up "key": in our host's compact JSON, starting at `from`. */
static const char *FindKey(const char *json, const char *key)
{
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *found = json ? strstr(json, pattern) : NULL;
    return found ? found + strlen(pattern) : NULL;
}

static bool ReadString(const char *json, const char *key, char *out, size_t cap)
{
    const char *value = FindKey(json, key);
    if (!value || *value != '"')
        return false;
    value++;
    size_t i = 0;
    while (*value && *value != '"' && i + 1 < cap)
        out[i++] = *value++;
    out[i] = '\0';
    return *value == '"';
}

/* ---- the current item ------------------------------------------------------ */

/* true for "key":true; anything else (false, missing) is false. */
static bool ReadTrue(const char *json, const char *key)
{
    const char *value = FindKey(json, key);
    return value && strncmp(value, "true", 4) == 0;
}

static void ClearHandoff(intf_thread_t *intf)
{
    intf_sys_t *sys = intf->p_sys;
    Request(sys->port, "POST", "/immersive", "{\"type\":\"clear\"}", NULL);
    sys->handed_off = false;
    sys->item_id[0] = '\0';
}

static void Unmute(intf_thread_t *intf)
{
    intf_sys_t *sys = intf->p_sys;
    if (sys->muted_by_us)
    {
        playlist_MuteSet(pl_Get(intf), false);
        sys->muted_by_us = false;
    }
}

static void OfferItem(intf_thread_t *intf, input_thread_t *input, const char *path)
{
    intf_sys_t *sys = intf->p_sys;
    input_item_t *item = input_GetItem(input);
    char *title = input_item_GetTitleFbName(item);

    /* Projection as VLC parsed it; flat streams leave the choice to the host
     * (file metadata or filename), which refuses non-VR video. */
    const char *projection = NULL, *stereo = "mono";
    float yaw = 0.f;
    vlc_mutex_lock(&item->lock);
    for (int i = 0; i < item->i_es; i++)
    {
        const es_format_t *es = item->es[i];
        if (es->i_cat != VIDEO_ES)
            continue;
        if (es->video.projection_mode == PROJECTION_MODE_EQUIRECTANGULAR)
            projection = "equirect-360";
        if (es->video.multiview_mode == MULTIVIEW_STEREO_SBS) stereo = "sbs";
        else if (es->video.multiview_mode == MULTIVIEW_STEREO_TB) stereo = "tb";
        yaw = es->video.pose.yaw;
        break;
    }
    vlc_mutex_unlock(&item->lock);

    char body[8192] = "{\"type\":\"offer\",\"origin\":\"vlc\",\"requireImmersive\":true,\"path\":\"";
    AppendEscaped(body, sizeof(body), path);
    strcat(body, "\",\"title\":\"");
    AppendEscaped(body, sizeof(body), title ? title : "");
    size_t len = strlen(body);
    if (projection)
        len += (size_t)snprintf(body + len, sizeof(body) - len,
                                "\",\"projection\":{\"projection\":\"%s\",\"stereo\":\"%s\",\"yawOffset\":%.3f,\"source\":\"vlc\"}",
                                projection, stereo, yaw);
    else
        len += (size_t)snprintf(body + len, sizeof(body) - len, "\"");
    const bool playing = var_GetInteger(input, "state") == PLAYING_S;
    snprintf(body + len, sizeof(body) - len, ",\"state\":{\"playing\":%s,\"position\":%.3f,\"duration\":%.3f}}",
             playing ? "true" : "false", var_GetInteger(input, "time") / 1e6, var_GetInteger(input, "length") / 1e6);
    VlcFree(title);

    char *reply = NULL;
    int status = Request(sys->port, "POST", "/immersive", body, &reply);
    if (status == 200 && reply)
    {
        const char *item_json = FindKey(reply, "item");
        const bool have_id = item_json && ReadString(item_json, "id", sys->item_id, sizeof(sys->item_id));
        if (have_id && !ReadTrue(item_json, "playable"))
        {
            /* Accepted, but the headset cannot play this container (MKV, AVI,
             * ...): keep the sound in VLC and take the dead item back. */
            msg_Info(intf, "Apple Vision Pro cannot play this file format; playing in VLC: %s", path);
            ClearHandoff(intf);
        }
        else if (have_id)
        {
            sys->handed_off = true;
            if (!playlist_MuteGet(pl_Get(intf)))
            {
                playlist_MuteSet(pl_Get(intf), true);  /* the headset plays the sound */
                sys->muted_by_us = true;
            }
            msg_Info(intf, "playing on Apple Vision Pro: %s", path);
        }
        else
            sys->item_id[0] = '\0';  /* ReadString may leave a partial id */
    }
    else if (status < 0)
        msg_Dbg(intf, "SpatialDesk host not reachable on port %d", sys->port);
    free(reply);
}

static void PostState(intf_thread_t *intf, bool playing, double position, double duration, double rate)
{
    intf_sys_t *sys = intf->p_sys;
    char body[512];
    snprintf(body, sizeof(body),
             "{\"type\":\"state\",\"origin\":\"vlc\",\"itemId\":\"%s\",\"playing\":%s,\"position\":%.3f,\"duration\":%.3f,\"rate\":%.3f}",
             sys->item_id, playing ? "true" : "false", position, duration, rate);
    Request(sys->port, "POST", "/immersive", body, NULL);
}

static void *TickThread(void *data)
{
    intf_thread_t *intf = data;
    intf_sys_t *sys = intf->p_sys;
    while (!sys->stop)
    {
        msleep(CLOCK_FREQ / 2);
        input_thread_t *input = pl_CurrentInput(intf);
        if (!input)
        {
            if (sys->handed_off)
                ClearHandoff(intf);
            Unmute(intf);
            VlcFree(sys->uri);
            sys->uri = NULL;
            continue;
        }
        char *uri = input_item_GetURI(input_GetItem(input));
        if (uri && (!sys->uri || strcmp(uri, sys->uri) != 0))
        {
            /* A new item: offer it if it is a local file. */
            VlcFree(sys->uri);
            sys->uri = uri;
            uri = NULL;
            const bool was_handed_off = sys->handed_off;
            sys->handed_off = false;
            sys->item_id[0] = '\0';
            Unmute(intf);
            char *path = vlc_uri2path(sys->uri);
            if (path)
            {
                OfferItem(intf, input, path);
                VlcFree(path);
            }
            /* A new offer replaces the old item; otherwise (flat video, a
             * stream) take the previous movie off the headset. */
            if (was_handed_off && !sys->handed_off)
                ClearHandoff(intf);
            sys->last_playing = var_GetInteger(input, "state") == PLAYING_S;
            sys->last_position = var_GetInteger(input, "time") / 1e6;
            sys->last_rate = var_GetFloat(input, "rate");
            sys->last_ticks = mdate();
        }
        VlcFree(uri);

        if (sys->handed_off)
        {
            const bool playing = var_GetInteger(input, "state") == PLAYING_S;
            const double position = var_GetInteger(input, "time") / 1e6;
            const double duration = var_GetInteger(input, "length") / 1e6;
            const double rate = var_GetFloat(input, "rate");
            const mtime_t now = mdate();

            /* Follow the headset first. */
            vlc_mutex_lock(&sys->lock);
            const bool pending = sys->remote_pending && strcmp(sys->remote_item, sys->item_id) == 0;
            const bool remote_playing = sys->remote_playing;
            const double remote_position = sys->remote_position + (sys->remote_playing ? sys->remote_age * sys->remote_rate : 0);
            sys->remote_pending = false;
            vlc_mutex_unlock(&sys->lock);
            if (pending)
            {
                if (remote_playing != playing)
                    playlist_Control(pl_Get(intf), remote_playing ? PLAYLIST_PLAY : PLAYLIST_PAUSE, pl_Unlocked);
                if (fabs(remote_position - position) > 2.0)
                    var_SetInteger(input, "time", (int64_t)(remote_position * 1e6));
                sys->last_playing = remote_playing;
                sys->last_position = remote_position;
                sys->last_rate = rate;
                sys->last_ticks = now;
            }
            else
            {
                /* Report local changes: play/pause, rate, or a jump (seek). */
                const double expected = sys->last_position +
                    (sys->last_playing ? (now - sys->last_ticks) / 1e6 * sys->last_rate : 0);
                if (playing != sys->last_playing || fabs(rate - sys->last_rate) > 0.01 || fabs(position - expected) > 1.5)
                {
                    PostState(intf, playing, position, duration, rate);
                    sys->last_playing = playing;
                    sys->last_position = position;
                    sys->last_rate = rate;
                    sys->last_ticks = now;
                }
            }
        }
        vlc_object_release(input);
    }
    return NULL;
}

/* Long-polls the host for state posted by the headset. */
static void *PollThread(void *data)
{
    intf_thread_t *intf = data;
    intf_sys_t *sys = intf->p_sys;
    unsigned long long revision = 0;
    while (!sys->stop)
    {
        SOCKET s = Connect(sys->port, 30000);
        if (s == INVALID_SOCKET)
        {
            for (int i = 0; i < 20 && !sys->stop; i++)
                msleep(CLOCK_FREQ / 10);
            continue;
        }
        vlc_mutex_lock(&sys->lock);
        sys->poll_socket = s;
        vlc_mutex_unlock(&sys->lock);
        char path[96];
        snprintf(path, sizeof(path), "/immersive?since=%llu&wait=20000", revision);
        char *reply = NULL;
        int status = Exchange(s, "GET", path, NULL, &reply);
        vlc_mutex_lock(&sys->lock);
        if (sys->poll_socket != INVALID_SOCKET)
            closesocket(sys->poll_socket);
        sys->poll_socket = INVALID_SOCKET;
        vlc_mutex_unlock(&sys->lock);
        if (status == 200 && reply)
        {
            const char *rev = FindKey(reply, "revision");
            if (rev)
                revision = strtoull(rev, NULL, 10);
            const char *item = FindKey(reply, "item");
            const char *state = item ? FindKey(item, "state") : NULL;
            char origin[32] = "", item_id[64] = "";
            if (state && ReadString(state, "origin", origin, sizeof(origin)) && strcmp(origin, "vlc") != 0 &&
                ReadString(item, "id", item_id, sizeof(item_id)))
            {
                const char *playing = FindKey(state, "playing");
                const char *position = FindKey(state, "position");
                const char *rate = FindKey(state, "rate");
                const char *updated = FindKey(state, "updatedMs");
                FILETIME ft;
                GetSystemTimeAsFileTime(&ft);
                const double now_ms = (((unsigned long long)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000.0) - 11644473600000.0;
                vlc_mutex_lock(&sys->lock);
                strncpy(sys->remote_item, item_id, sizeof(sys->remote_item) - 1);
                sys->remote_playing = playing && strncmp(playing, "true", 4) == 0;
                sys->remote_position = position ? atof(position) : 0;
                sys->remote_rate = rate ? atof(rate) : 1;
                sys->remote_age = updated ? (now_ms - atof(updated)) / 1000.0 : 0;
                if (sys->remote_age < 0 || sys->remote_age > 60) sys->remote_age = 0;
                sys->remote_pending = true;
                vlc_mutex_unlock(&sys->lock);
            }
        }
        else if (!sys->stop)
        {
            for (int i = 0; i < 10 && !sys->stop; i++)
                msleep(CLOCK_FREQ / 10);
        }
        free(reply);
    }
    return NULL;
}

static int OpenIntf(vlc_object_t *obj)
{
    intf_thread_t *intf = (intf_thread_t *)obj;
    intf_sys_t *sys = calloc(1, sizeof(*sys));
    if (!sys)
        return VLC_ENOMEM;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        free(sys);
        return VLC_EGENERIC;
    }
    sys->port = (int)var_InheritInteger(intf, "spatialdesk-port");
    sys->poll_socket = INVALID_SOCKET;
    vlc_mutex_init(&sys->lock);
    intf->p_sys = sys;
    if (vlc_clone(&sys->tick_thread, TickThread, intf, VLC_THREAD_PRIORITY_LOW))
    {
        vlc_mutex_destroy(&sys->lock);
        free(sys);
        WSACleanup();
        return VLC_EGENERIC;
    }
    if (vlc_clone(&sys->poll_thread, PollThread, intf, VLC_THREAD_PRIORITY_LOW))
    {
        sys->stop = true;
        vlc_join(sys->tick_thread, NULL);
        vlc_mutex_destroy(&sys->lock);
        free(sys);
        WSACleanup();
        return VLC_EGENERIC;
    }
    msg_Info(intf, "SpatialDesk interface ready (host port %d)", sys->port);
    return VLC_SUCCESS;
}

static void CloseIntf(vlc_object_t *obj)
{
    intf_thread_t *intf = (intf_thread_t *)obj;
    intf_sys_t *sys = intf->p_sys;
    sys->stop = true;
    vlc_mutex_lock(&sys->lock);
    if (sys->poll_socket != INVALID_SOCKET)
    {
        closesocket(sys->poll_socket);  /* ends a pending long poll */
        sys->poll_socket = INVALID_SOCKET;
    }
    vlc_mutex_unlock(&sys->lock);
    vlc_join(sys->tick_thread, NULL);
    vlc_join(sys->poll_thread, NULL);
    if (sys->handed_off)
        Request(sys->port, "POST", "/immersive", "{\"type\":\"clear\"}", NULL);
    Unmute(intf);
    VlcFree(sys->uri);
    vlc_mutex_destroy(&sys->lock);
    free(sys);
    WSACleanup();
}
