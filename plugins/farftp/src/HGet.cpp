#include <all_far.h>

#include "Int.h"
#include <StagedFile.h>
#include <cerrno>
#ifdef __APPLE__
#include <sys/acl.h>
#endif

static bool ExportHost(FTPHost &host, const char *path, const struct stat *previous)
{
	// Supersede the approved directory entry, never follow a link to its target.
	if (previous && !S_ISREG(previous->st_mode) && !S_ISLNK(previous->st_mode))
		return false;

	std::string directory(path);
	const auto slash = directory.rfind('/');
	if (slash != std::string::npos) {
		directory.resize(slash);
		if (!DoCreateDirectory(directory.data()))
			return false;
	}

	const auto approved = previous ? ApprovedDestination::Version(*previous) : ApprovedDestination{};
	// A host export can contain account data. Keep the exporting user's
	// private file rather than importing another file's owner or access list.
	StageIO io;
	io.set_mode = [](int fd, mode_t) { return fchmod(fd, 0600); };
	io.copy_acl = [](int, int fd) { return fsync(fd); };
	io.set_owner = [](const char *name, uid_t, gid_t) {
		struct stat saved{};
		if (lstat(name, &saved) != 0)
			return -1;
		if (saved.st_uid == geteuid() && (saved.st_mode & 0777) == 0600)
			return 0;
		errno = EACCES;
		return -1;
	};

	StagedFile stage(path, approved, {}, io);
	if (!stage || !host.WriteINI(stage.Path().c_str()))
		return false;
	const int fd = open(stage.Path().c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return false;
	bool ready = fchmod(fd, 0600) == 0;
#ifdef __APPLE__
	// Darwin can inherit entries that are independent of the mode bits.
	acl_t empty = acl_init(0);
	ready = ready && empty && acl_set_fd_np(fd, empty, ACL_TYPE_EXTENDED) == 0;
	if (empty)
		acl_free(empty);
#endif
	ready = ready && fsync(fd) == 0;
	return close(fd) == 0 && ready && stage.Publish();
}

int FTP::GetHostFiles(struct PluginPanelItem *PanelItem, int ItemsNumber, int Move, String &DestPath,
		int OpMode)
{
	PROC(("FTP::GetHostFiles", "%d [%s] %s %08X", ItemsNumber, DestPath.c_str(), Move ? "MOVE" : "COPY",
			OpMode))
	InitDialogItem InitItems[] = {
			{DI_DOUBLEBOX, 3, 1, 72, 6, 0, 0, 0,                            0, NULL         },
			{DI_TEXT,      5, 2, 0,  0, 0, 0, 0,                            0, NULL         },
			{DI_EDIT,      5, 3, 70, 3, 0, 0, 0,                            0, NULL         },
			{DI_TEXT,      3, 4, 3,  4, 0, 0, DIF_BOXCOLOR | DIF_SEPARATOR, 0, NULL         },
			{DI_BUTTON,    0, 5, 0,  0, 0, 0, DIF_CENTERGROUP,              1, FMSG(MCopy)  },
			{DI_BUTTON,    0, 5, 0,  0, 0, 0, DIF_CENTERGROUP,              0, FMSG(MCancel)},
	};
	FarDialogItem DialogItems[ARRAYSIZE(InitItems)];
	FP_SizeItemList il;

	if (!IS_SILENT(OpMode)) {
		if (Move) {
			InitItems[0].Data = FMSG(MMoveHostTitle);
			InitItems[1].Data = FMSG(MMoveHostTo);
		} else {
			InitItems[0].Data = FMSG(MCopyHostTitle);
			InitItems[1].Data = FMSG(MCopyHostTo);
		}

		InitDialogItems(InitItems, DialogItems, ARRAYSIZE(DialogItems));
		StrCpy(DialogItems[2].Data, DestPath.c_str(), sizeof(DialogItems[2].Data));
		int AskCode = FDialog(76, 8, "FTPCmd", DialogItems, ARRAYSIZE(DialogItems));

		if (AskCode != 4)
			return -1;

		DestPath = DialogItems[2].Data;
	}

	if (!DestPath.Length())
		return -1;

	if (!ExpandList(PanelItem, ItemsNumber, &il, TRUE))
		return 0;

	int OverwriteAll = FALSE, SkipAll = FALSE, Rename = FALSE;
	bool skipped = false, exported = false;
	int n;
	FTPHost *p;
	FTPHost h;
	char CheckKey[sizeof(HostsPath) + 1];
	char DestName[sizeof(HostsPath) + 1];

	if (DestPath.Cmp("..")) {
		if (*HostsPath == 0)
			return 0;
		else {
			StrCpy(CheckKey, HostsPath, sizeof(CheckKey));
			char *m = strrchr(CheckKey, '/');

			if (m)
				m[1] = 0;
			else
				CheckKey[0] = 0;

			Rename = TRUE;
		}
	} else {
		StrCpy(CheckKey, DestPath.c_str(), ARRAYSIZE(CheckKey));

		if (strchr(DestPath.c_str(), '/') != NULL && !FP_CheckRegKey(CheckKey)) {
			Rename = TRUE;
		} else if (FP_GetRegKey(CheckKey, "Folder", 0)) {
			AddEndSlash(CheckKey, '/', ARRAYSIZE(CheckKey));
			Rename = TRUE;
		}
	}

	AddEndSlash(DestPath, '/');

	// Rename
	if (Rename) {
		for (n = 0; n < il.Count(); n++) {
			p = FTPHost::Convert(&il.List[n]);

			if (!p)
				continue;

			// Check for folders
			if (p->Folder) {
				SayMsg(FMSG(MCanNotMoveFolder));
				return FALSE;
			}

			h.Assign(p);
			h.RegKey[0] = 0;

			if (!h.Write(CheckKey))
				return FALSE;

			if (Move && !p->Folder) {
				RegWipeScope reg_wipe_scope;
				if (!FP_DeleteRegKey(p->RegKey))
					return FALSE;

				if (n < ItemsNumber)
					PanelItem[n].Flags&= ~PPIF_SELECTED;
			}
		}
	}		// Rename
	else

		// INI
		for (n = 0; n < il.Count(); n++) {
			if (CheckForEsc(FALSE))
				return -1;
			p = FTPHost::Convert(&il.List[n]);
			if (!p) {
				// ExpandList clears the host tag on directory containers.
				if (!(il.List[n].FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
					skipped = true;
				continue;
			}
			if (p->Folder)
				continue;

			p->MkINIFile(DestName, HostsPath, DestPath.c_str());
			struct stat s{};
			const bool dest_exists = lstat(DestName, &s) == 0;
			const bool can_write = dest_exists || errno == ENOENT;

			if (!IS_SILENT(OpMode) && !OverwriteAll && dest_exists) {
				if (SkipAll)
					continue;

				LPCSTR MsgItems[] = {FMSG(Move ? MMoveHostTitle : MCopyHostTitle),
						FMSG(MAlreadyExist),	// FMSG(IS_FLAG(DestAttr,FILE_ATTRIBUTE_READONLY) ? MAlreadyExistRO : MAlreadyExist),
						DestName,
						/*0*/ FMSG(MOverwrite),
						/*1*/ FMSG(MOverwriteAll),
						/*2*/ FMSG(MCopySkip),
						/*3*/ FMSG(MCopySkipAll),
						/*4*/ FMSG(MCopyCancel)};
				int MsgCode = FMessage(FMSG_WARNING, NULL, MsgItems, ARRAYSIZE(MsgItems), 5);

				switch (MsgCode) {
					case 1:
						OverwriteAll = TRUE;
						break;
					case 3:
						SkipAll = TRUE;
						[[fallthrough]];
					case 2:
						skipped = true;
						continue;
					case -1:
					case 4:
						return (-1);
				}
			}

			if (!can_write || !ExportHost(*p, DestName, dest_exists ? &s : nullptr)) {
				LPCSTR MsgItems[] = {FMSG(MError), FMSG(MCannotCopyHost), DestName, FMSG(MOk)};
				FMessage(FMSG_WARNING | FMSG_DOWN | FMSG_ERRORTYPE, NULL, MsgItems, ARRAYSIZE(MsgItems), 1);
				return (0);
			}
			exported = true;
			if (Move) {
				RegWipeScope reg_wipe_scope;
				if (!FP_DeleteRegKey(p->RegKey))
					return FALSE;
			}
		}	// INI

	// RegDeleteKey removes a folder's values before it can report remaining children.
	if (!Rename && (skipped || !exported))
		return FALSE;

	if (Move)
		for (n = il.Count() - 1; n >= 0; n--) {
			if (CheckForEsc(FALSE))
				return -1;

			p = FTPHost::Convert(&il.List[n]);

			if (p && p->Folder) {
				RegWipeScope reg_wipe_scope;
				if (!FP_DeleteRegKey(p->RegKey))
					return FALSE;

				if (n < ItemsNumber)
					PanelItem[n].Flags&= ~PPIF_SELECTED;
			}
		}

	return 1;
}
