#pragma once

// Optional switching of the macOS keyboard to standard F1-F12 keys while far2l's terminal is focused.
// The mode is system-wide, so it has to be dropped whenever far2l loses focus or its terminal.

#ifdef __APPLE__
void MacFKeysEnable();
void MacFKeysAttach(bool attached);
void MacFKeysFocus(bool focused);
void MacFKeysRestore(); // for use by shim process if far2l died without cleanup
#else
inline void MacFKeysEnable() {}
inline void MacFKeysAttach(bool) {}
inline void MacFKeysFocus(bool) {}
inline void MacFKeysRestore() {}
#endif

struct MacFKeysScope
{
	MacFKeysScope() { MacFKeysAttach(true); }
	~MacFKeysScope() { MacFKeysAttach(false); }

	MacFKeysScope(const MacFKeysScope &) = delete;
	MacFKeysScope &operator=(const MacFKeysScope &) = delete;
};
