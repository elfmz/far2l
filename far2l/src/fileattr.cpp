/*
fileattr.cpp

Работа с атрибутами файлов
*/
/*
Copyright (c) 1996 Eugene Roshal
Copyright (c) 2000 Far Group
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the authors may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "headers.hpp"

#include "fileattr.hpp"
#include "lang.hpp"
#include "message.hpp"
#include "pathmix.hpp"
#include "fileowner.hpp"

#ifdef __APPLE__
#include <Availability.h>
#endif

int ESetFileMode(const wchar_t *Name, DWORD Mode, int SkipMode)
{
	const std::string &mb_name = Wide2MB(Name);

	for (;;) {
		if (sdc_chmod(mb_name.c_str(), Mode) == 0)
			break;

		int Code;

		if (SkipMode != SETATTR_RET_UNKNOWN)
			Code = SkipMode;
		else
			Code = Message(MSG_WARNING | MSG_ERRORTYPE, 4, Msg::Error, Msg::SetAttrCannotFor, Name,
					Msg::HRetry, Msg::HSkip, Msg::HSkipAll, Msg::HCancel);

		switch (Code) {
			case -2:
			case -1:
			case 1:
				return SETATTR_RET_SKIP;
			case 2:
				return SETATTR_RET_SKIPALL;
			case 3:
				return SETATTR_RET_ERROR;
		}
	}

	return SETATTR_RET_OK;
}

int ESetFileTime(const wchar_t *Name, FILETIME *AccessTime, FILETIME *ModifyTime, DWORD FileAttr,
		int SkipMode)
{
	if (!AccessTime && !ModifyTime)
		return SETATTR_RET_OK;

	const std::string &mb_name = Wide2MB(Name);
	struct timespec access{}, modification{};
	if (AccessTime)
		WINPORT(FileTime_Win32ToUnix)(AccessTime, &access);
	if (ModifyTime)
		WINPORT(FileTime_Win32ToUnix)(ModifyTime, &modification);

	for (;;) {
#if defined(UTIME_OMIT) && (!defined(__APPLE__) \
		|| (defined(MAC_OS_X_VERSION_10_13) && MAC_OS_X_VERSION_MAX_ALLOWED >= MAC_OS_X_VERSION_10_13))
		const struct timespec omit{0, UTIME_OMIT};
		const struct timespec times[2] = {AccessTime ? access : omit, ModifyTime ? modification : omit};
		if (sdc_utimens(mb_name.c_str(), times) == 0)
			break;
#else
		struct stat current{};
		// If one field is unchanged, read it again on retry. An unsuccessful
		// stat must never turn that field into the Unix epoch.
		if ((AccessTime && ModifyTime) || sdc_stat(mb_name.c_str(), &current) == 0) {
			const struct timespec times[2] = {AccessTime ? access : current.st_atim,
					ModifyTime ? modification : current.st_mtim};
			if (sdc_utimens(mb_name.c_str(), times) == 0)
				break;
		}
#endif

		int Code;

		if (SkipMode != SETATTR_RET_UNKNOWN)
			Code = SkipMode;
		else
			Code = Message(MSG_WARNING | MSG_ERRORTYPE, 4, Msg::Error, Msg::SetAttrTimeCannotFor, Name,
					Msg::HRetry,	// BUGBUG
					Msg::HSkip, Msg::HSkipAll, Msg::HCancel);

		switch (Code) {
			case -2:
			case -1:
			case 3:
				return SETATTR_RET_ERROR;
			case 2:
				return SETATTR_RET_SKIPALL;
			case 1:
				return SETATTR_RET_SKIP;
		}
	}

	return SETATTR_RET_OK;
}

int ESetFileOwner(LPCWSTR Name, LPCWSTR Owner, int SkipMode, FileOwnershipCache *Cache)
{
	const auto path = Wide2MB(Name);
	std::optional<uid_t> local;
	auto &id = Cache ? Cache->owner : local;
	int Ret = SETATTR_RET_OK;
	for (;;) {
		if (!id)
			id = OwnerIDByName(Owner);
		if (id && sdc_chown(path.c_str(), *id, -1) == 0)
			break;
		int Code;
		if (SkipMode != SETATTR_RET_UNKNOWN)
			Code = SkipMode;
		else
			Code = Message(MSG_WARNING | MSG_ERRORTYPE, 4, Msg::Error, Msg::SetAttrOwnerCannotFor, Name,
					Msg::HRetry, Msg::HSkip, Msg::HSkipAll, Msg::HCancel);

		if (Code == 1 || Code < 0) {
			Ret = SETATTR_RET_SKIP;
			break;
		} else if (Code == 2) {
			Ret = SETATTR_RET_SKIPALL;
			break;
		} else if (Code == 3) {
			Ret = SETATTR_RET_ERROR;
			break;
		}
	}
	return Ret;
}

int ESetFileGroup(LPCWSTR Name, LPCWSTR Group, int SkipMode, FileOwnershipCache *Cache)
{
	const auto path = Wide2MB(Name);
	std::optional<gid_t> local;
	auto &id = Cache ? Cache->group : local;
	int Ret = SETATTR_RET_OK;
	for (;;) {
		if (!id)
			id = GroupIDByName(Group);
		if (id && sdc_chown(path.c_str(), -1, *id) == 0)
			break;
		int Code;
		if (SkipMode != SETATTR_RET_UNKNOWN)
			Code = SkipMode;
		else
			Code = Message(MSG_WARNING | MSG_ERRORTYPE, 4, Msg::Error, Msg::SetAttrGroupCannotFor, Name,
					Msg::HRetry, Msg::HSkip, Msg::HSkipAll, Msg::HCancel);

		if (Code == 1 || Code < 0) {
			Ret = SETATTR_RET_SKIP;
			break;
		} else if (Code == 2) {
			Ret = SETATTR_RET_SKIPALL;
			break;
		} else if (Code == 3) {
			Ret = SETATTR_RET_ERROR;
			break;
		}
	}
	return Ret;
}
