// Opt-in integration test. Only creates and removes its own temporary entries.
#include "terminal.hpp"
#include "transfer.hpp"
#include "list_channel.hpp"
#include "text_pages.hpp"
#include "file_tools.hpp"
#include "jobs.hpp"
#include "desktop_data.hpp"
#include "phone_status.hpp"
#include <iostream>

int main(int argc, char **argv) {
    if (argc != 2 && !(argc==3 && (std::string_view(argv[2])=="--trash"||std::string_view(argv[2])=="--next"))) return 2;
    using namespace files;
    std::string id = argv[1];
    auto dir = adb::run({"-s", id, "shell", "-T", "mktemp -d /data/local/tmp/dny.XXXXXXXX"});
    while (!dir.empty() && (dir.back() == '\n' || dir.back() == '\r')) dir.pop_back();
    if (dir.size() != 28 || !dir.starts_with("/data/local/tmp/dny.") ||
        dir.substr(20).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != dir.npos)
        return 3;
    try {
        if(argc==3 && std::string_view(argv[2])=="--next"){
            struct Cleanup {std::string id,dir;~Cleanup(){try{adb::root(id,"rm -rf "+adb::quote(dir));}catch(...){}}} cleanup{id,dir};
            auto run=[&](std::string command){return adb::root(id,"cd "+adb::quote(dir)+" && "+command);};
            run("mkdir in out && echo first > in/f && dd if=/dev/zero of=in/data bs=1024 count=5100 2>/dev/null");
            Task t{Copy,id,dir,child(dir,"out"),{"in"}};
            std::atomic_bool stop=false,pause=false;
            try {stream_file(t,"in",[&](int p,double,double){if(p>0&&p<90)stop=true;},stop,pause);}catch(...){}
            if(!stop||t.tree.empty()||t.partial.empty())throw std::runtime_error("no checkpoint");
            stop=false; t=resume(snapshot(t,0));
            stream_file(t,"in",[](int,double,double){},stop,pause);
            run("cmp in/data out/in/data && cmp in/f out/in/f && echo changed > in/f && echo keep > out/in/keep");
            t.overwrite=true;t.renamed["in"]="in (1)";
            std::string backup;
            stream_file(t,"in",{},stop,pause,[&](auto path){backup=path;});
            if(backup.empty())throw std::runtime_error("no backup");
            run("test $(cat out/in/f) = changed && test $(cat out/in/keep) = keep && test $(cat "+adb::quote(backup+"/f")+") = first");
            run("printf abcdefghi > part");
            Task page{Save,id,dir,"",{"part"}};
            page.offset=3;page.truncated=true;page.original="defghi";page.argument="xyz";
            save(page,child(dir,"part"));
            run("test $(cat part) = abcxyz");
            page.offset=0;page.truncated=false;page.original="abcxyz";page.argument="final";
            backup.clear();page.backup=[&](auto p){backup=p;};
            save(page,child(dir,"part"));
            if(backup.empty())throw std::runtime_error("no editor backup");
            run("test $(cat part) = final && test $(cat "+adb::quote(backup)+") = abcxyz");
            run("printf '\\000\\001\\377' > test.dat");
            Task sample{Edit,id,dir,"",{"test.dat"}};
            if(!read_page(sample,stop,true)||sample.encoding!=5||hex_view(sample.original)!="00 01 FF")throw std::runtime_error("binary fallback");
            sample.argument=hex_bytes("AB 01 FF",3);
            sample.backup=[&](auto p){backup=p;};
            save(sample,child(dir,"test.dat"));
            if(read(id,child(dir,"test.dat"),nullptr,true)!=sample.argument||read(id,backup,nullptr,true)!=sample.original)throw std::runtime_error("binary save");
            for(auto bad:{"AB","AB 01 ZZ","AB 01 FF 0"}){
                bool refused=false;
                try{hex_bytes(bad,3);}catch(...){refused=true;}
                if(!refused)throw std::runtime_error("invalid hex accepted");
            }
            std::cout<<"binary checks OK\n";
            std::cout<<"resumed folder, merge, backup and chunk OK\n";return 0;
        }
        if(argc==3) {
            adb::root(id,"cd "+adb::quote(dir)+" && mkdir collection && echo sample > collection/one && echo note > note.txt");
            Task move{Delete,id,dir};
            std::vector<std::string> entries;
            for (auto name:{"collection","note.txt"}) execute(move,name,[&](auto path){entries.push_back(path);});
            auto measured=measure_trash(id,entries,std::atomic_bool(false));
            if(measured.size()!=2 || !measured[0].folder || measured[1].folder || measured[0].kib<0 || measured[1].kib<0)
                throw std::runtime_error("trash measurement");
            for(auto &row:measured) {
                if(inspect(id,row.entry,true).empty())throw std::runtime_error("trash info");
                auto restore=bin_item(id,row.entry,Restore);
                execute(restore,restore.names.at(0));
                std::cout<<row.kib<<" KiB restored\n";
            }
            adb::root(id,"cd "+adb::quote(dir)+" && echo temporary > purge-test");
            execute(move,"purge-test",[&](auto path){entries.push_back(path);});
            auto purge=bin_item(id,entries.back(),Purge);
            execute(purge,purge.names.at(0));
            adb::root(id,"cd "+adb::quote(dir)+" && test $(cat collection/one) = sample && test $(cat note.txt) = note && rm collection/one note.txt && rmdir collection && rmdir "+adb::quote(dir));
            std::cout<<"file and directory verified and removed\n"; return 0;
        }
        const std::string file = "hello '中文.txt";
        Task task{NewFolder, id, dir, dir};
        execute(task, "sub");
        adb::ListChannel channel;
        if (channel.list(id,dir).empty() || !channel.connected() || channel.list(id,dir).empty())
            throw std::runtime_error("listing channel");
        task.action = NewFile;
        execute(task, file);
        auto reject = [&](const std::string &name) {
            try { execute(task, name); }
            catch (const std::exception &) { return; }
            throw std::runtime_error("expected refusal");
        };
        reject(file);
        task.action = Save;
        task.argument = "Dny 你好\n第二行\n";
        execute(task, file);
        auto actual = read(id, child(dir, file));
        if (actual != task.argument) {
            std::cerr << "expected " << task.argument.size() << " got " << actual.size() << " [" << actual << "]\n";
            throw std::runtime_error("round trip");
        }
        Task find{Search,id,dir};
        find.argument="第二行";
        find.search_contents=true;
        auto matches=files::search(find);
        if (matches.size()!=1 || matches.front()!=child(dir,file)) throw std::runtime_error("content search");
        find.regex=true;
        if (files::search(find)!=matches) throw std::runtime_error("regex content");
        find.regex=false;
        find.search_contents=false;
        find.argument="*.txt";
        if (files::search(find)!=matches) throw std::runtime_error("filename search");
        reject(file); // stale editor
        Task link{Symlink,id,dir};
        link.argument=child(dir,"demo link");
        execute(link,file);
        if (adb::root(id,"readlink "+adb::quote(link.argument)).find(child(dir,file))!=0)
            throw std::runtime_error("symlink target");
        bool blocked=false;
        try { execute(link,file); } catch (const std::exception &) { blocked=true; }
        if (!blocked) throw std::runtime_error("overwrote existing link");
        adb::root(id,"rm "+adb::quote(link.argument));
        task.action = Rename;
        task.argument = "renamed";
        execute(task, file);
        task.destination = child(dir, "sub");
        task.action = Copy;
        transfer(task, "renamed", [](int,double,double) {});
        reject("renamed");
        task.action = Delete;
        execute(task, "renamed");
        {
            auto entries=trash_entries(task);
            if (entries.size()!=1) throw std::runtime_error("trash list");
            auto restore=task;
            restore.action=Restore;
            restore.argument=entries.front().substr(0,entries.front().find('/'));
            Task clash{NewFile,id,dir};
            execute(clash,"renamed");
            bool refused=false;
            try { execute(restore,"renamed"); } catch (...) { refused=true; }
            if (!refused) throw std::runtime_error("restore collision");
            adb::root(id,"rm "+adb::quote(child(dir,"renamed")));
            execute(restore,"renamed");
            execute(task,"renamed");
            restore.action=Purge;
            restore.argument=trash_entries(task).at(0).substr(0,19);
            execute(restore,"renamed");
        }
        task.folder = child(dir, "sub");
        task.destination = dir;
        task.action = Move;
        transfer(task, "renamed", [](int,double,double) {});
        task.folder = dir;
        auto folder = inspect(id, child(dir, "sub"), true);
        if (folder[1] == "—" || folder[0] != "directory") throw std::runtime_error("directory info");
        task.action = Rename;
        task.argument = "hello 'test.sh";
        execute(task, "renamed");
        const std::string script = task.argument;
        auto path = child(dir, script);
        task.action = Save;
        task.original = actual;
        const std::string contents = "read -r value\nprintf 'dny-check:%s\\n' \"$value\"\nexit 7\n";
        task.argument = contents;
        execute(task, script);
        task.action = ChangeMode;
        task.argument = "888";
        reject(script);
        task.argument = "755";
        execute(task, script);
        auto info = inspect(id, path, true);
        if (info[7] != "755" || info[1] != std::to_string(contents.size()) + " B")
            throw std::runtime_error("file info");
        for (auto mode : {"shell", "root"}) {
            task.argument = mode;
            task.names = {script};
            auto args = terminal::arguments(task, false);
            // Simulate two lines of keyboard input: one for the script and one to dismiss.
            args.back() = "printf 'interactive\\n\\n' | /system/bin/sh -c " + adb::quote(args.back())
                          + "; test $? = 7";
            auto output = adb::run(args);
            if (output.find("dny-check:interactive") == output.npos ||
                output.find("Exit code 7") == output.npos)
                throw std::runtime_error("script execution");
        }
        task.names = {script};
        if (!terminal::supported(task)) throw std::runtime_error("shell not supported");
        task.folder="/system/bin"; task.names={"toybox"};
        if (!terminal::supported(task)) throw std::runtime_error("ELF not detected");
        task.folder = dir;
        task.action = Delete;
        execute(task, script);
        auto local = temporary_folder(fs::temp_directory_path());
        auto upload = local / "input";
        fs::create_directory(upload);
        for (int i=0;i<=3;++i) {
            auto raw=convert_text("abc中文😀",i,true);
            int detected=0;
            if (convert_text(raw,detected,false)!="abc中文😀" || detected!=i) throw std::runtime_error("encoding");
        }
        std::string text(limit+22, 'x');
        text.replace(limit-2,6,"abcde\n");
        const std::string binary("a\0b\n\r\n",6);
        std::ofstream(upload/"large.txt",std::ios::binary) << text;
        std::ofstream(upload/"binary.bin",std::ios::binary) << binary;
        auto bytes = upload.u8string();
        task.action = Upload;
        task.argument.assign(reinterpret_cast<const char *>(bytes.data()),bytes.size());
        transfer(task,"tree",[](int,double,double){});
        task.folder = child(dir,"tree");
        task.names = {"large.txt"};
        if (terminal::supported(task)) throw std::runtime_error("non-ELF allowed");
        if (read(id,child(task.folder,"large.txt"),&task).size()!=limit || !task.truncated)
            throw std::runtime_error("preview");
        task.folder = dir;
        task.action = Download;
        auto target = local.u8string();
        task.destination.assign(reinterpret_cast<const char *>(target.data()),target.size());
        std::atomic_bool stopped=false,paused=false;
        {
            TrashIndex index(local);
            for (auto path:{dir,child(dir,"tree")}) {
                Task tmp{NewFile,id,path};
                execute(tmp,"restore-me");
                tmp.action=Delete;
                execute(tmp,"restore-me",[&](auto path){ index.record(id,path); });
            }
            TrashIndex reopened(local);
            auto records=reopened.list(id);
            if (records.size()!=2 || !reopened.list(id,true).empty()) throw std::runtime_error("trash records");
            for (auto &record:records) {
                auto t=bin_item(id,record,Restore);
                execute(t,t.names.at(0));
                reopened.record(id,record,true);
                adb::root(id,"test -f "+adb::quote(child(t.folder,"restore-me"))+
                    " && rm "+adb::quote(child(t.folder,"restore-me")));
            }
            if (!TrashIndex(local).list(id).empty()) throw std::runtime_error("stale records");
        }
        Task big_search{Search,id,child(dir,"tree")};
        big_search.argument="abcde"; big_search.search_contents=true;
        if (files::search(big_search).size()!=1) throw std::runtime_error("large content search");
        Task scan{Edit,id,child(dir,"tree"),"",{"large.txt"}};
        scan.argument="abcde";
        if (!read_page(scan,stopped) || scan.offset+scan.match!=limit-2) throw std::runtime_error("page search");
        scan={Edit,id,child(dir,"tree"),"",{"large.txt"}};
        scan.jump=2;
        if (!read_page(scan,stopped) || scan.offset+scan.match!=limit+4) throw std::runtime_error("line jump");
        Task streaming{Upload,id,dir};
        streaming.argument=path_text(upload/"large.txt");
        try { stream_file(streaming,"resume.txt",[&](int,double,double){stopped=true;},stopped,paused); }
        catch (const std::exception &) { if (!stopped) throw; }
        if (streaming.transferred!=limit) throw std::runtime_error("checkpoint");
        stopped=false;
        streaming.names={"resume.txt"};
        streaming.details={streaming.argument};
        Jobs(local).checkpoint(streaming,0);
        streaming=resume(load_json(local/"active.json"));
        streaming.argument=streaming.details.at(0);
        auto patch=[&](char byte) {
            adb::root(id,"printf "+std::string(1,byte)+" | dd bs=1 count=1 conv=notrunc of="+adb::quote(streaming.stage)+" 2>/dev/null");
        };
        patch('z');
        bool rejected=false;
        try { stream_file(streaming,"resume.txt",{},stopped,paused); }
        catch (const std::exception &e) { rejected=std::string(e.what())=="resume checksum mismatch"; }
        if (!rejected) throw std::runtime_error("damaged checkpoint accepted");
        patch('x');
        streaming=resume(load_json(local/"active.json"));
        streaming.argument=streaming.details.at(0);
        stream_file(streaming,"resume.txt",{},stopped,paused);
        stream_file(task,"resume.txt",{},stopped,paused);
        std::ifstream resumed(local/"resume.txt",std::ios::binary);
        if (std::string(std::istreambuf_iterator<char>(resumed),{})!=text) throw std::runtime_error("resume mismatch");
        resumed.close();
        streaming.action=Delete;
        execute(streaming,"resume.txt");
        stream_file(task,"tree",{},stopped,paused);
        Task folder_copy{Upload,id,dir};
        folder_copy.argument=path_text(local/"tree");
        stream_file(folder_copy,"uploaded",{},stopped,paused);
        if (read(id,child(dir,"uploaded")+"/binary.bin",nullptr,true)!=binary) throw std::runtime_error("binary upload");
        {
            // Exercise the cross-device publishing path with two isolated roots.
            // The public entry point must still reject the same physical phone.
            auto left=child(dir,"source"), right=child(dir,"target");
            auto l=adb::quote(left),r=adb::quote(right);
            adb::root(id,"mkdir -p "+l+"/album/empty "+r+"/album && echo new > "+l+"/album/f && echo old > "+r+"/album/f && echo keep > "+r+"/album/g");
            Task merge{Move,id,left,right,{"album"}};
            merge.peer=id; merge.overwrite=true; merge.renamed["album"]="album (1)";
            bool rejected=false;
            try { stream_file(merge,"album",{},stopped,paused); }
            catch (const std::exception &e) { rejected=std::string(e.what())=="distinct devices required"; }
            if (!rejected) throw std::runtime_error("same phone accepted");
            // Drop the transfer after one completed block and reload the persisted
            // checkpoint. A conflicting file must be kept until overwrite is confirmed.
            Task cross{Copy,id,child(dir,"tree"),right,{"large.txt"}};
            cross.peer=id;
            adb::root(id,"echo old > "+r+"/large.txt");
            cross.renamed["large.txt"]="large (1).txt";
            cross.overwrite=true;
            try {
                transfer_detail::stream_verified(cross,"large.txt",[&](int,double,double){stopped=true;},stopped,paused);
            } catch (const std::exception &) { if (!stopped) throw; }
            stopped=false;
            if (cross.transferred!=limit || read(id,right+"/large.txt")!="old\n") throw std::runtime_error("peer checkpoint");
            Jobs(local).checkpoint(cross,0);
            cross=resume(load_json(local/"active.json"));
            if (cross.overwrite || cross.transferred!=limit || cross.peer!=id) throw std::runtime_error("peer confirmation");
            cross.overwrite=true;
            transfer_detail::stream_verified(cross,"large.txt",{},stopped,paused);
            adb::root(id,"cmp "+adb::quote(child(dir,"tree")+"/large.txt")+" "+r+"/large.txt");
            adb::root(id,"ln -s g "+r+"/album/blocked");
            bool blocked_link=false;
            try { transfer_detail::stream_verified(merge,"album",{},stopped,paused); }
            catch (const std::exception &) { blocked_link=true; }
            if (!blocked_link || read(id,left+"/album/f")!="new\n" || read(id,right+"/album/f")!="old\n")
                throw std::runtime_error("unsafe peer merge");
            adb::root(id,"rm "+r+"/album/blocked");
            std::string bin;
            transfer_detail::stream_verified(merge,"album",{},stopped,paused,[&](auto path){bin=path;});
            if (read(id,right+"/album/f")!="new\n" || read(id,right+"/album/g")!="keep\n" ||
                bin.empty() || read(id,bin+"/f")!="new\n") throw std::runtime_error("peer merge");
            adb::root(id,"[ -d "+r+"/album/empty ] && [ ! -e "+l+"/album ] && rm -r "+l+" "+r);
        }
        Task perm{ChangeMode,id,dir};
        perm.recursive=true; perm.argument="0750"; perm.uid="0"; perm.gid="0";
        execute(perm,"uploaded");
        if (!adb::root(id,"stat -c %a "+adb::quote(child(dir,"uploaded")+"/binary.bin")).starts_with("750"))
            throw std::runtime_error("recursive permissions");
        folder_copy.action=Delete;
        execute(folder_copy,"uploaded");
        auto check = [&](const char *name,const std::string &expected) {
            std::ifstream stream(local/"tree"/name,std::ios::binary);
            std::string value((std::istreambuf_iterator<char>(stream)),{});
            if (value!=expected) throw std::runtime_error("download mismatch");
        };
        check("large.txt",text);
        check("binary.bin",binary);
        fs::remove_all(local);
        task.action = Delete;
        execute(task,"tree");
        if (phone_status::memory(id).find("/data")==std::string::npos) throw std::runtime_error("no memory info");
        for (auto &item:trash_entries(task)) {
            task.action=Purge;
            task.argument=item.substr(0,19);
            execute(task,item.substr(20));
        }
        adb::root(id, "rmdir " + adb::quote(child(dir, "sub")) + " " + adb::quote(dir));
        std::cout << "File operations passed; temporary directory removed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << " in " << dir << '\n';
        return 1;
    }
}
