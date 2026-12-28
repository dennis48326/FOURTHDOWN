/*
 * Controllers through SDL3 gamepads (replaces the toolkit's Windows XInput
 * backend, src/input/xinput_device.c, whose object is then never linked:
 * this file defines every function it exports).
 *
 * The game's XAPI XInput code talks to the toolkit's emulated USB host
 * controller (src/usb); the emulated Xbox pads ask xbox_InputGetState for
 * their state. Pads go to ports 1-4 in the order SDL reports them; the
 * keyboard (the toolkit's key table, fed from the SDL window's key events
 * here) is merged into port 1, so the game is playable with no pad.
 *
 * SDL's gamepad layout is positional: south = A, east = B, west = X,
 * north = Y. Black / White (the Xbox's small analogue buttons) are the
 * shoulders, as on later Xbox pads.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "xinput_xbox.h"
#include "keyboard.h"
#include "pad_icons.h"

static SDL_Gamepad *s_pads[XBOX_MAX_CONTROLLERS];
static DWORD        s_packet[XBOX_MAX_CONTROLLERS];
static XBOX_GAMEPAD s_last[XBOX_MAX_CONTROLLERS];

/* The button pictures: NFL_BUTTON_ICONS (the launcher's choice), else those of
 * the first controller connected. Not of the one used last: two players with
 * different ones would see the pictures change all the time. */
static volatile int s_icons = NFL_ICONS_XBOX;

int nfl_pad_icons(void)
{
    static int choice = -1;
    if (choice < 0)
        choice = nfl_icons_from_name(getenv("NFL_BUTTON_ICONS"));
    return choice != NFL_ICONS_AUTO ? choice : s_icons;
}

static int icons_of(SDL_Gamepad *g)
{
    switch (SDL_GetGamepadType(g)) {
    case SDL_GAMEPAD_TYPE_PS5: return NFL_ICONS_PS5;
    case SDL_GAMEPAD_TYPE_PS4: return NFL_ICONS_PS4;
    case SDL_GAMEPAD_TYPE_PS3: return NFL_ICONS_PS3;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return NFL_ICONS_SWITCH;
    default: return NFL_ICONS_XBOX;
    }
}

static void refresh_pads(void)
{
    int count = 0;
    SDL_JoystickID *ids;

    for (int i = 0; i < XBOX_MAX_CONTROLLERS; i++)
        if (s_pads[i] && !SDL_GamepadConnected(s_pads[i])) {
            SDL_CloseGamepad(s_pads[i]);
            s_pads[i] = NULL;
        }
    ids = SDL_GetGamepads(&count);
    if (!ids)
        return;
    for (int k = 0; k < count; k++) {
        int open = 0, slot = -1;
        for (int i = 0; i < XBOX_MAX_CONTROLLERS; i++) {
            if (s_pads[i] && SDL_GetGamepadID(s_pads[i]) == ids[k])
                open = 1;
            if (!s_pads[i] && slot < 0)
                slot = i;
        }
        if (!open && slot >= 0) {
            s_pads[slot] = SDL_OpenGamepad(ids[k]);
            if (s_pads[slot])
                fprintf(stderr, "[INPUT] port %d: %s (%s buttons)\n", slot + 1,
                        SDL_GetGamepadName(s_pads[slot]), nfl_icons_names[icons_of(s_pads[slot])]);
        }
    }
    SDL_free(ids);
    for (int i = 0; i < XBOX_MAX_CONTROLLERS; i++)
        if (s_pads[i]) {            /* (none left: the last one's stay) */
            s_icons = icons_of(s_pads[i]);
            break;
        }
}

