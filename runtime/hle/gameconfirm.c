// [Controls] GameConfirm = South: the game's buttons as newer Monster Hunter games lay them out. Menus confirm with the
// bottom face button and go back with the right one; in towns the bottom button talks and opens boxes (the two swap
// there: the game has no prompt for those to tell them by); in quests a box's prompt (the supply box...) takes the
// bottom button and the gathering and carving prompts keep the right one. Ported from the confirm-on-x Forge plugin
// (github.com/lick-mee/mhgu-confirm-on-x, MIT), which found the game code below.
//
// sFestaPad keeps, besides each pad's raw state the hunter reads, a menu input object: every frame it takes the pad's
// held buttons through a getter (FN_MENU_BUTTONS) and menus test its decide / cancel bits. So swapping those two in the
// getter's result moves confirm / cancel in menus only. The hunter's buttons are changed where every pad's state is
// read (FN_PAD_READ), and the menu getter puts back the buttons actually pressed (swapped), whatever the hunter got.
// The hunter's mode only changes while neither face button is held, so a press can't change meaning under it when a
// prompt comes or goes. The button icons follow (runtime/btnicons.c): the font's and the title's while it is on, the prompts' as they go.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "../actions.h"
#include "../btnicons.h"
#include "../config.h"
#include "../game_confirm.h"
#include "../hle.h"
#include "../mods.h"

// Game code and data (main, v1.4.0; runtime addresses)
#define FN_MENU_BUTTONS 0x5de4f8u   // (menu input, pad's held buttons) -> them with the left stick folded into the D-pad
#define FN_FIELD_BUTTONS 0x5de4b0u  // (gameplay input, pad's held buttons) -> the hunter's and the town avatar's
#define FN_PAD_READ     0xdac204u   // (pad, ?, ?, state *): a pad's raw state; state[0] its buttons' low word
#define FN_MY_PLAYER    0x476278u   // (sPlayer) -> our hunter
#define G_SPLAYER       0x1a85b58u
#define G_SQUEST        0x1a8ad90u  // sQuest *: +0x1c the quest timer, running only on a quest (0 in towns)
#define PLAYER_PROMPT   0x32b4u     // hunter: the interaction prompt shown (1..35, 0 none; quests only). The HUD
                                    // draws an icon above it from a table at 0x1834418 (12 bytes a prompt: icon,
                                    // colour, whether the button shows), and the button from one sprite for all
#define PADS            8

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

static int g_mode = FIELD_AS_IS, g_wanted = FIELD_AS_IS, g_quest = -1;
static uint64_t g_frame_at;  // the state below is read at most every 4 ms (a frame's pads are read together)
static struct { uint32_t pad, pressed, sent; } g_pads[PADS];  // what each pad had and what the hunter got

static bool active(void) {
    return config_live_game_confirm() == GAME_CONFIRM_SOUTH && config_live_face_buttons() == FACE_POSITION;
}

static uint32_t prompt_shown(Cpu *c) {
    uint32_t players = LD32(G_SPLAYER);
    if (!sane(players)) return 0;
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    c->r[0] = players;
    guest_call(c, FN_MY_PLAYER);
    uint32_t me = c->r[0];
    memcpy(c->r, saved, sizeof saved);
    return sane(me) ? LD32(me + PLAYER_PROMPT) : 0;
}

// Once a frame: town or quest, the prompt shown, and from them the hunter's buttons and the prompts' button icon
static void frame(Cpu *c) {
    uint64_t now = plat_now_ns();
    if (now - g_frame_at < 4000000) return;
    g_frame_at = now;
    if (!active()) {
        g_wanted = FIELD_AS_IS;
        btnicons_set(false, false);
        return;
    }
    uint32_t q = LD32(G_SQUEST);
    int quest = sane(q) && LD32(q + 0x1c) != 0;  // (no sQuest yet: a town)
    uint32_t prompt = quest ? prompt_shown(c) : 0;
    if (quest != g_quest) LOG("[gameconfirm] %s\n", quest ? "quest" : "town: face buttons swapped");
    g_quest = quest;
    g_wanted = game_confirm_field_mode(!quest, prompt);
    btnicons_set(true, g_wanted != FIELD_AS_IS);
}

static void pad_read(Cpu *c) {
    uint32_t pad = c->r[0], state = c->r[3];
    fnhook_call_original(c, FN_PAD_READ);
    if (!sane(state)) return;
    uint32_t r0 = c->r[0];
    frame(c);
    c->r[0] = r0;
    uint32_t pressed = LD32(state), sent = pressed;
    if (!(pressed & GAME_BTN_FACE)) g_mode = g_wanted;
    if (active()) {
        sent = game_confirm_field(pressed, g_mode);
        ST32(state, sent);
    }
    for (int i = 0; i < PADS; i++)
        if (g_pads[i].pad == pad || !g_pads[i].pad) {
            g_pads[i].pad = pad, g_pads[i].pressed = pressed, g_pads[i].sent = sent;
            break;
        }
}

static void menu_buttons(Cpu *c) {
    uint32_t held = c->r[1];
    fnhook_call_original(c, FN_MENU_BUTTONS);
    if (!active()) return;
    uint32_t b = c->r[0], pressed = b & GAME_BTN_FACE;
    for (int i = 0; i < PADS && g_pads[i].pad; i++)
        if (!((g_pads[i].sent ^ held) & 0xffff)) {  // (the pad these buttons came from: what was really pressed)
            pressed = g_pads[i].pressed & GAME_BTN_FACE;
            break;
        }
    c->r[0] = (b & ~GAME_BTN_FACE) | game_confirm_swap(pressed);
}

// With the game actions on (runtime/actions.h, hle/input_view.c) the hunter's buttons are built again from the
// bindings after the pad is read, which undoes pad_read's change: they get it here, behind that layer's hook.
static void field_buttons(Cpu *c) {
    if (active() && act_enabled()) c->r[1] = game_confirm_field(c->r[1], g_mode);
    fnhook_call_original(c, FN_FIELD_BUTTONS);
}

// The menus' two buttons are the other way round (hle/title_exit.c: which one is their Back)
bool gameconfirm_swaps_menus(void) { return active(); }

void gameconfirm_init(void) {
    if (!fnhook_set(FN_PAD_READ, hle_register("gameconfirm:pad_read", pad_read)) ||
        !fnhook_set(FN_FIELD_BUTTONS, hle_register("gameconfirm:field_buttons", field_buttons)) ||
        !fnhook_set(FN_MENU_BUTTONS, hle_register("gameconfirm:menu_buttons", menu_buttons))) {
        LOG("[gameconfirm] the game's pad code wasn't found: GameConfirm does nothing\n");
        return;
    }
    const char *layers[64];
    int n = mods_romfs_layers(layers, 64);
    for (int i = 0; i < n; i++) {
        char path[1100];
        struct stat st;
        snprintf(path, sizeof path, "%s/nativeNX/plugins/confirm_on_x.nro", layers[i]);
        if (!stat(path, &st))
            LOG("[gameconfirm] the confirm-on-x mod is installed (%s): with GameConfirm = South both swap the buttons, "
                "so they swap back; remove one\n", layers[i]);
    }
    LOG("[gameconfirm] GameConfirm = %s\n", config_live_game_confirm() == GAME_CONFIRM_SOUTH ? "South" : "Original");
}
