#ifndef __FISH_UI_H__
#define __FISH_UI_H__
// Fish UI: built-in theme (boot animation, icons, submenus, battery, loading fish).
// Enabled per board with -DFISH_UI. Every function is only called behind that flag.
#ifdef FISH_UI
#include <globals.h>
#include <vector>

void fishBegin();                    // after the config is loaded: switch old colors over to the fish ones
extern bool fishScreenHeld;          // true while starting: the backlight has to stay off
void fishScreenOn(bool clear = true); // turns the backlight on
void fishBoot();                     // line comes down, lights the logo up, sonar ping plays with it
bool fishDrawIcon(const char *name); // main menu icon, false if there is none (or no room for it)
void fishDrawSubmenu(int index, std::vector<Option> &options, const char *title);
void fishFrame(int x, int y, int w, int h, uint16_t color, uint16_t bg); // shaky hand-drawn border
void fishCursor(int x, int y, uint16_t color, uint16_t bg);              // 24x14 fish, looks right
void fishBadge(int x, int y, uint16_t bg);                               // 34x20 fish with alpha
void fishBattery(int bat, bool charging);
void fishTick();                               // call often from the main menu: battery bubbles
// Loading screens: the fish swims along a line
void fishProgress(int progress, int total, const String &text);
void fishBusy(const String &text); // for waits of unknown length

void fishInstallAssets();            // writes the attack fish to storage at boot
bool fishIsAttackText(const String &text); // true for "Spamming..", "Deauthing.." and the like
void fishAttack(const String &text, int ms = 1600); // plays the scheming "67" fish
#endif
#endif