/* SDL key -> Windows virtual key, the toolkit's key-table index. */
static int sdl_key_to_vk(SDL_Keycode key)
{
    if (key >= SDLK_A && key <= SDLK_Z) return 'A' + (int)(key - SDLK_A);
    if (key >= SDLK_0 && key <= SDLK_9) return '0' + (int)(key - SDLK_0);
    if (key >= SDLK_F1 && key <= SDLK_F12) return VK_F1 + (int)(key - SDLK_F1);
    switch (key) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return VK_RETURN;
    case SDLK_BACKSPACE: return VK_BACK;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return VK_SHIFT;
    case SDLK_LCTRL: case SDLK_RCTRL: return VK_CONTROL;
    case SDLK_LALT: case SDLK_RALT: return VK_MENU;
    case SDLK_UP: return VK_UP;
    case SDLK_DOWN: return VK_DOWN;
    case SDLK_LEFT: return VK_LEFT;
    case SDLK_RIGHT: return VK_RIGHT;
    case SDLK_TAB: return VK_TAB;
    case SDLK_ESCAPE: return VK_ESCAPE;
    case SDLK_SPACE: return VK_SPACE;
    case SDLK_PAGEUP: return VK_PRIOR;
    case SDLK_PAGEDOWN: return VK_NEXT;
    case SDLK_HOME: return VK_HOME;
    case SDLK_END: return VK_END;
    case SDLK_INSERT: return VK_INSERT;
    case SDLK_DELETE: return VK_DELETE;
    case SDLK_KP_0: return VK_NUMPAD0;
    case SDLK_KP_1: return VK_NUMPAD1;
    case SDLK_KP_2: return VK_NUMPAD2;
    case SDLK_KP_3: return VK_NUMPAD3;
    case SDLK_KP_4: return VK_NUMPAD4;
    case SDLK_KP_5: return VK_NUMPAD5;
    case SDLK_KP_6: return VK_NUMPAD6;
    case SDLK_KP_7: return VK_NUMPAD7;
    case SDLK_KP_8: return VK_NUMPAD8;
    case SDLK_KP_9: return VK_NUMPAD9;
    default: return 0;
    }
}

/* Called for every SDL event by the window's pump (gfx_d3d11.c). */
void nfl_input_pump_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
        refresh_pads();
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        int vk = sdl_key_to_vk(e->key.key);
        if (vk)
            xbox_InputKeySet(vk, e->type == SDL_EVENT_KEY_DOWN);
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        xbox_InputKeysClear();
        break;
    default:
        break;
    }
}

void xbox_InputInit(void)
{
    /* The window (gfx_init) initialises SDL's gamepad subsystem; this can run
     * first, from the USB layer. */
    if (!(SDL_WasInit(SDL_INIT_GAMEPAD) & SDL_INIT_GAMEPAD))
        SDL_InitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_EVENTS);
    refresh_pads();
}

static BYTE axis_byte(Sint16 v) { return v <= 0 ? 0 : (BYTE)((v * 255) / 32767); }
static SHORT flip_y(Sint16 v) { return (SHORT)(v == -32768 ? 32767 : -v); }

/* NFL_PAD_TEST="<ms>:<button>[:<hold ms>],...": scripted presses on port 0,
 * timed from the first poll (hold default 150 ms). Buttons: A B X Y WHITE
 * BLACK LT RT START BACK UP DOWN LEFT RIGHT. For unattended test runs. */
static void pad_press(XBOX_GAMEPAD *p, const char *name)
{
    static const struct { const char *name; int analog; WORD digital; } all[] = {
        {"A", XBOX_BUTTON_A, 0}, {"B", XBOX_BUTTON_B, 0}, {"X", XBOX_BUTTON_X, 0}, {"Y", XBOX_BUTTON_Y, 0},
        {"WHITE", XBOX_BUTTON_WHITE, 0}, {"BLACK", XBOX_BUTTON_BLACK, 0}, {"LT", XBOX_BUTTON_LTRIGGER, 0}, {"RT", XBOX_BUTTON_RTRIGGER, 0},
        {"START", 0, XBOX_GAMEPAD_START}, {"BACK", 0, XBOX_GAMEPAD_BACK}, {"UP", 0, XBOX_GAMEPAD_DPAD_UP}, {"DOWN", 0, XBOX_GAMEPAD_DPAD_DOWN},
        {"LEFT", 0, XBOX_GAMEPAD_DPAD_LEFT}, {"RIGHT", 0, XBOX_GAMEPAD_DPAD_RIGHT},
        {"LS", 0, XBOX_GAMEPAD_LEFT_THUMB}, {"RS", 0, XBOX_GAMEPAD_RIGHT_THUMB}};
    for (int i = 0; i < (int)(sizeof all / sizeof all[0]); ++i)
        if (!_stricmp(name, all[i].name)) {
            if (all[i].digital) p->wButtons |= all[i].digital;
            else p->bAnalogButtons[all[i].analog] = 255;
        }
}

/* NFL_PAD_FILE=<file>: the same from a file that somebody adds lines to while the game runs, one after the other:
 * <button>[:<hold ms>], wait:<ms>, shot:<file.bmp> (the window's picture), quit, random:<number> (from then on NFL_PAD_RANDOM's). */
