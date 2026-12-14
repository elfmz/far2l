mydir=WorkDir()
profile=mydir + "/profile"
left=mydir + "/left"
left_sub1=mydir + "/left/sub1"
left_sub2=mydir + "/left/sub2"
right=mydir + "/right"
MkdirsAll([profile, left, left_sub1, left_sub2, right], 0700)

left_files = [left + "/file1", left + "/file2", left + "/file3"]
left_sub_files = [left + "/sub1/aaa", left + "/sub1/bbb", left + "/sub1/ccc", left + "/sub2/ddd"]
Mkfiles(left_files, 0666, 0, 1024)
Mkfiles(left_sub_files, 0752, 10 * 1024 * 1024, 20 * 1024 * 1024)

left_items = [left + "/file1", left + "/file2", left + "/file3", left + "/sub1", left + "/sub2"]
right_items = [right + "/file1", right + "/file2", right + "/file3", right + "/sub1", right + "/sub2"]
left_hash = HashPathes(left_items, true, true, true, true, true)
left_tree = HashPath(left, false, true, true, true, false)

StartApp(["--tty", "--nodetect", "--mortal", "-u", profile, "-cd", left, "-cd", right]);
ExpectString("Help - FAR2L");
TypeEscape()
ExpectString("OSC52");

status = AppStatus();

TypeEscape()
TypeDown()
TypeIns()
TypeIns()
TypeIns()
TypeIns()
TypeIns()
TypeFKey(6)
ExpectString("════ Rename/Move ═════")
TypeEnter()
ExpectString("sub2", status.Width / 2, 0, 0, 12, 60000)
Sync(60000)

if (HashPathes(right_items, true, true, true, true, true) != left_hash ||
		HashPath(right, false, true, true, true, false) != left_tree) {
	Panic("Destination tree differs from the original source")
}
if (ReadDir(left).length != 0) {
	Panic("Some source files still existing!")
}

TypeFKey(10)
//TTYWrite("\x1b[21~");
ExpectString("Do you want to quit FAR?")
//TTYWrite("\r\n");
TypeEnter()
ExpectAppExit(0)

function checkMoveResume(caseName, destBytes, shouldMove) {
	var case_root = mydir + "/" + caseName
	var case_left = case_root + "/left"
	var case_right = case_root + "/right"
	var case_profile = case_root + "/profile"
	MkdirsAll([case_left, case_right, case_profile], 0700)
	var source = case_left + "/resume.dat"
	var destination = case_right + "/resume.dat"
	WriteFile(source, [1, 2, 3, 4], 0600)
	WriteFile(destination, destBytes, 0600)
	var expected = HashPath(source, true, false, false, false, false)
	var old_dest = HashPath(destination, true, false, false, false, false)

	var screen = StartApp(["--tty", "--nodetect", "--mortal", "-u", case_profile,
		"-cd", case_left, "-cd", case_right])
	ExpectString("Help - FAR2L")
	TypeEscape()
	ExpectString("OSC52")
	TypeEscape()
	TypeDown()
	TypeFKey(6)
	ExpectString("════ Rename/Move ═════")
	TypeEnter()
	ExpectString("Resume")
	TypeRight(5)
	TypeEnter()
	if (shouldMove) {
		ExpectNoString("resume.dat", 0, 0, screen.Width / 2, 12)
		Sync(10000)
		if (Exists(source) || HashPath(destination, true, false, false, false, false) != expected)
			Panic("Move Resume did not complete a matching prefix")
	} else {
		ExpectString("Cannot move")
		TypeEscape()
		if (HashPath(source, true, false, false, false, false) != expected ||
				HashPath(destination, true, false, false, false, false) != old_dest)
			Panic("Failed Move Resume changed the source or destination")
	}

	TypeFKey(10)
	ExpectString("Do you want to quit FAR?")
	TypeEnter()
	ExpectAppExit(0)
}

checkMoveResume("resume-prefix", [1, 2], true)
checkMoveResume("resume-complete", [1, 2, 3, 4], true)
checkMoveResume("resume-mismatch", [4, 3, 2, 1], false)
checkMoveResume("resume-oversized", [1, 2, 3, 4, 5], false)
0;
