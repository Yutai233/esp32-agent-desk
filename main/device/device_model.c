#include "device.h"
#include "sdkconfig.h"

buddy_prefs_t buddy_prefs_default(void)
{
#ifdef CONFIG_BUDDY_QUICK_SLEEP
    const int idle = 5, off = 10;
#else
    const int idle = 90, off = 300;
#endif
    return (buddy_prefs_t){.standby_light = 20, .idle_seconds = idle, .off_seconds = off,
        .active_light = 100, .auto_rotate = true,
        .home_cards = {BUDDY_CARD_PC, BUDDY_CARD_HEADSET, BUDDY_CARD_GIT},
        .sound_volume = {[BUDDY_SOUND_APPROVAL] = 60, [BUDDY_SOUND_FINISHED] = 60, [BUDDY_SOUND_TICK] = 30},
        .stack_slot = BUDDY_STACK_NONE};
}

bool buddy_home_cards_valid(const uint8_t cards[BUDDY_HOME_SLOT_COUNT])
{
    unsigned seen = 0;
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        if (cards[i] >= BUDDY_CARD_COUNT || (seen & (1u << cards[i]))) return false;
        seen |= 1u << cards[i];
    }
    return true;
}

bool buddy_home_cards_assign(uint8_t cards[BUDDY_HOME_SLOT_COUNT], unsigned slot, buddy_card_id_t card)
{
    if (slot >= BUDDY_HOME_SLOT_COUNT || (unsigned)card >= BUDDY_CARD_COUNT || cards[slot] == card) return false;
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        if (cards[i] != card) continue;
        cards[i] = cards[slot];
        break;
    }
    cards[slot] = (uint8_t)card;
    return true;
}

static bool home_layout_valid(const buddy_prefs_t *prefs)
{
    if (!prefs || !buddy_home_cards_valid(prefs->home_cards) || prefs->stack_count > BUDDY_STACK_EXTRA_MAX) return false;
    if (prefs->stack_count ? prefs->stack_slot >= BUDDY_HOME_SLOT_COUNT : prefs->stack_slot != BUDDY_STACK_NONE) return false;

    unsigned seen = 0;
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) seen |= 1u << prefs->home_cards[i];
    for (unsigned i = 0; i < BUDDY_STACK_EXTRA_MAX; ++i) {
        const unsigned id = prefs->stack_cards[i];
        if (i >= prefs->stack_count) {
            if (id != 0) return false;
        } else {
            if (id >= BUDDY_CARD_COUNT || (seen & (1u << id))) return false;
            seen |= 1u << id;
        }
    }
    return true;
}

unsigned buddy_home_slot_count(const buddy_prefs_t *prefs, unsigned slot)
{
    if (!prefs || slot >= BUDDY_HOME_SLOT_COUNT) return 0;
    if (slot == prefs->stack_slot && prefs->stack_count <= BUDDY_STACK_EXTRA_MAX) return 1u + prefs->stack_count;
    return 1;
}

buddy_card_id_t buddy_home_slot_card(const buddy_prefs_t *prefs, unsigned slot, unsigned item)
{
    if (item >= buddy_home_slot_count(prefs, slot)) return BUDDY_CARD_COUNT;
    const uint8_t id = item == 0 ? prefs->home_cards[slot] : prefs->stack_cards[item - 1];
    return id < BUDDY_CARD_COUNT ? (buddy_card_id_t)id : BUDDY_CARD_COUNT;
}

bool buddy_home_stack_add(buddy_prefs_t *prefs, unsigned slot, buddy_card_id_t id)
{
    if (slot >= BUDDY_HOME_SLOT_COUNT || (unsigned)id >= BUDDY_CARD_COUNT || !home_layout_valid(prefs) ||
            prefs->stack_count == BUDDY_STACK_EXTRA_MAX ||
            (prefs->stack_slot != BUDDY_STACK_NONE && prefs->stack_slot != slot)) return false;
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        if (prefs->home_cards[i] == id) return false;
    }
    for (unsigned i = 0; i < prefs->stack_count; ++i) {
        if (prefs->stack_cards[i] == id) return false;
    }
    prefs->stack_slot = (uint8_t)slot;
    prefs->stack_cards[prefs->stack_count++] = (uint8_t)id;
    return true;
}

static uint8_t *home_slot_item(buddy_prefs_t *prefs, unsigned slot, unsigned item)
{
    return item == 0 ? &prefs->home_cards[slot] : &prefs->stack_cards[item - 1];
}

bool buddy_home_stack_move(buddy_prefs_t *prefs, unsigned slot, unsigned item, int delta)
{
    const unsigned count = buddy_home_slot_count(prefs, slot);
    if (count < 2 || item >= count || (delta != -1 && delta != 1) ||
            (delta == -1 && item == 0) || (delta == 1 && item + 1 >= count) || !home_layout_valid(prefs)) return false;

    uint8_t *from = home_slot_item(prefs, slot, item);
    uint8_t *to = home_slot_item(prefs, slot, delta == -1 ? item - 1 : item + 1);
    const uint8_t id = *from;
    *from = *to;
    *to = id;
    return true;
}

bool buddy_home_stack_remove(buddy_prefs_t *prefs, unsigned slot, unsigned item)
{
    const unsigned count = buddy_home_slot_count(prefs, slot);
    if (count < 2 || item >= count || !home_layout_valid(prefs)) return false;

    for (unsigned i = item; i + 1 < count; ++i) {
        *home_slot_item(prefs, slot, i) = *home_slot_item(prefs, slot, i + 1);
    }
    prefs->stack_cards[--prefs->stack_count] = 0;
    if (prefs->stack_count == 0) prefs->stack_slot = BUDDY_STACK_NONE;
    return true;
}

bool buddy_home_card_assign(buddy_prefs_t *prefs, unsigned slot, buddy_card_id_t id)
{
    if (!home_layout_valid(prefs)) return false;
    for (unsigned i = 0; i < prefs->stack_count; ++i) {
        if (prefs->stack_cards[i] == id) return false;
    }
    return buddy_home_cards_assign(prefs->home_cards, slot, id);
}

bool buddy_prefs_valid(buddy_prefs_t p)
{
    for (unsigned i = 0; i < BUDDY_SOUND_COUNT; ++i) {
        if (p.sound_volume[i] > BUDDY_VOLUME_MAX || p.sound_volume[i] % BUDDY_VOLUME_STEP != 0) return false;
    }
    const bool valid_rotation = p.rotation_degrees <= 270 && p.rotation_degrees % 90 == 0;
    return valid_rotation && home_layout_valid(&p) &&
           p.active_light >= 10 && p.active_light <= 100 && p.active_light % 10 == 0 &&
           p.standby_light >= 10 && p.standby_light <= 50 && p.standby_light % 10 == 0 &&
           (p.idle_seconds == 5 || p.idle_seconds == 30 || p.idle_seconds == 60 ||
            p.idle_seconds == 90 || p.idle_seconds == 120) &&
           (p.off_seconds == 10 || p.off_seconds == 60 || p.off_seconds == 180 ||
            p.off_seconds == 300 || p.off_seconds == 600);
}

buddy_power_t buddy_power_decode(uint8_t status1, uint8_t status2, int gauge)
{
    const bool present = (status1 & (1u << 3)) != 0;
    return (buddy_power_t){
        .valid = true,
        .present = present,
        .usb = (status1 & (1u << 5)) && !(status2 & (1u << 3)),
        .charging = present && (status2 >> 5) == 1,
        .percent = present && gauge >= 0 && gauge <= 100 ? gauge : -1,
    };
}
