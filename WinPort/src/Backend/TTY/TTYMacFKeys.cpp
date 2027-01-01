#ifdef __APPLE__
#include <stdio.h>
#include <mutex>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include "TTYMacFKeys.h"

static bool s_enabled = false; // set once at startup

static std::mutex s_mutex; // guards variables below and order of mode changes
static bool s_attached = false;
static bool s_active = false;

static bool UserPrefersFKeys()
{
	CFPropertyListRef value = CFPreferencesCopyValue(CFSTR("com.apple.keyboard.fnState"),
		kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
	if (!value) {
		return false;
	}
	const bool out = CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)value);
	CFRelease(value);
	return out;
}

static bool SetFKeysMode(bool fkeys)
{
	io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(kIOHIDSystemClass));
	io_connect_t connection = IO_OBJECT_NULL;
	kern_return_t kr = IOServiceOpen(service, mach_task_self(), kIOHIDParamConnectType, &connection);
	IOObjectRelease(service);

	if (kr == KERN_SUCCESS) {
		const int mode = fkeys ? 1 : 0;
		CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &mode);
		kr = IOHIDSetCFTypeParameter(connection, CFSTR(kIOHIDFKeyModeKey), value);
		CFRelease(value);
		IOServiceClose(connection);
	}
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "%s(%d): error 0x%x\n", __FUNCTION__, fkeys, kr);
	}
	return kr == KERN_SUCCESS;
}

void MacFKeysEnable()
{
	s_enabled = true;
}

static void ActivateLocked(bool active)
{
	if (s_enabled && s_active != active && SetFKeysMode(active || UserPrefersFKeys())) {
		s_active = active;
	}
}

void MacFKeysAttach(bool attached)
{
	std::lock_guard<std::mutex> lock(s_mutex);
	s_attached = attached;
	ActivateLocked(attached);
}

void MacFKeysFocus(bool focused)
{
	std::lock_guard<std::mutex> lock(s_mutex);
	if (s_attached) {
		ActivateLocked(focused);
	}
}

void MacFKeysRestore()
{
	if (s_enabled) {
		SetFKeysMode(UserPrefersFKeys());
	}
}
#endif