static unsigned s_pad_random_now = 1;
static void pad_file(XBOX_GAMEPAD *p)
{
    extern void gfx_shot_next_frame(const char *path);
    static const char *path;
    static int init;
    static long at;
    static char what[300];
    static ULONGLONG until, rest, looked;
    const ULONGLONG now = GetTickCount64();
    if (!init) { init = 1; path = getenv("NFL_PAD_FILE"); if (path) path = _strdup(path); }
    if (!path || !*path) return;
    if (now < until) { pad_press(p, what); return; }
    if (now < rest || now - looked < 20) return;
    looked = now;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[400];
    fseek(f, at, SEEK_SET);
    if (fgets(line, sizeof line, f) && strchr(line, '\n')) {
        at = ftell(f);
        line[strcspn(line, "\r\n")] = 0;
        char *more = strchr(line, ':');
        if (more) *more++ = 0;
        const unsigned long n = more ? strtoul(more, NULL, 0) : 150;
        if (!strcmp(line, "wait")) rest = now + n;
        else if (!strcmp(line, "shot") && more) gfx_shot_next_frame(more);
        else if (!strcmp(line, "quit")) _exit(0);
        else if (!strcmp(line, "random")) s_pad_random_now = n;
        else { strcpy(what, line); until = now + n; rest = until + 250; }
    }
    fclose(f);
}

static void pad_test(XBOX_GAMEPAD *p)
{
    /* A copy: the pointer getenv returns goes stale when the runtime
     * changes the environment later. */
    static char spec[16384];
    static ULONGLONG t0;
    static int init;
    static char buf[16384];
    char *tok, *ctx = NULL;
    ULONGLONG now;

    if (!init) {
        const char *e = getenv("NFL_PAD_TEST");
        if (e)
            strncpy(spec, e, sizeof spec - 1);
        t0 = GetTickCount64();
        init = 1;
    }
    if (!spec[0])
        return;
    now = GetTickCount64() - t0;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        char name[16] = {0};
        unsigned long at = 0, hold = 150;
        int n = sscanf(tok, "%lu:%15[A-Za-z]:%lu", &at, name, &hold);
        if (n < 2 || now < at || now >= at + hold)
            continue;
        pad_press(p, name);
    }
}

/* NFL_PAD_RANDOM=<number>[:<ms>[:<ms>]]: somebody who presses anything on port 0 (from <ms> to <ms>): each half second or so another
 * direction and button, never START or BACK. The number makes them press the same again. */
static void pad_random(XBOX_GAMEPAD *p)
{
    static int init, on, x, y, button;
    static unsigned seed;
    static unsigned long from, until = 0xFFFFFFFFul;
    static ULONGLONG t0, next;
    ULONGLONG now = GetTickCount64();
    if (!init) {
        const char *e = getenv("NFL_PAD_RANDOM");
        init = 1;
        on = e && sscanf(e, "%u:%lu:%lu", &seed, &from, &until) >= 1;
        t0 = now;
    }
    if (s_pad_random_now != 1) {        /* NFL_PAD_FILE's: 0 = no more */
        on = s_pad_random_now != 0;
        if (on) { seed = s_pad_random_now; from = 0; until = 0xFFFFFFFFul; }
        s_pad_random_now = 1;
    }
    if (!on || now - t0 < from || now - t0 > until)
        return;
    if (now >= next) {
        seed = seed * 1664525u + 1013904223u;
        next = now + 150 + (seed >> 8) % 600;
        x = (int)((seed >> 16) % 3 - 1) * 32000;
        y = (int)((seed >> 20) % 3 - 1) * 32000;
        button = (seed >> 24) % 12;
    }
    p->sThumbLX = (SHORT)x;
    p->sThumbLY = (SHORT)y;
    if (next - now < 100)
        return;                         /* let go between two presses */
    if (button < 6)       p->bAnalogButtons[XBOX_BUTTON_A] = 255;
    else if (button == 6) p->bAnalogButtons[XBOX_BUTTON_X] = 255;
    else if (button == 7) p->bAnalogButtons[XBOX_BUTTON_Y] = 255;
    else if (button == 8) p->bAnalogButtons[XBOX_BUTTON_B] = 255;
    else if (button == 9) p->bAnalogButtons[XBOX_BUTTON_RTRIGGER] = 255;
}

