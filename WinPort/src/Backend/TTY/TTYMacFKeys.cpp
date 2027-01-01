#ifdef __APPLE__
#include <stdio.h>
#include <atomic>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include "TTYMacFKeys.h"

static std::atomic<bool> s_enabled{false};
static std::atomic<bool> s_active{false};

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

static void SetFKeysMode(bool fkeys)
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
}

void MacFKeysEnable()
{
	s_enabled = true;
}

void MacFKeysActivate(bool active)
{
	if (s_enabled && s_active.exchange(active) != active) {
		SetFKeysMode(active || UserPrefersFKeys());
	}
}
#endif
