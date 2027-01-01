#pragma once

// Optional switching of the macOS keyboard to standard F1-F12 keys while far2l's terminal is focused.
// The mode is system-wide, so it has to be dropped whenever far2l loses focus or its terminal.

#ifdef __APPLE__
void MacFKeysEnable();
void MacFKeysActivate(bool active);
#else
inline void MacFKeysEnable() {}
inline void MacFKeysActivate(bool) {}
#endif

struct MacFKeysScope
{
	MacFKeysScope() { MacFKeysActivate(true); }
	~MacFKeysScope() { MacFKeysActivate(false); }

	MacFKeysScope(const MacFKeysScope &) = delete;
	MacFKeysScope &operator=(const MacFKeysScope &) = delete;
};
