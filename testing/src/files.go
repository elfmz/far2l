package main

import (
	"log"
	"os"
	"fmt"
	"time"
	"io"
	"io/fs"
	"bufio"
	"math/rand"
	"hash"
	"crypto/sha256"
	"path/filepath"
)

func aux_Chmod(name string, mode os.FileMode) bool {
	performAutoSync()
	return assertNoError(os.Chmod(name, mode))
}

func aux_Chown(name string, uid, gid int) bool {
	performAutoSync()
	return assertNoError(os.Chown(name, uid, gid))
}

func aux_Chtimes(name string, atime time.Time, mtime time.Time) bool {
	performAutoSync()
	return assertNoError(os.Chtimes(name, atime, mtime))
}

func aux_Mkdir(name string, perm os.FileMode) bool {
	performAutoSync()
	return assertNoError(os.Mkdir(name, perm))
}

func aux_MkdirTemp(dir, pattern string) string {
	performAutoSync()
	out, err:= os.MkdirTemp(dir, pattern)
	if !assertNoError(err) {
		return ""
	}
	return out
}

func aux_Remove(name string) bool {
	performAutoSync()
	return assertNoError(os.Remove(name))
}

func aux_RemoveAll(name string) bool {
	performAutoSync()
	return assertNoError(os.RemoveAll(name))
}

func aux_Rename(oldpath, newpath string) bool {
	performAutoSync()
	return assertNoError(os.Rename(oldpath, newpath))
}

func aux_ReadFile(name string) []byte {
	performAutoSync()
	out, err:= os.ReadFile(name)
	if !assertNoError(err) {
		return []byte{}
	}
	return out
}

func aux_WriteFile(name string, data []byte, perm os.FileMode) bool {
	performAutoSync()
	return assertNoError(os.WriteFile(name, data, perm))
}

func aux_Truncate(name string, size int64) bool {
	performAutoSync()
	return assertNoError(os.Truncate(name, size))
}

func aux_ReadDir(name string) []os.DirEntry {
	performAutoSync()
	out, err := os.ReadDir(name)
	if !assertNoError(err) {
		return []os.DirEntry{}
	}
	return out
}

func aux_Symlink(oldname, newname string) bool {
	performAutoSync()
	return assertNoError(os.Symlink(oldname, newname))
}

func aux_Readlink(name string) string {
	performAutoSync()
	out, err:= os.Readlink(name)
	if !assertNoError(err) {
		return ""
	}
	return out
}

func aux_MkdirAll(path string, perm os.FileMode) bool {
	performAutoSync()
	return assertNoError(os.MkdirAll(path, perm))
}

func aux_MkdirsAll(pathes []string, perm os.FileMode) bool {
	performAutoSync()
	out:= true
	for _, path := range pathes {
		if !aux_MkdirAll(path, perm) {
			out = false
		}
	}
	return out
}


type LimitedRandomReader struct {
    remain uint64
}

func (r *LimitedRandomReader) Read(p []byte) (n int, err error) {
    if r.remain == 0 {
        return 0, io.EOF
    }
	piece := len(p)
	if piece == 0 {
		return 0, nil
	}
	if uint64(piece) > r.remain {
		piece = int(r.remain)
	}
	piece, err = rand.Read(p[0 : piece])
	if err == nil {
		if uint64(piece) < r.remain {
			r.remain -= uint64(piece)
		} else {
			r.remain = 0
		}
	}
    return piece, err
}

func aux_Mkfile(path string, mode os.FileMode, min_size uint64, max_size uint64) bool {
	performAutoSync()
	f, err := os.OpenFile(path, os.O_WRONLY | os.O_CREATE | os.O_TRUNC, mode)
	if err != nil {
		setErrorString(fmt.Sprintf("Error %v creating %v", err, path))
		return false
	}
	defer f.Close()

	lrr := LimitedRandomReader {
		remain : min_size,
	}
	if max_size > min_size {
		lrr.remain+= rand.Uint64() % (max_size - min_size)
	}

	_, err = io.Copy(f, &lrr)
	if err != nil {
		setErrorString(fmt.Sprintf("Error %v writing %v", err, path))
		return false
	}

	return true
}