int netplay_holds_pads(void);           /* netplay.inc */
DWORD xbox_InputGetState(DWORD port, XBOX_INPUT_STATE *st)
{
    SDL_Gamepad *g;
    XBOX_GAMEPAD *p;
    static int inited;

    if (port >= XBOX_MAX_CONTROLLERS || !st)
        return ERROR_DEVICE_NOT_CONNECTED;
    if (!inited) {
        inited = 1;
        xbox_InputInit();
        if (getenv("NFL_TRACE_PAD"))
            fprintf(stderr, "[PAD] first poll (port %lu)\n", (unsigned long)port);
    }
    memset(st, 0, sizeof *st);
    g = s_pads[port];
    if (!g && port != 0)
        return ERROR_DEVICE_NOT_CONNECTED;

    p = &st->Gamepad;
    if (g) {
        SDL_UpdateGamepads();
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP))    p->wButtons |= XBOX_GAMEPAD_DPAD_UP;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN))  p->wButtons |= XBOX_GAMEPAD_DPAD_DOWN;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT))  p->wButtons |= XBOX_GAMEPAD_DPAD_LEFT;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) p->wButtons |= XBOX_GAMEPAD_DPAD_RIGHT;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START))      p->wButtons |= XBOX_GAMEPAD_START;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_BACK))       p->wButtons |= XBOX_GAMEPAD_BACK;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_STICK)) p->wButtons |= XBOX_GAMEPAD_LEFT_THUMB;
        if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) p->wButtons |= XBOX_GAMEPAD_RIGHT_THUMB;
        p->bAnalogButtons[XBOX_BUTTON_A] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_B] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_EAST) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_X] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_WEST) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_Y] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_NORTH) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_WHITE] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_BLACK] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ? 255 : 0;
        p->bAnalogButtons[XBOX_BUTTON_LTRIGGER] = axis_byte(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        p->bAnalogButtons[XBOX_BUTTON_RTRIGGER] = axis_byte(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        /* SDL's Y axes point down; the Xbox's point up. */
        p->sThumbLX = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
        p->sThumbLY = flip_y(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY));
        p->sThumbRX = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX);
        p->sThumbRY = flip_y(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY));
    }
    if (port == 0) {
        XBOX_INPUT_STATE kb;
        xbox_InputKeyboardState(&kb);
        p->wButtons |= kb.Gamepad.wButtons;
        for (int i = 0; i < 8; i++)
            if (kb.Gamepad.bAnalogButtons[i] > p->bAnalogButtons[i])
                p->bAnalogButtons[i] = kb.Gamepad.bAnalogButtons[i];
        if (kb.Gamepad.sThumbLX) p->sThumbLX = kb.Gamepad.sThumbLX;
        if (kb.Gamepad.sThumbLY) p->sThumbLY = kb.Gamepad.sThumbLY;
        if (kb.Gamepad.sThumbRX) p->sThumbRX = kb.Gamepad.sThumbRX;
        if (kb.Gamepad.sThumbRY) p->sThumbRY = kb.Gamepad.sThumbRY;
    }
    if (port == 0) {
        pad_test(p);
        pad_file(p);
        pad_random(p);
    }
    if (netplay_holds_pads())
        memset(p, 0, sizeof *p);
    /* The game looks for changes by packet number. */
    if (memcmp(p, &s_last[port], sizeof *p)) {
        s_last[port] = *p;
        s_packet[port]++;
        if (getenv("NFL_TRACE_PAD"))
            fprintf(stderr, "[PAD] port %lu packet %lu: buttons %04X A %u B %u\n",
                    (unsigned long)port, (unsigned long)s_packet[port], p->wButtons,
                    p->bAnalogButtons[XBOX_BUTTON_A], p->bAnalogButtons[XBOX_BUTTON_B]);
    }
    st->dwPacketNumber = s_packet[port];
    return ERROR_SUCCESS;
}

DWORD xbox_InputSetState(DWORD port, const XBOX_VIBRATION *v)
{
    if (port >= XBOX_MAX_CONTROLLERS || !v || !s_pads[port])
        return ERROR_DEVICE_NOT_CONNECTED;
    SDL_RumbleGamepad(s_pads[port], v->wLeftMotorSpeed, v->wRightMotorSpeed, 250);
    return ERROR_SUCCESS;
}

BOOL xbox_InputIsConnected(DWORD port)
{
    if (port >= XBOX_MAX_CONTROLLERS) return FALSE;
    return port == 0 || s_pads[port] != NULL;
}

DWORD xbox_InputGetCapabilities(DWORD port, DWORD flags, XBOX_INPUT_CAPABILITIES *caps)
{
    (void)flags;
    if (port >= XBOX_MAX_CONTROLLERS || !caps || !xbox_InputIsConnected(port))
        return ERROR_DEVICE_NOT_CONNECTED;
    memset(caps, 0, sizeof *caps);
    caps->Type = 1;           /* XINPUT_DEVTYPE_GAMEPAD */
    caps->SubType = 1;        /* XINPUT_DEVSUBTYPE_GAMEPAD */
    return ERROR_SUCCESS;
}
