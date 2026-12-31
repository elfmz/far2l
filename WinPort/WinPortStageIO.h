#pragma once
#include <StagedFile.h>
#include <RandomString.h>
#include "sudo.h"

// Retain WinPort's configured permission prompts for interactive plugin saves.
inline StageIO WinPortStageIO()
{
	StageIO io;
	io.open_file = [](const char *path, int flags, unsigned mode) { return sdc_open(path, flags, mode); };
	io.stat_entry = sdc_lstat;
	io.resolve = sdc_realpath;
	io.copy_acl = sdc_copy_access_acl;
	io.rename_entry = sdc_rename;
	io.link_entry = sdc_link;
	io.unlink_entry = sdc_unlink;
	io.remove_dir = sdc_rmdir;
	io.set_owner = sdc_lchown;
	io.set_mode = sdc_fchmod;
	io.make_private_dir = [](std::string &path) {
		path.resize(path.size() - 6);
		RandomStringAppend(path, 6, 6, RNDF_ALNUM);
		return sdc_mkdir(path.c_str(), 0700) == 0;
	};
	return io;
}
