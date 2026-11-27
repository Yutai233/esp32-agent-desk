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
        .sound_volume = {[BUDDY_SOUND_APPROVAL] = 60, [BUDDY_SOUND_FINISHED] = 60, [BUDDY_SOUND_TICK] = 30}};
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

bool buddy_prefs_valid(buddy_prefs_t p)
{
    for (unsigned i = 0; i < BUDDY_SOUND_COUNT; ++i) {
        if (p.sound_volume[i] > BUDDY_VOLUME_MAX || p.sound_volume[i] % BUDDY_VOLUME_STEP != 0) return false;
    }
    const bool valid_rotation = p.rotation_degrees <= 270 && p.rotation_degrees % 90 == 0;
    return valid_rotation && buddy_home_cards_valid(p.home_cards) &&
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
