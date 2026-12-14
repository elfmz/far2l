#pragma once

#include <dirent.h>

namespace Sudo
{
	// A stream opened by the sudo helper only has a placeholder DIR on the client.
	int LocalDirFd(DIR *dir);
}
