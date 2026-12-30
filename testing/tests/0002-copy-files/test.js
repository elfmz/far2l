mydir=WorkDir()
profile=mydir + "/profile"
left=mydir + "/left"
left_sub1=mydir + "/left/sub1"
left_sub2=mydir + "/left/sub2"
right=mydir + "/right"
MkdirsAll([profile, left, left_sub1, left_sub2, right], 0700)

function treeHash(path) {
	return HashPath(path, true, true, true, false, false)
}

hash_left = mydir + "/hash-left"
hash_right = mydir + "/hash-right"
for (i = 0; i < 2; ++i) {
	hash_root = i == 0 ? hash_left : hash_right
	MkdirsAll([hash_root + "/nested", hash_root + "/empty"], 0700)
	WriteFile(hash_root + "/nested/file", [1, 2, 3], 0600)
	Symlink("nested/file", hash_root + "/link")
}
expected_hash = treeHash(hash_left)
if (treeHash(hash_right) != expected_hash)
	Panic("Identical trees at different paths must hash equally")
WriteFile(hash_right + "/nested/file", [1, 2, 4], 0600)
if (treeHash(hash_right) == expected_hash)
	Panic("Tree hash missed a changed byte in a nested file")
WriteFile(hash_right + "/nested/file", [1, 2, 3], 0600)
Remove(hash_right + "/empty")
if (treeHash(hash_right) == expected_hash)
	Panic("Tree hash missed a removed empty directory")
Mkdir(hash_right + "/empty", 0700)
Remove(hash_right + "/link")
Symlink("missing-target", hash_right + "/link")
if (treeHash(hash_right) == expected_hash)
	Panic("Tree hash missed a changed symlink target")
BeCalm()
bad_hash = HashPath(hash_right + "/link", true, true, false, false, false)
hash_error = Inspect()
BePanic()
if (bad_hash != "" || hash_error == "")
	Panic("Tree hash failed to report an I/O error")

left_files = [left + "/file1", left + "/file2", left + "/file3"]
left_sub_files = [left + "/sub1/aaa", left + "/sub1/bbb", left + "/sub1/ccc", left + "/sub2/ddd"]
Mkfiles(left_files, 0666, 0, 1024)
Mkfiles(left_sub_files, 0752, 10 * 1024 * 1024, 20 * 1024 * 1024)

items = ["/file1", "/file2", "/file3", "/sub1", "/sub2"]
left_items = items.map(function (name) { return left + name })
right_items = items.map(function (name) { return right + name })
left_hash = HashPathes(left_items, true, true, true, true, true)
left_tree = HashPath(left, false, true, true, true, false)

StartApp(["--tty", "--nodetect", "--mortal", "-u", profile, "-cd", left, "-cd", right]);
ExpectString("Help - FAR2L");
Snapshot("start")
TypeEscape()
ExpectString("OSC52");
TypeEscape()

status = AppStatus();

TypeDown()
TypeIns()
TypeIns()
TypeIns()
TypeIns()
TypeIns()
TypeFKey(5)
ExpectString("════ Copy ═════")
TypeEnter()
ExpectString("sub2", status.Width / 2, 0, 0, 12, 60000)
Sync(60000)

if (HashPathes(right_items, true, true, true, true, true) != left_hash ||
		HashPath(right, false, true, true, true, false) != left_tree) {
	Panic("Destination tree differs from the original source")
}

recent_left_hash = HashPathes(left_items, true, true, true, true, true)
if (left_hash != recent_left_hash || HashPath(left, false, true, true, true, false) != left_tree) {
	Log("Lhash: " + left_hash + " -> " + recent_left_hash)
	Panic("Source files had changed!")
}

TypeFKey(10)
ExpectString("Do you want to quit FAR?")
TypeEnter()
ExpectAppExit(0)
0;
