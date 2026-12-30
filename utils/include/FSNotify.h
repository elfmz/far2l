#pragma once
#include <string>

struct IFSNotify
{
	virtual ~IFSNotify() {};
	virtual bool Check() const noexcept = 0;
	// Clear queued changes before scanning, provided this watch still covers the path.
	virtual bool Reset() noexcept { return false; }
};

enum FSNotifyWhat
{
	FSNW_NAMES,
	FSNW_NAMES_AND_STATS
};

IFSNotify *IFSNotify_Create(const std::string &pathname, bool watch_subtree, FSNotifyWhat what);