func aux_Mkfiles(pathes []string, mode os.FileMode, min_size uint64, max_size uint64) bool {
	out:= true
	for _, path := range pathes {
		if !aux_Mkfile(path, mode, min_size, max_size) {
			out = false
		}
	}
	return out
}

type hashOptions struct {
	data, name, link, mode, times bool
}

func hashField(h hash.Hash, value string) {
	fmt.Fprintf(h, "%d:", len(value))
	io.WriteString(h, value)
}

func hashFileData(h hash.Hash, path string) error {
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()

	content := sha256.New()
	if _, err := io.Copy(content, f); err != nil {
		return err
	}
	hashField(h, string(content.Sum(nil)))
	return nil
}

func hashObject(h hash.Hash, path, relative string, opt hashOptions) error {
	var fi fs.FileInfo
	var err error
	if opt.link {
		fi, err = os.Lstat(path)
	} else {
		fi, err = os.Stat(path)
	}
	if err != nil {
		return err
	}
	hashField(h, fi.Mode().Type().String())
	if opt.name {
		hashField(h, filepath.ToSlash(relative))
	}
	if opt.mode {
		hashField(h, fi.Mode().String())
	}
	if opt.times {
		hashField(h, fi.ModTime().UTC().Truncate(time.Second).Format(time.RFC3339))
	}
	if opt.data && fi.Mode()&fs.ModeSymlink != 0 {
		target, err := os.Readlink(path)
		if err != nil {
			return err
		}
		hashField(h, target)
	}
	if opt.data && fi.Mode().IsRegular() {
		return hashFileData(h, path)
	}
	return nil
}

func hashPaths(paths []string, opt hashOptions) (string, error) {
	h := sha256.New()
	for _, root := range paths {
		hashField(h, "root")
		err := filepath.WalkDir(root, func(path string, _ fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			relative, err := filepath.Rel(root, path)
			if err != nil {
				return err
			}
			hashField(h, "entry")
			return hashObject(h, path, relative, opt)
		})
		if err != nil {
			return "", err
		}
	}
	return fmt.Sprintf("%x", h.Sum(nil)), nil
}

func aux_CheckFilesDataSame(path1, path2 string) bool {
	hash1 := aux_HashPath(path1, true, false, false, false, false)
	if hash1 == "" {
		return false
	}
	hash2 := aux_HashPath(path2, true, false, false, false, false)
	if hash2 == "" {
		return false
	}
	if (hash1 != hash2) {
		setErrorString("Files data differs: " + path1 + ":" + hash1 + " vs " + path2 + ":" + hash2)
		return false
	}
	log.Println("Files are same: " + path1 + " vs " + path2 + " " + hash2)
	return true
}

func aux_HashPath(path string, hash_data bool, hash_name bool, hash_link bool, hash_mode bool, hash_times bool) string {
	return aux_HashPathes([]string{path}, hash_data, hash_name, hash_link, hash_mode, hash_times)
}

func aux_HashPathes(pathes []string, hash_data bool, hash_name bool, hash_link bool, hash_mode bool, hash_times bool) string {
	performAutoSync()
	result, err := hashPaths(pathes, hashOptions{
		data: hash_data, name: hash_name, link: hash_link, mode: hash_mode, times: hash_times,
	})
	if err != nil {
		setErrorString(err.Error())
	}
	return result
}

func aux_Exists(path string) bool {
	performAutoSync()
	_, err := os.Lstat(path)
	return err == nil
}

func aux_CountExisting(pathes []string) int {
	performAutoSync()
	out:= 0
	for _, path := range pathes {
		if aux_Exists(path) {
			out++
		}
	}
	return out
}


func aux_SaveTextFile(fpath string, lines []string) {
	performAutoSync()
	file, err := os.Create(fpath)
	if err != nil {
		setErrorString(err.Error())
		return 
	}
    defer file.Close()

	for _, line := range lines {
		_, err := file.WriteString(line + "\n")
		if err != nil {
			log.Fatal(err)
		}
	}
}



func aux_LoadTextFile(fpath string) []string {
    var lines []string
	file, err := os.Open(fpath)
	if err != nil {
		setErrorString(err.Error())
		return lines
	}
    defer file.Close()

    scanner := bufio.NewScanner(file)
    for scanner.Scan() {
        lines = append(lines, scanner.Text())
    }
    return lines
}
