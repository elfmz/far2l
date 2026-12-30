#pragma once
#include "utils.h"
#include "WinCompat.h"
#include "ExecAsync.h"
#include <atomic>
#include <string>

enum class ImageOpResult;

class ToolExec : public ExecAsync
{
	std::atomic<bool> _exited{false};
	const std::atomic<bool> *_cancel{nullptr};

	void KillAndWait();

public:
	ToolExec(const std::atomic<bool> *cancel);
	void ErrorDialog(const char *pkg, int err);
	void InfoDialog(const char *pkg);
	bool ProgressDialog(const std::string &file, const std::string &size_str, const char *pkg, const std::string &info);
	static VOID sCallback(VOID *Context);
	ImageOpResult FN_PRINTF_ARGS(5) Run(const std::string &file, const std::string &size_str, const char *pkg, const char *info_fmt, ...);
	virtual void *ThreadProc();
};
