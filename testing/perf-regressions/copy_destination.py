from common import check

check('Core copy preserves hard links and keeps an existing destination until publication', r'''
#include <fcntl.h>
#include <cassert>
#include <unistd.h>
#include <cerrno>
#include <sys/stat.h>
static bool fixedMode=false;
static bool fixedOwner=false;
static int tryStatAt(int parent,const char* name,struct stat* st,int flags){
    const int result=fstatat(parent,name,st,flags);
    if(!result && fixedOwner && S_ISDIR(st->st_mode)){
        fixedOwner=false;
        st->st_uid=geteuid()==0 ? 1 : 0;
    }
    return result;
}
static int tryMkdirAt(int parent,const char* name,mode_t mode){
    int result=mkdirat(parent,name,mode);
    if(!result && fixedMode){
        fixedMode=false;
        return fchmodat(parent,name,0755,0);
    }
    return result;
}
static bool noLinks=false;
static bool competingTarget=false;
static int failDirectory=0;
template<typename... Args>
static int tryOpenAt(int parent,const char* name,int flags,Args... args){
    if(failDirectory && (flags&O_DIRECTORY)){errno=failDirectory;return -1;}
    return openat(parent,name,flags,args...);
}
static int failSyncAfter=-1;
static int trySync(int fd){
    if(failSyncAfter==0){errno=EIO;return -1;}
    if(failSyncAfter>0)--failSyncAfter;
    return fsync(fd);
}
static int failAfter=-1;
static ssize_t tryWrite(int fd,const void *data,size_t len){
    if(failAfter==0){errno=ENOSPC;return -1;}
    if(failAfter>0){--failAfter;len=1;}
    return write(fd,data,len);
}
static int tryLink(int from,const char *src,int to,const char *dst,int flags){
    if(competingTarget){
        int fd=openat(to,dst,O_CREAT|O_EXCL|O_WRONLY,0600);
        assert(fd>=0 && write(fd,"other",5)==5 && !close(fd));
    }
    if(noLinks){errno=ENOTSUP;return -1;}
    return linkat(from,src,to,dst,flags);
}
#define linkat tryLink
#define write tryWrite
#define fsync trySync
#define openat tryOpenAt
#define mkdirat tryMkdirAt
#define fstatat tryStatAt
#include "far2l/src/CopyDestination.hpp"
#undef fstatat
#undef mkdirat
#undef openat
#undef fsync
#undef write
#undef linkat
#include <cstdarg>
#include <fstream>
#include <iterator>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/xattr.h>
#endif
#include <cstdlib>
#ifdef __linux__
#include <endian.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#endif

static bool fail_mode = false;
std::string stageName;
void RandomStringAppend(std::string &name, size_t, size_t, unsigned){
    static unsigned i=0;
    name+=std::to_string(++i);
    stageName=name;
}
std::string InMyTemp(const char*){return "scratch";}
int RenameNoReplaceAt(int,const char*,int,const char*){errno=ENOSYS;return -1;}
void FDScope::CheckedClose(){if(Valid())close(Detach());}
void Stage(CopyDestination &copy,const char* text,mode_t mode=0644){
    int fd=copy.OpenStage(0600);
    assert(fd>=0 && write(fd,text,strlen(text))==ssize_t(strlen(text)));
    assert(!fchmod(fd,mode) && !close(fd));
}
static bool grantCreate=false;
int sdc_open(const char* path, int flags, ...) {
    if(!(flags&O_CREAT)) return open(path, flags);
    va_list args;
    va_start(args,flags);
    unsigned mode=va_arg(args,unsigned);
    va_end(args);
    if(grantCreate){
        assert(flags&O_EXCL);
        assert(!chmod("locked",0700));
    }
    return open(path,flags,mode);
}
int sdc_chown(const char* path, uid_t uid, gid_t gid) { return chown(path, uid, gid); }
int sdc_futimens(int fd,const timespec times[2]){return futimens(fd,times);}
int sdc_fchmod(int fd, mode_t mode) {
    if (fail_mode) { errno = EPERM; return -1; }
    return fchmod(fd, mode);
}
FDScope::~FDScope() { if (Valid()) close(Detach()); }
int sdc_stat(const char* p, struct stat* st) { return stat(p, st); }
static bool formerGroup=false;
int sdc_lstat(const char* p, struct stat* st) {
    int rc=lstat(p,st);
    if(!rc && formerGroup) st->st_gid=static_cast<gid_t>(-2);
    return rc;
}
char *sdc_realpath(const char* p,char* out) {return realpath(p,out);}
ssize_t sdc_readlink(const char *p,char *out,size_t size){return readlink(p,out,size);}
int sdc_unlink(const char* p) { return unlink(p); }
int sdc_rmdir(const char* p) { return rmdir(p); }
int sdc_mkdir(const char* p, mode_t mode) { return mkdir(p, mode); }
int sdc_chmod(const char* p, mode_t mode) { return chmod(p, mode); }
int sdc_rename(const char* from, const char* to) { return rename(from, to); }

static std::string Read(const char* path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), {}};
}

int main(int argc, char** argv) {
    assert(argc == 2 && chdir(argv[1]) == 0);
    std::ofstream("source") << "source";
    std::ofstream("dest") << "previous";
    assert(link("source", "alias") == 0);
    assert(symlink("source", "symlink") == 0);
    for (auto alias : {"alias", "symlink"}) {
        for (bool in_place : {false, true}) {
            CopyDestination copy;
            assert(!copy.Prepare("source", alias, in_place) && errno == EINVAL);
        }
    }
    assert(Read("source") == "source");
    {
        SaveDestination save;
        int fd=save.Open("new",true);
        assert(fd>=0 && write(fd,"ok",2)==2 && !close(fd) && save.Publish() && Read("new")=="ok");
    }
    struct stat identity{};
    for(int error:{EMFILE,EACCES}){
        CopyDestination d;
        failDirectory=error;
        assert(d.Prepare("source","dest",false)==(error==EACCES));
        assert(errno==error && d.OverwriteInPlace()==(error==EACCES));
        failDirectory=0;
        assert(lstat(stageName.c_str(),&identity)<0 && errno==ENOENT);
    }
#ifdef __APPLE__
    assert(!mkdir("inherit",0700));
    std::ofstream("inherit/old")<<"old";
    assert(!system("chmod +a \"user:$(id -un) allow readattr,file_inherit,directory_inherit\" inherit"));
    auto hasACL=[](int fd){
        acl_t acl=acl_get_fd(fd);
        if(!acl){assert(errno==ENOENT);return false;}
        acl_entry_t entry;
        bool present=acl_get_entry(acl,ACL_FIRST_ENTRY,&entry)==0;
        acl_free(acl);
        return present;
    };
    for(bool fresh:{true,false}){
        SaveDestination save;
        int fd=save.Open(fresh ? "inherit/new" : "inherit/old",fresh);
        assert(fd>=0 && !save.InPlace() && hasACL(fd)==fresh && !close(fd));
        assert(save.Publish());
    }
#endif
    noLinks=true;
    for(bool occupied:{false,true}){
        SaveDestination save;
        int fd=save.Open("without-links",true);
        assert(fd>=0 && write(fd,"complete",8)==8 && !close(fd));
        if(occupied)std::ofstream("without-links")<<"competitor";
        assert(save.Publish()==!occupied);
        assert(Read("without-links")==(occupied ? "competitor" : "complete"));
        assert(!unlink("without-links"));
    }
    noLinks=false;
    assert(!stat("dest",&identity));
    assert(!symlink("missing-fallback","dangling-fallback"));
    noLinks=true;
    for(int fault:{1,2,3,0}){
        CopyDestination d;
        assert(d.Prepare("source","dangling-fallback",false));
        int fd=d.OpenStage(0600);
        const timespec times[]={{1700000000,0},{1700000100,0}};
        struct stat version{};
        assert(fd>=0 && write(fd,"copied",6)==6 && !fchmod(fd,0640));
        assert(!futimens(fd,times) && !fstat(fd,&version) && !close(fd));
        if(fault==1){
            competingTarget=true;
            assert(!d.PublishFile("dangling-fallback",false,false) && errno==EEXIST);
            competingTarget=false;
            assert(Read("missing-fallback")=="other" && !unlink("missing-fallback"));
        }else if(fault==2){
            failAfter=1;
            assert(!d.PublishFile("dangling-fallback",false,false) && errno==ENOSPC);
            failAfter=-1;
            assert(access("missing-fallback",F_OK) && errno==ENOENT);
        }else if(fault==3){
            // Cancel during a short write, before the next write could fail.
            failAfter=1;
            const auto cancelled=[] {return failAfter==0;};
            assert(!d.PublishFile("dangling-fallback",false,false,&version,cancelled));
            assert(errno==ECANCELED && cancelled());
            failAfter=-1;
            assert(access("missing-fallback",F_OK) && errno==ENOENT);
            assert(Read("source")=="source");
        }else{
            assert(d.PublishFile("dangling-fallback",false,false,&version));
            struct stat published{};
            assert(!stat("dangling-fallback",&published) && SameCopyVersion(published,version));
            assert((published.st_mode&0777)==0640 && published.st_mtime==times[1].tv_sec);
            assert(Read("missing-fallback")=="copied");
        }
    }
    noLinks=false;
    assert(!mkdir("links",0700) && !symlink("../missing","links/dangling"));
    assert(!symlink("links/dangling","chain"));
    for(int conflict:{1,2,0}){
        struct stat link{};
        assert(!lstat("chain",&link));
        CopyDestination d;
        assert(d.Prepare("source","chain",false,link.st_dev,link.st_ino,true));
        Stage(d,"copied");
        if(conflict==1){
            std::ofstream("missing")<<"external";
            assert(!d.PublishFile("chain",false,false) && Read("missing")=="external");
            assert(!unlink("missing"));
        }else if(conflict==2){
            assert(!unlink("links/dangling") && !symlink("../different","links/dangling"));
            assert(!d.PublishFile("chain",false,false));
            assert(access("missing",F_OK) && access("different",F_OK));
            assert(!unlink("links/dangling") && !symlink("../missing","links/dangling"));
        }else{
            assert(d.PublishFile("chain",false,false) && Read("missing")=="copied");
            struct stat after{};
            assert(!lstat("chain",&after) && after.st_ino==link.st_ino && S_ISLNK(after.st_mode));
            assert(!lstat("links/dangling",&after) && S_ISLNK(after.st_mode));
        }
    }
    {
        CopyDestination copy;
        assert(!copy.Prepare("source","dest",false,identity.st_dev,identity.st_ino+1,true));
    }
    {
        CopyDestination copy;
        assert(copy.Prepare("source","dest",false));
        Stage(copy,"pending");
        assert(!rename(stageName.c_str(),"moved"));
        assert(!mkdir("unrelated",0700));
        std::ofstream("unrelated/item")<<"leave alone";
        assert(!symlink("unrelated",stageName.c_str()));
        assert(!copy.PublishFile("dest",false,false) && Read("dest")=="previous");
    }
    assert(Read("unrelated/item")=="leave alone" && !rmdir("moved") && !unlink(stageName.c_str()));
    std::ofstream("portable")<<"shared";
    assert(!link("portable","other") && !lstat("portable",&identity));
    {
        CopyDestination copy;
        assert(copy.ReplaceLink("source","portable",identity));
        assert(Read("portable")=="source" && Read("other")=="shared");
    }
    {
        CopyDestination copy;
        assert(copy.Prepare("source","dest",false));
        Stage(copy,"setuid",04555);
        assert(copy.PublishFile("dest",true,true));
        assert(!stat("dest",&identity) && (identity.st_mode & 07777)==04555);
        assert(!chmod("dest",0644));
        std::ofstream("dest")<<"previous";
    }
    auto overwrite=[](const char *name){
        CopyDestination copy;
        assert(copy.Prepare("source",name,false) && copy.OverwriteInPlace());
        int src=open("source",O_RDONLY), dst=open(name,O_WRONLY);
        assert(src>=0 && dst>=0 && copy.BeginOverwrite(src,dst,name));
        assert(write(dst,"new",3)==3 && !close(src) && !close(dst));
        assert(copy.PublishFile(name,false,false));
    };
    std::ofstream("linked")<<"previous";
    assert(!symlink("linked","via-link"));
    {
        CopyDestination copy;
        assert(copy.Prepare("source","via-link",false) && copy.create_new);
        Stage(copy,"through link");
        assert(copy.PublishFile("via-link",false,false));
        struct stat linkInfo{};
        assert(!lstat("via-link",&linkInfo) && S_ISLNK(linkInfo.st_mode));
        assert(Read("linked")=="through link");
    }
    assert(!link("linked","sibling"));
    overwrite("via-link");
    assert(Read("linked")=="new" && Read("sibling")=="new");
    {
        CopyDestination copy;
        assert(copy.Prepare("source","linked",false) && copy.OverwriteInPlace());
        int src=open("source",O_RDONLY), dst=open("linked",O_WRONLY);
        assert(!unlink("linked"));
        std::ofstream("linked")<<"another writer";
        assert(!copy.BeginOverwrite(src,dst,"linked"));
        assert(!close(src) && !close(dst) && Read("linked")=="another writer" && Read("sibling")=="new");
    }
    assert(!mkdir("scratch",0700));
    {
        CopyDestination d;
        fixedOwner=true;
        assert(d.Prepare("source","dest",false) && d.OverwriteInPlace() && !d.Staged());
        assert(!fixedOwner && lstat(stageName.c_str(),&identity)<0 && errno==ENOENT);
    }
    for(bool fresh:{true,false}){
        SaveDestination save;
        fixedOwner=true;
        int fd=save.Open("fixed-owner",fresh);
        assert(!fixedOwner && fd>=0 && save.InPlace() && write(fd,"saved",5)==5 && !close(fd));
        assert(save.Publish() && Read("fixed-owner")=="saved");
    }
    {
        CopyDestination d;
        fixedMode=true;
        assert(d.Prepare("source","dest",false) && d.OverwriteInPlace());
        assert(lstat(stageName.c_str(),&identity)<0 && errno==ENOENT);
    }
    for(bool fresh:{true,false}){
        SaveDestination save;
        fixedMode=true;
        int fd=save.Open("fixed-mode",fresh);
        assert(fd>=0 && save.InPlace() && write(fd,"saved",5)==5 && !close(fd));
        assert(save.Publish() && Read("fixed-mode")=="saved");
    }
    for(bool shared:{false,true}){
        std::ofstream("repair")<<"partial";
        if(shared)assert(!link("repair","repair-alias"));
        assert(!stat("repair",&identity));
        std::string recovery;
        {
            SaveDestination d;
            int fd=d.Open("repair",false,&identity);
            assert(fd>=0 && d.InPlace()==shared && write(fd,"complete",8)==8 && !close(fd));
            std::ofstream("repair")<<"external edit";
            assert(!d.Publish() && errno==ESTALE && !d.Partial());
            recovery=d.RecoveryPath();
        }
        assert(Read("repair")=="external edit" && Read(recovery.c_str())=="complete");
        SaveDestination stale;
        assert(stale.Open("repair",false,&identity)<0 && errno==ESTALE);
        assert(!stat("repair",&identity));
        if(shared){
            SaveDestination d;
            int fd=d.Open("repair",false,&identity);
            assert(fd>=0 && write(fd,"complete",8)==8 && !close(fd));
            failSyncAfter=1;
            assert(!d.Publish() && errno==EIO && d.Partial());
            failSyncAfter=-1;
            assert(Read("repair")=="complete" && !stat("repair",&identity));
            assert(SameCopyVersion(identity,d.PartialVersion()));
        }
        SaveDestination retry;
        int fd=retry.Open("repair",false,&identity);
        assert(fd>=0 && write(fd,"final",5)==5 && !close(fd));
        assert(retry.Publish() && !retry.Partial() && Read("repair")=="final");
        if(shared){
            SaveDestination d;
            fd=d.Open("repair",false);
            assert(fd>=0 && write(fd,"visible",7)==7 && !close(fd));
            failSyncAfter=1;
            assert(!d.Publish() && errno==EIO && d.RewriteVisible() && !d.Partial());
            failSyncAfter=-1;
            assert(Read("repair")=="visible");
        }
    }
    if(geteuid()!=0){
        assert(!mkdir("locked",0700));
        std::ofstream("locked/file")<<"old";
        assert(!chmod("locked",0500));
        std::ofstream("former")<<"old";
        formerGroup=true;
        overwrite("former");
        {
            SaveDestination d;
            int fd=d.Open("former",false);
            assert(fd>=0 && d.InPlace() && write(fd,"group",5)==5 && !close(fd));
            assert(d.Publish() && Read("former")=="group");
        }
        formerGroup=false;
        {
            SaveDestination d;
            int fd=d.Open("locked/file",false);
            assert(fd>=0 && d.InPlace() && write(fd,"updated",7)==7 && !close(fd));
            assert(Read("locked/file")=="old" && d.Publish() && Read("locked/file")=="updated");
        }
        std::string recovery;
        {
            SaveDestination d;
            int fd=d.Open("locked/file",false);
            assert(fd>=0 && write(fd,"retry",5)==5 && !close(fd));
            assert(!chmod("locked/file",0400));
            assert(!d.Publish() && Read("locked/file")=="updated");
            recovery=d.RecoveryPath();
        }
        assert(!recovery.empty() && Read(recovery.c_str())=="retry");
        assert(!chmod("locked/file",0600));
        {
            SaveDestination d;
            int fd=d.Open("locked/file",false);
            assert(fd>=0 && write(fd,"complete",8)==8 && !close(fd));
            failAfter=1;
            assert(!d.Publish() && d.Partial());
            failAfter=-1;
            assert(Read("locked/file")=="cpdated" && Read(d.RecoveryPath().c_str())=="complete");
        }
        overwrite("locked/file");
        {
            SaveDestination d;
            int fd=d.Open("locked/new",true);
            assert(fd>=0 && write(fd,"ok",2)==2 && !close(fd));
            grantCreate=true;
            assert(d.Publish() && Read("locked/new")=="ok");
            grantCreate=false;
        }
        assert(!chmod("locked",0700) && Read("locked/file")=="new");
        std::ofstream("write-only")<<"old";
        assert(!chmod("write-only",0200));
        overwrite("write-only");
        assert(!chmod("write-only",0600) && Read("write-only")=="new");
    }
    {
        CopyDestination copy;
        assert(copy.Prepare("source", "dest", false) && copy.create_new);
        Stage(copy,"partial");
    }
    assert(Read("dest") == "previous");
    {
        CopyDestination copy;
        assert(copy.Prepare("source", "dest", false));
        Stage(copy,"complete");
        assert(rename("dest", "saved") == 0);
        std::ofstream("dest") << "new owner";
        assert(!copy.PublishFile("dest", false, false) && errno == EEXIST);
    }
    assert(Read("saved") == "previous" && Read("dest") == "new owner");
    assert(chmod("dest", 0640) == 0);
    struct stat previous{};
    assert(stat("dest", &previous) == 0);
    std::vector<gid_t> groups(getgroups(0, nullptr));
    if (!groups.empty()) {
        assert(getgroups(groups.size(), groups.data()) >= 0);
        for (auto group : groups) {
            if (group != previous.st_gid && chown("dest", previous.st_uid, group) == 0) break;
        }
    }
    assert(stat("dest", &previous) == 0);
#if defined(__APPLE__)
    assert(setxattr("dest", "user.test", "label", 5, 0, 0) == 0);
    assert(system("chmod +a 'everyone deny execute' dest") == 0);
#elif defined(__linux__)
    assert(setxattr("dest", "user.test", "label", 5, 0) == 0);
    struct { posix_acl_xattr_header header; posix_acl_xattr_entry entries[5]; } acl = {
        {htole32(POSIX_ACL_XATTR_VERSION)},
        {{htole16(ACL_USER_OBJ),htole16(6),UINT32_MAX},
         {htole16(ACL_USER),htole16(4),htole32(getuid()+1)},
         {htole16(ACL_GROUP_OBJ),htole16(4),UINT32_MAX},
         {htole16(ACL_MASK),htole16(4),UINT32_MAX},
         {htole16(ACL_OTHER),0,UINT32_MAX}}};
    assert(setxattr("dest", "system.posix_acl_access", &acl, sizeof(acl), 0) == 0);
#endif
    {
        CopyDestination copy;
        assert(copy.Prepare("source", "dest", false));
        Stage(copy,"blocked");
        fail_mode = true;
        assert(!copy.PublishFile("dest", false, false));
        fail_mode = false;
        assert(Read("dest") == "new owner");
    }
    {
        CopyDestination copy;
        assert(copy.Prepare("source", "dest", false));
        Stage(copy,"complete");
        assert(copy.PublishFile("dest", false, false));
    }
    assert(Read("dest") == "complete");
    struct stat st{}; assert(stat("dest",&st)==0 && (st.st_mode & 0777)==0640);
    assert(st.st_gid == previous.st_gid && st.st_uid == previous.st_uid);
    char value[5];
#if defined(__APPLE__)
    assert(getxattr("dest", "user.test", value, 5, 0, 0) == 5);
    acl_t acl=acl_get_file("dest", ACL_TYPE_EXTENDED); assert(acl);
    char* text=acl_to_text(acl,nullptr);assert(text && strstr(text,"deny") && strstr(text,"execute"));
    acl_free(text);acl_free(acl);
#elif defined(__linux__)
    assert(getxattr("dest", "user.test", value, 5) == 5);
    decltype(acl) actual_acl{};
    assert(getxattr("dest","system.posix_acl_access",&actual_acl,sizeof(actual_acl)) == sizeof(acl));
    assert(!memcmp(&acl,&actual_acl,sizeof(acl)));
#endif
#if defined(__APPLE__) || defined(__linux__)
    assert(!memcmp(value,"label",5));
#endif
    {
        CopyDestination copy;
        assert(copy.Prepare("source", "dest", false));
        Stage(copy,"readonly",0444);
        assert(copy.PublishFile("dest", true, true));
        assert(stat("dest", &st) == 0 && (st.st_mode & 0777) == 0444);
#if defined(__APPLE__)
        acl_t saved=acl_get_file("dest",ACL_TYPE_EXTENDED);assert(saved);
        char* entries=acl_to_text(saved,nullptr);assert(entries && strstr(entries,"deny"));
        acl_free(entries);acl_free(saved);
#elif defined(__linux__)
        assert(getxattr("dest","system.posix_acl_access",&actual_acl,sizeof(acl))==sizeof(acl));
        assert(actual_acl.entries[1].e_id==acl.entries[1].e_id);
        assert(!mkdir("default-acl",0700));
        std::ofstream("default-acl/item")<<"old";
        auto directory_acl=acl;
        directory_acl.entries[0].e_perm=htole16(7);
        assert(!setxattr("default-acl","system.posix_acl_default",&directory_acl,sizeof(directory_acl),0));
        for(bool fromSource:{false,true}){
            CopyDestination d;
            assert(d.Prepare("source","default-acl/item",false));
            int fd=d.OpenStage(0600);
            assert(fd>=0 && fgetxattr(fd,"system.posix_acl_access",nullptr,0)<0 && errno==ENODATA);
            if(fromSource)assert(!fsetxattr(fd,"system.posix_acl_access",&acl,sizeof(acl),0));
            assert(!fchmod(fd,0600) && !close(fd));
            assert(d.PublishFile("default-acl/item",true,fromSource));
            const auto size=getxattr("default-acl/item","system.posix_acl_access",&actual_acl,sizeof(acl));
            if(fromSource)assert(size==sizeof(acl) && actual_acl.entries[3].e_perm==0);
            else assert(size<0 && errno==ENODATA);
        }
#endif
    }
}
''')
