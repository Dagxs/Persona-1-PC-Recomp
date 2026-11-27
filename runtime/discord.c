// Discord status ("Rich Presence"): what the player is doing, shown on their Discord profile.
// The Discord desktop app listens on a local named pipe (\\.\pipe\discord-ipc-0..9); a client
// sends a handshake with the application's id, then SET_ACTIVITY frames. Each frame is
// {u32 opcode, u32 length, JSON}. Everything runs on its own thread, so the game never waits on
// it, and nothing happens when Discord is not running (it retries now and then) or when the
// launcher setting is off.
//
// What the player is doing is read from where the main game thread is: the overlays the Windows
// port compiled into Persona.exe each have their own code range (the dungeon at 0x40xxxx-0x43xxxx,
// the story / school maps at 0x44xxxx-0x4bxxxx, the town at 0x4cxxxx-0x4fxxxx, battle at
// 0x50xxxx-0x533xxx, the name entry 0x538xxx-0x53bxxx, the movie player 0x53f000-0x540000).
#include "rt.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define APP_ID "1575694828543676518"

// <windows.h> defines LANG_ENGLISH as a Windows language id: keep the game's own value
static const int game_english = LANG_ENGLISH;

#ifdef _WIN32
#include <windows.h>

static HANDLE pipe = INVALID_HANDLE_VALUE;

static int send_frame(uint32_t op, const char *json) {
    uint32_t len = (uint32_t)strlen(json);
    uint8_t hdr[8];
    memcpy(hdr, &op, 4); memcpy(hdr + 4, &len, 4);
    DWORD w;
    if (!WriteFile(pipe, hdr, 8, &w, NULL) || w != 8 || !WriteFile(pipe, json, len, &w, NULL) || w != len) {
        CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE;
        return 0;
    }
    return 1;
}

static void drain(void) {                  // Discord's replies: read and dropped, so the pipe never fills
    DWORD avail = 0, r;
    char buf[1024];
    while (pipe != INVALID_HANDLE_VALUE && PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL) && avail)
        if (!ReadFile(pipe, buf, avail < sizeof buf ? avail : sizeof buf, &r, NULL)) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; }
}

static int connect_discord(void) {
    for (int k = 0; k < 10 && pipe == INVALID_HANDLE_VALUE; k++) {
        char name[64];
        snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", k);
        pipe = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (pipe == INVALID_HANDLE_VALUE) return 0;
    if (!send_frame(0, "{\"v\":1,\"client_id\":\"" APP_ID "\"}")) return 0;
    SDL_Delay(200);
    drain();
    return pipe != INVALID_HANDLE_VALUE;
}

// Where the player is: the map layers the frame draws (GsSortFastBg, seen by vwf_menu.c sf_sort)
// belong to one part of the game each; battle and movies are told by the code the main game
// thread runs (rt_fn_of).
volatile int discord_layer;                 // 1 dungeon, 2 story maps, 3 town, 4 name entry
volatile Uint64 discord_layer_at;

void discord_note_layer(uint32_t bg, uint32_t caller) {
    int k = 0;
    if (caller >= 0x538000 && caller < 0x53c000) k = 4;
    else if (bg >= 0x573e48 && bg < 0x573f20) k = 1;
    else if (bg >= 0x594478 && bg < 0x594550) k = 2;
    else if (bg >= 0x5a8ab8 && bg < 0x5a8b90) k = 3;
    else if (caller >= 0x401000 && caller < 0x440000) k = 1;   // the dungeon field's own layers
    if (k) { discord_layer = k; discord_layer_at = SDL_GetTicks(); }
}

static int discord_thread(void *arg) {
    (void)arg;
    long long start = (long long)time(NULL);
    const char *scene = "Starting up", *sent = NULL;
    int battle = 0, movie = 0, samples = 0;
    Uint64 last_try = 0, last_send = 0;
    int nonce = 0;
    for (;;) {
        SDL_Delay(100);
        uint32_t fn = rt_fn_of[0];
        battle += fn >= 0x500000 && fn < 0x534000;
        movie += fn >= 0x53f000 && fn < 0x540400;
        samples++;
        Uint64 t = SDL_GetTicks();
        if (t - last_send < 4000) continue;
        int layer = t - discord_layer_at < 1500 ? discord_layer : 0;
        if (layer == 4) scene = "Naming the hero";              // the name screen runs inside a movie
        else if (battle * 2 > samples) scene = "In battle";
        else if (movie * 2 > samples) scene = "Watching a cutscene";
        else if (layer == 1) scene = "In a dungeon";
        else if (layer == 2) scene = "Exploring";
        else if (layer == 3) scene = "In town";
        battle = movie = samples = 0;
        last_send = t;
        if (!cfg.discord) {
            if (pipe != INVALID_HANDLE_VALUE) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; sent = NULL; }
            continue;
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            if (last_try && t - last_try < 30000) continue;            // Discord not running: try again later
            last_try = t;
            sent = NULL;
            if (!connect_discord()) continue;
        }
        drain();
        if (scene == sent) continue;
        char json[768];
        snprintf(json, sizeof json,
                 "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,\"activity\":{"
                 "\"details\":\"%s\",\"state\":\"%s\",\"timestamps\":{\"start\":%lld},"
                 "\"assets\":{\"large_image\":\"cover\",\"large_text\":\"Megami Ibunroku Persona (PC, 1999)\"}}},"
                 "\"nonce\":\"%d\"}",
                 (unsigned long)GetCurrentProcessId(), scene,
                 cfg.language == game_english ? "English" : "Japanese", start, ++nonce);
        if (send_frame(1, json)) {
            sent = scene;
            fprintf(stderr, "discord: %s (%s)\n", scene, cfg.language == game_english ? "English" : "Japanese");
        }
    }
    return 0;
}

void discord_start(void) {
    SDL_Thread *t = SDL_CreateThread(discord_thread, "discord", NULL);
    if (t) SDL_DetachThread(t);
}
#else
void discord_start(void) {}
#endif
