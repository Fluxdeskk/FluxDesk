#include "updatefiles.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <system_error>
#include <thread>
#include <vector>
#ifdef Q_OS_MACOS
#include <sys/stdio.h>
#include <cerrno>
#endif
namespace fs=std::filesystem;
namespace flux::UpdateFiles {
namespace {
fs::path native(const QString &path) {return fs::path(path.toStdU16String());}
QString shown(const fs::path &path) {return QString::fromStdU16String(path.u16string());}
bool there(const fs::path &path) {
    std::error_code error;
    return fs::exists(fs::symlink_status(path,error));
}
bool fail(QString *why,const QString &text,const std::error_code &error={}) {
    if (why) *why=text+(error?": "+QString::fromLocal8Bit(error.message().c_str()):QString());
    return false;
}
// A virus scanner may hold a new file for a moment on Windows.
bool move(const fs::path &from,const fs::path &to,std::error_code &error) {
#ifdef Q_OS_WIN
    constexpr int tries=40;
#else
    constexpr int tries=1;
#endif
    for (int i=1;;++i) {
        error.clear();
        fs::rename(from,to,error);
        if (!error) return true;
        if (i==tries) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
bool place(const fs::path &from,const fs::path &to,std::error_code &error) {
    fs::create_directories(to.parent_path(),error);
    return !error && move(from,to,error);
}
// Every file and link below a folder, relative to it. Folders only as part of a path.
std::vector<fs::path> files(const fs::path &root,std::error_code &error) {
    std::vector<fs::path> list;
    for (fs::recursive_directory_iterator it(root,error),end;!error && it!=end;it.increment(error)) {
        const auto status=it->symlink_status(error);
        if (error) break;
        if (!fs::is_directory(status)) list.push_back(it->path().lexically_relative(root));
    }
    std::sort(list.begin(),list.end());
    return list;
}
bool library(const fs::path &file) {
    const auto name=file.filename().u8string();
    const std::string text(name.begin(),name.end());
    const auto ends=[&](const std::string &tail){return text.size()>tail.size() && !text.compare(text.size()-tail.size(),tail.size(),tail);};
    return ends(".dll") || ends(".DLL") || ends(".so") || text.find(".so.")!=std::string::npos;
}
// Windows takes names that differ only in case for the same file.
std::u16string folded(const fs::path &file) {
    auto name=file.generic_u16string();
    for (auto &c:name) if (c>=u'A' && c<=u'Z') c+=32;
    return name;
}
bool writeList(const fs::path &file,const std::vector<fs::path> &list) {
    std::ofstream out(file,std::ios::binary|std::ios::trunc);
    for (const auto &item:list) {
        const auto name=item.generic_u8string();
        out.write(reinterpret_cast<const char *>(name.data()),std::streamsize(name.size())).put('\0');
    }
    out.flush();
    return bool(out);
}
constexpr char listName[]=".fluxdesk-files";
std::vector<fs::path> readList(const fs::path &file) {
    std::vector<fs::path> list;
    std::ifstream in(file,std::ios::binary);
    for (std::string name;std::getline(in,name,'\0');) list.emplace_back(std::u8string(name.begin(),name.end()));
    return list;
}
}

bool replace(const QString &stagePath,const QString &rootPath,const QString &programPath,QString *why) {
    const auto stage=native(stagePath),root=native(rootPath),fresh=stage/"new",old=stage/"old",program=native(programPath);
    std::error_code error;
    if (interrupted(stagePath)) return fail(why,"An earlier change is not finished.");
    auto list=files(fresh,error);
    if (!error) {
        std::vector<fs::path> libraries;
        for (const auto &file:list) if (library(file)) libraries.push_back(file);
        if (!writeList(fresh/listName,libraries)) return fail(why,"Could not write to "+shown(fresh)+".");
        if (std::find(list.begin(),list.end(),fs::path(listName))==list.end()) list.emplace_back(listName);
    }
    if (error || list.empty()) return fail(why,"The new version is not complete",error);
    const auto main=std::find(list.begin(),list.end(),program.lexically_normal());
    if (main==list.end()) return fail(why,"The new version has no "+shown(program)+".");
    std::rotate(main,main+1,list.end());
    fs::remove_all(old,error);
    if (error) return fail(why,"Could not clear "+shown(old),error);
    // A library the new version no longer has could still be loaded by it. Only
    // those an update put here count. Anyone may keep other ones in this folder.
    std::vector<fs::path> stale,added;
    std::set<std::u16string> kept;
    for (const auto &file:list) kept.insert(folded(file));
    for (const auto &item:readList(root/listName)) {
        const auto file=item.lexically_normal();
        const bool inside=file.is_relative() && !file.empty() && *file.begin()!=fs::path("..");
        if (inside && library(file) && !kept.contains(folded(file)) && there(root/file)) stale.push_back(file);
    }
    for (const auto &file:list) if (!there(root/file)) added.push_back(file);
    // Known before the first file moves, so that an interrupted run finds its way back.
    if (!writeList(stage/"added",added) || !writeList(stage/"moving",{})) return fail(why,"Could not write to "+shown(stage)+".");
    const auto undo=[&](const QString &text) {
        const auto cause=error;
        QString more;
        if (!restore(stagePath,rootPath,&more)) return fail(why,text+" ("+QString::fromLocal8Bit(cause.message().c_str())+"), and the earlier files did not all go back: "+more);
        return fail(why,text,cause);
    };
    for (const auto &file:stale) if (!place(root/file,old/file,error)) return undo("Could not replace "+shown(file));
    for (const auto &file:list) {
        if (there(root/file) && !place(root/file,old/file,error)) return undo("Could not replace "+shown(file));
        if (!place(fresh/file,root/file,error)) return undo("Could not put the new "+shown(file)+" in place");
    }
    fs::remove(stage/"moving",error);
    if (there(stage/"moving")) return undo("Could not finish the change");
    return true;
}
bool restore(const QString &stagePath,const QString &rootPath,QString *why) {
    const auto stage=native(stagePath),root=native(rootPath),fresh=stage/"new",old=stage/"old";
    std::error_code error;
    std::vector<fs::path> list;
    if (!there(old) && !there(stage/"added")) return true;
    if (there(old)) list=files(old,error);
    if (error) return fail(why,"Could not read "+shown(old),error);
    // If this ends halfway, the next start goes on with it.
    if (!interrupted(stagePath) && !writeList(stage/"moving",{})) return fail(why,"Could not write to "+shown(stage)+".");
    bool ok=true;
    const auto note=[&](const fs::path &file) {if (ok) fail(why,"Could not restore "+shown(file),error);ok=false;};
    for (const auto &file:readList(stage/"added")) {
        if (there(root/file) && !place(root/file,fresh/file,error)) note(file);
        // Folders that came with it. One that holds anything stays.
        std::error_code full;
        for (auto folder=file.parent_path();!folder.empty() && fs::remove(root/folder,full);folder=folder.parent_path()) {}
    }
    for (const auto &file:list) {
        if (there(root/file) && !place(root/file,fresh/file,error)) {note(file);continue;}
        if (!place(old/file,root/file,error)) note(file);
    }
    if (ok) {fs::remove(stage/"added",error);fs::remove(stage/"moving",error);}
    return ok;
}
bool interrupted(const QString &stage) {return there(native(stage)/"moving");}

namespace {
bool swap(const fs::path &from,const fs::path &to,const fs::path &aside,std::error_code &error) {
#ifdef Q_OS_MACOS
    if (!::renamex_np(from.c_str(),to.c_str(),RENAME_SWAP)) return true;
    if (errno!=ENOTSUP && errno!=EINVAL) {error.assign(errno,std::generic_category());return false;}
#endif
    if (!move(to,aside,error)) return false;
    const bool moved=move(from,to,error);
    std::error_code ignored;
    move(aside,moved?from:to,ignored);
    return moved;
}
}
bool replaceWhole(const QString &stagePath,const QString &targetPath,QString *why) {
    const auto stage=native(stagePath),target=native(targetPath),fresh=stage/"new"/target.filename(),old=stage/"old";
    std::error_code error;
    if (!there(fresh)) return fail(why,"The new version is not complete.");
    fs::remove_all(old,error);
    if (!error) fs::create_directories(old,error);
    if (error) return fail(why,"Could not clear "+shown(old),error);
    if (!there(target)) return place(fresh,target,error) || fail(why,"Could not move the new version to "+shown(target),error);
    if (!swap(fresh,target,stage/"aside",error)) return fail(why,"Could not replace "+shown(target),error);
    if (move(fresh,old/target.filename(),error)) return true; // From there it could still run.
    const auto cause=error;
    restoreWhole(stagePath,targetPath,nullptr);
    return fail(why,"Could not keep the earlier version in "+shown(old),cause);
}
bool restoreWhole(const QString &stagePath,const QString &targetPath,QString *why) {
    const auto stage=native(stagePath),target=native(targetPath);
    std::error_code error;
    for (const auto &old:{stage/"old"/target.filename(),stage/"new"/target.filename()}) if (there(old))
        return swap(old,target,stage/"aside",error) || fail(why,"Could not restore "+shown(target),error);
    // There was none before.
    return place(target,stage/"new"/target.filename(),error) || fail(why,"Could not take back "+shown(target),error);
}
bool copyTree(const QString &from,const QString &to,QString *why) {
    std::error_code error;
    removeTree(to);
    fs::create_directories(native(to).parent_path(),error);
    if (!error) fs::copy(native(from),native(to),fs::copy_options::recursive|fs::copy_options::copy_symlinks,error);
    return !error || fail(why,"Could not copy the new version to "+to,error);
}
bool moveTo(const QString &from,const QString &to,QString *why) {
    std::error_code error;
    return place(native(from),native(to),error) || fail(why,"Could not move "+from,error);
}
bool removeTree(const QString &path) {
    std::error_code error;
    fs::remove_all(native(path),error);
    return !there(native(path));
}
bool clear(const QString &stage) {
    if (interrupted(stage)) return false;
    if (removeTree(stage)) return true;
    std::error_code error;
    const auto root=native(stage);
    auto aside=root;
    aside+=".left-"+std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    const auto rest=files(root,error);
    // Windows renames a running program, but not a folder it runs from.
    for (size_t i=0;i<rest.size();++i) place(root/rest[i],aside/std::to_string(i),error);
    return removeTree(stage);
}
void tidy(const QString &stage) {
    if (interrupted(stage)) return;
    removeTree(stage);
    std::error_code error;
    const auto root=native(stage);
    const auto start=root.filename().u16string()+u".left-";
    std::vector<fs::path> old;
    for (fs::directory_iterator it(root.parent_path(),error),end;!error && it!=end;it.increment(error))
        if (it->path().filename().u16string().starts_with(start)) old.push_back(it->path());
    for (const auto &path:old) fs::remove_all(path,error);
}
}
