    auto strings=[](const std::vector<std::string> &s){
        std::vector<slint::SharedString> rows;
        for(auto &line:s)rows.emplace_back(hub::clean(line));
        return std::make_shared<slint::VectorModel<slint::SharedString>>(rows);
    };
    auto ints=[](const std::vector<int> &v){return std::make_shared<slint::VectorModel<int>>(v);};
    auto base_dir=config.parent_path();
    int tab_seen=-1,cycle_hub=0;
    std::vector<hub::Draft> draft_files;
    std::vector<int> samples;
    std::future<hub::Report> report;
    std::string report_device,shell_id,seen_device,activity;
    int report_tab=-1;
    auto run_report=[&](int op,int index,std::string arg){
        if(report.valid()||ui_test)return;
        hub::Draft d;
        if(op==40||op==41){if(size_t(index)>=draft_files.size())return;d=draft_files[index];}
        report_tab=ui->get_station();report_device=serial;
        if(op!=20)ui->set_station_output("…");
        report=std::async(std::launch::async,[=,id=serial]{
            try{return hub::inspect(op,id,arg,d,download_folder(),*closing);}
            catch(const std::exception &e){return hub::Report{(op==60?"APK ×  ":"")+hub::clean(e.what())};}
        });
    };
    auto redraw_queue=[&]{
        std::vector<std::string> rows;
        for(auto &t:jobs.queue)
            rows.push_back(t.device+"  "+t.names.front()+"  × "+std::to_string(t.names.size())+
                " → "+t.peer+" "+(t.action==files::Upload?t.folder:t.destination));
        ui->set_tasks(strings(rows));
    };
    ui->on_station_action([&](int op,int index,slint::SharedString arg){
        if(op>=-1&&op<=1){
            if(index<0||index>=int(jobs.queue.size())||index+op<0||index+op>=int(jobs.queue.size()))return;
            auto old=jobs.queue;
            if(op==0)jobs.queue.erase(jobs.queue.begin()+index);
            else std::swap(jobs.queue[index],jobs.queue[index+op]);
            if(!save_queue()){jobs.queue=std::move(old);ui->set_queued(int(jobs.queue.size()));}
            redraw_queue();return;
        }
        if(op==2){jobs.run=true;return;}
        if(op==3){ui->invoke_pause_transfer();return;}
        if(op==4){ui->invoke_stop_batch();return;}
        if(op==5){command(true,41);return;}
        if(op==12){live.disconnect();return;}
        if(op==70||op==71){
            if(serial.empty()||ui_test||ui->get_device_index()<0)return;
            try{
                if(op==70){
                    auto text=android_bridge::call(serial,"get");
                    if(text.empty()||text.size()>65536)throw std::runtime_error("clipboard");
                    ui->invoke_copy_text(slint::SharedString(hub::clean(text)));
                }else{
                    auto text=std::string(arg);
                    if(text.empty()||text.size()>65536||android_bridge::call(serial,"set",files::shell_input(text)+"\n")!="OK")throw std::runtime_error("clipboard");
                }
                status(2);
            }catch(...){status(3);}
            return;
        }
        if(op==10||op==11){
            if(serial.empty()||ui->get_device_index()<0||ui_test)return;
            shell_id=serial;live.shell(serial,op==11?"\003":std::string(arg));return;
        }
        if(op==60){
            if(report.valid()){ui->set_export_status(ui->get_language()?"Busy, retry shortly":"正在处理其他任务，请稍后重试");return;}
            ui->set_exporting(true);
            ui->set_export_status(slint::SharedString((ui->get_language()?"Exporting APK… ":"正在导出 APK… ")+std::string(arg)));
        }
        if(op==61){ui->set_page(8);ui->set_station(5);tab_seen=5;seen_device=serial;}
        run_report(op,index,std::string(arg));
    });
    ui->set_guard_mode(access_log::Policy(base_dir).mode);
    fs::path question;
    ui->on_decide([&](bool yes){
        if(question.empty())return;
        std::error_code ec;
        if(fs::exists(question,ec)){
            auto target=question;target.replace_extension(".reply");auto tmp=target;tmp+=".tmp";
            {std::ofstream out(tmp);out<<(yes?"allow":"deny");}
            fs::rename(tmp,target,ec);
        }
        question.clear();ui->set_approval("");
    });
    fs::file_time_type log_stamp{},client_stamp{};
    std::string last_filter;
    int last_kind=-1;
    auto audit=[&](bool export_file){
        std::error_code ec;
        auto stamp=fs::last_write_time(base_dir/"mcp-log",ec);
        auto clients_stamp=fs::last_write_time(base_dir/"clients",ec);
        auto filter=std::string(ui->get_audit_filter());
        int kind=ui->get_audit_kind();
        if(!export_file && stamp==log_stamp && clients_stamp==client_stamp && filter==last_filter && kind==last_kind && cycle_hub%100!=0)return;
        hub::Stats stats(base_dir,filter,kind);
        log_stamp=stamp;client_stamp=clients_stamp;last_filter=filter;last_kind=kind;
        ui->set_audit(slint::SharedString(stats.log));
        ui->set_audit_stats(slint::SharedString(stats.label));
        ui->set_clients(slint::SharedString(stats.summary));ui->set_timings(ints(stats.bars));
        if(export_file){
            auto path=download_folder()/("Dny-MCP-"+std::to_string(std::time(nullptr))+".txt");
            fs::create_directories(path.parent_path());std::ofstream out(path);out<<stats.log;out.close();
            ui->set_toast(slint::SharedString(utf8(path)));status(out?17:3);
        }
        if(!activity.empty() && stats.last!=activity && !stats.last.empty() && !export_file && !ui->get_transferring()){
            ui->set_toast(slint::SharedString("MCP   "+stats.last));status(17);
        }
        activity=stats.last.empty()?"-":stats.last;
    };
    ui->on_audit_action([&](int op){
        if(ui_test)return;
        try{
            if(op==1){files::store_json(base_dir/"mcp-mode.json",ui->get_guard_mode());ui->invoke_manage_mcp(-1);}
            else audit(op==2);
        }catch(...){ui->set_guard_mode(access_log::Policy(base_dir).mode);status(3);}
    });
    slint::Timer hub_timer;
    if(!ui_test)hub_timer.start(slint::TimerMode::Repeated,std::chrono::milliseconds(300),[&]{
        try{
            ++cycle_hub;
            if(!shell_id.empty()&&(serial!=shell_id||ui->get_device_index()<0)){live.disconnect();shell_id.clear();}
            if(report.valid()&&report.wait_for(std::chrono::seconds(0))==std::future_status::ready){
                auto r=report.get();
                if(ui->get_exporting()){
                    ui->set_exporting(false);
                    ui->set_export_status(slint::SharedString(r.text));
                    ui->set_toast(slint::SharedString(r.text));status(17);
                }else if(serial==report_device && ui->get_page()==8 && ui->get_station()==report_tab){
                    ui->set_station_output(slint::SharedString(r.text));
                    ui->set_disks(strings(r.disks));ui->set_bars(ints(r.bars));
                    if(r.cpu>=0){samples.push_back(r.cpu);if(samples.size()>60)samples.erase(samples.begin());ui->set_samples(ints(samples));}
                }
            }
            if(ui->get_page()==8){
                auto tab=ui->get_station();
                if(tab!=tab_seen||seen_device!=serial){
                    if(seen_device!=serial){samples.clear();ui->set_samples(ints(samples));}
                    tab_seen=tab;seen_device=serial;ui->set_station_output("");ui->set_disks(strings({}));
                    if(tab==5)run_report(50,0,"");
                    if(tab==4){
                        draft_files=hub::drafts(bridge.drafts);
                        std::vector<std::string> v;for(auto &d:draft_files)v.push_back(d.id+"  "+d.target);
                        ui->set_drafts(strings(v));if(v.empty())ui->set_station_output(ui->get_language()?"No drafts":"没有可恢复的草稿");
                    }
                }
                if(tab==0)redraw_queue();
                if(tab==1&&shell_id==serial)ui->set_station_output(slint::SharedString(live.output()));
                if(tab==2&&cycle_hub%5==0&&!serial.empty())run_report(20,0,"");
            }else tab_seen=-1;
            std::error_code ec;
            if(!question.empty()&&!fs::exists(question,ec)){question.clear();ui->set_approval("");}
            if(question.empty()&&ui->get_guard_mode()==2){
                for(auto &f:fs::directory_iterator(base_dir/"approvals",ec)){
                    if(f.path().extension()!=".ask"||f.file_size()>4096||fs::file_time_type::clock::now()-f.last_write_time()>std::chrono::seconds(30))continue;
                    auto reply=f.path();reply.replace_extension(".reply");if(fs::exists(reply))continue;
                    std::ifstream in(f.path());std::string s(std::istreambuf_iterator<char>(in),{});
                    if(!s.empty()){question=f.path();ui->set_approval(slint::SharedString(hub::clean(s)));break;}
                }
            }
            if(cycle_hub%4==0) audit(false);
        }catch(...){}
    });
    if(first_setup&&!ui_test&&!fs::exists(base_dir/"welcome.json")){
        ui->set_station(5);ui->set_page(8);
        try{files::store_json(base_dir/"welcome.json",true);}catch(...){}
    }
